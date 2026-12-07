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

#ifndef Engine_Nodes_Scene_Utility_WavefrontGpu_h
#define Engine_Nodes_Scene_Utility_WavefrontGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

namespace gpu {
class GpuBufferPool;
class GpuDevice;
struct GpuDeviceInfo;
class GpuKernelRegistry;
class GpuPipelineCache;
class GpuRuntime;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief The GPU the utility renderer may use: the application's runtime. runtime is null when there is
 * none, and unavailable then says why, or when stopped is set, because cancel was set while the
 * application's GPU was still starting. hold keeps the application from recreating the runtime under
 * whoever keeps it.
 **/
struct UtilityGpu {
    gpu::GpuRuntime* runtime = nullptr;
    std::shared_ptr<void> hold;
    std::string unavailable;
    bool stopped = false;
};

// Waits a while for the application's GPU to finish starting, returning as soon as cancel, when given, is set.
UtilityGpu acquireUtilityGpu(const std::atomic<bool>* cancel = nullptr);

// The memory the application's GPU pool may use; 0 while there is no usable GPU. Never waits for it.
std::uint64_t utilityGpuBudget();

#ifdef NATRON_HAVE_GPU

// What WavefrontGpu::useAnalyticRaster()'s lists drew since the executor was made: the frames drawn from them, the
// frames that asked for them and were drawn pass by pass instead, the tiles of their lists, the tiles whose lists
// ran out of slots or held a triangle reaching the near plane, and the tiles drawn pass by pass for either reason.
// Of the frames drawn pass by pass, framesUnbinned are those whose passes the lists cannot draw, not one camera's
// at the bins' times, framesOverBudget those whose lists did not fit the free memory or one binding, and
// framesOverVertices those drawing more hull vertices than one draw takes. shadedPasses counts the passes of the
// frames drawn from lists that shaded anything, skippedPasses those that did not, as their pixels' fewer samples
// were all shaded by then. jitters and tileSide are those of the last frame drawn from lists: how many rays each
// pixel's bins share, and the side of its tiles in pixels; so are its shading, after Coarse at no more bins than
// Coarse takes became EveryBin, its slots per pixel, and its buckets.
struct WavefrontAnalyticStats {
    std::size_t frames = 0;
    std::size_t framesFallenBack = 0;
    std::size_t framesUnbinned = 0;
    std::size_t framesOverBudget = 0;
    std::size_t framesOverVertices = 0;
    std::size_t tiles = 0;
    std::size_t overflowTiles = 0;
    std::size_t nearPlaneTiles = 0;
    std::size_t fallbackTiles = 0;
    std::size_t shadedPasses = 0;
    std::size_t skippedPasses = 0;
    std::uint32_t jitters = 0;
    std::uint32_t tileSide = 0;
    WavefrontAnalyticShading shading = WavefrontAnalyticShading::EveryBin;
    std::uint32_t slotCount = 0;
    std::uint32_t buckets = 0;
};

const std::uint32_t kWavefrontAnalyticCoarseBins = 16;

// Since the executor was made: the frames drawn from approximate steps, their real steps, the steps spread along their
// motion, and the frames given steps that were drawn pass by pass instead.
struct WavefrontApproximateStats {
    std::size_t frames = 0;
    std::size_t steps = 0;
    std::size_t fills = 0;
    std::size_t fallbacks = 0;
};

// Reads NATRON_UTILITY_ANALYTIC_RASTER's form, <slots>[,<variant>[,<buckets>]], the variant one of a to e for
// EveryBin to Coarse and buckets 8 when not given. False, leaving the outputs alone, for anything else.
bool wavefrontParseAnalyticRaster(const char* text,
                                  std::uint32_t& slotCount,
                                  WavefrontAnalyticShading& shading,
                                  std::uint32_t& buckets);

// NATRON_UTILITY_ANALYTIC_TILE's and NATRON_UTILITY_ANALYTIC_JITTERS' form: a whole number and nothing else, which
// sets value, clamped to the largest it holds. False, leaving value, for any other text.
bool wavefrontParseWholeNumber(const char* text,
                               std::uint32_t& value);

/**
 * @brief Draws frames on the device with the SPIR-V builds of the kernels WavefrontCpu runs on the CPU,
 * tracing with a GpuTracer. Each batch of whole rows, of about a quarter of a million pixels so that a
 * stop is seen within one batch on a slow device, is one record context: ray generation, intersection
 * and shading back to back, then one submission. Rays, hit surfaces and the shading tables stay on the
 * device; only the AOVs the film binds on the host, and the hit ids that tell its misses, are read back.
 *
 * Before its first frame the executor has the driver compile every kernel it dispatches, without the time
 * limit the frame's submissions have; a render stopped meanwhile returns at once and the next one waits for
 * the rest. Destroying the executor does not wait for the kernel being compiled; the GpuContext going away
 * does, for a while, and leaves its runtime alive if the compilation still runs.
 *
 * A device failure never throws: render() returns false and status() says why. The pool must outlive
 * the executor, and the registry and its device must outlive the executor and its warm-up, which
 * waitForWarmUps() waits for; a GpuContext waits for it itself.
 **/
class WavefrontGpu : public WavefrontExecutor {
public:
    // runtimeHold, when given, is kept by the device films the executor leaves in the render buffers. Creates every
    // pipeline, which the driver compiles in the call, so it can take seconds and has no stop of its own.
    // pipelines, when given, keeps Raster mode's graphics pipelines from frame to frame; without it each pass
    // builds its own. It must outlive the executor.
    WavefrontGpu(gpu::GpuKernelRegistry& registry,
                 gpu::GpuBufferPool& pool,
                 const std::shared_ptr<void>& runtimeHold = std::shared_ptr<void>(),
                 gpu::GpuPipelineCache* pipelines = nullptr);
    virtual ~WavefrontGpu();

    // Waits up to timeout for the warm-ups of executors gone before them to end on device; false if some still run.
    static bool waitForWarmUps(const gpu::GpuDevice& device,
                               std::chrono::milliseconds timeout);

    // Empty when the device can render, else the Vulkan extensions and features it lacks.
    static std::string missingSupport(const gpu::GpuRuntime& runtime);

    // Returns false when stop ended it early or the device failed, as status() tells.
    virtual bool render(const UtilityScene::Snapshot& snapshot,
                        const WavefrontFrame& frame,
                        WavefrontFilm& film,
                        const std::atomic<bool>& stop,
                        int threads) OVERRIDE;

    // Checks the scene, uploads its tables and updates its tracer once, from the first pass's frame, then records
    // every pass the way render() records one.
    virtual bool renderPasses(const UtilityScene::Snapshot& snapshot,
                              const WavefrontFrame& frame,
                              const WavefrontPasses& passes,
                              WavefrontFilm& film,
                              const std::atomic<bool>& stop,
                              int threads) OVERRIDE;

    // Waits for the passes render() left running; false when stop ended the wait or the device failed.
    virtual bool finishPasses(const std::atomic<bool>& stop) OVERRIDE;

    // Why the last render() returned false, or the reason the executor cannot run at all.
    Tracer::Outcome status() const;

    // Whether the last render() failed while the tracer built the scene on the device, as opposed to
    // while it drew the frame; only then is the scene, not one frame, what the device cannot hold.
    bool sceneFailed() const;

    bool deviceLost() const;

    std::string deviceName() const;

    // Empty when the device can draw frames in Raster mode, else what it lacks.
    static std::string missingRasterSupport(const gpu::GpuDeviceInfo& info);

    // The same for this executor's device, or why its Raster mode kernel could not be made.
    std::string missingRasterSupport() const;

    // Lowers the widest and tallest tile a raster pass draws in one visibility buffer, so that tests split small
    // frames. Never raises it past the device's image limit; 0 removes the limit.
    void limitRasterTile(std::uint32_t texels);

    // Makes a Raster frame whose camera hits alone decide its pixels resolve its cutouts and shade its lights and
    // bounces anyway, as any other frame does, so that tests compare the two.
    void alwaysTraceRasterFrames(bool on);

    // Makes Raster frames draw their visibility buffers in submissions of their own, as on a device whose graphics
    // and compute queues differ, even where one queue does both, so that tests compare the two.
    void drawVisibilityApartForTesting(bool on);

    // Whether Raster frames draw their visibility buffers in the submissions of the work that reads them.
    bool drawsVisibilityInComputeSubmissions() const;

    // Takes every pass left running to have kept the device busy `nsPerWork` nanoseconds per kernel thread instead
    // of reading its timestamps, so that tests decide how passes batch whatever else loads the device. 0 goes
    // back to timing them.
    void fixPassTimeForTesting(double nsPerWork);

    // The device time per kernel thread learned, or fixed, for the passes of Raster frames, or of Ray frames;
    // 0 before any was timed.
    double passTimeForTesting(bool raster) const;

    // Whether the last render() drew a Raster frame from its camera hits alone: every surface unlit, or nothing
    // lighting it and no bounce, so that no structure was built, no ray traced, and its cutouts were left undrawn
    // by the visibility pass.
    bool drewUntraced() const;

    // The compute and graphics queue submissions the last render() drew its pass in, the uploads of the scene and
    // of the frame's settings aside.
    std::size_t submissions() const;

    // What the executor's tracer has built and refit since it was made.
    Tracer::Stats tracerStats() const;

    // The shading tables, the texels and their addresses aside, uploaded since the executor was made.
    std::size_t shadeTablesUploaded() const;
    // The scenes since the executor was made whose shading tables were all as before, so that none went up.
    std::size_t shadeTableSetsKept() const;
    // The bytes of texels copied from the host since the executor was made; the device builds the mips.
    std::uint64_t texelBytesUploaded() const;
    // For tests: the texel table on the device, mips included, as the last frame drew it; false with no table
    // or when it cannot be read back. Call it with no frame drawing.
    bool texelsForTesting(std::vector<unsigned char>* texels) const;
    // The batches since the executor was made recorded into the submission of the batches before them.
    std::size_t batchesJoined() const;

    // The times since the executor was made that it checked the scene, its tables and its tracer before drawing:
    // once a render(), and once for all the passes of a renderPasses().
    std::size_t framesPrepared() const;

    // Makes renderPasses() call render() for each pass, as an executor without its own renderPasses() does, so
    // that tests compare the two.
    void renderPassesOneByOne(bool on);

    // Draws the passes of a motion-blurred Raster frame from lists of up to slotCount triangles per pixel, made by
    // one draw over the whole shutter, rather than from a visibility buffer drawn per pass; 0 draws every pass.
    // A tile whose lists ran short, or a frame the lists cannot draw, is drawn pass by pass. The executor starts
    // with the value of NATRON_UTILITY_ANALYTIC_RASTER, read by wavefrontParseAnalyticRaster(), 0 slots when it is
    // unset or not of that form. shading is how the lists' pixels are shaded, buckets used by Buckets only. Each of
    // the three, once given here or by its variable, overrides what frames ask for in WavefrontFrame::analyticRaster.
    void useAnalyticRaster(std::uint32_t slotCount,
                           WavefrontAnalyticShading shading = WavefrontAnalyticShading::EveryBin,
                           std::uint32_t buckets = 8);

    // Caps the side of the analytic lists' tiles in pixels below what memory and the device allow, so that a list
    // running short sends only its own tile pass by pass; 0 leaves the tiles as large as allowed. The executor
    // starts with the value of NATRON_UTILITY_ANALYTIC_TILE, 0 when it is unset or not a whole number.
    void setAnalyticTileSide(std::uint32_t pixels);
    std::uint32_t analyticTileSide() const;

    // How many rays through each pixel the analytic lists' bins share, ray j the jitter of the frame's pass j and the
    // bin of pass p taking ray p % jitters; never more than the bins, and fewer when the statics for that many do
    // not fit the free memory. 0 takes one for each bin, every bin then seeing what its pass alone would. The executor starts with the value of NATRON_UTILITY_ANALYTIC_JITTERS, 0 when it is unset
    // or not a whole number.
    void setAnalyticJitters(std::uint32_t jitters);
    std::uint32_t analyticJitters() const;

    // Shades Project3D plates as one constant colour rather than reading them, so that a bench tells the shading's
    // maths from its memory traffic. The executor starts with it on when NATRON_UTILITY_CONSTANT_PROJECT3D is 1.
    void setConstantProject3D(bool on);
    bool constantProject3D() const;

    // Shades each pass of a Raster frame that only its camera hits decide, drawn to a film on the device with no AOV
    // the host takes, straight from its visibility buffer into the film, rather than through the batch's hits and
    // colours. On unless NATRON_UTILITY_UNFUSED_RASTER is 1 when the executor is made, so that a bench or a test
    // compares the two.
    void setFusedRasterShading(bool on);
    bool fusedRasterShading() const;
    // The batches since the executor was made shaded straight into the film.
    std::size_t fusedRasterBatches() const;

    // Lowers the most passes of a Raster frame shaded straight into the film that one batch draws and shades
    // together, so that tests compare them with one at a time; 0 removes the limit, below the kernel's own.
    void limitRasterLayers(std::uint32_t passes);
    // Caps the device memory the passes drawn together may take, as if that were all the budget left, so that a
    // test sees them fall back to one at a time; 0 lifts the cap.
    void setRasterLayerBudgetForTests(std::uint64_t bytes);
    // Caps the work, in kernel threads, any one submission is given, as if the device had been timed that slow, so
    // that a test sees fewer passes drawn together; 0 lifts the cap.
    void setSubmitWorkForTests(std::uint64_t work);
    // The most passes one batch of the last renderPasses() drew and shaded together.
    std::uint32_t rasterLayersDrawn() const;

    WavefrontAnalyticStats analyticRasterStats() const;
    WavefrontApproximateStats approximateRasterStats() const;

    // Caps the device memory a frame's approximate steps may take, as if that were all the budget left; 0 lifts the
    // cap. Lets a test send a frame back to its passes.
    void setApproximateBudgetForTests(std::uint64_t bytes);

private:
    // render()'s work up to its first batch: the scene, its tables, the tracer and the frame's uploads.
    bool prepareFrame(const UtilityScene::Snapshot& snapshot,
                      const WavefrontFrame& frame,
                      const std::atomic<bool>& stop,
                      int threads);

    // render()'s work from its first batch on: one pass of the frame prepareFrame() was given, or several in pass
    // order drawn and shaded together, which only a pass shaded straight into the film allows.
    bool recordPass(std::span<const WavefrontFrame> frames,
                    WavefrontFilm& film,
                    const std::atomic<bool>& stop);

    // Draws the frame from passes' approximate steps. False with fellBack set, and nothing drawn, when it cannot,
    // for renderPasses() to draw every pass; false without it when the frame was stopped or failed.
    bool renderApproximate(const UtilityScene::Snapshot& snapshot,
                           const WavefrontFrame& frame,
                           const WavefrontPasses& passes,
                           WavefrontFilm& film,
                           const std::atomic<bool>& stop,
                           int threads,
                           bool& fellBack);

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_WavefrontGpu_h
