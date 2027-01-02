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

#include "NativeGpuParity.h"

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include <sys/prctl.h>
#include <unistd.h>

#include <QElapsedTimer>
#include <QThread>

#include "RenderBothWays.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"
#endif

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

const float kSentinel = -1234.f;
const qint64 kFrameTimeoutMs = 60000;

bool
gpuRequired()
{
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GPU");

    return require && (std::strcmp(require, "1") == 0);
}

} // namespace

void
reportNoGpu(const std::string& reason)
{
    if (gpuRequired()) {
        ADD_FAILURE() << "no usable Vulkan device: " << reason;
    } else {
        std::printf("[  SKIPPED ] no usable Vulkan device: %s\n", reason.c_str());
    }
}

ImageDiff
compareImages(const std::vector<float>& reference,
              const std::vector<float>& got,
              const ParityTolerance& tolerance)
{
    ImageDiff diff;

    EXPECT_EQ(reference.size(), got.size());
    const std::size_t n = std::min(reference.size(), got.size());
    for (std::size_t i = 0; i < n; ++i) {
        ++diff.compared;
        const double d = std::fabs((double)reference[i] - (double)got[i]);
        if (d > diff.worstAbsolute) {
            diff.worstAbsolute = d;
            diff.worstIndex = i;
        }
        if (!tolerance.accepts(reference[i], got[i])) {
            if (diff.mismatches == 0) {
                diff.firstMismatchIndex = i;
            }
            ++diff.mismatches;
        }
    }

    return diff;
}

#ifdef NATRON_HAVE_GPU

struct GpuParityRuntime::Impl {
    std::unique_ptr<gpu::GpuRuntime> runtime;
    std::vector<std::unique_ptr<gpu::GpuBuffer>> buffers;
    std::vector<std::size_t> capacities;
};

GpuParityRuntime::GpuParityRuntime()
    : _impl(new Impl)
{
}

GpuParityRuntime::~GpuParityRuntime()
{
}

gpu::GpuRuntime&
GpuParityRuntime::runtime()
{
    return *_impl->runtime;
}

gpu::GpuBuffer*
GpuParityRuntime::buffer(int slot,
                         std::size_t floats)
{
    floats = std::max<std::size_t>(floats, 1);
    if ((int)_impl->buffers.size() <= slot) {
        _impl->buffers.resize(slot + 1);
        _impl->capacities.resize(slot + 1, 0);
    }
    if (_impl->buffers[slot] && (_impl->capacities[slot] >= floats)) {
        return _impl->buffers[slot].get();
    }
    _impl->buffers[slot].reset();
    _impl->capacities[slot] = 0;
    gpu::GpuBuffer created;
    const gpu::GpuStatus s = gpu::GpuBuffer::createDeviceLocal(_impl->runtime->device(), floats * sizeof(float), gpu::kGpuBufferDefaultUsage, created);
    EXPECT_TRUE(bool(s)) << s.message;
    if (!s || !created) {
        return nullptr;
    }
    _impl->buffers[slot].reset(new gpu::GpuBuffer(std::move(created)));
    _impl->capacities[slot] = floats;

    return _impl->buffers[slot].get();
}

bool
createRuntime(std::unique_ptr<GpuParityRuntime>& runtime,
              bool pushDescriptors)
{
    std::unique_ptr<GpuParityRuntime> created(new GpuParityRuntime);
    gpu::GpuRuntimeOptions options;
    options.device.disablePushDescriptor = !pushDescriptors;
    options.device.deviceSelector = gputest::cpuFallbackSelector();
    const gpu::GpuStatus status = gpu::GpuRuntime::create(options, created->_impl->runtime);
    if (!status) {
        reportNoGpu(status.message);

        return false;
    }
    std::printf("vulkan device: %s\n", created->_impl->runtime->device().info().name.c_str());
    runtime = std::move(created);

    return true;
}

namespace {

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         std::vector<float>& data,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data.data(), data.size() * sizeof(float) };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

int
strideOf(const RectI& bounds,
         int nComps,
         const GpuViewLayout& layout)
{
    return bounds.width() * nComps + layout.rowPadFloats;
}

// Uploads the image into `slot` and describes it as a view; the view stays empty when the image
// holds no pixels.
bool
uploadInput(GpuParityRuntime& runtime,
            int slot,
            const GpuParityImage& image,
            GpuImageView* view)
{
    *view = GpuImageView();
    if (image.pixels.empty()) {
        return true;
    }
    const std::size_t rowFloats = (std::size_t)image.bounds.width() * image.nComps;
    EXPECT_EQ(rowFloats * image.bounds.height(), image.pixels.size());
    const int stride = strideOf(image.bounds, image.nComps, image.layout);
    std::vector<float> data((std::size_t)image.layout.padFloats + (std::size_t)stride * image.bounds.height(), 0.f);
    for (int y = 0; y < image.bounds.height(); ++y) {
        std::copy(image.pixels.begin() + (std::size_t)y * rowFloats,
                  image.pixels.begin() + (std::size_t)(y + 1) * rowFloats,
                  data.begin() + image.layout.padFloats + (std::size_t)y * stride);
    }
    gpu::GpuBuffer* buffer = runtime.buffer(slot, data.size());
    if (!buffer || !transfer(runtime.runtime(), *buffer, data, true)) {
        return false;
    }
    view->buffer = buffer;
    view->byteOffset = (uint64_t)image.layout.padFloats * sizeof(float);
    view->bounds = image.bounds;
    view->rowStrideFloats = stride;
    view->nComps = image.nComps;

    return true;
}

const int kOutputSlot = 16;

} // namespace

namespace {

GpuRunResult
runRenderGpuOn(GpuParityRuntime& runtime,
               NativeEffectBase& effect,
               int effectMaskInput,
               const GpuQuery& query,
               const std::vector<GpuParityImage>& inputs,
               const GpuParityImage* mask,
               const RectI& outputRect,
               const GpuViewLayout& layout,
               const std::vector<GpuParityLayerImage>& layers)
{
    GpuRunResult result;

    GpuQuery planeQuery = query;
    if (planeQuery.plane == ImageLayerDesc()) {
        planeQuery.plane = (planeQuery.nComps == 1) ? ImageLayerDesc::getAlphaComponents() : ImageLayerDesc::getRGBAComponents();
    }
    EXPECT_TRUE(effect.canRenderOnGpu(planeQuery));
    std::size_t nInputs = inputs.size();
    int maskInput = -1;
    if (mask) {
        maskInput = effectMaskInput;
        EXPECT_GE(maskInput, 0) << "the effect has no mask input";
        if (maskInput < 0) {
            return result;
        }
        nInputs = std::max(nInputs, (std::size_t)maskInput + 1);
    }
    EXPECT_LT(nInputs, (std::size_t)kOutputSlot);
    if (nInputs >= (std::size_t)kOutputSlot) {
        return result;
    }

    std::unique_ptr<gpu::GpuRecordContext> context;
    const int nComps = query.nComps;
    const RectI outBounds(outputRect.x1 - layout.marginLeft, outputRect.y1 - layout.marginBottom,
                          outputRect.x2 + layout.marginRight, outputRect.y2 + layout.marginTop);
    const int outStride = strideOf(outBounds, nComps, layout);
    std::vector<float> dst((std::size_t)layout.padFloats + (std::size_t)outStride * outBounds.height(), kSentinel);
    const std::vector<float> sentinel(dst);

    std::vector<GpuImageView> views(nInputs);
    for (std::size_t i = 0; i < nInputs; ++i) {
        const GpuParityImage* image = (mask && ((int)i == maskInput)) ? mask : ((i < inputs.size()) ? &inputs[i] : nullptr);
        if (image && !uploadInput(runtime, (int)i, *image, &views[i])) {
            return result;
        }
    }
    std::vector<GpuLayerInput> layerInputs(layers.size());
    for (std::size_t i = 0; i < layers.size(); ++i) {
        layerInputs[i].inputNb = layers[i].inputNb;
        layerInputs[i].layer = layers[i].layer;
        if (!uploadInput(runtime, kOutputSlot + 1 + (int)i, layers[i].image, &layerInputs[i].view)) {
            return result;
        }
    }
    gpu::GpuBuffer* dstBuffer = runtime.buffer(kOutputSlot, dst.size());
    if (!dstBuffer || !transfer(runtime.runtime(), *dstBuffer, dst, true)) {
        return result;
    }

    const gpu::GpuStatus created = runtime.runtime().newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return result;
    }
    GpuRenderArgs args(*context);
    args.query = planeQuery;
    args.outputRect = outputRect;
    args.inputs = views;
    args.layerInputs = layerInputs;
    args.output.buffer = dstBuffer;
    args.output.byteOffset = (uint64_t)layout.padFloats * sizeof(float);
    args.output.bounds = outBounds;
    args.output.rowStrideFloats = outStride;
    args.output.nComps = nComps;
    EXPECT_EQ(eStatusOK, effect.renderGpu(args));
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();
    if (!submitted || !transfer(runtime.runtime(), *dstBuffer, dst, false)) {
        return result;
    }

    const std::size_t windowRowFloats = (std::size_t)outputRect.width() * nComps;
    result.pixels.assign(windowRowFloats * outputRect.height(), 0.f);
    for (std::size_t i = 0; i < dst.size(); ++i) {
        bool inside = false;
        if (i >= (std::size_t)layout.padFloats) {
            const std::size_t rel = i - layout.padFloats;
            const std::size_t row = rel / outStride;
            const std::size_t col = rel % outStride;
            const std::size_t firstCol = (std::size_t)layout.marginLeft * nComps;
            if ((row >= (std::size_t)layout.marginBottom) && (row < (std::size_t)layout.marginBottom + outputRect.height()) && (col >= firstCol) && (col < firstCol + windowRowFloats)) {
                inside = true;
                result.pixels[(row - layout.marginBottom) * windowRowFloats + (col - firstCol)] = dst[i];
            }
        }
        if (!inside && (std::memcmp(&dst[i], &sentinel[i], sizeof(float)) != 0)) {
            ++result.writtenOutside;
        }
    }
    result.ok = true;

    return result;
}

} // namespace

GpuRunResult
runRenderGpu(GpuParityRuntime& runtime,
             NativeEffectBase& effect,
             const GpuQuery& query,
             const std::vector<GpuParityImage>& inputs,
             const GpuParityImage* mask,
             const RectI& outputRect,
             const GpuViewLayout& layout,
             const std::vector<GpuParityLayerImage>& layers)
{
    int maskInput = -1;
    if (mask) {
        const StagedImageEffect* staged = dynamic_cast<const StagedImageEffect*>(&effect);
        EXPECT_TRUE(staged != nullptr) << "only a StagedImageEffect has a mask input";
        if (!staged) {
            return GpuRunResult();
        }
        maskInput = staged->getMaskInput();
    }

    return runRenderGpuOn(runtime, effect, maskInput, query, inputs, mask, outputRect, layout, layers);
}

#endif // NATRON_HAVE_GPU

namespace {

struct FrameRun {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
};

bool
prepareFrame(const NodePtr& root,
             double time,
             const RectI& window,
             unsigned mipmapLevel,
             FrameRun* run,
             std::string* error)
{
    const AppInstancePtr app = root->getApp();

    run->abortInfo = AbortableRenderInfo::create(true, 0);
    run->stats = std::make_shared<RenderStats>(false);
    run->stats->setTrackRenderRoICalls(true);

    ParallelRenderArgsSetter frameArgs(time,
                                       ViewIdx(0),
                                       false /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       run->abortInfo,
                                       root,
                                       0 /*textureIndex*/,
                                       app->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       run->stats);
    std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
    const RectI canonical = window.upscalePowerOfTwo(mipmapLevel);
    const RectD rod(canonical.x1, canonical.y1, canonical.x2, canonical.y2);
    if (EffectInstance::computeRequestPass(time, ViewIdx(0), mipmapLevel, rod, root, *request) == eStatusFailed) {
        *error = "request pass failed";

        return false;
    }
    frameArgs.updateNodesRequest(*request);

    run->context = FrameRenderContext::create(time,
                                              ViewIdx(0),
                                              false /*isRenderUserInteraction*/,
                                              false /*isSequential*/,
                                              run->abortInfo,
                                              root,
                                              0 /*textureIndex*/,
                                              app->getTimeLine().get(),
                                              NodePtr(),
                                              false /*isAnalysis*/,
                                              false /*draftMode*/,
                                              run->stats);
    run->context->setRequest(request);
    run->graph = RenderScheduler::buildGraph(run->context, root, time, ViewIdx(0), mipmapLevel);
    if (run->graph.tasks.empty()) {
        *error = "empty graph";

        return false;
    }

    return true;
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

// Installs a forced GPU context for its lifetime. The application's own may refuse the device, as
// Auto ignores CPU-type ones.
class ForcedGpuContext {
public:
    ForcedGpuContext()
        : _previous()
        , _installed(false)
        , _reason()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
#ifdef NATRON_HAVE_GPU
        options.device = gputest::cpuFallbackSelector();
#endif
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _reason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

            return;
        }
        _previous = appPTR->swapGpuContextForTests(std::move(forced));
        _installed = true;
    }

    ~ForcedGpuContext()
    {
        if (_installed) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_previous));
            forced.reset();
        }
    }

    ForcedGpuContext(const ForcedGpuContext&) = delete;
    ForcedGpuContext& operator=(const ForcedGpuContext&) = delete;

    bool installed() const { return _installed; }
    const std::string& reason() const { return _reason; }

private:
    std::unique_ptr<GpuContext> _previous;
    bool _installed;
    std::string _reason;
};

class RegionBodyScope {
public:
    explicit RegionBodyScope(RenderScheduler* scheduler)
        : _scheduler(scheduler)
        , _saved(scheduler->getRegionBody())
    {
        _scheduler->setRegionBody(&runGpuRegion);
    }

    ~RegionBodyScope()
    {
        _scheduler->setRegionBody(_saved);
    }

    RegionBodyScope(const RegionBodyScope&) = delete;
    RegionBodyScope& operator=(const RegionBodyScope&) = delete;

private:
    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _saved;
};

// Puts every task of `nodes` that its effect accepts on the GPU, as placeGraph() would if every region
// were accepted.
void
placeOnGpu(FrameRun* run,
           const std::vector<NodePtr>& nodes)
{
    std::set<const Node*> gpuNodes;
    for (const NodePtr& node : nodes) {
        gpuNodes.insert(node.get());
    }
    const FrameRenderContextPtr context = run->context;
    PlacementInputs inputs;
    inputs.canRenderOnGpu = [gpuNodes, context](const FrameGraph::Task& task, GpuRefusal*) {
        std::vector<GpuTaskPlane> planes;

        return gpuNodes.count(task.key.node.get()) && makeGpuTaskPlanes(task, *context, &planes);
    };
    inputs.readsRaw = taskReadsRaw;
    placeGraph(run->graph, inputs);
}

#ifdef NATRON_HAVE_GPU
class BatchOverride {
public:
    BatchOverride(std::uint64_t work,
                  const std::function<void()>& hook)
    {
        gpu::GpuRecordContext::setBatchWorkForTests(work);
        gpu::GpuRecordContext::setBatchFinishedHookForTests(hook);
    }

    ~BatchOverride()
    {
        gpu::GpuRecordContext::setBatchWorkForTests(0);
        gpu::GpuRecordContext::setBatchFinishedHookForTests(std::function<void()>());
    }

    BatchOverride(const BatchOverride&) = delete;
    BatchOverride& operator=(const BatchOverride&) = delete;
};

struct GpuFrame {
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
    bool hasPlanes = false;
    std::vector<float> pixels;
    std::chrono::steady_clock::time_point finishedAt;
    std::map<std::string, int> gpuTasksPerNode;
    std::map<std::string, int> fallbacks;
};

bool
runGpuFrame(const std::vector<NodePtr>& graph,
            const NodePtr& root,
            const RectI& window,
            double time,
            const std::function<void(const FrameRenderContextPtr&)>& beforeSubmit,
            GpuFrame* frame,
            std::string* error)
{
    RenderScheduler* scheduler = appPTR->getRenderScheduler();
    FrameRun run;
    if (!prepareFrame(root, time, window, 0, &run, error)) {
        return false;
    }
    placeOnGpu(&run, graph);
    if (beforeSubmit) {
        beforeSubmit(run.context);
    }
    run.future = scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
    QElapsedTimer timer;
    timer.start();
    while (!run.future->isFinished()) {
        if (timer.elapsed() > kFrameTimeoutMs) {
            scheduler->abort(run.context);
            run.future->wait();
            *error = "the GPU frame timed out";

            return false;
        }
        QThread::msleep(1);
    }
    frame->finishedAt = std::chrono::steady_clock::now();
    frame->code = run.future->wait();
    const std::map<ImageLayerDesc, ImagePtr> rootPlanes = run.future->takeRootPlanes();
    frame->hasPlanes = !rootPlanes.empty();
    for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = rootPlanes.begin(); it != rootPlanes.end(); ++it) {
        if (it->first.isColorLayer()) {
            frame->pixels = readRgba(it->second, window);
        }
    }
    frame->gpuTasksPerNode = run.stats->getGpuTasksPerNode();
    frame->fallbacks = run.stats->getCpuFallbackReasons();

    return true;
}

// Waits for the tasks of a finished frame, which hand what they hold back after its future reports it finished, to end.
void
waitForOutstandingRunnables()
{
    RenderScheduler* scheduler = appPTR->getRenderScheduler();
    QElapsedTimer timer;
    timer.start();
    while ((scheduler->getOutstandingRunnables() > 0) && (timer.elapsed() < 5000)) {
        QThread::msleep(1);
    }
}

// Clears the caches and waits for what a finished frame's tasks hold to go back to the pool, which happens after its
// future reports it finished, for as long as a frame that leaked nothing can take.
unsigned long long
settledLiveBytes(unsigned long long ceiling)
{
    RenderScheduler* scheduler = appPTR->getRenderScheduler();
    gpu::GpuBufferPool& pool = appPTR->getGpuContext()->runtime()->pool();
    appPTR->clearAllCaches();
    QElapsedTimer timer;
    timer.start();
    while (((scheduler->getOutstandingRunnables() > 0) || (pool.stats().liveBytes > ceiling)) && (timer.elapsed() < 5000)) {
        QThread::msleep(1);
    }

    return pool.stats().liveBytes;
}

// Renders a frame split into command buffers of batchWork and aborts it once abortAfterBatches have finished. False with
// *error set when the frame could not be run.
bool
runAbortedFrame(const std::vector<NodePtr>& graph,
                const NodePtr& root,
                const RectI& window,
                double time,
                std::uint64_t batchWork,
                int abortAfterBatches,
                AbortedFrameResult* result,
                std::string* error)
{
    std::atomic<int> batches { 0 };
    std::atomic<bool> fired { false };
    std::chrono::steady_clock::time_point firedAt;
    FrameRenderContextPtr context;
    const BatchOverride split(batchWork, [&]() {
        if (++batches == abortAfterBatches) {
            firedAt = std::chrono::steady_clock::now();
            context->getAbortInfo()->setAborted();
            fired = true;
        }
    });
    GpuFrame frame;
    if (!runGpuFrame(graph, root, window, time, [&context](const FrameRenderContextPtr& c) { context = c; }, &frame, error)) {
        return false;
    }
    result->fired = fired;
    result->code = frame.code;
    result->hasPlanes = frame.hasPlanes;
    result->fallbacks = frame.fallbacks;
    result->batchesAfterAbort = batches - abortAfterBatches;
    result->largestBatchWork = gpu::GpuRecordContext::largestBatchWorkForTests();
    if (fired) {
        result->abortToEndMs = std::chrono::duration<double, std::milli>(frame.finishedAt - firedAt).count();
    }

    return true;
}
#endif // NATRON_HAVE_GPU
} // namespace

#ifdef NATRON_HAVE_GPU
AbortedSolveResult
renderWithAbortMidSolve(const std::vector<NodePtr>& graph,
                        const NodePtr& root,
                        const RectI& window,
                        double time,
                        int abortAfterBatches)
{
    AbortedSolveResult result;
    ForcedGpuContext forced;
    if (!forced.installed()) {
        reportNoGpu(forced.reason());
        result.skipped = true;

        return result;
    }
    RegionBodyScope body(appPTR->getRenderScheduler());
    appPTR->clearAllCaches();
    {
        const BatchOverride never(UINT64_MAX, std::function<void()>());
        GpuFrame frame;
        if (!runGpuFrame(graph, root, window, time, nullptr, &frame, &result.error)) {
            return result;
        }
        if (frame.code != EffectInstance::eRenderRoIRetCodeOk) {
            result.error = "the clean GPU frame failed";

            return result;
        }
        result.unsplit = frame.pixels;
    }
    result.liveAfterClean = settledLiveBytes(0);

    if (!runAbortedFrame(graph, root, window, time, 1, abortAfterBatches, &result.aborted, &result.error)) {
        return result;
    }
    // The caches stay as the aborted frame left them, so the next frame reads anything it stored.
    waitForOutstandingRunnables();

    {
        std::atomic<int> batches { 0 };
        const BatchOverride split(1, [&batches]() { ++batches; });
        GpuFrame frame;
        if (!runGpuFrame(graph, root, window, time, nullptr, &frame, &result.error)) {
            return result;
        }
        if (frame.code != EffectInstance::eRenderRoIRetCodeOk) {
            result.error = "the GPU frame after the abort failed";

            return result;
        }
        result.split = frame.pixels;
        result.splitBatches = batches;
        result.splitGpuTasksPerNode = frame.gpuTasksPerNode;
    }
    result.liveAfterAbort = settledLiveBytes(result.liveAfterClean);

    return result;
} // renderWithAbortMidSolve

AbortedFrameResult
renderAbortedFrame(const std::vector<NodePtr>& graph,
                   const NodePtr& root,
                   const RectI& window,
                   double time,
                   std::uint64_t batchWork,
                   int abortAfterBatches)
{
    AbortedFrameResult result;
    ForcedGpuContext forced;
    if (!forced.installed()) {
        reportNoGpu(forced.reason());
        result.skipped = true;

        return result;
    }
    RegionBodyScope body(appPTR->getRenderScheduler());
    result.liveBefore = settledLiveBytes(0);
    if (runAbortedFrame(graph, root, window, time, batchWork, abortAfterBatches, &result, &result.error)) {
        result.liveAfter = settledLiveBytes(result.liveBefore);
    }

    return result;
}

AbortedFrameResult
renderFrameAbortedWhen(const std::vector<NodePtr>& graph,
                       const NodePtr& root,
                       const RectI& window,
                       double time,
                       const std::function<bool()>& trigger)
{
    AbortedFrameResult result;
    ForcedGpuContext forced;
    if (!forced.installed()) {
        reportNoGpu(forced.reason());
        result.skipped = true;

        return result;
    }
    RegionBodyScope body(appPTR->getRenderScheduler());
    std::atomic<bool> stop { false };
    std::atomic<bool> fired { false };
    std::chrono::steady_clock::time_point firedAt;
    std::thread watcher;
    GpuFrame frame;
    const std::function<void(const FrameRenderContextPtr&)> startWatcher = [&](const FrameRenderContextPtr& context) {
        watcher = std::thread([&stop, &fired, &firedAt, &trigger, context]() {
            while (!stop) {
                if (trigger()) {
                    firedAt = std::chrono::steady_clock::now();
                    context->getAbortInfo()->setAborted();
                    fired = true;

                    return;
                }
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        });
    };
    const bool ran = runGpuFrame(graph, root, window, time, startWatcher, &frame, &result.error);
    stop = true;
    if (watcher.joinable()) {
        watcher.join();
    }
    if (!ran) {
        return result;
    }
    result.fired = fired;
    result.code = frame.code;
    result.hasPlanes = frame.hasPlanes;
    result.fallbacks = frame.fallbacks;
    if (fired) {
        result.abortToEndMs = std::chrono::duration<double, std::milli>(frame.finishedAt - firedAt).count();
    }

    return result;
}

int
countBatchesOfFrame(const std::vector<NodePtr>& graph,
                    const NodePtr& root,
                    const RectI& window,
                    double time,
                    std::string* error)
{
    ForcedGpuContext forced;
    if (!forced.installed()) {
        reportNoGpu(forced.reason());

        return -1;
    }
    RegionBodyScope body(appPTR->getRenderScheduler());
    appPTR->clearAllCaches();
    std::atomic<int> batches { 0 };
    const BatchOverride split(1, [&batches]() { ++batches; });
    GpuFrame frame;
    if (!runGpuFrame(graph, root, window, time, nullptr, &frame, error)) {
        return -1;
    }
    if (frame.code != EffectInstance::eRenderRoIRetCodeOk) {
        *error = "the GPU frame failed";

        return -1;
    }

    return batches;
}
#endif // NATRON_HAVE_GPU

namespace {

std::atomic<int> gPoolPoisonScopes { 0 };

void
appendPixel(std::string* out,
            const char* label,
            const std::vector<float>& frame,
            std::size_t pixel)
{
    *out += std::string(" ") + label + "=(";
    for (int c = 0; c < 4; ++c) {
        const std::size_t i = pixel * 4 + (std::size_t)c;
        *out += (c ? "," : "") + ((i < frame.size()) ? std::to_string(frame[i]) : std::string("?"));
    }
    *out += ")";
}

int
regionOf(const EndToEndResult& result,
         const NodePtr& node)
{
    for (std::size_t r = 0; r < result.regionNodes.size(); ++r) {
        const std::vector<NodePtr>& nodes = result.regionNodes[r];
        if (std::find(nodes.begin(), nodes.end(), node) != nodes.end()) {
            return (int)r;
        }
    }

    return -1;
}

} // namespace

GpuPoolPoisonScope::GpuPoolPoisonScope()
{
    ++gPoolPoisonScopes;
}

GpuPoolPoisonScope::~GpuPoolPoisonScope()
{
    --gPoolPoisonScopes;
}

std::string
describeGpuMismatch(const EndToEndResult& result,
                    const std::vector<float>& reference,
                    const ParityTolerance& tolerance)
{
    const int width = result.window.width();
    std::size_t pixels = 0;
    std::size_t poisonFloats = 0;
    RectI bbox;
    std::map<int, int> perRow;
    std::vector<std::size_t> firsts;
    for (std::size_t p = 0; (p * 4 + 3) < result.cpu.size() && (p * 4 + 3) < result.gpu.size(); ++p) {
        bool differs = false;
        for (int c = 0; c < 4; ++c) {
            const float got = result.gpu[p * 4 + c];
            if (!tolerance.accepts(result.cpu[p * 4 + c], got)) {
                differs = true;
#ifdef NATRON_HAVE_GPU
                std::uint32_t bits = 0;
                std::memcpy(&bits, &got, sizeof(bits));
                poisonFloats += (bits == gpu::kGpuPoolPoisonBits) ? 1 : 0;
#endif
            }
        }
        if (!differs) {
            continue;
        }
        const int x = result.window.x1 + (int)(p % (std::size_t)width);
        const int y = result.window.y1 + (int)(p / (std::size_t)width);
        bbox = pixels ? RectI(std::min(bbox.x1, x), std::min(bbox.y1, y), std::max(bbox.x2, x + 1), std::max(bbox.y2, y + 1)) : RectI(x, y, x + 1, y + 1);
        ++pixels;
        ++perRow[y];
        if (firsts.size() < 4) {
            firsts.push_back(p);
        }
    }

    std::string out = "\n  " + std::to_string(pixels) + " pixels differ, within " + std::to_string(bbox.x1) + "," + std::to_string(bbox.y1) + "-" + std::to_string(bbox.x2) + "," + std::to_string(bbox.y2) + "; per row:";
    for (const std::pair<const int, int>& row : perRow) {
        out += " y" + std::to_string(row.first) + "=" + std::to_string(row.second);
    }
    out += "\n  pool poisoned: " + std::string(result.poolPoisoned ? "yes" : "no") + "; differing GPU floats holding the poison: " + std::to_string(poisonFloats);
    if (!reference.empty() && (reference.size() == result.cpu.size())) {
        out += "\n  against the independent CPU render: the CPU frame differs at " + std::to_string(compareImages(reference, result.cpu, tolerance).mismatches) + " floats, the GPU frame at " + std::to_string(compareImages(reference, result.gpu, tolerance).mismatches);
    }
    for (std::size_t p : firsts) {
        out += "\n  at " + std::to_string(result.window.x1 + (int)(p % (std::size_t)width)) + "," + std::to_string(result.window.y1 + (int)(p / (std::size_t)width)) + ":";
        appendPixel(&out, "cpu", result.cpu, p);
        appendPixel(&out, "gpu", result.gpu, p);
        if (!reference.empty()) {
            appendPixel(&out, "independent", reference, p);
        }
    }
    out += "\n  regions:";
    for (std::size_t r = 0; r < result.regionNodes.size(); ++r) {
        const std::vector<NodePtr>& nodes = result.regionNodes[r];
        out += " " + std::to_string(r) + "=[";
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            out += (i ? " " : "") + (nodes[i] ? nodes[i]->getScriptName_mt_safe() : std::string("?"));
        }
        out += "]";
        if (r < result.regionExternalInputs.size()) {
            out += " reading";
            for (const NodePtr& input : result.regionExternalInputs[r]) {
                const int from = regionOf(result, input);
                out += " " + (input ? input->getScriptName_mt_safe() : std::string("?"));
                out += (from < 0) ? std::string(" (CPU render, uploaded from RAM)") : " (GPU render of region " + std::to_string(from) + ")";
            }
        }
    }
    out += "\n  regions run " + std::to_string(result.gpuRegionsRun) + ", retries " + std::to_string(result.gpuRegionRetries) + ", strip halvings " + std::to_string(result.gpuStripHalvings) + ", strip pipelines serialized " + std::to_string(result.gpuStripPipelinesSerialized) + ", pipelined regions " + std::to_string(result.gpuPipelinedRegions) + ", evictions " + std::to_string(result.evictions);
    out += "; GPU tasks:";
    for (const std::pair<const std::string, int>& t : result.gpuTasksPerNode) {
        out += " " + t.first + "=" + std::to_string(t.second);
    }
    out += "; uploads " + std::to_string(result.uploads) + ", downloads " + std::to_string(result.downloads) + "; CPU fallbacks:";
    for (const std::pair<const std::string, int>& f : result.cpuFallbackReasons) {
        out += " '" + f.first + "'=" + std::to_string(f.second);
    }

    return out;
}

bool
EndToEndResult::ranInRegion(const NodePtr& node) const
{
    for (const std::vector<NodePtr>& nodes : regionNodes) {
        if (std::find(nodes.begin(), nodes.end(), node) != nodes.end()) {
            return true;
        }
    }

    return false;
}

namespace {

// Plain values only, so the watchdog thread never touches gtest or node state.
struct HangCase {
    std::string testName;
    std::string rootName;
    RectI window;
    double time;
    unsigned mipmapLevel;
};

HangCase
makeHangCase(const NodePtr& root,
             const RectI& window,
             double time,
             unsigned mipmapLevel)
{
    const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
    HangCase c;
    c.testName = info ? std::string(info->test_case_name()) + "." + info->name() : "?";
    c.rootName = root ? root->getScriptName_mt_safe() : "?";
    c.window = window;
    c.time = time;
    c.mipmapLevel = mipmapLevel;

    return c;
}

// The hung thread cannot be joined, so the process is aborted: ctest then records a crash with the stacks in
// its log instead of killing the test silently at its own timeout.
[[noreturn]] void
reportHangAndAbort(const char* half,
                   const HangCase& c)
{
    std::fprintf(stderr,
                 "\nHANG: %s did not finish within %lld ms in %s (root '%s', time %g, mipmap level %u, window %d,%d-%d,%d)\n",
                 half,
                 (long long)kFrameTimeoutMs,
                 c.testName.c_str(),
                 c.rootName.c_str(),
                 c.time,
                 c.mipmapLevel,
                 c.window.x1,
                 c.window.y1,
                 c.window.x2,
                 c.window.y2);
    std::fflush(stderr);

    // gdb is a child of this process, which Yama's default ptrace scope refuses to let attach to its parent.
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
    const long pid = (long)getpid();
    char command[512];
    if (std::system("command -v gdb >/dev/null 2>&1") == 0) {
        std::snprintf(command, sizeof(command), "timeout 60 gdb -p %ld -batch -ex 'thread apply all bt' 1>&2", pid);
    } else if (std::system("command -v eu-stack >/dev/null 2>&1") == 0) {
        std::snprintf(command, sizeof(command), "timeout 60 eu-stack -p %ld 1>&2", pid);
    } else {
        command[0] = '\0';
        std::fprintf(stderr, "Neither gdb nor eu-stack is on PATH: no thread stacks to dump.\n");
    }
    if (command[0] != '\0') {
        std::fprintf(stderr, "Dumping all thread stacks of pid %ld\n", pid);
        std::fflush(stderr);
        const int status = std::system(command);
        if (status != 0) {
            std::fprintf(stderr, "The stack dump exited with status %d (ptrace may be refused in this container)\n", status);
        }
    }
    std::fprintf(stderr, "FAIL: %s hung; aborting because the hung thread cannot be joined\n", half);
    std::fflush(stderr);
    std::abort();
}

// The CPU reference render must stay on the calling thread (cache purges assert on the main thread), so the
// deadline is enforced from a second thread that aborts the process if the render never returns.
class CpuWatchdog {
public:
    explicit CpuWatchdog(const HangCase& c)
        : _thread([this, c]() {
            std::unique_lock<std::mutex> lock(_mutex);
            if (!_cv.wait_for(lock, std::chrono::milliseconds(kFrameTimeoutMs), [this]() { return _done; })) {
                reportHangAndAbort("the CPU reference render", c);
            }
        })
    {
    }

    ~CpuWatchdog()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _done = true;
        }
        _cv.notify_one();
        _thread.join();
    }

private:
    std::mutex _mutex;
    std::condition_variable _cv;
    bool _done = false;
    std::thread _thread;
};

} // namespace

EndToEndResult
renderEndToEnd(const std::vector<NodePtr>& graph,
               const NodePtr& root,
               const RectI& window,
               double time,
               const GpuContextReady& onGpuContext,
               const GpuFrameDone& onGpuFrame,
               unsigned mipmapLevel)
{
    EndToEndResult result;
    result.window = window;

    ForcedGpuContext forced;
    if (!forced.installed()) {
        reportNoGpu(forced.reason());
        result.skipped = true;
        result.error = forced.reason();

        return result;
    }
#ifdef NATRON_HAVE_GPU
    result.poolPoisoned = gPoolPoisonScopes.load() > 0;
    appPTR->getGpuContext()->runtime()->pool().setPoisonOnAcquire(result.poolPoisoned);
#endif
    if (onGpuContext && !onGpuContext(&result.error)) {
        return result;
    }

    RenderScheduler* scheduler = appPTR->getRenderScheduler();
    {
        RegionBodyScope body(scheduler);
        appPTR->clearAllCaches();
        FrameRun run;
        if (!prepareFrame(root, time, window, mipmapLevel, &run, &result.error)) {
            return result;
        }
        // A root's default planes are the ones it renders, which leaves out the colour of a root that only passes it
        // through. A viewer on such a root asks for colour explicitly, as the CPU render below does.
        FrameGraph::Task& rootTask = run.graph.tasks.front();
        const bool asksForColour = std::any_of(rootTask.components.begin(), rootTask.components.end(), [](const ImageLayerDesc& layer) {
            return layer.isColorLayer();
        });
        if (!asksForColour) {
            rootTask.components.assign(1, ImageLayerDesc::getRGBAComponents());
        }
        placeOnGpu(&run, graph);
        result.regions = run.graph.regions;
        for (const FrameGraph::Region& region : run.graph.regions) {
            std::vector<NodePtr> nodes;
            for (int member : region.members) {
                nodes.push_back(run.graph.tasks[member].key.node);
            }
            result.regionNodes.push_back(nodes);
            std::vector<NodePtr> inputs;
            for (int input : region.externalInputs) {
                inputs.push_back(run.graph.tasks[input].key.node);
            }
            result.regionExternalInputs.push_back(inputs);
        }
        run.future = scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
        QElapsedTimer timer;
        timer.start();
        while (!run.future->isFinished()) {
            if (timer.elapsed() > kFrameTimeoutMs) {
                // Dumped before the abort request, which cannot pre-empt a running dispatch and would
                // only change what the stacks show.
                reportHangAndAbort("the GPU dispatch", makeHangCase(root, window, time, mipmapLevel));
            }
            QThread::msleep(1);
        }
        if (run.future->wait() != EffectInstance::eRenderRoIRetCodeOk) {
            result.error = "the GPU frame failed";

            return result;
        }
        const std::map<ImageLayerDesc, ImagePtr> rootPlanes = run.future->takeRootPlanes();
        if (rootPlanes.empty()) {
            result.error = "the GPU frame has no root plane";

            return result;
        }
        // The colour plane, which the CPU render below asks for. A root that passes its input's other layers
        // through also returns them, and a layer ID such as "spec" sorts before the colour plane's.
        std::map<ImageLayerDesc, ImagePtr>::const_iterator colour = rootPlanes.end();
        for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = rootPlanes.begin(); it != rootPlanes.end(); ++it) {
            if (it->first.isColorLayer()) {
                colour = it;
                break;
            }
        }
        if (colour == rootPlanes.end()) {
            result.error = "the GPU frame has no colour plane";

            return result;
        }
        result.gpu = readRgba(colour->second, window);
        result.gpuTasksPerNode = run.stats->getGpuTasksPerNode();
        result.uploads = run.stats->getUploadCount();
        result.downloads = run.stats->getDownloadCount();
        result.cpuFallbackReasons = run.stats->getCpuFallbackReasons();
        result.gpuRegionsRun = run.stats->getGpuRegionsRun();
        result.gpuRegionRetries = run.stats->getGpuRegionRetries();
        result.gpuStripHalvings = run.stats->getGpuStripHalvings();
        result.gpuStripPipelinesSerialized = run.stats->getGpuStripPipelinesSerialized();
        result.gpuPipelinedRegions = run.stats->getGpuPipelinedRegions();
        result.evictions = run.stats->getEvictions();
#ifdef NATRON_HAVE_GPU
        result.poolPeakBytes = appPTR->getGpuContext()->runtime()->pool().stats().peakBytes;
#endif
    }
    if (onGpuFrame) {
        onGpuFrame();
    }

    appPTR->clearAllCaches();
    {
        GpuPlacementOffGuard off;
        std::vector<RenderedPlane> planes;
        const bool rendered = [&]() {
            CpuWatchdog watchdog(makeHangCase(root, window, time, mipmapLevel));

            return renderNodePlanesDirect(root, time, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &result.error);
        }();
        if (!rendered) {
            return result;
        }
        if (planes.size() != 1) {
            result.error = "the CPU render has no single plane";

            return result;
        }
        result.cpu = planes.front().pixels;
    }
    result.ok = true;

    return result;
}

NATRON_NAMESPACE_EXIT
