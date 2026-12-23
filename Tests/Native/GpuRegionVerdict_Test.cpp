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
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "MultiTimeTestEffect.h"
#include "RasterRegionTestEffect.h"
#include "RenderBothWays.h"

#include "Gpu/GpuTestSelector.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/ImagePipelineSpec.h"
#include "Engine/Nodes/Image/Op.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU

#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuSizeClass.h"

#define kTestPluginIDRegionVerdict "test.natron.built-in.RegionVerdict"

NATRON_NAMESPACE_ENTER

namespace RegionVerdictTest {

inline constexpr InputSpec kSourceInputs[] = {
    InputSpec { .label = "Source" },
};

inline constexpr NodeSpec kVerdictSpec = {
    .id = kTestPluginIDRegionVerdict,
    .label = "Test Region Verdict",
    .grouping = "Other/Test",
    .inputs = kSourceInputs,
};

inline constexpr ImagePipelineSpec kCustomPipeline = {
    .stages = {},
    .layers = LayerPolicy::none(),
    .op = OpKind::Custom,
};

inline constexpr int kWidth = 96;
inline constexpr int kHeight = 64;

inline constexpr char kReason[] = "the test node cut its work short";

// What the GPU render of the node says of its result.
enum class Verdict {
    Accept,
    Reject,

    // Rejects only where it renders the top row of the frame, so in a strip run only one of the strips.
    RejectTopRow
};

/**
 * @brief A Custom op copying its Source, 4-component float. Its GPU render registers a two-word status, of which it
 * sets only the second word when it rejects its result, and then writes a constant instead of the Source, so a
 * rejected result that is shown differs from the CPU's.
 **/
class VerdictTestEffect
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VerdictTestEffect(node);
    }

    explicit VerdictTestEffect(NodePtr node)
        : StagedImageEffect(node)
        , _verdict(Verdict::Accept)
        , _gpuRecordings(0)
        , _rejections(0)
        , _notices(std::make_shared<std::atomic<int>>(0))
        , _noticesAtFirstCpuRender(-1)
        , _recordedHook()
    {
    }

    // Neither setter may be called while a frame renders.
    void setVerdict(Verdict verdict)
    {
        _verdict = verdict;
    }

    // Called at the end of every renderGpu(), on the region's thread.
    void setRecordedHook(const std::function<void()>& hook)
    {
        _recordedHook = hook;
    }

    // The renderGpu() calls so far, one per strip of a strip run, and those that rejected their result.
    int gpuRecordings() const
    {
        return _gpuRecordings.load();
    }

    int rejections() const
    {
        return _rejections.load();
    }

    // How many times the region has told the node that its result was rejected, and how many it had told it when the
    // node first rendered on the CPU, -1 while it has not.
    int notices() const
    {
        return _notices->load();
    }

    int noticesAtFirstCpuRender() const
    {
        return _noticesAtFirstCpuRender.load();
    }

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kVerdictSpec>();
    }

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticImagePipelineSpec<kCustomPipeline, kVerdictSpec>();
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

private:
    virtual void initializeKnobs() OVERRIDE FINAL
    {
        addStageKnobs(createControlsPage());
    }

    virtual bool isOpIdentity(double /*time*/,
                              const RenderScale& /*scale*/,
                              const RectI& /*roi*/,
                              ViewIdx /*view*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& /*plan*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        int unset = -1;
        _noticesAtFirstCpuRender.compare_exchange_strong(unset, _notices->load());
        for (const std::pair<ImageLayerDesc, ImagePtr>& output : args.outputLayers) {
            const ImagePtr& dst = output.second;
            const ImagePtr src = fetchInputAt(0, args.time, args, &output.first);
            if (!dst || !src || (dst->getBitDepth() != eImageBitDepthFloat) || (dst->getComponentsCount() != 4) || (src->getBitDepth() != eImageBitDepthFloat)) {
                return eStatusFailed;
            }
            const int srcComps = std::min(4, (int)src->getComponentsCount());
            Image::ReadAccess srcAccess(src->getReadRights());
            Image::WriteAccess dstAccess(dst.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)dstAccess.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    const float* in = (const float*)srcAccess.pixelAt(x, y);
                    for (int c = 0; c < 4; ++c) {
                        pixel[c] = (in && (c < srcComps)) ? in[c] : 0.f;
                    }
                }
            }
        }

        return eStatusOK;
    }

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return (query.bitDepth == eImageBitDepthFloat) && (query.nComps == 4) && !query.hasMask;
    }

    virtual bool getOpGpuInputLayer(int /*inputNb*/,
                                    const ImageLayerDesc& plane,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *layer = plane;

        return true;
    }

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const GpuImageView* source = args.inputAt(0, args.query.time);
        const GpuImageView& output = args.output;
        const RectI& rect = args.outputRect;
        if (!source || (source->nComps != 4) || !source->bounds.contains(rect) || !output.buffer || (output.nComps != 4) || !output.bounds.contains(rect)) {
            return eStatusFailed;
        }
        ++_gpuRecordings;
        gpu::GpuBuffer* status = nullptr;
        const VkDeviceSize statusBytes = 2 * sizeof(std::uint32_t);
        if (!args.context.scratch(statusBytes, status) || !status || !args.context.fillBuffer(*status, statusBytes, 0)) {
            return eStatusFailed;
        }
        // Registered through a copy of the args, as the nodes that change an argument for a helper would.
        const GpuRenderArgs copied(args);
        // The callback owns the counter, as the region may call it once this effect has gone.
        const std::shared_ptr<std::atomic<int>> notices = _notices;
        if (!copied.rejectResultIfSet(*status, 2, kReason, [notices]() { ++*notices; })) {
            return eStatusFailed;
        }
        const bool rejects = (_verdict == Verdict::Reject) || ((_verdict == Verdict::RejectTopRow) && (rect.y2 >= kHeight));
        if (rejects) {
            ++_rejections;
        }
        if (!(rejects ? recordRejected(args, *status) : recordCopy(args, *source))) {
            return eStatusFailed;
        }
        if (_recordedHook) {
            _recordedHook();
        }

        return eStatusOK;
    }

    static bool recordCopy(const GpuRenderArgs& args,
                           const GpuImageView& source)
    {
        const std::vector<VkBufferCopy> rows = RasterRegionTest::rowCopies(args.outputRect, source, (VkDeviceSize)source.rowStrideFloats * sizeof(float), args.output);

        return args.context.copyBuffer(*source.buffer, *args.output.buffer, rows).ok();
    }

    static bool recordRejected(const GpuRenderArgs& args,
                               const gpu::GpuBuffer& status)
    {
        const RectI& rect = args.outputRect;
        const float wrong = 7.f;
        std::uint32_t wrongBits = 0;
        std::memcpy(&wrongBits, &wrong, sizeof(wrongBits));
        const VkDeviceSize rowBytes = (VkDeviceSize)rect.width() * 4 * sizeof(float);
        const VkDeviceSize bytes = rowBytes * (VkDeviceSize)rect.height();
        gpu::GpuBuffer* constant = nullptr;
        if (!args.context.scratch(bytes, constant) || !constant || !args.context.fillBuffer(*constant, bytes, wrongBits)) {
            return false;
        }
        GpuImageView constantView;
        constantView.bounds = rect;
        constantView.rowStrideFloats = rect.width() * 4;
        constantView.nComps = 4;
        const std::vector<VkBufferCopy> rows = RasterRegionTest::rowCopies(rect, constantView, rowBytes, args.output);
        const std::array<std::uint32_t, 1> set = { 1u };

        return args.context.copyBuffer(*constant, *args.output.buffer, rows).ok()
            && args.context.updateBuffer(status, sizeof(std::uint32_t), std::as_bytes(std::span<const std::uint32_t>(set))).ok();
    }

    Verdict _verdict;
    std::atomic<int> _gpuRecordings;
    std::atomic<int> _rejections;
    std::shared_ptr<std::atomic<int>> _notices;
    std::atomic<int> _noticesAtFirstCpuRender;
    std::function<void()> _recordedHook;
};

} // namespace RegionVerdictTest

inline void
registerRegionVerdictTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        MultiTimeTest::registerPlugin<RegionVerdictTest::VerdictTestEffect>();
    });
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

namespace {

using RegionVerdictTest::kHeight;
using RegionVerdictTest::kWidth;
using RegionVerdictTest::Verdict;
using RegionVerdictTest::VerdictTestEffect;

const double kTime = 1.;

// The CheckerBoard computes its colours on both sides; the node under test only copies them.
const float kTolerance = 1e-6f;

const qint64 kFrameTimeoutMs = 60000;

struct FrameRun {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
};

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

} // namespace

class GpuRegionVerdictTest
    : public BaseTest {
protected:
    GpuRegionVerdictTest()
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
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "gpuRegionVerdict96x64", 1.));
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
        options.device = gputest::cpuFallbackSelector();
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
        setGpuStripOverridesForTests(0, 0);
        setGpuStripPipeliningForTests(GpuStripPipelining::Auto);
        setGpuStripSubmittedHookForTests(std::function<void(std::size_t)>());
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

    static gpu::GpuRuntime* runtime()
    {
        return appPTR->getGpuContext()->runtime();
    }

    NodePtr makeNode(const char* pluginID,
                     int major)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID), major);
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    bool prepareFrame(const NodePtr& root,
                      FrameRun* run,
                      std::string* error)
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
        const RectD window(0, 0, kWidth, kHeight);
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
                                                  false /*draftMode*/,
                                                  run->stats);
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, kTime, ViewIdx(0), 0 /*mipmapLevel*/);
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

    // Compares the root of run with root rendered directly on the CPU over the whole frame.
    void expectMatchesCpu(const NodePtr& root,
                          const FrameRun& run)
    {
        const RectI window(0, 0, kWidth, kHeight);
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(root, kTime, ViewIdx(0), 0 /*mipmapLevel*/, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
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

    struct Chain {
        NodePtr checker;
        NodePtr node;
        VerdictTestEffect* effect = nullptr;
    };

    // A CheckerBoard feeding the test node.
    void makeChain(Chain* chain)
    {
        registerRegionVerdictTestPluginOnce();
        chain->checker = makeNode(PLUGINID_NATRON_CHECKERBOARD, PLUGIN_MAJOR_NATRON_CHECKERBOARD);
        chain->node = createNode(QString::fromUtf8(kTestPluginIDRegionVerdict));
        ASSERT_TRUE(chain->checker != nullptr);
        ASSERT_TRUE(chain->node != nullptr);
        connectNodes(chain->checker, chain->node, 0, true);
        chain->effect = dynamic_cast<VerdictTestEffect*>(chain->node->getEffectInstance().get());
        ASSERT_TRUE(chain->effect != nullptr);
    }

    // Plans a frame of chain with both nodes in one region on the GPU and nothing of it cached.
    void planChain(const Chain& chain,
                   FrameRun* run)
    {
        clearCaches();
        std::string error;
        ASSERT_TRUE(prepareFrame(chain.node, run, &error)) << error;
        placeOnGpu(run, { chain.checker, chain.node });
        ASSERT_EQ(1u, run->graph.regions.size());
        ASSERT_EQ(2u, run->graph.regions[0].members.size());
    }

    // The frame completed on the CPU, once, for the reason the node gave.
    void expectRejected(const Chain& chain,
                        const FrameRun& run)
    {
        const std::map<std::string, int> want = { { RegionVerdictTest::kReason, 1 } };
        EXPECT_EQ(want, run.stats->getCpuFallbackReasons());
        const std::vector<RegionFallback> fallbacks = run.future->getRegionFallbacks();
        ASSERT_EQ(1u, fallbacks.size());
        EXPECT_EQ(std::string(RegionVerdictTest::kReason), fallbacks[0].reason);
        EXPECT_FALSE(fallbacks[0].deviceLost);
        EXPECT_EQ(0, fallbacks[0].retries) << "a rejected region ran on the GPU again";
        EXPECT_GE(renderRoICallsOf(run, chain.node), 1) << "the node did not render on the CPU";
        clearCaches();
        expectMatchesCpu(chain.node, run);
    }

    void expectAborted(const Chain& chain,
                       const FrameRun& run)
    {
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
        EXPECT_TRUE(run.stats->getCpuFallbackReasons().empty());
        EXPECT_TRUE(run.future->getRegionFallbacks().empty());
        EXPECT_EQ(0, renderRoICallsOf(run, chain.node)) << "the aborted region fell back to the CPU";
        EXPECT_FALSE(runtime()->isLost());
    }

    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _savedBody;
    std::unique_ptr<GpuContext> _swappedContext;
    bool _swapped;
    bool _gpuReady;
    std::string _skipReason;
};

TEST_F(GpuRegionVerdictTest, ARejectedMemberRendersOnTheCpu)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    chain.effect->setVerdict(Verdict::Reject);

    FrameRun run;
    ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    ASSERT_EQ(1u, collected->reports.size());
    EXPECT_EQ(0, collected->reports[0].strips);
    EXPECT_EQ(0, collected->reports[0].publishedToDevice) << "a rejected output reached the device tier";
    EXPECT_EQ(1, chain.effect->gpuRecordings());
    EXPECT_EQ(1, chain.effect->rejections());
    EXPECT_EQ(1, chain.effect->notices());
    EXPECT_EQ(1, chain.effect->noticesAtFirstCpuRender()) << "the node was told after the CPU fallback started";
    expectRejected(chain, run);
}

TEST_F(GpuRegionVerdictTest, AStripRunIsRejectedToo)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    chain.effect->setVerdict(Verdict::RejectTopRow);

    // Under the 96 KiB of the frame, and the pool's smallest buffer, which every strip is rounded up to.
    setGpuStripOverridesForTests(gpu::kMinSizeClass, 0);
    const GpuStripPipelining modes[] = { GpuStripPipelining::Off, GpuStripPipelining::On };
    for (GpuStripPipelining mode : modes) {
        SCOPED_TRACE((mode == GpuStripPipelining::On) ? "pipelined" : "serial");
        setGpuStripPipeliningForTests(mode);
        const int recordingsBefore = chain.effect->gpuRecordings();
        const int rejectionsBefore = chain.effect->rejections();
        const int noticesBefore = chain.effect->notices();
        FrameRun run;
        ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
        const std::shared_ptr<RegionReports> collected = collectRegionReports();
        ASSERT_TRUE(render(&run));
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_GT(collected->reports[0].strips, 1);
        EXPECT_EQ(collected->reports[0].strips, chain.effect->gpuRecordings() - recordingsBefore);
        EXPECT_EQ(1, chain.effect->rejections() - rejectionsBefore) << "one strip alone must reject the region";
        EXPECT_EQ(1, chain.effect->notices() - noticesBefore);
        ASSERT_NO_FATAL_FAILURE(expectRejected(chain, run));
    }
}

// Every strip of a member rejects, and the member is told once.
TEST_F(GpuRegionVerdictTest, AMemberWhoseStripsAllRejectIsToldOnce)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    chain.effect->setVerdict(Verdict::Reject);
    setGpuStripOverridesForTests(gpu::kMinSizeClass, 0);
    FrameRun run;
    ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    ASSERT_EQ(1u, collected->reports.size());
    EXPECT_GT(collected->reports[0].strips, 1);
    EXPECT_GT(chain.effect->rejections(), 1);
    EXPECT_EQ(1, chain.effect->notices());
}

// A member whose own result is fine is not told that another member's was rejected.
TEST_F(GpuRegionVerdictTest, OnlyTheRejectingMemberIsTold)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    const NodePtr second = createNode(QString::fromUtf8(kTestPluginIDRegionVerdict));
    ASSERT_TRUE(second != nullptr);
    connectNodes(chain.node, second, 0, true);
    VerdictTestEffect* const secondEffect = dynamic_cast<VerdictTestEffect*>(second->getEffectInstance().get());
    ASSERT_TRUE(secondEffect != nullptr);
    chain.effect->setVerdict(Verdict::Accept);
    secondEffect->setVerdict(Verdict::Reject);

    clearCaches();
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(second, &run, &error)) << error;
    placeOnGpu(&run, { chain.checker, chain.node, second });
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(3u, run.graph.regions[0].members.size());
    ASSERT_TRUE(render(&run));
    EXPECT_EQ(1, secondEffect->rejections());
    EXPECT_EQ(0, chain.effect->rejections());
    EXPECT_EQ(1, secondEffect->notices());
    EXPECT_EQ(0, chain.effect->notices());
}

TEST_F(GpuRegionVerdictTest, AnAcceptedMemberStaysOnTheGpu)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));

    for (const bool strips : { false, true }) {
        SCOPED_TRACE(strips ? "strips" : "whole");
        setGpuStripOverridesForTests(strips ? gpu::kMinSizeClass : 0, 0);
        const int recordingsBefore = chain.effect->gpuRecordings();
        FrameRun run;
        ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
        const std::shared_ptr<RegionReports> collected = collectRegionReports();
        ASSERT_TRUE(render(&run));
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_EQ(strips, collected->reports[0].strips > 1);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
        EXPECT_GE(chain.effect->gpuRecordings() - recordingsBefore, 1);
        EXPECT_EQ(0, chain.effect->rejections());
        EXPECT_EQ(0, chain.effect->notices());
        EXPECT_TRUE(run.stats->getCpuFallbackReasons().empty());
        EXPECT_TRUE(run.future->getRegionFallbacks().empty());
        EXPECT_EQ(0, renderRoICallsOf(run, chain.node)) << "the node rendered on the CPU";
        clearCaches();
        ASSERT_NO_FATAL_FAILURE(expectMatchesCpu(chain.node, run));
    }
}

TEST_F(GpuRegionVerdictTest, AnAbortedFrameReportsNoFallback)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    chain.effect->setVerdict(Verdict::Reject);
    {
        SCOPED_TRACE("whole, aborted once recorded");
        FrameRun run;
        ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
        const AbortableRenderInfoPtr abortInfo = run.abortInfo;
        chain.effect->setRecordedHook([abortInfo]() {
            abortInfo->setAborted();
        });
        EXPECT_FALSE(render(&run));
        chain.effect->setRecordedHook(std::function<void()>());
        EXPECT_EQ(1, chain.effect->rejections());
        EXPECT_EQ(0, chain.effect->notices()) << "an aborted frame told the node of a rejection";
        expectAborted(chain, run);
    }
    if (!runtime()->device().info().pushDescriptor) {
        std::printf("[          ] the device has no push descriptors, so strips never run pipelined\n");

        return;
    }
    {
        SCOPED_TRACE("strips, aborted with one in flight");
        setGpuStripOverridesForTests(gpu::kMinSizeClass, 0);
        setGpuStripPipeliningForTests(GpuStripPipelining::On);
        FrameRun run;
        ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
        const AbortableRenderInfoPtr abortInfo = run.abortInfo;
        const std::shared_ptr<std::atomic<int>> submitted = std::make_shared<std::atomic<int>>(0);
        setGpuStripSubmittedHookForTests([abortInfo, submitted](std::size_t) {
            ++*submitted;
            abortInfo->setAborted();
        });
        EXPECT_FALSE(render(&run));
        EXPECT_EQ(1, submitted->load());
        EXPECT_EQ(0, chain.effect->notices());
        expectAborted(chain, run);
    }
}

// The status of a lost device's work means nothing, so the loss is the only reason the frame gives.
TEST_F(GpuRegionVerdictTest, ALostDeviceIsNotReportedAsARejection)
{
    if (!gpuOrSkip()) {
        return;
    }
    Chain chain;
    ASSERT_NO_FATAL_FAILURE(makeChain(&chain));
    chain.effect->setVerdict(Verdict::Reject);
    {
        FrameRun run;
        ASSERT_NO_FATAL_FAILURE(planChain(chain, &run));
        gpu::GpuRuntime* const lost = runtime();
        chain.effect->setRecordedHook([lost]() {
            lost->device().injectFault(gpu::GpuFaultPlan::Kind::DeviceLost, 1);
        });
        ASSERT_TRUE(render(&run));
        chain.effect->setRecordedHook(std::function<void()>());
        const std::map<std::string, int> want = { { "device lost", 1 } };
        EXPECT_EQ(want, run.stats->getCpuFallbackReasons());
        const std::vector<RegionFallback> fallbacks = run.future->getRegionFallbacks();
        ASSERT_EQ(1u, fallbacks.size());
        EXPECT_TRUE(fallbacks[0].deviceLost);
        EXPECT_EQ(0, chain.effect->notices()) << "a lost device told the node of a rejection";
        clearCaches();
        expectMatchesCpu(chain.node, run);
    }
    EXPECT_TRUE(appPTR->getGpuContext()->recoverIfLost()) << "the device was not recreated";
}

#endif // NATRON_HAVE_GPU
