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

#ifndef NATRON_TESTS_NATIVEGPUPARITY_H
#define NATRON_TESTS_NATIVEGPUPARITY_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "NativeParity.h"

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"

namespace gpu {
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

// How a view sits in its device buffer. The view starts `padFloats` floats into the buffer and its
// rows are `rowPadFloats` floats longer than the pixels in them. The margins grow an output view past
// the rendered window, in pixels on each side, and are ignored for inputs, whose view is exactly
// their image.
struct GpuViewLayout {
    int padFloats = 0;
    int rowPadFloats = 0;
    int marginLeft = 0;
    int marginBottom = 0;
    int marginRight = 0;
    int marginTop = 0;
};

// An input of runRenderGpu(): the pixels of `bounds`, packed row by row from the bottom row. An image
// with no pixels stands for an input that is not connected. `bounds` need not cover the window the
// effect renders; reads past it are the effect's to wrap.
struct GpuParityImage {
    RectI bounds;
    int nComps = 4;
    std::vector<float> pixels;
    GpuViewLayout layout;
};

// An extra layer of input `inputNb` for runRenderGpu(), read in addition to the input's own image.
struct GpuParityLayerImage {
    int inputNb = 0;
    ImageLayerDesc layer;
    GpuParityImage image;
};

struct GpuRunResult {
    bool ok = false;

    // The rendered window, nComps floats per pixel, packed from the bottom row.
    std::vector<float> pixels;

    // Floats of the output buffer outside the window, padding included, that differ from what the
    // buffer held before the render.
    std::size_t writtenOutside = 0;
};

// The first mismatch and the worst error of compareImages().
struct ImageDiff {
    std::size_t compared = 0;
    std::size_t mismatches = 0;
    double worstAbsolute = 0.;
    std::size_t worstIndex = 0;
    std::size_t firstMismatchIndex = 0;
};

// Compares two packed images float by float with the tolerance. The indices are float indices, so
// the pixel is index / nComps and the channel index % nComps. The images must be the same size.
ImageDiff compareImages(const std::vector<float>& reference,
                        const std::vector<float>& got,
                        const ParityTolerance& tolerance);

// Reports that there is no GPU to run on: a skip notice, or a test failure under
// NATRON_TEST_REQUIRE_GPU=1. The bundled gtest has no GTEST_SKIP, so the caller returns after it.
void reportNoGpu(const std::string& reason);

#ifdef NATRON_HAVE_GPU

// A Vulkan runtime and the device buffers the harness reuses between renders.
class GpuParityRuntime;

// Creates a runtime on whatever Vulkan device exists, software ones included, since the
// application's context refuses CPU devices outside Force mode. Returns false after reportNoGpu()
// when there is none: the test must return. Without `pushDescriptors` the device is opened with
// VK_KHR_push_descriptor masked off, as on drivers that lack it.
bool createRuntime(std::unique_ptr<GpuParityRuntime>& runtime,
                   bool pushDescriptors = true);

class GpuParityRuntime {
public:
    ~GpuParityRuntime();

    gpu::GpuRuntime& runtime();

    // A device buffer of at least `floats` floats, kept under `slot` until the next call for the same
    // slot asks for more. Null after a failed test expectation.
    gpu::GpuBuffer* buffer(int slot,
                           std::size_t floats);

private:
    friend bool createRuntime(std::unique_ptr<GpuParityRuntime>& runtime,
                              bool pushDescriptors);

    struct Impl;
    GpuParityRuntime();
    std::unique_ptr<Impl> _impl;
};

// Uploads the images, records effect.renderGpu() over outputRect into output views laid out as
// `layout` says, submits, waits and downloads. `query.nComps` is the output's component count and
// `query.plane` the plane rendered, taken as RGBA or Alpha by nComps when left unset. The mask, when
// given, goes to the effect's mask input, which only a StagedImageEffect has. `layers` are uploaded
// into GpuRenderArgs::layerInputs. The test fails when the effect does not accept the query or does
// not render.
GpuRunResult runRenderGpu(GpuParityRuntime& runtime,
                          NativeEffectBase& effect,
                          const GpuQuery& query,
                          const std::vector<GpuParityImage>& inputs,
                          const GpuParityImage* mask,
                          const RectI& outputRect,
                          const GpuViewLayout& layout = GpuViewLayout(),
                          const std::vector<GpuParityLayerImage>& layers = std::vector<GpuParityLayerImage>());

#endif // NATRON_HAVE_GPU

// A frame rendered through the scheduler on the GPU and on the CPU. The pixels are RGBA over
// `window`, packed from the bottom row.
struct EndToEndResult {
    bool ok = false;

    // Set when no GPU is available; reportNoGpu() has then reported the skip and nothing is rendered.
    bool skipped = false;
    std::string error;

    RectI window;
    std::vector<float> gpu;
    std::vector<float> cpu;

    // The regions the GPU frame was placed in, and the nodes of each one's members.
    std::vector<FrameGraph::Region> regions;
    std::vector<std::vector<NodePtr>> regionNodes;

    // Tasks the GPU frame ran on the device, by node script name.
    std::map<std::string, int> gpuTasksPerNode;

    // Images the GPU frame's regions uploaded to the device and downloaded from it.
    int uploads = 0;
    int downloads = 0;

    // The forced context's pool peak (live plus pooled bytes) over this frame, the pool being new to it.
    unsigned long long poolPeakBytes = 0;
    // Why tasks of the GPU frame were moved back to the CPU, with how many.
    std::map<std::string, int> cpuFallbackReasons;

    // Per region, the nodes of the tasks outside it that its members read: each one rendered either on the CPU and
    // uploaded, or by another region.
    std::vector<std::vector<NodePtr>> regionExternalInputs;

    // How the scheduler ran the GPU frame's regions.
    int gpuRegionsRun = 0;
    int gpuRegionRetries = 0;
    int gpuStripHalvings = 0;
    int gpuStripPipelinesSerialized = 0;
    int gpuPipelinedRegions = 0;
    int evictions = 0;

    // Whether the forced context's pool poisoned what it handed out (GpuPoolPoisonScope).
    bool poolPoisoned = false;

    bool ranInRegion(const NodePtr& node) const;
};

// While one lives, renderEndToEnd() makes its forced context's buffer pool fill every buffer it hands out with a
// NaN (gpu::kGpuPoolPoisonBits), so a GPU frame that reads memory nothing wrote differs from the CPU one wherever
// it does, instead of only when a previous user happened to leave different values there. Scopes nest.
class GpuPoolPoisonScope {
public:
    GpuPoolPoisonScope();
    ~GpuPoolPoisonScope();
    GpuPoolPoisonScope(const GpuPoolPoisonScope&) = delete;
    GpuPoolPoisonScope& operator=(const GpuPoolPoisonScope&) = delete;
};

// For a GPU frame that differs from its CPU frame: where and how many pixels differ, the values at the first of
// them, how many of the GPU's are the pool's poison, which render is wrong against `reference` (an independent CPU
// render of the same case; pass an empty vector when there is none), and how the frame was placed and run: its
// regions, where each region's external inputs came from, strip and retry counts, uploads, downloads and CPU
// fallbacks. An intermittent mismatch cannot be rerun at will, so the report has to say it all.
std::string describeGpuMismatch(const EndToEndResult& result,
                                const std::vector<float>& reference,
                                const ParityTolerance& tolerance);

// Called once the forced GPU context is installed and before the GPU frame is planned, so a test can
// register kernels on its runtime (appPTR->getGpuContext()->runtime()). Returning false fails the run
// with `error`.
typedef std::function<bool(std::string* error)> GpuContextReady;

// Called once the GPU frame has rendered and before the CPU one, so a test can read the state the
// GPU frame alone left.
typedef std::function<void()> GpuFrameDone;

// Renders `root` over `window` at `time` twice. First as a frame of the render scheduler with a
// forced GPU context, with every node of `graph` whose effect accepts the task on the GPU, as
// regions, a run of raw-reading tasks all or nothing as a render places it. Then on the CPU under
// a GpuPlacementOffGuard. `window` is in the pixels of mipmapLevel.
EndToEndResult renderEndToEnd(const std::vector<NodePtr>& graph,
                              const NodePtr& root,
                              const RectI& window,
                              double time = 1.,
                              const GpuContextReady& onGpuContext = GpuContextReady(),
                              const GpuFrameDone& onGpuFrame = GpuFrameDone(),
                              unsigned mipmapLevel = 0);

#ifdef NATRON_HAVE_GPU
// A frame split into command buffers and aborted after some of them had finished.
struct AbortedFrameResult {
    bool skipped = false;
    std::string error;

    bool fired = false;
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    bool hasPlanes = false;
    double abortToEndMs = 0.;
    int batchesAfterAbort = 0;
    std::map<std::string, int> fallbacks;
    // The most work a command buffer of the frame held, which bounds what the device runs once the abort comes.
    std::uint64_t largestBatchWork = 0;

    // Pool bytes held, with the caches cleared, before the frame and once it has gone; set by renderAbortedFrame() only.
    unsigned long long liveBefore = 0;
    unsigned long long liveAfter = 0;
};

// What renderWithAbortMidSolve() saw of each of its three frames.
struct AbortedSolveResult {
    bool skipped = false;
    std::string error;

    // The clean frame in one command buffer per region part, and its pixels.
    std::vector<float> unsplit;

    // The frame split at every charge and aborted after `abortAfterBatches` command buffers.
    AbortedFrameResult aborted;

    // Pool bytes still held, with the caches cleared, once the clean frame has gone, then once the aborted frame and
    // the one after it have.
    unsigned long long liveAfterClean = 0;
    unsigned long long liveAfterAbort = 0;

    // The frame rendered after the abort without clearing the caches, split at every charge.
    std::vector<float> split;
    int splitBatches = 0;
    std::map<std::string, int> splitGpuTasksPerNode;
};

// Renders `root` over `window` on the GPU three times under a forced GPU context: clean and unsplit; split at every
// charge and aborted after abortAfterBatches command buffers have finished; and split again, reading whatever the aborted
// frame left in the caches.
AbortedSolveResult renderWithAbortMidSolve(const std::vector<NodePtr>& graph,
                                           const NodePtr& root,
                                           const RectI& window,
                                           double time,
                                           int abortAfterBatches);

// Renders `root` over `window` on the GPU once under a forced GPU context, split into command buffers of batchWork, and
// aborts it after abortAfterBatches of them have finished. Only those run on the device, so a large frame costs little.
AbortedFrameResult renderAbortedFrame(const std::vector<NodePtr>& graph,
                                      const NodePtr& root,
                                      const RectI& window,
                                      double time,
                                      std::uint64_t batchWork,
                                      int abortAfterBatches);

// Renders `root` over `window` on the GPU once under a forced GPU context, and aborts it once `trigger`, polled from
// another thread while the frame runs, first answers true: for an abort in host work the frame does before it
// submits anything, which renderAbortedFrame() cannot reach. Fills neither the batch counts nor the pool bytes.
AbortedFrameResult renderFrameAbortedWhen(const std::vector<NodePtr>& graph,
                                          const NodePtr& root,
                                          const RectI& window,
                                          double time,
                                          const std::function<bool()>& trigger);

// The command buffers a frame split at every charge ran beyond each context's last. Negative when there is no device or
// the frame failed; *error is empty only when there is no device.
int countBatchesOfFrame(const std::vector<NodePtr>& graph,
                        const NodePtr& root,
                        const RectI& window,
                        double time,
                        std::string* error);
#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_NATIVEGPUPARITY_H
