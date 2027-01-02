/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "NativeParity.h"

#include "Gpu/GpuTestSelector.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/GpuTransferModel.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ColorCorrect.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Engine/Gpu/GpuRuntime.h"

NATRON_NAMESPACE_USING

namespace {

const int kWidth = 256;
const int kHeight = 768;
const double kTime = 1.;
const qint64 kFrameTimeoutMs = 60000;
const char* const kStripsReason = "viewer handoff: strips";
const char* const kRefusalDetail = "5 channels";

struct FrameRun {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
};

int
taskOf(const FrameGraph& graph,
       const NodePtr& node)
{
    for (std::size_t i = 0; i < graph.tasks.size(); ++i) {
        if (graph.tasks[i].key.node == node) {
            return (int)i;
        }
    }

    return -1;
}

// Asks no effect, so the plan depends only on the node lists and needs no device.
PlacementInputs
placementOf(const std::vector<NodePtr>& gpuNodes,
            const std::vector<NodePtr>& cachedNodes = std::vector<NodePtr>())
{
    std::set<const Node*> gpu;
    for (const NodePtr& node : gpuNodes) {
        gpu.insert(node.get());
    }
    std::set<const Node*> cached;
    for (const NodePtr& node : cachedNodes) {
        cached.insert(node.get());
    }
    PlacementInputs inputs;
    inputs.canRenderOnGpu = [gpu](const FrameGraph::Task& task, GpuRefusal* refusal) {
        if (gpu.count(task.key.node.get())) {
            return true;
        }
        refusal->detail = kRefusalDetail;

        return false;
    };
    inputs.isCached = [cached](const FrameGraph::Task& task) {
        return cached.count(task.key.node.get()) != 0;
    };

    return inputs;
}

void
addPlacedGraph(const FrameGraph& unplaced,
               const PlacementInputs& inputs,
               const std::vector<RegionFallback>& fallbacks,
               GpuPlacementSnapshotBuilder* builder)
{
    FrameGraph real = unplaced;
    const ShadowPlacement shadow = placeGraphWithShadow(real, inputs);
    builder->addGraph(real, shadow);
    builder->finishGraph(EffectInstance::eRenderRoIRetCodeOk, fallbacks);
}

const GpuPlacementSnapshot::Member*
findMember(const GpuPlacementSnapshot::Region& region,
           const NodePtr& node)
{
    for (const GpuPlacementSnapshot::Member& member : region.members) {
        if (member.node.lock() == node) {
            return &member;
        }
    }

    return nullptr;
}

const GpuPlacementSnapshot::Region*
findRegion(const GpuPlacementSnapshot& snapshot,
           const NodePtr& node)
{
    for (const GpuPlacementSnapshot::Region& region : snapshot.regions) {
        if (findMember(region, node)) {
            return &region;
        }
    }

    return nullptr;
}

const GpuPlacementSnapshot::NodeDevice*
findDevice(const GpuPlacementSnapshot& snapshot,
           const NodePtr& node)
{
    for (const GpuPlacementSnapshot::NodeDevice& device : snapshot.devices) {
        if (device.node.lock() == node) {
            return &device;
        }
    }

    return nullptr;
}

bool
isPipe(const GpuPlacementSnapshot::Pipe& pipe,
       const NodePtr& destNode,
       int inputNb)
{
    return (pipe.destNode.lock() == destNode) && (pipe.inputNb == inputNb);
}

std::vector<float>
readRgba(const ImagePtr& image,
         const RectI& window)
{
    std::vector<float> out((std::size_t)window.area() * 4, 0.f);

    if (!image || (image->getBitDepth() != eImageBitDepthFloat)) {
        return out;
    }
    const int nComps = (int)image->getComponentsCount();
    Image::ReadAccess access = image->getReadRights();
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* pixel = (const float*)access.pixelAt(x, y);
            if (!pixel) {
                continue;
            }
            float* dst = &out[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
            for (int c = 0; c < std::min(nComps, 4); ++c) {
                dst[c] = pixel[c];
            }
        }
    }

    return out;
}

float
worstDiff(const std::vector<float>& a,
          const std::vector<float>& b)
{
    float worst = 0.f;
    for (std::size_t i = 0; (i < a.size()) && (i < b.size()); ++i) {
        worst = std::max(worst, std::fabs(a[i] - b[i]));
    }

    return worst;
}

bool
anyNonZero(const std::vector<float>& pixels)
{
    return std::any_of(pixels.begin(), pixels.end(), [](float v) { return v != 0.f; });
}

std::string
writeSource(const QTemporaryDir& dir)
{
    const std::string path = (dir.path() + QString::fromUtf8("/source.exr")).toStdString();
    OIIO::ImageSpec spec(kWidth, kHeight, 4, OIIO::TypeDesc::FLOAT);
    std::vector<float> pixels((std::size_t)kWidth * kHeight * 4);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            float* p = &pixels[((std::size_t)y * kWidth + x) * 4];
            p[0] = (float)x / kWidth;
            p[1] = (float)y / kHeight;
            p[2] = (float)((x * 7 + y * 13) % 97) / 96.f;
            p[3] = 0.25f + 0.75f * (float)((x + y) % 5) / 4.f;
        }
    }
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    if (!out || !out->open(path, spec) || !out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) || !out->close()) {
        return std::string();
    }

    return path;
}

std::vector<std::string>
readProfileRecords(const std::string& path)
{
    std::vector<std::string> records;
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return records;
    }
    for (const QByteArray& line : file.readAll().split('\n')) {
        if (!line.isEmpty()) {
            records.push_back(line.toStdString());
        }
    }

    return records;
}

double
numberOf(const std::string& record,
         const std::string& key)
{
    const std::size_t at = record.find("\"" + key + "\":");

    return (at == std::string::npos) ? -1. : std::atof(record.c_str() + at + key.size() + 3);
}

int
legacyFallbacksOf(const FrameRun& run,
                  const std::string& reason)
{
    const std::map<std::string, int> reasons = run.stats->getLegacyFallbackReasons();
    const std::map<std::string, int>::const_iterator found = reasons.find(reason);

    return (found == reasons.end()) ? 0 : found->second;
}

int
cpuFallbacksOf(const FrameRun& run)
{
    int total = 0;
    for (const std::pair<const std::string, int>& reason : run.stats->getCpuFallbackReasons()) {
        total += reason.second;
    }

    return total;
}

} // namespace

/**
 * @brief A CPU Read feeding a Grade, a Blur and a ColorCorrect, which the frames place on the GPU as one region whose
 * output is the frame's root.
 **/
class ViewerRootOnDevice
    : public BaseTest {
protected:
    ViewerRootOnDevice()
        : BaseTest()
        , _scheduler(0)
        , _savedBody()
        , _swappedContext()
        , _swapped(false)
        , _gpuReady(false)
        , _skipReason()
        , _last(std::make_shared<RenderScheduler::RegionReport>())
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(false);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "viewerRootOnDevice", 1.));
        appPTR->clearAllCaches();

        _scheduler = appPTR->getRenderScheduler();
        _savedBody = _scheduler->getRegionBody();
        std::shared_ptr<RenderScheduler::RegionReport> last = _last;
        _scheduler->setRegionBody([last](const FrameRenderContextPtr& context,
                                         const FrameGraph& graph,
                                         int region,
                                         const RenderScheduler::CpuFallbackLease& lease,
                                         std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
                                         RenderScheduler::RegionReport* report) {
            const EffectInstance::RenderRoIRetCode code = runGpuRegion(context, graph, region, lease, rootPlanes, report);
            if (report) {
                *last = *report;
            }

            return code;
        });

        GpuContext* app = appPTR->getGpuContext();
        if (app) {
            app->waitForInit(std::chrono::seconds(60));
        }
        if (app && app->isAvailable()) {
            _gpuReady = true;

            return;
        }
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _skipReason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

            return;
        }
        _swappedContext = appPTR->swapGpuContextForTests(std::move(forced));
        _swapped = true;
        _gpuReady = true;
    }

    virtual void TearDown() OVERRIDE
    {
        setGpuStripOverridesForTests(0, 0);
        setGpuStripPipeliningForTests(GpuStripPipelining::Auto);
        _scheduler->setRegionBody(_savedBody);
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        if (_swapped) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_swappedContext));
            forced.reset();
            _swapped = false;
        }
        BaseTest::TearDown();
    }

    // The bundled gtest has no GTEST_SKIP, so each test returns early on false.
    bool gpuOrSkip()
    {
        if (_gpuReady) {
            return true;
        }
        const char* require = std::getenv("NATRON_TEST_REQUIRE_GPU");
        if (require && (std::strcmp(require, "1") == 0)) {
            ADD_FAILURE() << "NATRON_TEST_REQUIRE_GPU=1 but " << _skipReason;
        } else {
            std::printf("[  SKIPPED ] %s\n", _skipReason.c_str());
        }

        return false;
    }

    NodePtr makeNode(const char* pluginID,
                     int major)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID), major);
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    bool makeChain()
    {
        if (!_sourceDir.isValid()) {
            return false;
        }
        const std::string path = writeSource(_sourceDir);
        if (path.empty()) {
            return false;
        }
        _read = makeNode(PLUGINID_NATRON_READ, PLUGIN_MAJOR_NATRON_READ);
        _grade = makeNode(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
        _blur = makeNode(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);
        _colorCorrect = makeNode(PLUGINID_NATRON_COLORCORRECT, PLUGIN_MAJOR_NATRON_COLORCORRECT);
        if (!_read || !_grade || !_blur || !_colorCorrect) {
            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kOfxImageEffectFileParamName).get());
        if (!file) {
            return false;
        }
        file->setValue(path);
        _read->getEffectInstance()->dropCachedMetadata();
        const std::string master = kColorCorrectGroupMaster;
        if (!setKnobValues(_grade, "multiply", { 1.25, 1.25, 1.25, 1.25 }) || !setKnobValues(_grade, "offset", { 0.05, 0.05, 0.05, 0.05 }) || !setKnobValues(_blur, kBlurParamSize, { 9., 9. }) || !setKnobValues(_colorCorrect, master + kColorCorrectParamSaturation, { 0.8, 0.8, 0.8, 0.8 }) || !setKnobValues(_colorCorrect, master + kColorCorrectParamGain, { 1.1, 1.1, 1.1, 1.1 })) {
            return false;
        }
        connectNodes(_read, _grade, 0, true);
        connectNodes(_grade, _blur, 0, true);
        connectNodes(_blur, _colorCorrect, 0, true);

        return true;
    }

    bool prepareFrame(const NodePtr& root,
                      const RectI& renderWindow,
                      FrameRun* run,
                      std::string* error,
                      bool draftMode = false)
    {
        run->abortInfo = AbortableRenderInfo::create(true, 0);
        run->stats = std::make_shared<RenderStats>(false);

        ParallelRenderArgsSetter frameArgs(kTime,
                                           ViewIdx(0),
                                           false /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           run->abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           draftMode,
                                           run->stats);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        const RectD window(renderWindow.x1, renderWindow.y1, renderWindow.x2, renderWindow.y2);
        if (EffectInstance::computeRequestPass(kTime, ViewIdx(0), 0 /*mipmapLevel*/, window, root, *request) == eStatusFailed) {
            *error = "request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);

        run->context = FrameRenderContext::create(kTime,
                                                  ViewIdx(0),
                                                  false /*isRenderUserInteraction*/,
                                                  false /*isSequential*/,
                                                  run->abortInfo,
                                                  root,
                                                  0 /*textureIndex*/,
                                                  getApp()->getTimeLine().get(),
                                                  NodePtr(),
                                                  false /*isAnalysis*/,
                                                  draftMode,
                                                  run->stats);
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, kTime, ViewIdx(0), 0 /*mipmapLevel*/);
        if (run->graph.tasks.empty()) {
            *error = "empty graph";

            return false;
        }

        return true;
    }

    // Every task of gpuNodes whose effect can render it on the GPU, placed as placeGraph() does if every region is accepted.
    static PlacementInputs gpuOnly(const FrameRenderContextPtr& context,
                                   const std::vector<NodePtr>& gpuNodes)
    {
        std::set<const Node*> gpu;
        for (const NodePtr& node : gpuNodes) {
            gpu.insert(node.get());
        }
        PlacementInputs inputs;
        inputs.canRenderOnGpu = [gpu, context](const FrameGraph::Task& task, GpuRefusal*) {
            if (!gpu.count(task.key.node.get())) {
                return false;
            }
            GpuQuery query;
            if (!makeGpuQueryForTask(task, *context, &query)) {
                return false;
            }
            const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(task.key.node->getEffectInstance().get());

            return native && native->canRenderOnGpu(query);
        };

        return inputs;
    }

    // The chain's frame, its three GPU nodes placed as one region, asking for its root on the device or not.
    bool prepareChainFrame(bool wantsRootOnDevice,
                           FrameRun* run,
                           std::string* error)
    {
        if (!prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), run, error)) {
            return false;
        }
        placeGraph(run->graph, gpuOnly(run->context, { _grade, _blur, _colorCorrect }));
        if ((run->graph.regions.size() != 1) || (run->graph.regions[0].members.size() != 3)) {
            *error = "the chain is not one region of three members";

            return false;
        }
        run->context->setWantsRootOnDevice(wantsRootOnDevice);

        return true;
    }

    bool render(FrameRun* run)
    {
        *_last = RenderScheduler::RegionReport();
        run->future = _scheduler->submit(run->context, std::move(run->graph), RenderScheduler::Priority::Interactive);
        QElapsedTimer timer;
        timer.start();
        while (!run->future->isFinished()) {
            if (timer.elapsed() > kFrameTimeoutMs) {
                _scheduler->abort(run->context);
                run->future->wait();

                return false;
            }
            QThread::msleep(1);
        }

        return run->future->wait() == EffectInstance::eRenderRoIRetCodeOk;
    }

    // The key renderRoI looks the RGBA output of node's task in graph up by.
    static ImageKey outputKey(const FrameGraph& graph,
                              const NodePtr& node)
    {
        const int index = taskOf(graph, node);
        if (index < 0) {
            return ImageKey();
        }
        const FrameGraph::Task& task = graph.tasks[index];

        return task.key.node->getEffectInstance()->outputCacheKey(task.nodeHash, task.cacheKeyHasTime, task.key.time, task.key.view, false /*draft*/, task.cacheMipmapLevel).forEntry(task.key.mipmapLevel, ImageLayerDesc::getRGBAComponents(), eImageBitDepthFloat);
    }

    // A RAM entry of the host tier, not the stub a peek makes of a device entry.
    static bool inHostTier(const ImageKey& key)
    {
        std::list<ImagePtr> cached;
        if (!appPTR->peekImage(key, &cached)) {
            return false;
        }
        for (const ImagePtr& image : cached) {
            if (image && (image->getStorageMode() == eStorageModeRAM) && image->isAllocated()) {
                return true;
            }
        }

        return false;
    }

    // The bytes of the RAM entry of the host tier under key, 0 without one.
    static std::size_t hostTierBytes(const ImageKey& key)
    {
        std::list<ImagePtr> cached;
        if (!appPTR->peekImage(key, &cached)) {
            return 0;
        }
        for (const ImagePtr& image : cached) {
            if (image && (image->getStorageMode() == eStorageModeRAM) && image->isAllocated()) {
                return (std::size_t)image->getBounds().area() * image->getComponentsCount() * sizeof(float);
            }
        }

        return 0;
    }

    // The chain's RAM root, rendered on the GPU without asking for the root on the device.
    bool renderRamRoot(ImagePtr* root,
                       std::string* error)
    {
        FrameRun run;
        if (!prepareChainFrame(false, &run, error)) {
            return false;
        }
        if (!render(&run)) {
            *error = "the frame without the flag failed";

            return false;
        }
        const std::map<ImageLayerDesc, ImagePtr> planes = run.future->takeRootPlanes();
        if (planes.empty() || !planes.begin()->second || !run.context->takeRootDevicePlanes().empty()) {
            *error = "the frame without the flag has no RAM root, or a device one";

            return false;
        }
        if ((run.stats->getGpuRegionsRun() != 1) || (run.stats->getDownloadCount() != 1)) {
            *error = "the frame without the flag did not run one region downloading its root";

            return false;
        }
        *root = planes.begin()->second;
        appPTR->clearAllCaches();

        return true;
    }

    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _savedBody;
    std::unique_ptr<GpuContext> _swappedContext;
    bool _swapped;
    bool _gpuReady;
    std::string _skipReason;
    std::shared_ptr<RenderScheduler::RegionReport> _last;
    QTemporaryDir _sourceDir;
    NodePtr _read;
    NodePtr _grade;
    NodePtr _blur;
    NodePtr _colorCorrect;
};

TEST_F(ViewerRootOnDevice, TheRootStaysOnTheDeviceAndMatchesTheRamRoot)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(makeChain());
    const RectI window(0, 0, kWidth, kHeight);
    ImagePtr ramRoot;
    std::string error;
    ASSERT_TRUE(renderRamRoot(&ramRoot, &error)) << error;
    const std::vector<float> want = readRgba(ramRoot, window);
    ASSERT_TRUE(anyNonZero(want)) << "the RAM root is black, which proves nothing";

    FrameRun run;
    ASSERT_TRUE(prepareChainFrame(true, &run, &error)) << error;
    QTemporaryDir profileDir;
    ASSERT_TRUE(profileDir.isValid());
    RenderScheduler::setProfilePath((profileDir.path() + QString::fromUtf8("/profile")).toStdString());
    const bool rendered = render(&run);
    RenderScheduler::flushProfile();
    const std::string profilePath = RenderScheduler::getProfileFilePath();
    RenderScheduler::setProfilePath(std::string());
    ASSERT_TRUE(rendered);

    const RenderScheduler::RegionReport report = *_last;
    EXPECT_EQ(0, cpuFallbacksOf(run));
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, report.strips);
    EXPECT_GT(report.uploadBytes, 0u);
    EXPECT_EQ(0u, report.downloadBytes);
    EXPECT_EQ(0, run.stats->getDownloadCount());
    EXPECT_EQ(0, run.context->getStore().downloadCount());
    EXPECT_EQ(0, legacyFallbacksOf(run, kStripsReason));
    EXPECT_TRUE(run.future->getRootPlanes().empty());

    int regionRecords = 0;
    for (const std::string& record : readProfileRecords(profilePath)) {
        if (record.compare(0, 17, "{\"kind\":\"region\",") != 0) {
            continue;
        }
        ++regionRecords;
        EXPECT_EQ(0., numberOf(record, "downloadBytes")) << record;
        EXPECT_GT(numberOf(record, "uploadBytes"), 0.) << record;
    }
    EXPECT_EQ(1, regionRecords);

    std::map<ImageLayerDesc, GpuDeviceImagePtr> devicePlanes = run.context->takeRootDevicePlanes();
    ASSERT_EQ(1u, devicePlanes.size());
    const GpuDeviceImagePtr device = devicePlanes.begin()->second;
    ASSERT_TRUE(bool(device));
    EXPECT_EQ(ramRoot->getBounds(), device->bounds());
    const ImagePtr downloaded = device->downloadToRam();
    ASSERT_TRUE(bool(downloaded));
    EXPECT_EQ(0.f, worstDiff(want, readRgba(downloaded, window)));
}

TEST_F(ViewerRootOnDevice, AnEvictedRootKeepsItsPixels)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(makeChain());
    const RectI window(0, 0, kWidth, kHeight);
    ImagePtr ramRoot;
    std::string error;
    ASSERT_TRUE(renderRamRoot(&ramRoot, &error)) << error;

    FrameRun run;
    ASSERT_TRUE(prepareChainFrame(true, &run, &error)) << error;
    ASSERT_TRUE(render(&run));
    std::map<ImageLayerDesc, GpuDeviceImagePtr> devicePlanes = run.context->takeRootDevicePlanes();
    ASSERT_EQ(1u, devicePlanes.size());
    const GpuDeviceImagePtr device = devicePlanes.begin()->second;
    ASSERT_TRUE(bool(device));
    const std::size_t bytes = device->bytes();
    ASSERT_GT(bytes, 0u);

    gpu::GpuRuntime* runtime = appPTR->getGpuContext()->runtime();
    EXPECT_GE(runtime->pool().evict(std::numeric_limits<std::uint64_t>::max()), (std::uint64_t)bytes);
    EXPECT_EQ(0u, device->bytes()) << "the pool could not reclaim the root";
    EXPECT_EQ(nullptr, device->pin());
    EXPECT_EQ(1, run.stats->getEvictions());
    const ImagePtr copy = device->downloadToRam();
    ASSERT_TRUE(bool(copy));
    EXPECT_EQ(0.f, worstDiff(readRgba(ramRoot, window), readRgba(copy, window)));
}

TEST_F(ViewerRootOnDevice, ForcedStripsDownloadTheRootAndCountIt)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(makeChain());
    const RectI window(0, 0, kWidth, kHeight);
    ImagePtr ramRoot;
    std::string error;
    ASSERT_TRUE(renderRamRoot(&ramRoot, &error)) << error;

    // A 1 MB storage buffer range holds 256 rows of the 256-pixel RGBA float image, so the region strips.
    setGpuStripOverridesForTests(1u << 20, 64);
    FrameRun run;
    ASSERT_TRUE(prepareChainFrame(true, &run, &error)) << error;
    const ImageKey gradeKey = outputKey(run.graph, _grade);
    const ImageKey blurKey = outputKey(run.graph, _blur);
    ASSERT_FALSE(inHostTier(gradeKey));
    ASSERT_FALSE(inHostTier(blurKey));
    ASSERT_TRUE(render(&run));

    const RenderScheduler::RegionReport report = *_last;
    EXPECT_EQ(0, cpuFallbacksOf(run));
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_GT(report.strips, 1);
    const std::size_t rootBytes = (std::size_t)ramRoot->getBounds().area() * 4 * sizeof(float);
    EXPECT_GT(run.stats->getDownloadCount(), 0);
    EXPECT_TRUE(inHostTier(gradeKey)) << "the host tier did not admit the Grade";
    EXPECT_TRUE(inHostTier(blurKey)) << "the host tier did not admit the Blur";
    // The Grade and the Blur reach the host tier, and the root comes back to RAM whole on top of them.
    const std::size_t gradeBytes = hostTierBytes(gradeKey);
    const std::size_t blurBytes = hostTierBytes(blurKey);
    EXPECT_GT(gradeBytes, 0u);
    EXPECT_GT(blurBytes, 0u);
    EXPECT_GE(report.downloadBytes, rootBytes + gradeBytes + blurBytes);
    EXPECT_EQ(1, legacyFallbacksOf(run, kStripsReason));
    EXPECT_TRUE(run.context->takeRootDevicePlanes().empty());

    const std::map<ImageLayerDesc, ImagePtr> planes = run.future->getRootPlanes();
    ASSERT_FALSE(planes.empty());
    EXPECT_EQ(0.f, worstDiff(readRgba(ramRoot, window), readRgba(planes.begin()->second, window)));
}

// Three light nodes weigh under kGpuRegionMinWeight, so the weight rule sends the region to the GPU only when it moves
// no image: with every input already on the device that holds once the root stays there, and not while it downloads.
TEST_F(ViewerRootOnDevice, PlacementAcceptsTheRegionOnceTheRootStaysOnTheDevice)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;
    FrameGraph whole = run.graph;
    placeGraph(whole, gpuOnly(run.context, { _grade, _blur, _colorCorrect }));
    ASSERT_EQ(1u, whole.regions.size());
    const FrameGraph::Region region = whole.regions[0];
    ASSERT_GE(taskPixelCount(whole.tasks[taskOf(whole, _colorCorrect)]), kGpuRegionMinPixels);
    ASSERT_FALSE(region.externalInputs.empty());
    for (int e : region.externalInputs) {
        whole.tasks[e].device = FrameGraph::Device::Gpu;
    }

    const auto light = [](const FrameGraph::Task&) {
        return GpuWeight::filter(0.5);
    };
    EXPECT_TRUE(regionTransfersAreFree(whole, region, true));
    EXPECT_FALSE(regionTransfersAreFree(whole, region, false));
    EXPECT_GT(regionWeightGain(whole, region, light, true), 0.);
    EXPECT_LT(regionWeightGain(whole, region, light, false), 0.);
}

// The placement a render uses reads the frame's flag and weighs its tasks: a region whose only output is the root has
// free transfers when the root is kept on the device and does not when it is downloaded.
TEST_F(ViewerRootOnDevice, RenderPlacementTreatsAKeptRootAsFree)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;
    FrameGraph whole = run.graph;
    placeGraph(whole, gpuOnly(run.context, { _grade, _blur, _colorCorrect }));
    ASSERT_EQ(1u, whole.regions.size());
    const FrameGraph::Region region = whole.regions[0];
    for (int e : region.externalInputs) {
        whole.tasks[e].device = FrameGraph::Device::Gpu;
    }

    for (int wantsRootOnDevice = 0; wantsRootOnDevice < 2; ++wantsRootOnDevice) {
        SCOPED_TRACE(wantsRootOnDevice ? "root kept on the device" : "root downloaded");
        run.context->setWantsRootOnDevice(wantsRootOnDevice != 0);
        const PlacementInputs inputs = makeRenderPlacementInputs(run.context);
        ASSERT_TRUE(bool(inputs.taskWeight));
        EXPECT_EQ(wantsRootOnDevice != 0, inputs.rootOnDevice);
        EXPECT_EQ(wantsRootOnDevice != 0, regionTransfersAreFree(whole, region, inputs.rootOnDevice));
    }
}

// renderRoI looks a draft frame's output up under the draft key too, so a cached draft image keeps the node on the CPU.
TEST_F(ViewerRootOnDevice, PlacementProbesTheDraftKeyOfADraftFrame)
{
    if (!gpuOrSkip()) {
        return;
    }
    ASSERT_TRUE(_sourceDir.isValid());
    const std::string path = writeSource(_sourceDir);
    ASSERT_FALSE(path.empty());
    _read = makeNode(PLUGINID_NATRON_READ, PLUGIN_MAJOR_NATRON_READ);
    NodePtr reformat = makeNode(PLUGINID_NATRON_REFORMAT, PLUGIN_MAJOR_NATRON_REFORMAT);
    _grade = makeNode(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(_read && reformat && _grade);
    KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kOfxImageEffectFileParamName).get());
    ASSERT_TRUE(file != nullptr);
    file->setValue(path);
    _read->getEffectInstance()->dropCachedMetadata();
    connectNodes(_read, reformat, 0, true);
    connectNodes(reformat, _grade, 0, true);
    ASSERT_TRUE(_grade->isDraftModeUsed());
    ASSERT_TRUE(setKnobValues(_grade, "multiply", { 1.25, 1.25, 1.25, 1.25 }));

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_grade, RectI(0, 0, kWidth, kHeight), &run, &error, true /*draftMode*/)) << error;
    const int index = taskOf(run.graph, _grade);
    ASSERT_GE(index, 0);
    const FrameGraph::Task task = run.graph.tasks[index];
    ASSERT_FALSE(task.isIdentity);
    ASSERT_FALSE(task.components.empty());

    const PlacementInputs inputs = makeRenderPlacementInputs(run.context);
    ASSERT_TRUE(bool(inputs.isCached));
    const auto cachedAfterPruning = [&](FrameGraph graph, const FrameRenderContextPtr& context) {
        RenderScheduler::pruneBehindCacheHits(graph, context);
        const int pruned = taskOf(graph, _grade);

        return (pruned >= 0) && inputs.isCached(graph.tasks[pruned]);
    };
    EXPECT_FALSE(cachedAfterPruning(run.graph, run.context));

    const FrameRequestMap::const_iterator request = run.context->getRequest()->find(NodeCtxKey(_grade, 0));
    ASSERT_TRUE(request != run.context->getRequest()->end());
    const ImageLayerDesc layer = task.components.front();
    const ImageKey draftKey = _grade->getEffectInstance()->outputCacheKey(request->second->nodeHash, task.cacheKeyHasTime, task.key.time, task.key.view, true, task.cacheMipmapLevel);
    ImageParamsPtr params = Image::makeParams(RectD(0, 0, kWidth, kHeight), 1., task.cacheMipmapLevel, false, layer, eImageBitDepthFloat, eImageFieldingOrderNone);
    ImagePtr cached;
    appPTR->getImageOrCreate(draftKey, params, &cached);
    ASSERT_TRUE(cached != nullptr);
    cached->allocateMemory();
    cached->markForRendered(RectI(0, 0, kWidth, kHeight));

    EXPECT_TRUE(cachedAfterPruning(run.graph, run.context));

    FrameRun plain;
    ASSERT_TRUE(prepareFrame(_grade, RectI(0, 0, kWidth, kHeight), &plain, &error)) << error;
    EXPECT_FALSE(cachedAfterPruning(plain.graph, plain.context));
}

// A lone Grade over a UHD frame, whose downloaded root moves enough bytes to run as overlapped strips, stays whole once
// the root is kept on the device: stripping would only download it.
TEST_F(ViewerRootOnDevice, ARootKeptOnTheDeviceIsNeverStrippedToHideItsTransfer)
{
    if (!gpuOrSkip()) {
        return;
    }
    if (!appPTR->getGpuContext()->runtime()->device().info().pushDescriptor) {
        std::printf("[  SKIPPED ] the device has no push descriptors, so strips never run pipelined\n");

        return;
    }
    const int width = 3840;
    const int height = 2160;
    NodePtr source = makeNode(PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT);
    NodePtr grade = makeNode(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(source && grade);
    ASSERT_TRUE(setKnobValue(source, kNativeGeneratorParamExtent, kNativeGeneratorExtentSize));
    ASSERT_TRUE(setKnobValues(source, kNativeGeneratorParamBottomLeft, { 0., 0. }));
    ASSERT_TRUE(setKnobValues(source, kNativeGeneratorParamSize, { (double)width, (double)height }));
    ASSERT_TRUE(setKnobValues(source, kConstantParamColor, { 0.25, 0.5, 0.75, 1. }));
    ASSERT_TRUE(setKnobValues(grade, "multiply", { 1.5, 1.5, 1.5, 1.5 }));
    connectNodes(source, grade, 0, true);
    const RectI window(0, 0, width, height);

    GpuTransferModel& session = GpuTransferModel::session();
    struct RatesBack {
        GpuTransferModel& model;
        GpuTransferRates rates;
        ~RatesBack()
        {
            model.setTransferRates(rates);
        }
    } ratesBack { session, session.transferRates() };
    GpuTransferRates rates;
    rates.uploadBytesPerSecond = 10e9;
    rates.downloadBytesPerSecond = 10e9;
    session.setTransferRates(rates);
    setGpuStripPipeliningForTests(GpuStripPipelining::On);

    std::vector<float> stripped;
    for (int rootOnDevice = 0; rootOnDevice < 2; ++rootOnDevice) {
        SCOPED_TRACE(rootOnDevice ? "root kept on the device" : "root downloaded");
        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(grade, window, &run, &error)) << error;
        placeGraph(run.graph, gpuOnly(run.context, { grade }));
        ASSERT_EQ(1u, run.graph.regions.size());
        run.context->setWantsRootOnDevice(rootOnDevice != 0);
        ASSERT_TRUE(render(&run));
        const RenderScheduler::RegionReport report = *_last;
        EXPECT_EQ(0, cpuFallbacksOf(run));
        if (!rootOnDevice) {
            EXPECT_GE(report.strips, kGpuStripMaxInFlight);
            EXPECT_TRUE(report.overlapStrips);
            const std::map<ImageLayerDesc, ImagePtr> planes = run.future->getRootPlanes();
            ASSERT_FALSE(planes.empty());
            stripped = readRgba(planes.begin()->second, window);
        } else {
            EXPECT_EQ(0, report.strips);
            EXPECT_FALSE(report.overlapStrips);
            EXPECT_EQ(0u, report.downloadBytes);
            EXPECT_EQ(0, run.stats->getDownloadCount());
            EXPECT_EQ(0, legacyFallbacksOf(run, kStripsReason));
            std::map<ImageLayerDesc, GpuDeviceImagePtr> devicePlanes = run.context->takeRootDevicePlanes();
            ASSERT_EQ(1u, devicePlanes.size());
            const ImagePtr downloaded = devicePlanes.begin()->second->downloadToRam();
            ASSERT_TRUE(bool(downloaded));
            EXPECT_EQ(0.f, worstDiff(stripped, readRgba(downloaded, window)));
        }
    }
}

TEST_F(ViewerRootOnDevice, ASnapshotListsTheExitsEntriesAndReasonsOfAGraph)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(2u, snapshot->regions.size());

    const GpuPlacementSnapshot::Region* upstream = findRegion(*snapshot, _grade);
    ASSERT_TRUE(upstream != nullptr);
    ASSERT_EQ(1u, upstream->members.size());
    EXPECT_FALSE(upstream->members[0].mixed);
    ASSERT_EQ(1u, upstream->exits.size());
    EXPECT_TRUE(isPipe(upstream->exits[0].pipe, _blur, 0));
    EXPECT_EQ(FrameGraph::PlacementReason::NoGpuPath, upstream->exits[0].reason);
    EXPECT_EQ(std::string(kRefusalDetail), upstream->exits[0].detail);
    EXPECT_FALSE(upstream->exits[0].mixed);
    ASSERT_EQ(1u, upstream->entries.size());
    EXPECT_TRUE(isPipe(upstream->entries[0], _grade, 0));
    EXPECT_FALSE(upstream->fellBack);

    const GpuPlacementSnapshot::Region* root = findRegion(*snapshot, _colorCorrect);
    ASSERT_TRUE(root != nullptr);
    EXPECT_NE(upstream, root);
    EXPECT_TRUE(root->exits.empty()) << "a region feeding the viewer has no exit for it";
    ASSERT_EQ(1u, root->entries.size());
    EXPECT_TRUE(isPipe(root->entries[0], _colorCorrect, 0));
}

TEST_F(ViewerRootOnDevice, SplitRectsThatDisagreeAreMergedAsMixed)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _blur, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    const GpuPlacementSnapshot::Region& region = snapshot->regions[0];
    ASSERT_EQ(3u, region.members.size());
    EXPECT_TRUE(findMember(region, _blur)->mixed);
    EXPECT_FALSE(findMember(region, _grade)->mixed);
    EXPECT_FALSE(findMember(region, _colorCorrect)->mixed);

    ASSERT_EQ(1u, region.exits.size());
    EXPECT_TRUE(isPipe(region.exits[0].pipe, _blur, 0));
    EXPECT_EQ(FrameGraph::PlacementReason::NoGpuPath, region.exits[0].reason);
    EXPECT_TRUE(region.exits[0].mixed);

    ASSERT_EQ(1u, region.entries.size()) << "the Blur is drawn inside the region, so the pipe out of it gets no tick";
    EXPECT_TRUE(isPipe(region.entries[0], _grade, 0));
}

TEST_F(ViewerRootOnDevice, GraphsThatAgreeAreNotMixed)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(2u, snapshot->regions.size());
    for (const GpuPlacementSnapshot::Region& region : snapshot->regions) {
        ASSERT_EQ(1u, region.members.size());
        EXPECT_FALSE(region.members[0].mixed);
        for (const GpuPlacementSnapshot::Exit& regionExit : region.exits) {
            EXPECT_FALSE(regionExit.mixed);
        }
    }
}

// An A/B input whose graph never reaches a node has no opinion about it.
TEST_F(ViewerRootOnDevice, ANodeOnlyOneInputReachesIsNotMixed)
{
    ASSERT_TRUE(makeChain());
    FrameRun inputA;
    FrameRun inputB;
    std::string error;
    ASSERT_TRUE(prepareFrame(_grade, RectI(0, 0, kWidth, kHeight), &inputA, &error)) << error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &inputB, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(inputA.graph, placementOf({ _grade, _blur, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    addPlacedGraph(inputB.graph, placementOf({ _grade, _blur, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    ASSERT_EQ(3u, snapshot->regions[0].members.size());
    for (const GpuPlacementSnapshot::Member& member : snapshot->regions[0].members) {
        EXPECT_FALSE(member.mixed);
    }
}

TEST_F(ViewerRootOnDevice, AFallbackMapsOntoTheShadowRegionWithItsCachedMembers)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    RegionFallback fallback;
    fallback.region = 0;
    fallback.reason = "out of device memory";
    fallback.retries = 2;
    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _blur, _colorCorrect }, { _grade }), { fallback }, &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    const GpuPlacementSnapshot::Region& region = snapshot->regions[0];
    ASSERT_EQ(3u, region.members.size());
    EXPECT_TRUE(findMember(region, _grade) != nullptr);
    EXPECT_TRUE(region.fellBack);
    EXPECT_EQ(fallback.reason, region.fallbackReason);
    EXPECT_EQ(2, region.retries);
    EXPECT_FALSE(region.deviceLost);
    EXPECT_FALSE(region.fallbackMixed);
}

TEST_F(ViewerRootOnDevice, ALostDeviceMarksEveryRegionOfItsGraph)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    RegionFallback fallback;
    fallback.region = 0;
    fallback.deviceLost = true;
    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), { fallback }, &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(2u, snapshot->regions.size());
    for (const GpuPlacementSnapshot::Region& region : snapshot->regions) {
        EXPECT_TRUE(region.fellBack);
        EXPECT_TRUE(region.deviceLost);
        EXPECT_TRUE(region.fallbackReason.empty());
    }
}

TEST_F(ViewerRootOnDevice, AFallbackInOnlyOneGraphIsMixed)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    RegionFallback fallback;
    fallback.region = 0;
    fallback.reason = "out of device memory";
    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _blur, _colorCorrect }), { fallback }, &builder);
    addPlacedGraph(run.graph, placementOf({ _grade, _blur, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    EXPECT_TRUE(snapshot->regions[0].fellBack);
    EXPECT_TRUE(snapshot->regions[0].fallbackMixed);
}

TEST_F(ViewerRootOnDevice, APlacedGraphMarksItsRegionMembersGpuAndTheRestCpu)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    const GpuPlacementSnapshot::NodeDevice* grade = findDevice(*snapshot, _grade);
    const GpuPlacementSnapshot::NodeDevice* blur = findDevice(*snapshot, _blur);
    ASSERT_TRUE(grade != nullptr);
    ASSERT_TRUE(blur != nullptr);
    EXPECT_TRUE(grade->gpu);
    EXPECT_FALSE(grade->cpu);
    EXPECT_TRUE(blur->cpu);
    EXPECT_FALSE(blur->gpu);
}

// Read -> Grade (forced GPU) -> Blur (forced CPU) -> ColorCorrect, with every region refused on its merits: only the
// Grade's is placed, and its pipe into the Blur says why the Blur is not in it.
TEST_F(ViewerRootOnDevice, RenderPlacementInputsTakeEachNodesExecution)
{
    ASSERT_TRUE(makeChain());
    ASSERT_TRUE(setKnobValue(_grade, "execution", "gpu"));
    ASSERT_TRUE(setKnobValue(_blur, "execution", "cpu"));
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    PlacementInputs inputs = placementOf({ _grade, _blur, _colorCorrect });
    inputs.userPlacement = makeRenderPlacementInputs(run.context).userPlacement;
    ASSERT_TRUE(bool(inputs.userPlacement));
    inputs.regionGain = [](const FrameGraph&, const FrameGraph::Region&) {
        return -1.;
    };
    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, inputs, std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(1u, snapshot->regions.size());
    const GpuPlacementSnapshot::Region* region = findRegion(*snapshot, _grade);
    ASSERT_TRUE(region != nullptr);
    EXPECT_EQ(1u, region->members.size());
    ASSERT_EQ(1u, region->exits.size());
    EXPECT_TRUE(isPipe(region->exits[0].pipe, _blur, 0));
    EXPECT_EQ(FrameGraph::PlacementReason::UserCpu, region->exits[0].reason);
    EXPECT_TRUE(region->exits[0].detail.empty());
    EXPECT_FALSE(region->exits[0].mixed);

    const GpuPlacementSnapshot::NodeDevice* grade = findDevice(*snapshot, _grade);
    const GpuPlacementSnapshot::NodeDevice* blur = findDevice(*snapshot, _blur);
    const GpuPlacementSnapshot::NodeDevice* colorCorrect = findDevice(*snapshot, _colorCorrect);
    ASSERT_TRUE(grade != nullptr);
    ASSERT_TRUE(blur != nullptr);
    ASSERT_TRUE(colorCorrect != nullptr);
    EXPECT_TRUE(grade->gpu);
    EXPECT_FALSE(grade->cpu);
    EXPECT_TRUE(blur->cpu);
    EXPECT_FALSE(blur->gpu);
    EXPECT_TRUE(colorCorrect->cpu);
    EXPECT_FALSE(colorCorrect->gpu);
}

TEST_F(ViewerRootOnDevice, AnUnplacedGraphMarksEveryNodeCpu)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    builder.addUnplacedGraph(run.graph);
    builder.finishGraph(EffectInstance::eRenderRoIRetCodeOk, std::vector<RegionFallback>());
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    ASSERT_EQ(run.graph.tasks.size(), snapshot->devices.size());
    for (const GpuPlacementSnapshot::NodeDevice& device : snapshot->devices) {
        EXPECT_TRUE(device.cpu);
        EXPECT_FALSE(device.gpu);
    }

    GpuPlacementSnapshotBuilder bare;
    bare.addUnplacedGraph();
    bare.finishGraph(EffectInstance::eRenderRoIRetCodeOk, std::vector<RegionFallback>());
    const GpuPlacementSnapshotPtr none = bare.build();
    ASSERT_TRUE(bool(none));
    EXPECT_TRUE(none->devices.empty());
}

TEST_F(ViewerRootOnDevice, GraphsThatDisagreeOnANodeSetBothDeviceFlags)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade, _blur, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();

    ASSERT_TRUE(bool(snapshot));
    const GpuPlacementSnapshot::NodeDevice* blur = findDevice(*snapshot, _blur);
    const GpuPlacementSnapshot::NodeDevice* grade = findDevice(*snapshot, _grade);
    ASSERT_TRUE(blur != nullptr);
    ASSERT_TRUE(grade != nullptr);
    EXPECT_TRUE(blur->cpu);
    EXPECT_TRUE(blur->gpu);
    EXPECT_FALSE(grade->cpu);
    EXPECT_TRUE(grade->gpu);
}

TEST_F(ViewerRootOnDevice, AChangeInDevicesAloneCountsAsAChangedPlacement)
{
    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder builder;
    addPlacedGraph(run.graph, placementOf({ _grade }), std::vector<RegionFallback>(), &builder);
    const GpuPlacementSnapshotPtr snapshot = builder.build();
    ASSERT_TRUE(bool(snapshot));

    GpuPlacementSnapshot same = *snapshot;
    EXPECT_TRUE(sameGpuPlacement(*snapshot, same));

    GpuPlacementSnapshot changed = *snapshot;
    ASSERT_FALSE(changed.devices.empty());
    changed.devices[0].cpu = !changed.devices[0].cpu;
    EXPECT_FALSE(sameGpuPlacement(*snapshot, changed));
}

TEST_F(ViewerRootOnDevice, AnAbortedOrEmptyRenderPublishesNothing)
{
    EXPECT_FALSE(bool(GpuPlacementSnapshotBuilder().build()));

    ASSERT_TRUE(makeChain());
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(_colorCorrect, RectI(0, 0, kWidth, kHeight), &run, &error)) << error;

    GpuPlacementSnapshotBuilder aborted;
    addPlacedGraph(run.graph, placementOf({ _grade, _colorCorrect }), std::vector<RegionFallback>(), &aborted);
    aborted.finishGraph(EffectInstance::eRenderRoIRetCodeAborted, std::vector<RegionFallback>());
    EXPECT_FALSE(bool(aborted.build()));

    GpuPlacementSnapshotBuilder unplaced;
    unplaced.addUnplacedGraph();
    unplaced.finishGraph(EffectInstance::eRenderRoIRetCodeOk, std::vector<RegionFallback>());
    const GpuPlacementSnapshotPtr nothing = unplaced.build();
    ASSERT_TRUE(bool(nothing));
    EXPECT_TRUE(nothing->regions.empty());
}

#endif // NATRON_HAVE_GPU
