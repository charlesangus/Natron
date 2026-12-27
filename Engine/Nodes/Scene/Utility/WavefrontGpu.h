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
#include "Engine/Nodes/Scene/Utility/WavefrontPhase.h"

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
    // pipelines, when given, keeps Raster mode's graphics pipelines from frame to frame, and the compute kernels for
    // every executor, tracer and film made with it, so that only the first of them on a device compiles them;
    // without it each pass builds its own graphics pipelines and each executor its own kernels. It must be for the
    // registry's device and outlive the executor. phase, when given, is told what the executor's making and frames
    // are doing, and must outlive it.
    WavefrontGpu(gpu::GpuKernelRegistry& registry,
                 gpu::GpuBufferPool& pool,
                 const std::shared_ptr<void>& runtimeHold = std::shared_ptr<void>(),
                 gpu::GpuPipelineCache* pipelines = nullptr,
                 WavefrontPhase* phase = nullptr);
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

    // The device bytes a ray of a batch of frame takes in the film's AOVs and deep bins, which sizes the batches of a
    // frame that does not fit the device's memory at once.
    std::uint64_t batchBytesPerRay(const WavefrontFrame& frame,
                                   const WavefrontFilm& film) const;

    // The times since the executor was made that it checked the scene, its tables and its tracer before drawing:
    // once a render(), and once for all the passes of a renderPasses().
    std::size_t framesPrepared() const;

    // Makes renderPasses() call render() for each pass, as an executor without its own renderPasses() does, so
    // that tests compare the two.
    void renderPassesOneByOne(bool on);

    // Shades Project3D plates as one constant colour rather than reading them, so that a bench tells the shading's
    // maths from its memory traffic. The executor starts with it on when NATRON_UTILITY_CONSTANT_PROJECT3D is 1.
    void setConstantProject3D(bool on);
    bool constantProject3D() const;

    // Shades each pass of a Raster frame that only its camera hits decide, drawn to a film on the device with no AOV
    // the host takes, straight from its visibility buffer into the film, rather than through the batch's hits and
    // colours. On unless NATRON_UTILITY_UNFUSED_RASTER is 1 when the executor is made, so that a bench or a test
    // compares the two.
    void setFusedRasterShading(bool on);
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

private:
    // render()'s work up to its first batch: the scene, its tables, the tracer and the frame's uploads.
    bool prepareFrame(const UtilityScene::Snapshot& snapshot,
                      const WavefrontFrame& frame,
                      const WavefrontFilm& film,
                      const std::atomic<bool>& stop,
                      int threads);

    // render()'s work from its first batch on: one pass of the frame prepareFrame() was given, or several in pass
    // order drawn and shaded together, which only a pass shaded straight into the film allows.
    bool recordPass(std::span<const WavefrontFrame> frames,
                    WavefrontFilm& film,
                    const std::atomic<bool>& stop);

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_WavefrontGpu_h
