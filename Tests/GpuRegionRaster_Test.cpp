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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "RasterRegionTestEffect.h"
#include "RenderBothWays.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"
#endif

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/Gpu/GpuSizeClass.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

const int kWidth = 96;
const int kHeight = 64;
const double kTime = 1.;

// The draws add whole numbers to the CheckerBoard's values, which float holds exactly on both sides.
const float kTolerance = 1e-6f;

const qint64 kFrameTimeoutMs = 60000;

// How soon a frame aborted while a prepare waits on the abort must end.
const qint64 kAbortDeadlineMs = 1000;

// Raster passes the test node records, each in a command buffer of its own while the batch size is forced to one.
const int kExtraPasses = 40;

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

// The pixels of image over window, zero where it has none, as float RGBA rows from the bottom one.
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

// Strips every region while it lives, so a failed assertion cannot leave the override on.
struct StripEveryRegion {
    StripEveryRegion()
    {
        // A storage buffer range under one 96x64 RGBA float image (96 KiB) that still holds the pool's smallest
        // buffer, which every strip is rounded up to.
        setGpuStripOverridesForTests(gpu::kMinSizeClass, 0);
    }

    ~StripEveryRegion()
    {
        setGpuStripOverridesForTests(0, 0);
    }

    StripEveryRegion(const StripEveryRegion&) = delete;
    StripEveryRegion& operator=(const StripEveryRegion&) = delete;
};

#ifdef NATRON_HAVE_GPU
// Makes the device report that it cannot blend float attachments while it lives.
struct NoRasterFloatBlend {
    NoRasterFloatBlend()
    {
        gpu::GpuDevice::setRasterFloatBlendOffForTests(true);
    }

    ~NoRasterFloatBlend()
    {
        gpu::GpuDevice::setRasterFloatBlendOffForTests(false);
    }

    NoRasterFloatBlend(const NoRasterFloatBlend&) = delete;
    NoRasterFloatBlend& operator=(const NoRasterFloatBlend&) = delete;
};

// Splits a record context at every charge and runs hook after each command buffer finishes, while it lives.
struct SplitEveryCharge {
    explicit SplitEveryCharge(const std::function<void()>& hook)
    {
        gpu::GpuRecordContext::setBatchWorkForTests(1);
        gpu::GpuRecordContext::setBatchFinishedHookForTests(hook);
    }

    ~SplitEveryCharge()
    {
        gpu::GpuRecordContext::setBatchFinishedHookForTests(std::function<void()>());
        gpu::GpuRecordContext::setBatchWorkForTests(0);
    }

    SplitEveryCharge(const SplitEveryCharge&) = delete;
    SplitEveryCharge& operator=(const SplitEveryCharge&) = delete;
};
#endif

} // namespace

class GpuRegionRasterTest
    : public BaseTest {
protected:
    GpuRegionRasterTest()
        : BaseTest()
        , _scheduler(0)
        , _savedBody()
        , _swappedContext()
        , _swapped(false)
        , _gpuReady(false)
        , _skipReason()
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "gpuRegionRaster96x64", 1.));
        appPTR->clearAllCaches();

        _scheduler = appPTR->getRenderScheduler();
        _savedBody = _scheduler->getRegionBody();
        _scheduler->setRegionBody(&runGpuRegion);

        // The application's context may refuse the device (Auto ignores CPU-type ones), so a forced one stands in.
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
#ifdef NATRON_HAVE_GPU
        options.device = gputest::cpuFallbackSelector();
#endif
        // The context outlives SetUp() and logs again when it recovers from a device loss.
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

#ifdef NATRON_HAVE_GPU
    static gpu::GpuRuntime* runtime()
    {
        return appPTR->getGpuContext()->runtime();
    }
#endif

    // A member that draws renders on the GPU only on a device that blends float attachments.
    bool rasterRegionsOrSkip()
    {
#ifdef NATRON_HAVE_GPU
        if (runtime()->device().info().rasterFloatBlend) {
            return true;
        }
#endif
        std::printf("[  SKIPPED ] the device cannot blend float attachments\n");

        return false;
    }

    NodePtr makeNode(const char* pluginID,
                     int major)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID), major);
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    // A CheckerBoard feeding the raster test node, which is returned in *raster.
    bool makeChain(NodePtr* checker,
                   NodePtr* raster)
    {
        registerRasterRegionTestPluginOnce();
        *checker = makeNode(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
        *raster = createNode(QString::fromUtf8(kTestPluginIDRasterRegion));
        if (!*checker || !*raster) {
            return false;
        }
        connectNodes(*checker, *raster, 0, true);

        return true;
    }

    bool prepareFrame(const NodePtr& root,
                      FrameRun* run,
                      std::string* error,
                      const RectI& renderWindow = RectI(0, 0, kWidth, kHeight),
                      unsigned int mipmapLevel = 0)
    {
        run->abortInfo = AbortableRenderInfo::create(true, 0);
        run->stats = std::make_shared<RenderStats>(false);
        run->stats->setTrackRenderRoICalls(true);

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
                                           false /*draftMode*/,
                                           run->stats);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        const RectD window(renderWindow.x1, renderWindow.y1, renderWindow.x2, renderWindow.y2);
        if (EffectInstance::computeRequestPass(kTime, ViewIdx(0), mipmapLevel, window, root, *request) == eStatusFailed) {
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
                                                  false /*draftMode*/,
                                                  run->stats);
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, kTime, ViewIdx(0), mipmapLevel);
        if (run->graph.tasks.empty()) {
            *error = "empty graph";

            return false;
        }

        return true;
    }

    // Places, as placeGraph() would if every region were accepted, every task of gpuNodes their effect can render on the GPU.
    static void placeOnGpu(FrameRun* run,
                           const std::vector<NodePtr>& gpuNodes)
    {
        std::set<const Node*> gpu;
        for (const NodePtr& node : gpuNodes) {
            gpu.insert(node.get());
        }
        const FrameRenderContextPtr context = run->context;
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
        placeGraph(run->graph, inputs);
    }

    bool render(FrameRun* run)
    {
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

    // Compares the root of run with root rendered directly on the CPU over window, in pixels at mipmapLevel.
    void expectMatchesCpu(const NodePtr& root,
                          const FrameRun& run,
                          const RectI& window = RectI(0, 0, kWidth, kHeight),
                          unsigned int mipmapLevel = 0)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(root, kTime, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
        ASSERT_EQ(1u, planes.size());
        const std::map<ImageLayerDesc, ImagePtr> rootPlanes = run.future->getRootPlanes();
        ASSERT_FALSE(rootPlanes.empty());
        const std::vector<float> got = readRgba(rootPlanes.begin()->second, window);
        const std::vector<float>& want = planes.front().pixels;
        ASSERT_EQ(want.size(), got.size());

        float worst = 0.f;
        std::size_t worstAt = 0;
        bool nonZero = false;
        for (std::size_t i = 0; i < want.size(); ++i) {
            const float diff = std::fabs(want[i] - got[i]);
            if (!(diff <= worst)) {
                worst = diff;
                worstAt = i;
            }
            nonZero = nonZero || (want[i] != 0.f);
        }
        EXPECT_TRUE(nonZero) << "the CPU render is black, which proves nothing";
        EXPECT_LE(worst, kTolerance) << "worst at pixel " << (worstAt / 4) << " channel " << (worstAt % 4) << ": CPU " << want[worstAt] << ", GPU " << got[worstAt];
    }

    static int renderRoICallsOf(const FrameRun& run,
                                const NodePtr& node)
    {
        int calls = 0;
        const std::map<std::tuple<std::string, double, int>, int> all = run.stats->getRenderRoICalls();
        for (std::map<std::tuple<std::string, double, int>, int>::const_iterator it = all.begin(); it != all.end(); ++it) {
            if (std::get<0>(it->first) == node->getScriptName_mt_safe()) {
                calls += it->second;
            }
        }

        return calls;
    }

    static int gpuRunsOf(const FrameRun& run,
                         const NodePtr& node)
    {
        const std::map<std::string, int> runs = run.stats->getGpuTasksPerNode();
        const std::map<std::string, int>::const_iterator found = runs.find(node->getScriptName_mt_safe());

        return (found == runs.end()) ? 0 : found->second;
    }

    static int fallbacksOf(const FrameRun& run)
    {
        int total = 0;
        for (const std::pair<const std::string, int>& reason : run.stats->getCpuFallbackReasons()) {
            total += reason.second;
        }

        return total;
    }

    // Regions of one frame may run at once, so their reports are collected under a lock.
    struct RegionReports {
        std::mutex mutex;
        std::vector<RenderScheduler::RegionReport> reports;
    };

    // Runs the regions on the GPU and keeps a copy of each one's report.
    std::shared_ptr<RegionReports> collectRegionReports()
    {
        std::shared_ptr<RegionReports> collected = std::make_shared<RegionReports>();
        _scheduler->setRegionBody([collected](const FrameRenderContextPtr& context,
                                              const FrameGraph& graph,
                                              int region,
                                              const RenderScheduler::CpuFallbackLease& lease,
                                              std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
                                              RenderScheduler::RegionReport* report) {
            const EffectInstance::RenderRoIRetCode code = runGpuRegion(context, graph, region, lease, rootPlanes, report);
            std::lock_guard<std::mutex> lock(collected->mutex);
            collected->reports.push_back(*report);

            return code;
        });

        return collected;
    }

    static RasterRegionTest::RasterRegionTestEffect* testEffectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<RasterRegionTest::RasterRegionTestEffect*>(node->getEffectInstance().get()) : nullptr;
    }

    // Without both tiers cleared, a render of the same graph reads the last one's output instead of running a region,
    // and the CPU reference reads the GPU's.
    static void clearCaches()
    {
        appPTR->clearAllCaches();
        const CacheDeviceTierPtr tier = appPTR->getDeviceCacheTier();
        if (tier) {
            tier->clear();
        }
    }

    // Renders checker into raster as one region on the GPU, which must run there on the graphics queue, and copies
    // the region's report into *report.
    void renderChainOnGpu(const NodePtr& checker,
                          const NodePtr& raster,
                          FrameRun* run,
                          RenderScheduler::RegionReport* report)
    {
        clearCaches();
        std::string error;
        ASSERT_TRUE(prepareFrame(raster, run, &error)) << error;
        placeOnGpu(run, { checker, raster });
        ASSERT_EQ(1u, run->graph.regions.size());
        ASSERT_EQ(2u, run->graph.regions[0].members.size());

        const std::shared_ptr<RegionReports> collected = collectRegionReports();
        ASSERT_TRUE(render(run));
        {
            std::lock_guard<std::mutex> lock(collected->mutex);
            ASSERT_EQ(1u, collected->reports.size());
            *report = collected->reports[0];
        }
        EXPECT_TRUE(report->graphicsQueue);
        EXPECT_TRUE(report->cpuFallback.empty()) << report->cpuFallback;
        EXPECT_GE(report->prepareMs, 0.);
        EXPECT_EQ(0, fallbacksOf(*run));
        EXPECT_GE(gpuRunsOf(*run, raster), 1);
        EXPECT_EQ(0, renderRoICallsOf(*run, raster)) << "the raster node rendered on the CPU";
        clearCaches();
    }

    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _savedBody;
    std::unique_ptr<GpuContext> _swappedContext;
    bool _swapped;
    bool _gpuReady;
    std::string _skipReason;
};

TEST_F(GpuRegionRasterTest, DrawingMemberAfterGpuSourceRecordsOnTheGraphicsQueue)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(2u, run.graph.regions[0].members.size());
    ASSERT_EQ(0u, run.graph.regions[0].externalInputs.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_TRUE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
        EXPECT_EQ(0, collected->reports[0].strips);
    }
    EXPECT_EQ(0, run.stats->getUploadCount()) << "the CheckerBoard's output was uploaded";
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(1, gpuRunsOf(run, checker));
    EXPECT_EQ(1, gpuRunsOf(run, raster));
    EXPECT_EQ(0, renderRoICallsOf(run, checker)) << "the CheckerBoard rendered on the CPU";
    EXPECT_EQ(0, renderRoICallsOf(run, raster)) << "the raster node rendered on the CPU";
    expectMatchesCpu(raster, run);
}

TEST_F(GpuRegionRasterTest, MemberWithoutDrawsRecordsOnTheComputeQueue)
{
    if (!gpuOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    KnobBoolPtr drawRects = std::dynamic_pointer_cast<KnobBool>(raster->getKnobByName("drawRects"));
    ASSERT_TRUE(drawRects != nullptr);
    drawRects->setValue(false);

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(2u, run.graph.regions[0].members.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_FALSE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
    }
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(1, gpuRunsOf(run, checker));
    EXPECT_EQ(1, gpuRunsOf(run, raster));
    expectMatchesCpu(raster, run);
}

TEST_F(GpuRegionRasterTest, DrawingMemberInSerialStripsMatchesCpu)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    const StripEveryRegion stripped;

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(2u, run.graph.regions[0].members.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_TRUE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
        EXPECT_GT(collected->reports[0].strips, 1);
    }
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_GE(gpuRunsOf(run, checker), 1);
    EXPECT_GE(gpuRunsOf(run, raster), 1);
    EXPECT_EQ(0, renderRoICallsOf(run, raster)) << "the raster node rendered on the CPU";
    expectMatchesCpu(raster, run);
}

TEST_F(GpuRegionRasterTest, DrawingMemberWithoutFloatBlendIsPlacedOnTheCpu)
{
    if (!gpuOrSkip()) {
        return;
    }
#ifdef NATRON_HAVE_GPU
    const NoRasterFloatBlend noBlend;
#endif
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeGraph(run.graph, makeRenderPlacementInputs(run.context));
    const int rasterTask = taskOf(run.graph, raster);
    ASSERT_GE(rasterTask, 0);
    EXPECT_TRUE(run.graph.tasks[rasterTask].device == FrameGraph::Device::Cpu);
    EXPECT_TRUE(run.graph.tasks[rasterTask].placementReason == FrameGraph::PlacementReason::NoGpuPath);

    ASSERT_TRUE(render(&run));
    EXPECT_EQ(0, gpuRunsOf(run, raster));
    EXPECT_GT(renderRoICallsOf(run, raster), 0);
    expectMatchesCpu(raster, run);
}

TEST_F(GpuRegionRasterTest, CustomGeneratorDrawsInARegionOfItsOwn)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    registerRasterRegionTestPluginOnce();
    const NodePtr generator = createNode(QString::fromUtf8(kTestPluginIDRasterRectsGenerator));
    ASSERT_TRUE(generator != nullptr);

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(generator, &run, &error)) << error;
    placeOnGpu(&run, { generator });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(1u, run.graph.regions[0].members.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_TRUE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
    }
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(1, gpuRunsOf(run, generator));
    EXPECT_EQ(0, renderRoICallsOf(run, generator)) << "the generator rendered on the CPU";
    clearCaches();
    expectMatchesCpu(generator, run);
}

TEST_F(GpuRegionRasterTest, CustomPointOpDrawsItsGpuAuxInputInTheSameRegion)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    registerRasterRegionTestPluginOnce();
    const NodePtr source = makeNode(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    const NodePtr aux = makeNode(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    const NodePtr point = createNode(QString::fromUtf8(kTestPluginIDRasterAuxPoint));
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(aux != nullptr);
    ASSERT_TRUE(point != nullptr);
    connectNodes(source, point, 0, true);
    connectNodes(aux, point, 1, true);
    KnobDoublePtr rectValue = std::dynamic_pointer_cast<KnobDouble>(point->getKnobByName("rectValue"));
    ASSERT_TRUE(rectValue != nullptr);
    rectValue->setValue(0.5);

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(point, &run, &error)) << error;
    placeOnGpu(&run, { source, aux, point });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(3u, run.graph.regions[0].members.size());
    ASSERT_EQ(0u, run.graph.regions[0].externalInputs.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_TRUE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
    }
    EXPECT_EQ(0, run.stats->getUploadCount()) << "a CheckerBoard's output was uploaded";
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(1, gpuRunsOf(run, aux));
    EXPECT_EQ(1, gpuRunsOf(run, point));
    EXPECT_EQ(0, renderRoICallsOf(run, aux)) << "the Aux CheckerBoard rendered on the CPU";
    EXPECT_EQ(0, renderRoICallsOf(run, point)) << "the Point op rendered on the CPU";
    clearCaches();
    expectMatchesCpu(point, run);
}

TEST_F(GpuRegionRasterTest, PointOpWithoutCustomGpuStaysOnTheCpu)
{
    if (!gpuOrSkip()) {
        return;
    }
    registerRasterRegionTestPluginOnce();
    const NodePtr generator = createNode(QString::fromUtf8(kTestPluginIDRasterRectsGenerator));
    const NodePtr source = makeNode(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    const NodePtr point = createNode(QString::fromUtf8(kTestPluginIDRasterAuxPoint));
    ASSERT_TRUE(generator != nullptr);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(point != nullptr);
    connectNodes(source, point, 0, true);
    connectNodes(generator, point, 1, true);
    for (const NodePtr& node : { generator, point }) {
        KnobBoolPtr customGpu = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName("customGpu"));
        ASSERT_TRUE(customGpu != nullptr);
        customGpu->setValue(false);
    }

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(point, &run, &error)) << error;
    placeGraph(run.graph, makeRenderPlacementInputs(run.context));
    for (const NodePtr& node : { generator, point }) {
        const int task = taskOf(run.graph, node);
        ASSERT_GE(task, 0);
        EXPECT_TRUE(run.graph.tasks[task].device == FrameGraph::Device::Cpu) << node->getPluginID();
        EXPECT_TRUE(run.graph.tasks[task].placementReason == FrameGraph::PlacementReason::NoGpuPath) << node->getPluginID();
    }

    ASSERT_TRUE(render(&run));
    EXPECT_EQ(0, gpuRunsOf(run, generator));
    EXPECT_EQ(0, gpuRunsOf(run, point));
    EXPECT_GT(renderRoICallsOf(run, point), 0);
    clearCaches();
    expectMatchesCpu(point, run);
}

TEST_F(GpuRegionRasterTest, PrepareReadsBackTheRectColourAndCachesItPerValue)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobDoublePtr rectValue = std::dynamic_pointer_cast<KnobDouble>(raster->getKnobByName("rectValue"));
    ASSERT_TRUE(rectValue != nullptr);
    rectValue->setValue(0.5);

    {
        FrameRun run;
        RenderScheduler::RegionReport report;
        ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &run, &report));
        EXPECT_EQ(0, report.strips);
        EXPECT_EQ(1, effect->prepareCalls());
        EXPECT_EQ(1, effect->prepareSubmissions());
        expectMatchesCpu(raster, run);
    }
    {
        FrameRun run;
        RenderScheduler::RegionReport report;
        ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &run, &report));
        EXPECT_EQ(2, effect->prepareCalls());
        EXPECT_EQ(1, effect->prepareSubmissions()) << "the prepare submitted again for a value it had read";
        expectMatchesCpu(raster, run);
    }
    rectValue->setValue(2.);
    {
        FrameRun run;
        RenderScheduler::RegionReport report;
        ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &run, &report));
        EXPECT_EQ(3, effect->prepareCalls());
        EXPECT_EQ(2, effect->prepareSubmissions()) << "the prepare did not submit for a new value";
        expectMatchesCpu(raster, run);
    }
}

TEST_F(GpuRegionRasterTest, SerialStripsPrepareOnce)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobDoublePtr rectValue = std::dynamic_pointer_cast<KnobDouble>(raster->getKnobByName("rectValue"));
    ASSERT_TRUE(rectValue != nullptr);
    rectValue->setValue(0.25);
    const StripEveryRegion stripped;

    FrameRun run;
    RenderScheduler::RegionReport report;
    ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &run, &report));
    EXPECT_GT(report.strips, 1);
    EXPECT_GT(gpuRunsOf(run, raster), 0);
    EXPECT_EQ(1, effect->prepareCalls());
    EXPECT_EQ(1, effect->prepareSubmissions());
    expectMatchesCpu(raster, run);
}

// A member reporting the region too large for the device has it retried as strips halved until each fits, which
// stays on the GPU rather than falling back to the CPU.
TEST_F(GpuRegionRasterTest, RegionTooLargeRetriesAsHalvedStrips)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const int kRowsThatFit = 16;
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobIntPtr tooLargeAboveRows = std::dynamic_pointer_cast<KnobInt>(raster->getKnobByName("tooLargeAboveRows"));
    ASSERT_TRUE(tooLargeAboveRows != nullptr);
    tooLargeAboveRows->setValue(kRowsThatFit);
    clearCaches();

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(2u, run.graph.regions[0].members.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
        EXPECT_GT(collected->reports[0].strips, 1);
        EXPECT_GE(collected->reports[0].retries, 1);
    }
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_GE(run.stats->getGpuStripHalvings(), 1);
    EXPECT_GE(gpuRunsOf(run, raster), 1);
    EXPECT_EQ(0, renderRoICallsOf(run, raster)) << "the raster node rendered on the CPU";
    EXPECT_GT(effect->tallestRecordedRows(), 0);
    EXPECT_LE(effect->tallestRecordedRows(), kRowsThatFit);
    expectMatchesCpu(raster, run);
    clearCaches();
}

// A member that is too large even over the thinnest strip renders the region on the CPU, for that reason.
TEST_F(GpuRegionRasterTest, RegionTooLargeAtTheThinnestStripFallsBackToTheCpu)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobIntPtr tooLargeAboveRows = std::dynamic_pointer_cast<KnobInt>(raster->getKnobByName("tooLargeAboveRows"));
    ASSERT_TRUE(tooLargeAboveRows != nullptr);
    tooLargeAboveRows->setValue(kGpuStripRowQuantum - 1);
    clearCaches();

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_EQ(std::string("too large for the GPU"), collected->reports[0].cpuFallback);
    }
    const std::map<std::string, int> reasons = run.stats->getCpuFallbackReasons();
    const std::map<std::string, int>::const_iterator tooLarge = reasons.find("too large for the GPU");
    EXPECT_TRUE(tooLarge != reasons.end());
    EXPECT_EQ(1, fallbacksOf(run));
    EXPECT_GE(run.stats->getGpuStripHalvings(), 1);
    EXPECT_EQ(0, effect->tallestRecordedRows()) << "a rect over the limit was recorded";
    expectMatchesCpu(raster, run);
    clearCaches();
}

TEST_F(GpuRegionRasterTest, AbortWhilePrepareWaitsEndsTheFrameAborted)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobBoolPtr spinInPrepare = std::dynamic_pointer_cast<KnobBool>(raster->getKnobByName("spinInPrepare"));
    ASSERT_TRUE(spinInPrepare != nullptr);
    spinInPrepare->setValue(true);
    clearCaches();

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());
    run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);

    QElapsedTimer timer;
    timer.start();
    while (!effect->prepareSpinning() && !run.future->isFinished() && (timer.elapsed() < kFrameTimeoutMs)) {
        QThread::msleep(1);
    }
    const bool spinning = effect->prepareSpinning();

    QElapsedTimer abortClock;
    abortClock.start();
    run.abortInfo->setAborted();
    _scheduler->abort(run.context);
    while (!run.future->isFinished() && (abortClock.elapsed() < kFrameTimeoutMs)) {
        QThread::msleep(1);
    }
    const qint64 endedMs = abortClock.elapsed();
    if (!run.future->isFinished()) {
        // A frame that never ends is leaked rather than waited on, so that it fails the test instead of wedging it.
        new FrameFuturePtr(run.future);
        FAIL() << "the frame did not end once aborted";
    }
    ASSERT_TRUE(spinning) << "the prepare never ran";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
    EXPECT_LT(endedMs, kAbortDeadlineMs);
    EXPECT_FALSE(effect->prepareSpinning());
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(0, renderRoICallsOf(run, raster)) << "the aborted region fell back to the CPU";
    EXPECT_EQ(0, effect->prepareSubmissions());

    spinInPrepare->setValue(false);
    FrameRun next;
    RenderScheduler::RegionReport report;
    ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &next, &report));
    EXPECT_EQ(1, effect->prepareSubmissions());
    expectMatchesCpu(raster, next);
}

#ifdef NATRON_HAVE_GPU
TEST_F(GpuRegionRasterTest, AbortBetweenRasterPassesStopsTheDeviceWork)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    NodePtr checker, raster;
    ASSERT_TRUE(makeChain(&checker, &raster));
    RasterRegionTest::RasterRegionTestEffect* effect = testEffectOf(raster);
    ASSERT_TRUE(effect != nullptr);
    KnobIntPtr extraPasses = std::dynamic_pointer_cast<KnobInt>(raster->getKnobByName("extraPasses"));
    ASSERT_TRUE(extraPasses != nullptr);
    extraPasses->setValue(kExtraPasses);
    clearCaches();

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(raster, &run, &error)) << error;
    placeOnGpu(&run, { checker, raster });
    ASSERT_EQ(1u, run.graph.regions.size());

    QElapsedTimer clock;
    std::atomic<int> batchesRun { 0 };
    std::atomic<qint64> abortedAtMs { -1 };
    const AbortableRenderInfoPtr abortInfo = run.abortInfo;
    {
        const SplitEveryCharge split([&]() {
            if (batchesRun.fetch_add(1) == 0) {
                abortedAtMs = clock.elapsed();
                abortInfo->setAborted();
            }
        });
        clock.start();
        run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
        while (!run.future->isFinished() && (clock.elapsed() < kFrameTimeoutMs)) {
            QThread::msleep(1);
        }
        if (!run.future->isFinished()) {
            // A frame that never ends is leaked rather than waited on, so that it fails the test instead of wedging it.
            new FrameFuturePtr(run.future);
            FAIL() << "the frame did not end once aborted";
        }
    }
    const qint64 endedMs = clock.elapsed();
    ASSERT_GE(abortedAtMs.load(), 0) << "no command buffer finished before the frame ended";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
    EXPECT_LT(endedMs - abortedAtMs.load(), kAbortDeadlineMs);
    EXPECT_EQ(kExtraPasses, effect->extraPassesRecorded());
    EXPECT_GE(batchesRun.load(), 1);
    EXPECT_LT(batchesRun.load(), kExtraPasses) << "every recorded command buffer ran after the abort";
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(0, renderRoICallsOf(run, raster)) << "the aborted region fell back to the CPU";
    EXPECT_FALSE(runtime()->isLost());

    FrameRun next;
    RenderScheduler::RegionReport report;
    ASSERT_NO_FATAL_FAILURE(renderChainOnGpu(checker, raster, &next, &report));
    EXPECT_EQ(2 * kExtraPasses, effect->extraPassesRecorded());
    EXPECT_FALSE(runtime()->isLost());
    expectMatchesCpu(raster, next);
}
#endif
