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

#include "WavefrontGpu.h"

#include <atomic>
#include <cctype>
#include <chrono>

#include "Engine/AppManager.h"
#include "Engine/GpuContext.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuPipelineCache.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuTexture.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityGpuLimits.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/WavefrontAnalytic.h"

#include "utility_approximate_blur_spirv.h"
#include "utility_approximate_velocity_spirv.h"
#include "utility_raster_hits_spirv.h"
#include "utility_raster_shade_accumulate_spirv.h"
#include "utility_raygen_spirv.h"
#include "utility_raygen_uv_spirv.h"
#include "utility_resolve_hits_spirv.h"
#include "utility_shade_lights_spirv.h"
#include "utility_shade_surface_spirv.h"
#include "utility_texture_mip_spirv.h"

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_ENTER

namespace {
// The application's GPU starts on a thread of its own at launch; a frame asked for that early waits for it,
// looking at its cancel flag every kGpuInitPoll.
const std::chrono::milliseconds kGpuInitWait(10000);
const std::chrono::milliseconds kGpuInitPoll(20);
} // anon namespace

UtilityGpu
acquireUtilityGpu(const std::atomic<bool>* cancel)
{
    UtilityGpu result;

#ifdef NATRON_HAVE_GPU
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;

    if (!context) {
        result.unavailable = "GPU compute is turned off in the preferences";

        return result;
    }
    for (std::chrono::milliseconds waited(0); context->isInitializing() && waited < kGpuInitWait; waited += kGpuInitPoll) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.unavailable = "the frame was stopped while the GPU was starting";
            result.stopped = true;

            return result;
        }
        (void)context->waitForInit(kGpuInitPoll);
    }
    if (!context->recoverIfLost() || !context->isAvailable()) {
        const std::string reason = context->unavailableReason();

        result.unavailable = !reason.empty() ? reason
            : context->isInitializing()      ? std::string("the GPU was still starting after ") + std::to_string(kGpuInitWait.count() / 1000) + " s"
                                             : std::string("no usable Vulkan device is available");

        return result;
    }
    result.hold = context->holdRuntime();
    result.runtime = context->runtime();
    if (!result.hold || !result.runtime || result.runtime->isLost()) {
        result = UtilityGpu();
        result.unavailable = "the Vulkan device was lost";
    }
#else
    result.unavailable = "Natron was built without the Vulkan backend";
#endif

    return result;
}

std::uint64_t
utilityGpuBudget()
{
#ifdef NATRON_HAVE_GPU
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;

    if (!context || context->isInitializing()) {
        return 0;
    }

    const std::shared_ptr<void> hold = context->holdRuntime();
    gpu::GpuRuntime* runtime = hold ? context->runtime() : nullptr;

    return (runtime && !runtime->isLost()) ? runtime->pool().budget() : 0;
#else
    return 0;
#endif
}

#ifdef NATRON_HAVE_GPU

namespace {
static_assert(sizeof(KernelRayGenParams) == utility_raygen_push_bytes && sizeof(KernelRayGenParams) == utility_raygen_uv_push_bytes);
static_assert(utility_raygen_uv_storage_buffers == 5);
static_assert(sizeof(KernelShadeParams) == utility_shade_surface_push_bytes);
static_assert(sizeof(KernelShadeLightsParams) == utility_shade_lights_push_bytes);
static_assert(sizeof(KernelResolveParams) == utility_resolve_hits_push_bytes);
static_assert(utility_raygen_storage_buffers == 3 && utility_shade_surface_storage_buffers == 24 && utility_shade_lights_storage_buffers == 5);
static_assert(utility_resolve_hits_storage_buffers == 15);
static_assert(sizeof(KernelRasterHitsParams) == utility_raster_hits_push_bytes && utility_raster_hits_storage_buffers == 5);
static_assert(sizeof(KernelRasterShadeParams) == utility_raster_shade_accumulate_push_bytes && utility_raster_shade_accumulate_storage_buffers == 11);
static_assert(sizeof(KernelApproximateVelocityParams) == utility_approximate_velocity_push_bytes && utility_approximate_velocity_storage_buffers == 3);
static_assert(sizeof(KernelApproximateBlurParams) == utility_approximate_blur_push_bytes && utility_approximate_blur_storage_buffers == 7);
static_assert(sizeof(KernelPathState) == 32);
static_assert(sizeof(KernelLightRecord) == 144);
static_assert(sizeof(KernelGeometryRecord) == 80);
static_assert(sizeof(KernelMaterialRecord) == 144 && sizeof(KernelTextureBinding) == 112 && sizeof(KernelProjectionRecord) == 256);

const std::size_t kRayArrays = kUtilityRayArrays;
const std::size_t kHitArrays = kUtilityHitArrays;

// The fewest rays a batch takes while the device's speed is unknown, short enough on an integrated GPU or
// lavapipe that the device is not kept busy for long by work a stop has made useless.
const std::uint64_t kMinBatchRays = std::min<std::uint64_t>(kUtilityMaxDispatchRays, std::uint64_t(1) << 18);
// Lights sampled per shading pass. A full batch of rays then needs a few tens of megabytes of shadow
// rays per light, and more lights take more passes over the same hits rather than more memory.
const std::uint32_t kLightBatch = 4;
// The work, in kernel threads, one submission records beyond its first dispatch until the executor has timed
// its device: a stop that lands while the device runs it returns at once, but leaves the device busy with it.
// A batch of kMinBatchRays with one light batch and no holes takes one submission.
const std::uint64_t kMaxSubmitWork = 8 * kMinBatchRays;
// The most a submission's work is allowed to grow to on a fast device, which bounds the submissions that a
// scene far costlier per thread than the one the device was timed on makes.
const std::uint64_t kMaxLearnedSubmitWork = std::uint64_t(1) << 32;
// How long a submission is meant to keep the device busy, as the work it holds is learned. A frame that fits
// this goes in one submission; one that does not is split, so that the device leaves a stopped frame soon.
const std::uint64_t kSubmitTargetNs = 50'000'000ull;
// The same for an interactive frame, whose first pass is waited for and whose stop must take hold within a frame
// of the display. The device runs at most about this much of a frame's passes ahead of the host as well.
const std::uint64_t kInteractiveSubmitTargetNs = 16'000'000ull;
// The batches one submission takes at most, however fast the device was timed: batches of one shape share their
// scratch buffers, so this bounds only the device time a stop waits for when the timing was wrong.
const std::size_t kMaxBatchesPerSubmission = 16;
// The same for batches that cannot share them, each holding its own until the submission is done.
const std::size_t kMaxUnsharedBatchesPerSubmission = 3;
// How long a wait for a pass left running sleeps between looks at the stop flag.
const std::uint64_t kPassWaitSliceNs = 2'000'000ull;
// The timestamp pairs an executor cycles through, far more than it has submissions in flight.
const std::uint32_t kTimestampPairs = 512;
const std::uint32_t kNoTimestamp = ~0u;
// The threads one ray of a batch costs at most in its largest dispatches, the camera rays and their hits
// then a full light batch of shadow rays, so that a batch's first submission stays near the learned work.
const std::uint64_t kWorkPerBatchRay = 2 + kLightBatch;
// As long as the compute submissions may take: a visibility pass draws the whole scene once per tile.
const std::uint64_t kRasterSubmitTimeoutNs = 30'000'000'000ull;
const std::uint64_t kSubmitTimeoutNs = 30'000'000'000ull;

// Vulkan has no zero-sized buffer, and a scene without colours or triangles still binds all of them.
const VkDeviceSize kMinTableBytes = 16;
// The texels, and any other table past this size, go up in submissions of at most this many bytes, the stop flag
// looked at between them, as a scene's textures and meshes can run to gigabytes.
const std::size_t kUploadChunkBytes = std::size_t(64) << 20;

Tracer::Status
classify(const gpu::GpuStatus& status,
         const gpu::GpuDevice& device)
{
    return classifyUtilityGpuStatus(status, device);
}

gpu::GpuKernelDesc
rayGenDesc()
{
    return gpu::GpuKernelDesc {
        utility_raygen_spirv, utility_raygen_spirv_words, utility_raygen_entry, utility_raygen_storage_buffers, utility_raygen_push_bytes, { utility_raygen_group_size[0], utility_raygen_group_size[1], utility_raygen_group_size[2] }
    };
}

gpu::GpuKernelDesc
rayGenUvDesc()
{
    return gpu::GpuKernelDesc {
        utility_raygen_uv_spirv, utility_raygen_uv_spirv_words, utility_raygen_uv_entry, utility_raygen_uv_storage_buffers, utility_raygen_uv_push_bytes, { utility_raygen_uv_group_size[0], utility_raygen_uv_group_size[1], utility_raygen_uv_group_size[2] }
    };
}

gpu::GpuKernelDesc
shadeSurfaceDesc()
{
    return gpu::GpuKernelDesc {
        utility_shade_surface_spirv, utility_shade_surface_spirv_words, utility_shade_surface_entry, utility_shade_surface_storage_buffers, utility_shade_surface_push_bytes, { utility_shade_surface_group_size[0], utility_shade_surface_group_size[1], utility_shade_surface_group_size[2] }
    };
}

gpu::GpuKernelDesc
shadeLightsDesc()
{
    return gpu::GpuKernelDesc {
        utility_shade_lights_spirv, utility_shade_lights_spirv_words, utility_shade_lights_entry, utility_shade_lights_storage_buffers, utility_shade_lights_push_bytes, { utility_shade_lights_group_size[0], utility_shade_lights_group_size[1], utility_shade_lights_group_size[2] }
    };
}

gpu::GpuKernelDesc
rasterHitsDesc()
{
    return gpu::GpuKernelDesc {
        utility_raster_hits_spirv, utility_raster_hits_spirv_words, utility_raster_hits_entry, utility_raster_hits_storage_buffers, utility_raster_hits_push_bytes, { utility_raster_hits_group_size[0], utility_raster_hits_group_size[1], utility_raster_hits_group_size[2] }
    };
}

gpu::GpuKernelDesc
approximateVelocityDesc()
{
    return gpu::GpuKernelDesc {
        utility_approximate_velocity_spirv, utility_approximate_velocity_spirv_words, utility_approximate_velocity_entry, utility_approximate_velocity_storage_buffers, utility_approximate_velocity_push_bytes, { utility_approximate_velocity_group_size[0], utility_approximate_velocity_group_size[1], utility_approximate_velocity_group_size[2] }
    };
}

gpu::GpuKernelDesc
approximateBlurDesc()
{
    return gpu::GpuKernelDesc {
        utility_approximate_blur_spirv, utility_approximate_blur_spirv_words, utility_approximate_blur_entry, utility_approximate_blur_storage_buffers, utility_approximate_blur_push_bytes, { utility_approximate_blur_group_size[0], utility_approximate_blur_group_size[1], utility_approximate_blur_group_size[2] }
    };
}

gpu::GpuKernelDesc
rasterShadeAccumulateDesc()
{
    return gpu::GpuKernelDesc {
        utility_raster_shade_accumulate_spirv, utility_raster_shade_accumulate_spirv_words, utility_raster_shade_accumulate_entry, utility_raster_shade_accumulate_storage_buffers, utility_raster_shade_accumulate_push_bytes, { utility_raster_shade_accumulate_group_size[0], utility_raster_shade_accumulate_group_size[1], utility_raster_shade_accumulate_group_size[2] }
    };
}

gpu::GpuKernelDesc
textureMipDesc()
{
    return gpu::GpuKernelDesc {
        utility_texture_mip_spirv, utility_texture_mip_spirv_words, utility_texture_mip_entry, utility_texture_mip_storage_buffers, utility_texture_mip_push_bytes, { utility_texture_mip_group_size[0], utility_texture_mip_group_size[1], utility_texture_mip_group_size[2] }
    };
}

// TextureMipParams in TextureMip.slang mirrors this.
struct KernelTextureMipParams {
    std::uint32_t texels[2];
    std::uint32_t sourceOffset;
    std::uint32_t destinationOffset;
    std::uint32_t sourceWidth;
    std::uint32_t sourceHeight;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t floatTexels;
};
static_assert(sizeof(KernelTextureMipParams) == 36, "TextureMipParams is 36 bytes");

// The rows of the row-vector matrix that takes OpenGL's clip space, which the frame's projection maps into, to
// Vulkan's over one tile of the window: depth from 0 to w rather than from -w to w, and x and y stretched so that
// the tile's pixels fill the attachment. Vulkan puts -1 in y at the attachment's first row, which is then the
// tile's bottom row, as the batch's arrays are ordered.
PXR_NS::GfMatrix4d
tileClip(const WavefrontRect& window,
         int tileX,
         int tileY,
         int tileWidth,
         int tileHeight)
{
    const double scaleX = static_cast<double>(window.width) / tileWidth;
    const double scaleY = static_cast<double>(window.height) / tileHeight;
    const double centreX = (2. * tileX + tileWidth) / window.width - 1.;
    const double centreY = (2. * tileY + tileHeight) / window.height - 1.;

    return PXR_NS::GfMatrix4d(scaleX, 0., 0., 0.,
                              0., scaleY, 0., 0.,
                              0., 0., 0.5, 0.,
                              -centreX * scaleX, -centreY * scaleY, 0.5, 1.);
}

void
storeAddress(VkDeviceAddress address,
             std::uint32_t& low,
             std::uint32_t& high)
{
    low = static_cast<std::uint32_t>(address & 0xffffffffull);
    high = static_cast<std::uint32_t>(address >> 32);
}

gpu::GpuKernelDesc
resolveHitsDesc()
{
    return gpu::GpuKernelDesc {
        utility_resolve_hits_spirv, utility_resolve_hits_spirv_words, utility_resolve_hits_entry, utility_resolve_hits_storage_buffers, utility_resolve_hits_push_bytes, { utility_resolve_hits_group_size[0], utility_resolve_hits_group_size[1], utility_resolve_hits_group_size[2] }
    };
}

// The host-visible copies of what a batch's film reads, kept from frame to frame and grown when a batch
// outgrows them. Only the arrays the film reads exist.
struct BatchReadback {
    std::size_t capacity = 0;
    WavefrontAovs aovs;
    gpu::GpuBuffer hitGeometry;
    gpu::GpuBuffer weight;
    // Indexed by utilityAovIndex(), but for the light groups, whose planes lightGroups holds one after another.
    std::array<gpu::GpuBuffer, kUtilityAovCount> planes;
    gpu::GpuBuffer lightGroups;
};

constexpr std::size_t kShadeTableCount = 18;

struct ShadeTableBuffers {
    std::uint64_t version = 0;
    bool valid = false;
    gpu::GpuBufferHandle geometries;
    gpu::GpuBufferHandle colors;
    gpu::GpuBufferHandle triangles;
    gpu::GpuBufferHandle instanceIds;
    gpu::GpuBufferHandle materials;
    gpu::GpuBufferHandle textureBindings;
    gpu::GpuBufferHandle images;
    gpu::GpuBufferHandle projections;
    gpu::GpuBufferHandle points;
    gpu::GpuBufferHandle instanceTransforms;
    gpu::GpuBufferHandle sts;
    gpu::GpuBufferHandle normals;
    gpu::GpuBufferHandle lights;
    gpu::GpuBufferHandle lightData;
    gpu::GpuBufferHandle linkMasks;
    gpu::GpuBufferHandle instanceMotion;
    gpu::GpuBufferHandle motionRows;
    gpu::GpuBufferHandle primvars;
    // The device addresses of the tables at the KernelTableSlot slots, which ShadeSurface and ResolveHits
    // read through them rather than through bindings the storage buffer range would bound.
    gpu::GpuBufferHandle addresses;
    // Uploaded only when the images change, not with the rest.
    std::uint64_t texelVersion = 0;
    gpu::GpuBufferHandle texels;
    // What each of the other tables held, in the order uploadTables() puts them, so one that did not change is
    // kept rather than uploaded again.
    std::array<std::uint64_t, kShadeTableCount> keys {};
};

std::uint64_t
contentKey(const void* data,
           std::size_t bytes)
{
    std::uint64_t key = 0x9E3779B97F4A7C15ULL ^ bytes;
    const unsigned char* at = static_cast<const unsigned char*>(data);
    const auto mix = [&key](std::uint64_t word) {
        key = (key ^ word) * 0xFF51AFD7ED558CCDULL;
        key ^= key >> 32;
    };

    for (std::size_t i = 0; i + sizeof(std::uint64_t) <= bytes; i += sizeof(std::uint64_t)) {
        std::uint64_t word;

        std::memcpy(&word, at + i, sizeof(word));
        mix(word);
    }

    const std::size_t tail = bytes % sizeof(std::uint64_t);

    if (tail) {
        std::uint64_t word = 0;

        std::memcpy(&word, at + (bytes - tail), tail);
        mix(word);
    }

    return key;
}

bool
sameAovs(const WavefrontAovs& a,
         const WavefrontAovs& b)
{
    return a.mask == b.mask && a.lightGroups == b.lightGroups;
}

// How often a render waiting for the kernels to compile looks at its stop flag.
const std::chrono::milliseconds kWarmUpPoll(20);

struct WarmUp {
    std::mutex mutex;
    std::condition_variable cond;
    bool finished = false;
    gpu::GpuStatus status;
    // Set when the executor goes away, so that the kernels not yet compiled are skipped.
    std::atomic<bool> abandon { false };
};

/**
 * @brief Runs one group of each kernel, one submission each, so that the driver has compiled every pipeline
 * before a frame's batches run under submitAndWait()'s time limit: a software device compiles a pipeline at its
 * first dispatch, which on a loaded machine has taken longer than that limit. Every Utility kernel returns at
 * once for a thread past the count its zeroed push constants give, so the dispatches touch no buffer. Runs on
 * a thread of its own because a record context must be destroyed on the thread that made it, and a render
 * stopped meanwhile must not wait for it.
 **/
void
warmKernels(gpu::GpuKernelRegistry& registry,
            const std::vector<std::shared_ptr<gpu::GpuKernel>>& kernels,
            const std::shared_ptr<WarmUp>& state)
{
    gpu::GpuBuffer dummy;
    gpu::GpuStatus status = gpu::GpuBuffer::createDeviceLocal(registry.device(), kMinTableBytes, gpu::kGpuBufferDefaultUsage, dummy);

    for (const std::shared_ptr<gpu::GpuKernel>& kernel : kernels) {
        if (!status || state->abandon.load(std::memory_order_relaxed)) {
            break;
        }

        std::unique_ptr<gpu::GpuRecordContext> ctx;

        status = gpu::GpuRecordContext::create(registry, ctx);
        if (!status) {
            break;
        }

        std::vector<gpu::GpuBinding> bindings;

        for (const gpu::GpuKernelBinding& binding : kernel->bindings()) {
            bindings.push_back(gpu::GpuBinding::storage(binding.binding, dummy));
        }

        const std::vector<std::byte> push(kernel->desc().pushConstantBytes, std::byte(0));

        status = ctx->dispatchBindings(kernel, bindings, push, { 1, 1, 1 });
        if (status) {
            // The work is one empty group per kernel, so only the compilation can make it long, never a hang.
            status = ctx->submitAndWait(std::numeric_limits<std::uint64_t>::max());
        }
    }
    {
        const std::lock_guard<std::mutex> l(state->mutex);

        state->status = status;
        state->finished = true;
    }
    state->cond.notify_all();
}

// How long a GPU context going away waits for the warm-ups still compiling on its device.
const std::chrono::seconds kWarmUpTeardownWait(2);

// The warm-up threads still running, by device. Never destroyed, as a detached thread may end during
// static destruction.
struct WarmUpThreads {
    std::mutex mutex;
    std::condition_variable ended;
    std::map<const gpu::GpuDevice*, int> running;
};

WarmUpThreads&
warmUpThreads()
{
    static WarmUpThreads* threads = new WarmUpThreads;

    return *threads;
}

/**
 * @brief The warm-up thread: the executor detaches it when it goes first, so the thread keeps the kernels and
 * the runtime hold itself, and lets go of them before it counts itself out, after which the device may go.
 **/
void
runWarmUp(gpu::GpuKernelRegistry* registry,
          std::vector<std::shared_ptr<gpu::GpuKernel>> kernels,
          std::shared_ptr<WarmUp> state,
          std::shared_ptr<void> runtimeHold)
{
    const gpu::GpuDevice* device = &registry->device();

    warmKernels(*registry, kernels, state);
    kernels.clear();
    state.reset();
    runtimeHold.reset();

    WarmUpThreads& threads = warmUpThreads();

    {
        const std::lock_guard<std::mutex> l(threads.mutex);

        --threads.running[device];
    }
    threads.ended.notify_all();
}

std::thread
startWarmUp(gpu::GpuKernelRegistry& registry,
            std::vector<std::shared_ptr<gpu::GpuKernel>> kernels,
            const std::shared_ptr<WarmUp>& state,
            const std::shared_ptr<void>& runtimeHold)
{
    static std::once_flag registered;

    std::call_once(registered, []() {
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) { return WavefrontGpu::waitForWarmUps(runtime.device(), kWarmUpTeardownWait); });
    });

    WarmUpThreads& threads = warmUpThreads();
    const gpu::GpuDevice* device = &registry.device();

    {
        const std::lock_guard<std::mutex> l(threads.mutex);

        ++threads.running[device];
    }
    try {
        return std::thread(runWarmUp, &registry, std::move(kernels), state, runtimeHold);
    } catch (...) {
        {
            const std::lock_guard<std::mutex> l(threads.mutex);

            --threads.running[device];
        }
        threads.ended.notify_all();
        throw;
    }
}
} // anon namespace

namespace {
/**
 * @brief A visibility pass submitted to signal its semaphore, which the compute work using its hits waits for on
 * the device. Held by that compute work's context, so it goes once that work is done, or, when the work is never
 * submitted, once the pass is: its command buffers and the compute scratch it writes are not freed under it.
 **/
struct PendingRaster {
    explicit PendingRaster(gpu::GpuDevice& device)
        : device(device)
    {
    }

    ~PendingRaster()
    {
        if (signalled && !device.waitSemaphore(semaphore, 1, kRasterSubmitTimeoutNs)) {
            // Freeing work the device may still run is invalid: a lost or hung device keeps it.
            (void)ctx.release();

            return;
        }
        ctx.reset();
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device.device(), semaphore, nullptr);
        }
    }

    PendingRaster(const PendingRaster&) = delete;
    PendingRaster& operator=(const PendingRaster&) = delete;

    gpu::GpuDevice& device;
    VkSemaphore semaphore = VK_NULL_HANDLE;
    bool signalled = false;
    std::unique_ptr<gpu::GpuRecordContext> ctx;
};

// The timeline the passes left running signal, one value each, in submission order.
struct PassTimeline {
    explicit PassTimeline(gpu::GpuDevice& device)
        : device(device)
    {
    }

    ~PassTimeline()
    {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device.device(), semaphore, nullptr);
        }
    }

    PassTimeline(const PassTimeline&) = delete;
    PassTimeline& operator=(const PassTimeline&) = delete;

    std::uint64_t reached() const
    {
        std::uint64_t value = 0;

        if (vkGetSemaphoreCounterValue(device.device(), semaphore, &value) != VK_SUCCESS) {
            return 0;
        }

        return value;
    }

    gpu::GpuDevice& device;
    VkSemaphore semaphore = VK_NULL_HANDLE;
    std::uint64_t submitted = 0;
};

/**
 * @brief A batch's last submission, left running when the film is not to be shown its pass yet, with every
 * context of the batch: the earlier ones hold scratch buffers it binds. It goes once the device is done with it;
 * on a device that never finishes it, its contexts and the timeline are left to the device.
 **/
struct DeferredPass {
    DeferredPass() = default;

    ~DeferredPass()
    {
        if (!signalled) {
            return;
        }
        if (!timeline->device.waitSemaphore(timeline->semaphore, value, kSubmitTimeoutNs)) {
            for (std::unique_ptr<gpu::GpuRecordContext>& ctx : contexts) {
                (void)ctx.release();
            }
            (void)new std::shared_ptr<PassTimeline>(timeline);
        }
    }

    DeferredPass(const DeferredPass&) = delete;
    DeferredPass& operator=(const DeferredPass&) = delete;

    std::shared_ptr<PassTimeline> timeline;
    std::uint64_t value = 0;
    bool signalled = false;
    std::vector<std::unique_ptr<gpu::GpuRecordContext>> contexts;
    // The work it holds, and whether nothing else was running ahead of it, which makes the time to its end that
    // of the work alone.
    std::uint64_t work = 0;
    // The bytes of the scratch buffers its batches share, held until it is done.
    std::uint64_t scratchBytes = 0;
    bool alone = false;
    bool raster = false;
    std::chrono::steady_clock::time_point submittedAt;
    std::uint32_t timestamp = kNoTimestamp;
    // The pairs the visibility draws it waits for wrote on the graphics queue, read once it is done.
    std::vector<std::uint32_t> rasterTimestamps;
    // The pairs it wrote around work timed apart from the rest of it, on the compute queue, and the stage of each.
    std::vector<std::pair<std::uint32_t, utilityProfile::Stage>> stageTimestamps;
};
} // anon namespace

struct WavefrontGpu::Implementation {
    Implementation(gpu::GpuKernelRegistry& registry,
                   gpu::GpuBufferPool& pool,
                   const std::shared_ptr<void>& runtimeHold,
                   gpu::GpuPipelineCache* pipelines)
        : registry(registry)
        , pool(pool)
        , device(registry.device())
        , pipelines(pipelines)
        , tracer(registry, pool)
        , runtimeHold(runtimeHold)
    {
    }

    // A warm-up still compiling is left to end on its own: the GPU context waits for it before it destroys the
    // device.
    ~Implementation()
    {
        deferred.clear();
        if (timestamps != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device.device(), timestamps, nullptr);
        }
        if (rasterTimestamps != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device.device(), rasterTimestamps, nullptr);
        }
        if (warmUpThread.joinable()) {
            warmUp->abandon.store(true, std::memory_order_relaxed);
            warmUpThread.detach();
        }
    }

    bool fail(const std::string& what,
              const gpu::GpuStatus& status)
    {
        outcome = Outcome { classify(status, device), what + ": " + status.message };

        return false;
    }

    bool stopped()
    {
        outcome = Outcome { Status::Stopped, "WavefrontGpu: the frame was stopped" };

        return false;
    }

    bool stage(VkDeviceSize bytes,
               const char* what,
               gpu::GpuBuffer& out)
    {
        if (gpu::GpuStatus s = gpu::GpuBuffer::createStaging(device, std::max(bytes, kMinTableBytes), gpu::kGpuBufferDefaultUsage, out); !s) {
            return fail("WavefrontGpu could not hold the " + std::to_string(bytes) + " bytes of " + what, s);
        }

        return true;
    }

    // Records a copy of `data` into a device-local buffer from the pool, through a staging buffer the context
    // holds until its work is done.
    bool upload(gpu::GpuRecordContext& ctx,
                const void* data,
                std::size_t bytes,
                const char* what,
                gpu::GpuBufferHandle& out)
    {
        out = gpu::GpuBufferHandle();
        if (gpu::GpuStatus s = pool.acquire(std::max<VkDeviceSize>(bytes, kMinTableBytes), out); !s) {
            return fail("WavefrontGpu could not hold the " + std::to_string(bytes) + " bytes of " + what, s);
        }
        if (!bytes) {
            return true;
        }

        std::shared_ptr<gpu::GpuBuffer> staging = std::make_shared<gpu::GpuBuffer>();

        if (!stage(bytes, what, *staging)) {
            return false;
        }
        std::memcpy(staging->mapped(), data, bytes);
        if (gpu::GpuStatus s = ctx.copyBuffer(*staging, 0, out.buffer(), 0, bytes); !s) {
            return fail(std::string("WavefrontGpu could not upload its ") + what, s);
        }
        ctx.hold(std::move(staging));

        return true;
    }

    // The table needs VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, which the pool's buffers have on a device with
    // ray queries, as this executor's must.
    KernelTableAddress tableAddress(const gpu::GpuBufferHandle& table) const
    {
        return kernelTableAddress(table.buffer().deviceAddress(device));
    }

    /**
     * @brief Records a batch's work into as many submissions as its work asks for, each submitted and waited
     * for before the next is recorded, the stop flag looked at between them and during each wait, but for a last
     * one that defer() leaves running. The
     * contexts submitted are kept until the recorder goes away, as they hold the scratch buffers later
     * submissions bind. A stop during a wait leaves that submission to finish on the device on its own.
     * A recorder whose last batch is neither finished nor deferred goes on recording the batches after it, of
     * the same pass or of the frame's next ones, into the same submission.
     **/
    class Recorder {
    public:
        Recorder(Implementation& imp,
                 const std::atomic<bool>& stop,
                 std::uint64_t work,
                 bool raster)
            : _imp(imp)
            , _stop(stop)
            , _work(work)
            , _raster(raster)
            , _fused(raster && imp.fusesRaster())
        {
        }

        // Copies that never reach the device leave the tables the executor holds unfilled.
        ~Recorder()
        {
            if (_tableCopies) {
                _imp.tables.valid = false;
            }
        }

        bool begin();
        gpu::GpuRecordContext& ctx() { return *_current; }
        // Whether what it records holds the table copies, not yet submitted.
        bool holdsTableCopies() const { return _tableCopies; }
        // Submits what is recorded, the table copies with it, without waiting for it, then goes on recording, for
        // a visibility pass submitted next that reads the tables. False when the frame was stopped or the
        // submission failed.
        bool submitTableCopies();
        // Makes room for `work` more kernel threads, submitting what is recorded first when it would take the
        // submission past the work the recorder was given. False when the frame was stopped or a submission failed.
        bool reserve(std::uint64_t work);
        // The work a submission is given, which the film's clears and copies split by as well.
        std::uint64_t work() const { return _work; }
        // Submits what is recorded and waits for it, so that the host may read what it wrote, then goes on
        // recording. False when the frame was stopped or the submission failed.
        bool sync() { return next(); }
        bool finish(const std::string& what);
        // Submits what is recorded without waiting for it, handing the batch's contexts to the passes left
        // running. False when the frame was stopped or the submission failed.
        bool defer(const std::string& what);
        const std::atomic<bool>& stop() const { return _stop; }
        // Whether what it records is left unsubmitted, for the batches after it to join.
        bool pending() const { return _current && !_ended; }
        void batchRecorded() { ++_batches; }
        std::size_t batches() const { return _batches; }
        std::uint64_t recorded() const { return _recorded; }
        bool raster() const { return _raster; }
        // Whether the visibility draws go into what it records rather than into a graphics queue submission of their
        // own, which one queue doing both graphics and compute allows.
        bool fused() const { return _fused && _current && _current->isRaster(); }
        // Starts a batch, whose scratch() buffers are taken from those the batches before it in the submission had,
        // as each batch is done with them before the next one starts.
        void beginBatch();
        // Whether its batches share their scratch buffers: not when another queue's draws write a batch's hits
        // before the work recorded here for the batches ahead of it runs.
        bool reuses() const { return !_raster || (fused() && !_imp.analytic); }
        // A scratch buffer of the current context's for the batch being recorded: one an earlier batch of the
        // submission asked for of the same size, else a new one.
        gpu::GpuStatus scratch(VkDeviceSize bytes,
                               gpu::GpuBuffer*& out);
        // The bytes of the scratch buffers the context being recorded holds for its batches.
        std::uint64_t scratchBytes() const { return _scratchBytes; }
        // Notes the timestamp pair of a visibility draw what it records waits for.
        void addRasterTimestamp(std::uint32_t pair) { _rasterTimestamps.push_back(pair); }
        // Notes a pair of timestamps of the compute queue's that what it records writes around stage's work.
        void addStageTimestamp(std::uint32_t pair,
                               utilityProfile::Stage stage)
        {
            _stageTimestamps.emplace_back(pair, stage);
        }
        // Whether the device can skip work whose flag word is zero, so that loops ending on a flag are recorded to
        // their bound instead of waiting to read the flag.
        bool gates() const { return _imp.device.supportsConditionalRendering(); }
        // Until closeGate(), the device skips the dispatches recorded unless word `word` of `flags` is non-zero. A
        // gate opened inside another stands in for it until closed, so its word must only ever be set by work the
        // outer gate let run.
        bool openGate(const gpu::GpuBuffer& flags, std::uint32_t word);
        bool closeGate();

    private:
        bool next();
        bool submit(const std::string& what);
        bool beginGate();

        Implementation& _imp;
        const std::atomic<bool>& _stop;
        const std::uint64_t _work;
        const bool _raster;
        const bool _fused;
        std::uint32_t _timestamp = kNoTimestamp;
        std::vector<std::unique_ptr<gpu::GpuRecordContext>> _submitted;
        std::unique_ptr<gpu::GpuRecordContext> _current;
        std::uint64_t _recorded = 0;
        std::size_t _batches = 0;
        bool _ended = false;
        bool _tableCopies = false;
        std::vector<std::uint32_t> _rasterTimestamps;
        std::vector<std::pair<std::uint32_t, utilityProfile::Stage>> _stageTimestamps;
        std::vector<std::pair<const gpu::GpuBuffer*, std::uint32_t>> _gates;
        struct Scratch {
            VkDeviceSize bytes = 0;
            gpu::GpuBuffer* buffer = nullptr;
            bool taken = false;
        };
        std::vector<Scratch> _scratch;
        std::uint64_t _scratchBytes = 0;
        bool _reuseOrdered = true;
    };

    // Whether a Raster frame's visibility draws go into its compute submissions.
    bool fusesRaster() const { return rasterHitsKernel && device.info().graphicsSharesComputeQueue && !rasterApart; }
    // A context for a recorder, on the graphics queue when it is to record draws as well.
    gpu::GpuStatus createContext(bool raster,
                                 std::unique_ptr<gpu::GpuRecordContext>& out)
    {
        return raster ? gpu::GpuRecordContext::createRaster(registry, out, &pool, pipelines) : gpu::GpuRecordContext::create(registry, out, &pool);
    }
    void noteSubmission()
    {
        ++submissions;
        utilityProfile::noteSubmit();
    }
    bool warm(const std::atomic<bool>& stop);
    // raster when the copies are to go into a submission that draws visibility buffers too.
    bool uploadTables(std::uint64_t version,
                      bool raster,
                      const std::atomic<bool>& stop);
    bool uploadChunked(const void* data,
                       std::size_t bytes,
                       const char* what,
                       gpu::GpuBufferHandle& out,
                       const std::atomic<bool>& stop);
    // Bytes from the host for one range of a device buffer.
    struct HostPiece {
        const unsigned char* data = nullptr;
        std::size_t bytes = 0;
        VkDeviceSize offset = 0;
    };
    // Copies the pieces into destination through the staging buffers the executor keeps, a submission per staging
    // buffer's worth, the next one's memcpy running while the device copies the last; stop is looked at between
    // them, and none is left running when it returns. after, when given, records into the last submission, after
    // its copies.
    bool streamPieces(const std::vector<HostPiece>& pieces,
                      const gpu::GpuBuffer& destination,
                      const char* what,
                      utilityProfile::Stage timedAs,
                      const std::function<bool(gpu::GpuRecordContext&)>& after,
                      const std::atomic<bool>& stop);
    // Brings buffer up to the texel table shadeTables lays out: the images whose levels it already holds where
    // the table puts them are kept, the full-size levels of the rest uploaded and their mips built on the device.
    // A buffer laid out otherwise is replaced.
    bool uploadTexels(gpu::GpuBufferHandle& buffer,
                      const std::atomic<bool>& stop);
    bool recordMips(gpu::GpuRecordContext& ctx,
                    const gpu::GpuBuffer& texels,
                    const std::vector<std::size_t>& slots);
    bool uploadUnwrap(const WavefrontUnwrapConstPtr& unwrap);
    bool uploadCameraSteps(const std::vector<float>& steps);
    bool reserveReadback(std::size_t rays,
                         const WavefrontAovs& aovs);
    struct ResolveScratch {
        gpu::GpuBuffer* retrace = nullptr;
        gpu::GpuBuffer* nextHitValues = nullptr;
        gpu::GpuBuffer* nextHitIds = nullptr;
        // One word per pass, ResolveHits.slang's pending.
        gpu::GpuBuffer* pending = nullptr;
    };

    bool reserveResolve(Recorder& rec,
                        std::size_t count,
                        std::uint32_t maxCutouts,
                        ResolveScratch& out);
    bool reserveFlagReadback(std::size_t words);
    // Reads words of flags from first on, through flagReadback, which out then points into until the next read.
    bool readFlags(Recorder& rec,
                   const gpu::GpuBuffer& flags,
                   std::size_t first,
                   std::size_t words,
                   const std::uint32_t*& out);
    bool recordResolve(Recorder& rec,
                       const ResolveScratch& scratch,
                       KernelResolveParams params,
                       std::size_t count,
                       std::uint32_t maxCutouts,
                       const gpu::GpuBuffer& rays,
                       const gpu::GpuBuffer& hitValues,
                       const gpu::GpuBuffer& hitIds,
                       const gpu::GpuBuffer& blocked,
                       const gpu::GpuBuffer& rayLights,
                       const gpu::GpuBuffer& shadowContributions);
    // A tile of a batch, in pixels from its corner, and the visibility buffers the passes drew it into, one after
    // the other.
    struct VisibleTile {
        WavefrontRect tile;
        const gpu::GpuBuffer* visibility = nullptr;
    };
    // With visible, the draws' tiles go into it rather than into rays, weights and hits, which it leaves alone. Only
    // with visible may frames hold more than one pass, and then neither from lists nor an approximate step.
    bool rasterHits(std::span<const WavefrontFrame> frames,
                    const WavefrontRect& rect,
                    Recorder& rec,
                    gpu::GpuBuffer* rays,
                    gpu::GpuBuffer* weights,
                    gpu::GpuBuffer* hitValues,
                    gpu::GpuBuffer* hitIds,
                    bool cutouts,
                    std::vector<VisibleTile>* visible = nullptr);
    // Draws an eligible Raster batch's passes, frames in pass order, straight into deviceColor and deviceAovs, as
    // fusesRasterShading() says, reading and writing each pixel of the film and the picks once for all of them.
    bool shadeRasterBatch(std::span<const WavefrontFrame> frames,
                          const WavefrontRect& rect,
                          Recorder& rec,
                          UtilityRenderBuffer& deviceColor,
                          UtilityDeviceAovs* deviceAovs,
                          std::uint32_t& deepest);
    bool fusesRasterShading(const WavefrontFrame& frame,
                            const WavefrontAovs& hostAovs) const;
    // Draws the lists of a frame whose passes are all made, when they can draw it; false when stopped or failed.
    bool buildAnalytic(const UtilityScene::Snapshot& snapshot,
                       const std::vector<WavefrontFrame>& passes,
                       const std::atomic<bool>& stop);
    // More than one of frames only for passes the batch shades straight into the film.
    bool renderBatch(std::span<const WavefrontFrame> frames,
                     const WavefrontRect& rect,
                     Recorder& rec,
                     WavefrontFilm& film,
                     UtilityRenderBuffer* deviceColor,
                     UtilityDeviceAovs* deviceAovs,
                     std::uint32_t& deepest);
    void learnSubmitWork(std::uint64_t work,
                         std::uint64_t ns);
    std::uint64_t submitWorkFor(const WavefrontFrame& frame) const;
    // Learns a mode's device time per kernel thread from a pass the device timed, ns on the compute queue, and
    // from the visibility draws it waited for.
    void learnPassNs(DeferredPass& pass,
                     std::uint64_t ns);
    // Drops the passes left running that the device has finished, learning from them.
    void retirePasses();
    bool waitPass(DeferredPass& pass,
                  const std::atomic<bool>* stop);
    // Submits the batches left recorded, then waits for every pass left running; with no stop flag, as long as the
    // device takes. A stop drops the batches left recorded unsubmitted.
    bool finishPasses(const std::atomic<bool>* stop);
    // Before anything the passes left running, or the batches left recorded, read is replaced.
    bool settlePasses() { return (deferred.empty() && !open) || finishPasses(nullptr); }
    // Whether the batch just recorded leaves room in its submission for one more like it.
    bool keepsOpen(const WavefrontFrame& frame,
                   const Recorder& rec) const;
    // The work a recorder of the frame's is given: in Raster mode, once its passes are timed on the device, what
    // they show fits the submission's time, as the learned submission work overstates a raster pass's by far.
    std::uint64_t recordWorkFor(const WavefrontFrame& frame) const;
    // The pair of timestamps a submission writes at its start and end; kNoTimestamp on a device without them.
    std::uint32_t takeTimestamp();
    // The device time between a pair's timestamps, once the device has written them, added to the profile too; 0
    // when there is none.
    std::uint64_t readTimestamp(std::uint32_t pair);
    // The pair of timestamps a visibility draw's submission writes on the graphics queue; kNoTimestamp on a device
    // without them there, or while the draw that last wrote the pair may still be running.
    std::uint32_t takeRasterTimestamp();
    // The device time of the visibility draws whose pairs these are, each added to the profile; the pairs are
    // then cleared, as each is read once.
    std::uint64_t readRasterTimestamps(std::vector<std::uint32_t>& pairs);
    // Adds the device time of each pair to its stage in the profile; the pairs are then cleared.
    void readStageTimestamps(std::vector<std::pair<std::uint32_t, utilityProfile::Stage>>& pairs);
    std::uint64_t readPair(VkQueryPool pool,
                           std::uint32_t pair,
                           std::uint64_t mask) const;
    // Leaves at most the submission just made running while the host records the next one, and none when the
    // memory left could not hold a second set of its scratch buffers.
    bool throttlePasses(const std::atomic<bool>& stop);
    std::uint64_t batchBytesPerRay(const WavefrontFrame& frame,
                                   const WavefrontAovs& aovs) const;
    // reusable is what the recorder the batch goes into already holds for it, which counts as free.
    std::uint64_t batchRaysFor(const WavefrontFrame& frame,
                               const WavefrontAovs& aovs,
                               std::uint64_t reusable) const;
    // How many of the frame's next passes, at most passesLeft, its fused batches draw and shade together.
    std::uint32_t rasterLayersFor(const WavefrontFrame& frame,
                                  int passesLeft) const;
    bool haveFilmKernels();
    UtilityRenderBuffer* deviceColorOf(const WavefrontFilm& film);
    UtilityDeviceAovs* deviceAovsOf(const WavefrontFilm& film,
                                    const gpu::GpuRecordContext& ctx,
                                    const WavefrontRect& window);

    using Outcome = Tracer::Outcome;
    using Status = Tracer::Status;

    gpu::GpuKernelRegistry& registry;
    gpu::GpuBufferPool& pool;
    gpu::GpuDevice& device;
    gpu::GpuPipelineCache* pipelines;
    GpuTracer tracer;
    std::shared_ptr<gpu::GpuKernel> rayGenKernel;
    std::shared_ptr<gpu::GpuKernel> rayGenUvKernel;
    std::shared_ptr<gpu::GpuKernel> shadeKernel;
    std::shared_ptr<gpu::GpuKernel> shadeLightsKernel;
    std::shared_ptr<gpu::GpuKernel> resolveKernel;
    std::shared_ptr<gpu::GpuKernel> textureMipKernel;
    // Null when the device cannot draw visibility buffers.
    std::shared_ptr<gpu::GpuKernel> rasterHitsKernel;
    // Null with rasterHitsKernel, or when the device could not make it, which leaves every frame unfused.
    std::shared_ptr<gpu::GpuKernel> rasterShadeKernel;
    // Null with rasterHitsKernel, or when the device could not make them, which draws every frame pass by pass.
    std::shared_ptr<gpu::GpuKernel> approximateVelocityKernel;
    std::shared_ptr<gpu::GpuKernel> approximateBlurKernel;
    // The buffers of the frame renderApproximate() draws, laid out as Kernels/ApproximateBlur.slang binds them, and
    // the step rasterHits() writes the motion of; null for any other frame.
    struct Approximate {
        gpu::GpuBufferHandle kept;
        gpu::GpuBufferHandle step;
        gpu::GpuBufferHandle velocity;
        gpu::GpuBufferHandle tiles;
        gpu::GpuBufferHandle longest;
        KernelApproximateVelocityFrame frame {};
    };
    std::shared_ptr<Approximate> approximate;
    WavefrontApproximateStats approximateStats;
    std::uint64_t approximateBudgetForTests = 0;
    bool fusedRasterShading = true;
    std::size_t fusedRasterBatches = 0;
    // Whether every batch of the pass recordPass() drew last was shaded straight into the film.
    bool passShadedFused = false;
    // limitRasterLayers()'s, 0 for kKernelRasterShadeMaxLayers.
    std::uint32_t rasterLayerLimit = 0;
    std::uint64_t rasterLayerBudgetForTests = 0;
    // setSubmitWorkForTests()'s, 0 for no cap.
    std::uint64_t submitWorkForTests = 0;
    // The most passes one batch of the last renderPasses() shaded.
    std::uint32_t rasterLayersDrawn = 0;
    // The visibility buffer's attachments, kept while the tiles keep their size.
    std::unique_ptr<gpu::GpuTexture> visibilityColour;
    std::unique_ptr<gpu::GpuTexture> visibilityDepth;
    std::uint32_t rasterTileLimit = 0;
    bool alwaysTraceRaster = false;
    bool rasterApart = false;
    // useAnalyticRaster()'s slots per pixel, 0 to draw every pass, and its shading.
    std::uint32_t analyticSlots = 0;
    WavefrontAnalyticShading analyticShading = WavefrontAnalyticShading::EveryBin;
    std::uint32_t analyticBuckets = 8;
    // setAnalyticTileSide()'s and setAnalyticJitters()'s.
    std::uint32_t analyticTileSide = 0;
    std::uint32_t analyticJitters = 0;
    // Which of the three above were given, by a setter or the environment, and so override the frame's.
    bool analyticListsPinned = false;
    bool analyticTileSidePinned = false;
    bool analyticJittersPinned = false;
    bool constantProject3D = false;
    // What the frame renderPasses() draws uses: the frame's analyticRaster, each pinned value in its place.
    WavefrontAnalyticRaster analyticDrawn;
    WavefrontAnalyticKernels analyticKernels;
    WavefrontAnalyticStats analyticStats;
    // The lists of the frame renderPasses() draws, null when its passes draw one by one, and the pass it records.
    std::shared_ptr<WavefrontAnalyticLists> analytic;
    std::uint32_t analyticPass = 0;
    // Whether the frame render() draws is a Raster one whose pixels its camera hits decide alone.
    bool untraced = false;
    const std::shared_ptr<void> runtimeHold;
    std::shared_ptr<const UtilityFilmKernels> filmKernels;
    bool filmKernelsTried = false;
    std::shared_ptr<WarmUp> warmUp;
    std::thread warmUpThread;
    bool warmed = false;
    bool usable = false;
    // Set while unusable.
    Outcome unusable;
    Outcome outcome;
    bool sceneFailed = false;
    WavefrontShadeTables shadeTables;
    ShadeTableBuffers tables;
    // The copies of the tables uploadTables() recorded and left unsubmitted, which the frame's first batch
    // submits with its own work rather than in a submission of their own.
    std::unique_ptr<gpu::GpuRecordContext> tableCopies;
    // Reached once the copies are done, for a visibility pass on a queue other than the compute one, which
    // submission order does not order after them; empty once the host has waited for them. The holder keeps the
    // semaphore alive, and the submission that signals it when no pass left running holds that. Declared after
    // tables so it is waited for and freed first.
    gpu::TimelineValue tablesCopied;
    std::shared_ptr<void> tablesCopiedHolder;
    BatchReadback readback;
    // The host-visible copy of the flags that tell whether rays go on, kept from frame to frame.
    gpu::GpuBuffer flagReadback;
    std::size_t flagReadbackWords = 0;
    // The UV unwrap on the device, kept while the frames draw the same one.
    WavefrontUnwrapConstPtr unwrap;
    gpu::GpuBufferHandle unwrapGrid;
    gpu::GpuBufferHandle unwrapTriangles;
    // The device addresses of the grid then the triangles, which RayGenUv reads through them.
    gpu::GpuBufferHandle unwrapAddresses;
    // RayGen's cameraSteps, kept while the frames draw the same camera.
    std::vector<float> cameraSteps;
    gpu::GpuBufferHandle cameraStepsBuffer;
    // The kernel threads a submission holds, learned from how long the frames' submissions take on this device.
    std::uint64_t submitWork = kMaxSubmitWork;
    // The device nanoseconds a kernel thread of a pass left running takes, by mode (Ray, Raster); 0 until timed.
    // The learned submission work is timed on the host around blocking submissions of Ray mode batches, which
    // overstates a raster pass by far.
    double passNsPerWork[2] = { 0., 0. };
    bool passTimeFixed = false;
    std::size_t submissions = 0;
    // Since the executor was made: the shading tables uploaded, and the times a new scene found none changed.
    std::size_t shadeTablesUploaded = 0;
    std::size_t shadeTableSetsKept = 0;
    std::uint64_t texelBytesUploaded = 0;
    // What tables.texels holds, slot by slot of shadeTables.texelSlots(): each image's size and whether it stores
    // float, 0 by 0 for a missing tile, and the UtilityTextureImage::serial whose levels it holds there, 0 for none.
    std::vector<std::array<int, 3>> texelSizes;
    std::vector<std::uint64_t> texelSerials;
    std::size_t texelTotal = 0;
    // Kept from upload to upload, so that a frame's uploads allocate no host memory once the first has.
    std::shared_ptr<gpu::GpuBuffer> staging[2];
    std::size_t stagingBytes = 0;
    // The timestamp pair recordMips() took for the upload under way.
    std::uint32_t pendingMipTimestamp = kNoTimestamp;
    std::size_t batchesJoined = 0;
    std::size_t framesPrepared = 0;
    bool passesOneByOne = false;
    std::shared_ptr<PassTimeline> passTimeline;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    bool timestampsTried = false;
    std::uint32_t nextTimestamp = 0;
    double timestampPeriodNs = 1.;
    std::uint64_t timestampMask = 0;
    // The graphics queue's timestamps have their own valid bits. A pair is reset from the host when the device
    // allows it, which is invalid while a draw may still write it, so each pair keeps the draw that last took it.
    VkQueryPool rasterTimestamps = VK_NULL_HANDLE;
    bool rasterTimestampsTried = false;
    std::uint32_t nextRasterTimestamp = 0;
    std::uint64_t rasterTimestampMask = 0;
    std::vector<std::weak_ptr<PendingRaster>> rasterTimestampHolders;
    // The scene version the passes left running draw, whose structures stay until they are done.
    std::uint64_t deferredVersion = 0;
    bool deferredTraces = false;
    // Last but for open, so that the passes left running are waited for before anything they read goes.
    std::deque<std::unique_ptr<DeferredPass>> deferred;
    // The batches render() recorded and left unsubmitted, for the frame's next pass to add to. Dropped first: the
    // visibility passes it waits for are waited for as it goes.
    std::unique_ptr<Recorder> open;

    // Drops what a render() or renderPasses() left behind unless it ended well.
    struct FrameGuard {
        Implementation& imp;
        bool keep = false;

        ~FrameGuard()
        {
            if (!keep) {
                imp.open.reset();
            }
            // A context is used only on the thread that made it, and the next frame may render on another.
            if (imp.tableCopies) {
                imp.tableCopies.reset();
                imp.tables.valid = false;
            }
        }
    };
};

/**
 * @brief Compiles every pipeline the executor dispatches, once, before its first frame: warmKernels() tells
 * why. A stop returns at once and leaves the compilation running, for the next render() to wait for.
 **/
bool
WavefrontGpu::Implementation::warm(const std::atomic<bool>& stop)
{
    if (warmed) {
        return true;
    }
    if (!warmUp) {
        std::vector<std::shared_ptr<gpu::GpuKernel>> kernels = tracer.kernels();

        kernels.insert(kernels.end(), { rayGenKernel, rayGenUvKernel, shadeKernel, shadeLightsKernel, resolveKernel, textureMipKernel });
        if (rasterHitsKernel) {
            kernels.push_back(rasterHitsKernel);
        }
        if (rasterShadeKernel) {
            kernels.push_back(rasterShadeKernel);
        }
        if (approximateVelocityKernel && approximateBlurKernel) {
            kernels.insert(kernels.end(), { approximateVelocityKernel, approximateBlurKernel });
        }
        if (filmKernels) {
            const std::vector<std::shared_ptr<gpu::GpuKernel>> film = utilityFilmKernelList(*filmKernels);

            kernels.insert(kernels.end(), film.begin(), film.end());
        }

        std::shared_ptr<WarmUp> state = std::make_shared<WarmUp>();

        try {
            warmUpThread = startWarmUp(registry, std::move(kernels), state, runtimeHold);
        } catch (const std::system_error& e) {
            outcome = Outcome { Status::Failed, std::string("WavefrontGpu could not start compiling its kernels: ") + e.what() };

            return false;
        }
        warmUp = std::move(state);
    }

    gpu::GpuStatus status;

    {
        std::unique_lock<std::mutex> l(warmUp->mutex);

        while (!warmUp->finished) {
            if (stop.load(std::memory_order_relaxed)) {
                return stopped();
            }
            warmUp->cond.wait_for(l, kWarmUpPoll);
        }
        status = warmUp->status;
    }
    if (warmUpThread.joinable()) {
        warmUpThread.join();
    }
    if (!status) {
        return fail("WavefrontGpu could not compile its kernels", status);
    }
    warmed = true;

    return true;
}

bool
WavefrontGpu::Implementation::uploadChunked(const void* data,
                                            std::size_t bytes,
                                            const char* what,
                                            gpu::GpuBufferHandle& out,
                                            const std::atomic<bool>& stop)
{
    gpu::GpuBufferHandle buffer;

    out = gpu::GpuBufferHandle();
    if (gpu::GpuStatus s = pool.acquire(std::max<VkDeviceSize>(bytes, kMinTableBytes), buffer); !s) {
        return fail("WavefrontGpu could not hold the " + std::to_string(bytes) + " bytes of " + what, s);
    }

    const HostPiece piece { static_cast<const unsigned char*>(data), bytes, 0 };

    if (!streamPieces({ piece }, buffer.buffer(), what, utilityProfile::Stage::Uploads, std::function<bool(gpu::GpuRecordContext&)>(), stop)) {
        return false;
    }
    out = std::move(buffer);

    return true;
}

bool
WavefrontGpu::Implementation::streamPieces(const std::vector<HostPiece>& pieces,
                                           const gpu::GpuBuffer& destination,
                                           const char* what,
                                           utilityProfile::Stage timedAs,
                                           const std::function<bool(gpu::GpuRecordContext&)>& after,
                                           const std::atomic<bool>& stop)
{
    std::size_t total = 0;

    for (const HostPiece& piece : pieces) {
        total += piece.bytes;
    }

    // Big enough that a large upload pays for few submissions, small enough to leave the host and the budget
    // their memory; grown to what an upload needs, never shrunk.
    const std::size_t floorBytes = std::size_t(1) << 20;
    const std::size_t budgetBytes = std::max<std::size_t>(floorBytes, static_cast<std::size_t>(pool.budget() / 16));
    const std::size_t wanted = std::min({ kUploadChunkBytes, budgetBytes, (total + floorBytes - 1) / floorBytes * floorBytes });

    if (wanted > stagingBytes) {
        staging[0].reset();
        staging[1].reset();
        stagingBytes = wanted;
    }

    // Each fill is one staging buffer's worth: its copy regions and, region by region, the host bytes to put there.
    struct Fill {
        std::vector<VkBufferCopy> regions;
        std::vector<const unsigned char*> sources;
        std::size_t bytes = 0;
    };
    std::vector<Fill> fills;
    std::size_t used = stagingBytes;

    for (const HostPiece& piece : pieces) {
        for (std::size_t first = 0; first < piece.bytes;) {
            if (used == stagingBytes) {
                fills.emplace_back();
                used = 0;
            }

            const std::size_t bytes = std::min(piece.bytes - first, stagingBytes - used);

            fills.back().regions.push_back(VkBufferCopy { used, piece.offset + first, bytes });
            fills.back().sources.push_back(piece.data + first);
            fills.back().bytes += bytes;
            used += bytes;
            first += bytes;
        }
    }
    for (std::size_t slot = 0; slot < std::min<std::size_t>(2, fills.size()); ++slot) {
        if (!staging[slot]) {
            std::shared_ptr<gpu::GpuBuffer> buffer = std::make_shared<gpu::GpuBuffer>();

            if (!stage(stagingBytes, what, *buffer)) {
                return false;
            }
            staging[slot] = std::move(buffer);
        }
    }

    const auto fillStaging = [&fills, this](std::size_t index) {
        const Fill& fill = fills[index];
        unsigned char* const mapped = static_cast<unsigned char*>(staging[index % 2]->mapped());

        for (std::size_t i = 0; i < fill.regions.size(); ++i) {
            std::memcpy(mapped + fill.regions[i].srcOffset, fill.sources[i], fill.regions[i].size);
        }
    };

    // The texel table dwarfs the other tables, so it is timed apart from them.
    const bool timesCopies = timedAs == utilityProfile::Stage::TextureUpload;

    if (!fills.empty()) {
        fillStaging(0);
    }
    for (std::size_t index = 0; index < std::max<std::size_t>(fills.size(), after ? 1 : 0); ++index) {
        if (stop.load(std::memory_order_relaxed)) {
            return stopped();
        }

        std::unique_ptr<gpu::GpuRecordContext> ctx;

        if (gpu::GpuStatus s = gpu::GpuRecordContext::create(registry, ctx, &pool); !s) {
            return fail("WavefrontGpu could not create a record context", s);
        }

        const std::uint32_t pair = (timesCopies && utilityProfile::enabled()) ? takeTimestamp() : kNoTimestamp;

        if (pair != kNoTimestamp) {
            ctx->resetQueries(timestamps, 2 * pair, 2);
            ctx->writeTimestamp(timestamps, 2 * pair);
        }
        if (index < fills.size()) {
            const std::shared_ptr<gpu::GpuBuffer>& from = staging[index % 2];

            if (gpu::GpuStatus s = ctx->copyBuffer(*from, destination, fills[index].regions); !s) {
                return fail(std::string("WavefrontGpu could not upload its ") + what, s);
            }
            ctx->hold(from);
            if (timesCopies) {
                texelBytesUploaded += fills[index].bytes;
            }
        }
        if (pair != kNoTimestamp) {
            ctx->writeTimestamp(timestamps, 2 * pair + 1);
        }
        if (after && index + 1 >= fills.size() && !after(*ctx)) {
            return false;
        }

        // The context is submitted from the thread that made it, so the next fill's memcpy is what moves.
        std::thread next;

        if (index + 1 < fills.size()) {
            try {
                next = std::thread(fillStaging, index + 1);
            } catch (const std::system_error&) {
                fillStaging(index + 1);
            }
        }

        const gpu::GpuStatus submitted = ctx->submitAndWait(kSubmitTimeoutNs);

        if (next.joinable()) {
            next.join();
        }
        if (!submitted) {
            staging[0].reset();
            staging[1].reset();
            stagingBytes = 0;

            return fail(std::string("WavefrontGpu could not upload its ") + what, submitted);
        }
        if (const std::uint64_t ns = readPair(timestamps, pair, timestampMask); ns > 0) {
            utilityProfile::addGpuTime(timedAs, static_cast<double>(ns) / 1e6);
        }
    }

    return true;
}

bool
WavefrontGpu::Implementation::recordMips(gpu::GpuRecordContext& ctx,
                                         const gpu::GpuBuffer& texels,
                                         const std::vector<std::size_t>& slots)
{
    const std::vector<WavefrontShadeTables::TexelSlot>& layout = shadeTables.texelSlots();
    const std::uint32_t pair = utilityProfile::enabled() ? takeTimestamp() : kNoTimestamp;

    if (pair != kNoTimestamp) {
        ctx.resetQueries(timestamps, 2 * pair, 2);
        ctx.writeTimestamp(timestamps, 2 * pair);
    }

    // Level by level, every image's at once, a barrier between one level and the next that reads it. Each
    // image's params hold the level last built, which the next halves.
    std::vector<KernelTextureMipParams> chains;

    for (std::size_t slot : slots) {
        const WavefrontShadeTables::TexelSlot& texelSlot = layout[slot];
        KernelTextureMipParams params {};

        storeAddress(texels.deviceAddress(device), params.texels[0], params.texels[1]);
        params.destinationOffset = static_cast<std::uint32_t>(texelSlot.offset);
        params.width = static_cast<std::uint32_t>(texelSlot.image->width);
        params.height = static_cast<std::uint32_t>(texelSlot.image->height);
        params.floatTexels = texelSlot.image->storesFloat ? 1u : 0u;
        chains.push_back(params);
    }
    for (bool any = true; any;) {
        any = false;
        for (KernelTextureMipParams& p : chains) {
            if (p.width <= 1 && p.height <= 1) {
                continue;
            }
            p.sourceOffset = p.destinationOffset;
            p.sourceWidth = p.width;
            p.sourceHeight = p.height;
            p.destinationOffset += p.width * p.height * (p.floatTexels ? 2u : 1u);
            p.width = std::max(1u, p.width / 2);
            p.height = std::max(1u, p.height / 2);
            if (gpu::GpuStatus s = ctx.dispatchBindings(textureMipKernel, std::span<const gpu::GpuBinding>(), std::as_bytes(std::span(&p, 1)), { p.width, p.height, 1 }); !s) {
                return fail("WavefrontGpu could not build its texture mips", s);
            }
            any = true;
        }
        if (any) {
            ctx.computeBarrier();
        }
    }
    if (pair != kNoTimestamp) {
        ctx.writeTimestamp(timestamps, 2 * pair + 1);
    }
    pendingMipTimestamp = pair;

    return true;
}

bool
WavefrontGpu::Implementation::uploadTexels(gpu::GpuBufferHandle& buffer,
                                           const std::atomic<bool>& stop)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::TextureUpload);
    const std::vector<WavefrontShadeTables::TexelSlot>& layout = shadeTables.texelSlots();
    std::vector<std::array<int, 3>> sizes;
    std::size_t total = 0;

    for (const WavefrontShadeTables::TexelSlot& slot : layout) {
        sizes.push_back(slot.image ? std::array<int, 3> { slot.image->width, slot.image->height, slot.image->storesFloat ? 1 : 0 } : std::array<int, 3> { 0, 0, 0 });
        total = std::max(total, slot.offset + slot.count);
    }

    const std::size_t bytes = total * WavefrontShadeTables::kTexelUnitBytes;

    // Any image of another size moves the ones after it, which a repack of them all handles as well as a move.
    if (!buffer || sizes != texelSizes || total != texelTotal || texelSerials.size() != layout.size()) {
        buffer = gpu::GpuBufferHandle();
        texelSerials.assign(layout.size(), 0);
        if (gpu::GpuStatus s = pool.acquire(std::max<VkDeviceSize>(bytes, kMinTableBytes), buffer); !s) {
            return fail("WavefrontGpu could not hold the " + std::to_string(bytes) + " bytes of texels", s);
        }
    }
    texelSizes.swap(sizes);
    texelTotal = total;

    std::vector<std::size_t> changed;
    std::vector<HostPiece> pieces;

    for (std::size_t slot = 0; slot < layout.size(); ++slot) {
        const UtilityTextureImageConstPtr& image = layout[slot].image;

        if (!image || (image->serial != 0 && image->serial == texelSerials[slot])) {
            continue;
        }
        texelSerials[slot] = 0;
        changed.push_back(slot);
        pieces.push_back(HostPiece { image->fullLevel(), image->texelCount() * image->texelBytes(), layout[slot].offset * WavefrontShadeTables::kTexelUnitBytes });
    }
    if (changed.empty()) {
        return true;
    }
    pendingMipTimestamp = kNoTimestamp;

    const gpu::GpuBuffer& texels = buffer.buffer();
    const std::function<bool(gpu::GpuRecordContext&)> mips = [this, &texels, &changed](gpu::GpuRecordContext& ctx) { return recordMips(ctx, texels, changed); };

    if (!streamPieces(pieces, texels, "texels", utilityProfile::Stage::TextureUpload, mips, stop)) {
        return false;
    }
    if (const std::uint64_t ns = readPair(timestamps, pendingMipTimestamp, timestampMask); ns > 0) {
        utilityProfile::addGpuTime(utilityProfile::Stage::TextureMips, static_cast<double>(ns) / 1e6);
    }
    pendingMipTimestamp = kNoTimestamp;
    for (std::size_t slot : changed) {
        texelSerials[slot] = layout[slot].image->serial;
    }

    return true;
}

bool
WavefrontGpu::Implementation::uploadTables(std::uint64_t version,
                                           bool raster,
                                           const std::atomic<bool>& stop)
{
    if (tables.valid && tables.version == version) {
        return true;
    }
    if (stop.load(std::memory_order_relaxed)) {
        return stopped();
    }

    const KernelShadeBuffers source = shadeTables.buffers();
    const std::uint64_t texelVersion = shadeTables.texelVersion();
    const std::uint64_t geometryData = shadeTables.geometryDataVersion();
    // The per-geometry arrays are large and change only with the version that says so; the rest are hashed.
    const auto geometryKey = [geometryData](std::size_t bytes) { return contentKey(&geometryData, sizeof(geometryData)) ^ bytes; };
    const std::array<std::uint64_t, kShadeTableCount> keys = {
        contentKey(source.geometries, source.geometryCount * sizeof(KernelGeometryRecord)),
        geometryKey(source.colorCount * 4 * sizeof(float)),
        geometryKey(source.triangleIndexCount * sizeof(std::int32_t)),
        contentKey(source.instanceIds, source.instanceCount * sizeof(std::int32_t)),
        contentKey(source.materials, source.materialCount * sizeof(KernelMaterialRecord)),
        contentKey(source.textureBindings, source.textureBindingCount * sizeof(KernelTextureBinding)),
        contentKey(source.images, source.imageCount * 4 * sizeof(std::uint32_t)),
        contentKey(source.projections, source.projectionCount * sizeof(KernelProjectionRecord)),
        geometryKey(source.pointCount * 4 * sizeof(float)),
        contentKey(source.instanceTransforms, source.instanceTransformRowCount * 4 * sizeof(float)),
        geometryKey(source.stCount * 2 * sizeof(float)),
        geometryKey(source.normalCount * 4 * sizeof(float)),
        contentKey(source.lights, source.lightCount * sizeof(KernelLightRecord)),
        contentKey(source.lightData, source.lightDataCount * sizeof(float)),
        contentKey(source.linkMasks, source.linkMaskCount * sizeof(std::uint32_t)),
        contentKey(source.instanceMotion, source.instanceMotionCount * sizeof(std::uint32_t)),
        contentKey(source.motionRows, source.motionRowCount * 4 * sizeof(float)),
        geometryKey(source.primvarCount * 4 * sizeof(float)),
    };

    // Nothing the passes left running read is replaced, so they need not be waited for.
    if (tables.valid && tables.texels && tables.texelVersion == texelVersion && tables.keys == keys) {
        tables.version = version;
        ++shadeTableSetsKept;
        utilityProfile::count(utilityProfile::Counter::ShadeTableSetsKept);

        return true;
    }
    if (!settlePasses()) {
        return false;
    }
    tablesCopied = gpu::TimelineValue();
    tablesCopiedHolder.reset();

    std::unique_ptr<gpu::GpuRecordContext> ctx;

    // The frame's first batch records into the context that holds the copies.
    if (gpu::GpuStatus s = createContext(raster && fusesRaster(), ctx); !s) {
        return fail("WavefrontGpu could not create a record context", s);
    }
    // The largest buffer the pool hands out that a binding still takes whole.
    const std::uint64_t bindLimit = ctx->maxScratchBytes() ? ctx->maxScratchBytes() : ctx->maxStorageBufferBytes();
    // Kept whole when the texels did not change, patched in place when only some images did.
    gpu::GpuBufferHandle keptTexels = std::move(tables.texels);
    const bool texelsCurrent = keptTexels && tables.texelVersion == texelVersion;

    ShadeTableBuffers previous = tables.valid ? std::move(tables) : ShadeTableBuffers();

    tables = ShadeTableBuffers();

    gpu::GpuBufferHandle* const previousHandles[kShadeTableCount] = {
        &previous.geometries,
        &previous.colors,
        &previous.triangles,
        &previous.instanceIds,
        &previous.materials,
        &previous.textureBindings,
        &previous.images,
        &previous.projections,
        &previous.points,
        &previous.instanceTransforms,
        &previous.sts,
        &previous.normals,
        &previous.lights,
        &previous.lightData,
        &previous.linkMasks,
        &previous.instanceMotion,
        &previous.motionRows,
        &previous.primvars,
    };

    // The tables the kernels bind rather than read through their addresses. They grow with the materials,
    // textures and lights rather than with the geometry, and one over the range sends the scene to the CPU.
    const std::pair<std::size_t, const char*> bound[] = {
        { source.materialCount * sizeof(KernelMaterialRecord), "material records" },
        { source.textureBindingCount * sizeof(KernelTextureBinding), "texture bindings" },
        { source.imageCount * 4 * sizeof(std::uint32_t), "image records" },
        { source.projectionCount * sizeof(KernelProjectionRecord), "projection records" },
        { source.lightCount * sizeof(KernelLightRecord), "light records" },
    };

    for (const std::pair<std::size_t, const char*>& table : bound) {
        if (table.first > bindLimit) {
            outcome = Outcome { Status::OverStorageRange, "WavefrontGpu: the " + std::to_string(table.first) + " bytes of " + table.second + " exceed the GPU's " + std::to_string(ctx->maxStorageBufferBytes()) + "-byte storage buffer range" };

            return false;
        }
    }

    ShadeTableBuffers next;

    // Uploaded in submissions of its own, before the address table that holds its address.
    next.texels = std::move(keptTexels);
    if (!texelsCurrent && !uploadTexels(next.texels, stop)) {
        if (outcome.status == Status::Stopped) {
            // What was done is kept, for the next frame to upload only the rest.
            tables.texels = std::move(next.texels);
        } else {
            texelSerials.clear();
        }

        return false;
    }
    next.texelVersion = texelVersion;
    // A table past one chunk goes up in submissions of its own, the stop flag looked at between them, so that a
    // stop never waits for a whole mesh's worth of copies; the rest share one submission.
    bool stoppedHere = false;
    std::size_t slot = 0;
    const auto put = [&](const void* data, std::size_t bytes, const char* what, gpu::GpuBufferHandle& out) {
        if (stop.load(std::memory_order_relaxed)) {
            stoppedHere = true;

            return false;
        }

        const std::size_t table = slot++;
        // The buffer the table replaces goes back to the pool before its successor is asked for.
        gpu::GpuBufferHandle kept = std::move(*previousHandles[table]);

        if (kept && previous.keys[table] == keys[table]) {
            out = std::move(kept);

            return true;
        }
        kept = gpu::GpuBufferHandle();
        ++shadeTablesUploaded;
        utilityProfile::count(utilityProfile::Counter::ShadeTablesUploaded);
        if (bytes > kUploadChunkBytes) {
            if (!uploadChunked(data, bytes, what, out, stop)) {
                stoppedHere = outcome.status == Status::Stopped;

                return false;
            }

            return true;
        }

        return upload(*ctx, data, bytes, what, out);
    };

    if (!put(source.geometries, source.geometryCount * sizeof(KernelGeometryRecord), "geometry records", next.geometries)
        || !put(source.colors, source.colorCount * 4 * sizeof(float), "colours", next.colors)
        || !put(source.triangles, source.triangleIndexCount * sizeof(std::int32_t), "triangle indices", next.triangles)
        || !put(source.instanceIds, source.instanceCount * sizeof(std::int32_t), "instance ids", next.instanceIds)
        || !put(source.materials, source.materialCount * sizeof(KernelMaterialRecord), "material records", next.materials)
        || !put(source.textureBindings, source.textureBindingCount * sizeof(KernelTextureBinding), "texture bindings", next.textureBindings)
        || !put(source.images, source.imageCount * 4 * sizeof(std::uint32_t), "image records", next.images)
        || !put(source.projections, source.projectionCount * sizeof(KernelProjectionRecord), "projection records", next.projections)
        || !put(source.points, source.pointCount * 4 * sizeof(float), "points", next.points)
        || !put(source.instanceTransforms, source.instanceTransformRowCount * 4 * sizeof(float), "instance transforms", next.instanceTransforms)
        || !put(source.sts, source.stCount * 2 * sizeof(float), "texture coordinates", next.sts)
        || !put(source.normals, source.normalCount * 4 * sizeof(float), "normals", next.normals)
        || !put(source.lights, source.lightCount * sizeof(KernelLightRecord), "light records", next.lights)
        || !put(source.lightData, source.lightDataCount * sizeof(float), "light tables", next.lightData)
        || !put(source.linkMasks, source.linkMaskCount * sizeof(std::uint32_t), "light-link masks", next.linkMasks)
        || !put(source.instanceMotion, source.instanceMotionCount * sizeof(std::uint32_t), "instance motion", next.instanceMotion)
        || !put(source.motionRows, source.motionRowCount * 4 * sizeof(float), "motion rows", next.motionRows)
        || !put(source.primvars, source.primvarCount * 4 * sizeof(float), "AOV primvars", next.primvars)) {
        if (stoppedHere) {
            tables.texels = std::move(next.texels);
            tables.texelVersion = texelVersion;

            return stopped();
        }

        return false;
    }

    std::array<KernelTableAddress, eKernelTableCount> addresses {};

    addresses[eKernelTableGeometries] = tableAddress(next.geometries);
    addresses[eKernelTableColors] = tableAddress(next.colors);
    addresses[eKernelTableTriangles] = tableAddress(next.triangles);
    addresses[eKernelTableInstanceIds] = tableAddress(next.instanceIds);
    addresses[eKernelTablePoints] = tableAddress(next.points);
    addresses[eKernelTableInstanceTransforms] = tableAddress(next.instanceTransforms);
    addresses[eKernelTableSts] = tableAddress(next.sts);
    addresses[eKernelTableNormals] = tableAddress(next.normals);
    addresses[eKernelTableLightData] = tableAddress(next.lightData);
    addresses[eKernelTableLinkMasks] = tableAddress(next.linkMasks);
    addresses[eKernelTableTexels] = tableAddress(next.texels);
    addresses[eKernelTableInstanceMotion] = tableAddress(next.instanceMotion);
    addresses[eKernelTableMotionRows] = tableAddress(next.motionRows);
    addresses[eKernelTablePrimvars] = tableAddress(next.primvars);
    if (!upload(*ctx, addresses.data(), sizeof(addresses), "table addresses", next.addresses)) {
        return false;
    }
    if (stop.load(std::memory_order_relaxed)) {
        // Kept for the next frame, which then uploads only the tables.
        tables.texels = std::move(next.texels);
        tables.texelVersion = texelVersion;

        return stopped();
    }

    tableCopies = std::move(ctx);
    tables = std::move(next);
    tables.version = version;
    tables.keys = keys;
    tables.valid = true;

    return true;
}

bool
WavefrontGpu::Implementation::uploadUnwrap(const WavefrontUnwrapConstPtr& next)
{
    if (next == unwrap && unwrapGrid && unwrapTriangles && unwrapAddresses) {
        return true;
    }
    if (!settlePasses()) {
        return false;
    }
    unwrap.reset();
    unwrapGrid = gpu::GpuBufferHandle();
    unwrapTriangles = gpu::GpuBufferHandle();
    unwrapAddresses = gpu::GpuBufferHandle();

    std::unique_ptr<gpu::GpuRecordContext> ctx;

    if (gpu::GpuStatus s = gpu::GpuRecordContext::create(registry, ctx, &pool); !s) {
        return fail("WavefrontGpu could not create a record context", s);
    }

    gpu::GpuBufferHandle grid;
    gpu::GpuBufferHandle triangles;
    gpu::GpuBufferHandle addresses;

    if (!upload(*ctx, next->grid.data(), next->grid.size() * sizeof(std::int32_t), "UV unwrap grid", grid)
        || !upload(*ctx, next->triangles.data(), next->triangles.size() * sizeof(float), "UV unwrap triangles", triangles)) {
        return false;
    }

    const std::array<KernelTableAddress, 2> tableAddresses = { tableAddress(grid), tableAddress(triangles) };

    if (!upload(*ctx, tableAddresses.data(), sizeof(tableAddresses), "UV unwrap addresses", addresses)) {
        return false;
    }
    if (gpu::GpuStatus s = ctx->submitAndWait(); !s) {
        return fail("WavefrontGpu could not upload its UV unwrap", s);
    }
    unwrap = next;
    unwrapGrid = std::move(grid);
    unwrapTriangles = std::move(triangles);
    unwrapAddresses = std::move(addresses);

    return true;
}

bool
WavefrontGpu::Implementation::uploadCameraSteps(const std::vector<float>& steps)
{
    if (cameraStepsBuffer && steps == cameraSteps) {
        return true;
    }
    if (!settlePasses()) {
        return false;
    }
    cameraStepsBuffer = gpu::GpuBufferHandle();

    std::unique_ptr<gpu::GpuRecordContext> ctx;

    if (gpu::GpuStatus s = gpu::GpuRecordContext::create(registry, ctx, &pool); !s) {
        return fail("WavefrontGpu could not create a record context", s);
    }
    // A camera that does not move is one row whose step count is zero.
    const std::array<float, 4> still = { 0.f, 0.f, 0.f, 0.f };
    const bool moving = !steps.empty();
    gpu::GpuBufferHandle buffer;

    if (!upload(*ctx, moving ? steps.data() : still.data(), (moving ? steps.size() : still.size()) * sizeof(float), "camera steps", buffer)) {
        return false;
    }
    if (gpu::GpuStatus s = ctx->submitAndWait(); !s) {
        return fail("WavefrontGpu could not upload its camera steps", s);
    }
    cameraSteps = steps;
    cameraStepsBuffer = std::move(buffer);

    return true;
}

bool
WavefrontGpu::Implementation::reserveReadback(std::size_t rays,
                                              const WavefrontAovs& aovs)
{
    if (readback.capacity >= rays && sameAovs(readback.aovs, aovs)) {
        return true;
    }
    readback = BatchReadback();
    if (!aovs.any()) {
        return true;
    }
    if (!stage(rays * sizeof(std::uint32_t), "hit geometry ids", readback.hitGeometry)
        || !stage(rays * sizeof(float), "sample weights", readback.weight)) {
        readback = BatchReadback();

        return false;
    }
    for (std::size_t index = 0; index < kUtilityAovCount; ++index) {
        const UtilityAov aov = static_cast<UtilityAov>(index);

        if (aov == UtilityAov::LightGroup) {
            continue;
        }
        if (aovs.has(aov) && !stage(rays * wavefrontTilePlaneBytes(aov), utilityAovInfo(aov).name.c_str(), readback.planes[index])) {
            readback = BatchReadback();

            return false;
        }
    }

    const std::uint32_t groups = wavefrontLightGroupCount(aovs);

    if (groups > 0 && !stage(rays * groups * utilityAovPixelBytes(UtilityAov::LightGroup), "light groups", readback.lightGroups)) {
        readback = BatchReadback();

        return false;
    }
    readback.capacity = rays;
    readback.aovs = aovs;

    return true;
}

bool
WavefrontGpu::Implementation::reserveFlagReadback(std::size_t words)
{
    if (flagReadbackWords >= words) {
        return true;
    }
    flagReadback = gpu::GpuBuffer();
    flagReadbackWords = 0;
    if (!stage(words * sizeof(std::uint32_t), "ray flags", flagReadback)) {
        return false;
    }
    flagReadbackWords = words;

    return true;
}

bool
WavefrontGpu::Implementation::readFlags(Recorder& rec,
                                        const gpu::GpuBuffer& flags,
                                        std::size_t first,
                                        std::size_t words,
                                        const std::uint32_t*& out)
{
    if (gpu::GpuStatus s = rec.ctx().copyBuffer(flags, first * sizeof(std::uint32_t), flagReadback, 0, words * sizeof(std::uint32_t)); !s) {
        return fail("WavefrontGpu could not read back which rays go on", s);
    }
    if (!rec.sync()) {
        return false;
    }
    out = static_cast<const std::uint32_t*>(flagReadback.mapped());

    return true;
}

bool
WavefrontGpu::Implementation::haveFilmKernels()
{
    if (!filmKernelsTried) {
        filmKernelsTried = true;

        gpu::GpuStatus status;

        filmKernels = makeUtilityFilmKernels(device, &status);
    }

    return filmKernels != nullptr;
}

UtilityRenderBuffer*
WavefrontGpu::Implementation::deviceColorOf(const WavefrontFilm& film)
{
    UtilityRenderBuffer* buffer = film.deviceColor();

    if (!buffer || !buffer->canRenderOnDevice()) {
        return nullptr;
    }

    // Without the film's kernels the colour comes back in tiles, as every other AOV does.
    return haveFilmKernels() ? buffer : nullptr;
}

UtilityDeviceAovs*
WavefrontGpu::Implementation::deviceAovsOf(const WavefrontFilm& film,
                                           const gpu::GpuRecordContext& ctx,
                                           const WavefrontRect& window)
{
    UtilityDeviceAovs* aovs = film.deviceAovs();

    // A window too large for one binding hands its depth and ids over in tiles, batch by batch.
    if (!aovs || !haveFilmKernels() || !aovs->fits(ctx, window.width, window.height)) {
        return nullptr;
    }

    return aovs;
}

bool
WavefrontGpu::Implementation::Recorder::begin()
{
    const utilityProfile::Scope timed(utilityProfile::Stage::RecorderBegin);

    // Each copy is followed by a barrier that makes it visible to the dispatches recorded after it.
    if (_imp.tableCopies) {
        _current = std::move(_imp.tableCopies);
        _tableCopies = true;
    } else if (gpu::GpuStatus s = _imp.createContext(_fused, _current); !s) {
        return _imp.fail("WavefrontGpu could not create a record context", s);
    }
    _recorded = 0;
    _scratch.clear();
    _scratchBytes = 0;
    _reuseOrdered = true;
    _timestamp = _imp.takeTimestamp();
    if (_timestamp != kNoTimestamp) {
        _current->resetQueries(_imp.timestamps, 2 * _timestamp, 2);
        _current->writeTimestamp(_imp.timestamps, 2 * _timestamp);
    }
    // Passes left running are ahead on the queue, and the barrier orders their writes before this one's reads.
    if (!_imp.deferred.empty()) {
        _current->computeBarrier();
    }

    return true;
}

bool
WavefrontGpu::Implementation::Recorder::submit(const std::string& what)
{
    gpu::GpuStatus submitted;
    const auto begin = std::chrono::steady_clock::now();

    if (_timestamp != kNoTimestamp) {
        _current->writeTimestamp(_imp.timestamps, 2 * _timestamp + 1);
    }
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::GpuSubmitWait);

        submitted = _current->submitAndWait(kSubmitTimeoutNs, [this]() { return _stop.load(std::memory_order_relaxed); });
    }
    _imp.noteSubmission();
    if (!submitted) {
        if (submitted.result == VK_INCOMPLETE && _stop.load(std::memory_order_relaxed)) {
            return _imp.stopped();
        }

        return _imp.fail(what, submitted);
    }
    _tableCopies = false;
    _imp.readTimestamp(_timestamp);
    _imp.readRasterTimestamps(_rasterTimestamps);
    _imp.readStageTimestamps(_stageTimestamps);
    _imp.learnSubmitWork(_recorded, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count()));

    return true;
}

bool
WavefrontGpu::Implementation::Recorder::submitTableCopies()
{
    std::shared_ptr<PendingRaster> staged = std::make_shared<PendingRaster>(_imp.device);

    if (gpu::GpuStatus s = _imp.device.createTimelineSemaphore(0, staged->semaphore); !s) {
        return _imp.fail("WavefrontGpu could not create the semaphore of its shading tables", s);
    }

    const gpu::TimelineValue copied { staged->semaphore, 1 };
    const gpu::GpuStatus submitted = _current->submit({}, copied, [this]() { return _stop.load(std::memory_order_relaxed); });

    _imp.noteSubmission();
    // An aborted context still submits the signal, and the semaphore must outlive it.
    staged->signalled = submitted || submitted.aborted;
    if (!submitted) {
        if (submitted.aborted || (submitted.result == VK_INCOMPLETE && _stop.load(std::memory_order_relaxed))) {
            return _imp.stopped();
        }

        return _imp.fail("WavefrontGpu could not upload its shading tables", submitted);
    }
    _tableCopies = false;
    staged->ctx = std::move(_current);
    _imp.tablesCopied = copied;
    _imp.tablesCopiedHolder = std::move(staged);
    // The timestamp pair begun in the submission is ended by the one that takes its place, on the same queue.
    if (gpu::GpuStatus s = _imp.createContext(_fused, _current); !s) {
        return _imp.fail("WavefrontGpu could not create a record context", s);
    }
    _scratch.clear();
    _scratchBytes = 0;
    // A barrier orders the earlier submission's writes on the queue before this one's reads.
    _current->computeBarrier();

    return _gates.empty() || beginGate();
}

bool
WavefrontGpu::Implementation::Recorder::next()
{
    if (!submit("WavefrontGpu could not render part of a batch")) {
        return false;
    }
    _submitted.push_back(std::move(_current));
    if (_stop.load(std::memory_order_relaxed)) {
        return _imp.stopped();
    }
    if (!begin()) {
        return false;
    }
    // A barrier orders the earlier submissions' writes on the queue before this one's reads.
    _current->computeBarrier();

    return _gates.empty() || beginGate();
}

void
WavefrontGpu::Implementation::Recorder::beginBatch()
{
    for (Scratch& held : _scratch) {
        held.taken = false;
    }
    _reuseOrdered = false;
}

gpu::GpuStatus
WavefrontGpu::Implementation::Recorder::scratch(VkDeviceSize bytes,
                                                gpu::GpuBuffer*& out)
{
    const bool reuses = this->reuses();

    if (reuses) {
        for (Scratch& held : _scratch) {
            if (held.taken || held.bytes != bytes) {
                continue;
            }
            if (!_reuseOrdered) {
                _current->workBarrier();
                _reuseOrdered = true;
            }
            held.taken = true;
            out = held.buffer;

            return {};
        }
    }
    if (gpu::GpuStatus s = _current->scratch(bytes, out); !s) {
        return s;
    }
    _scratchBytes += bytes;
    if (reuses) {
        _scratch.push_back(Scratch { bytes, out, true });
    }

    return {};
}

bool
WavefrontGpu::Implementation::Recorder::beginGate()
{
    if (gpu::GpuStatus s = _current->beginConditional(*_gates.back().first, _gates.back().second * sizeof(std::uint32_t)); !s) {
        return _imp.fail("WavefrontGpu could not make work wait on a flag", s);
    }

    return true;
}

bool
WavefrontGpu::Implementation::Recorder::openGate(const gpu::GpuBuffer& flags, std::uint32_t word)
{
    _current->endConditional();
    _gates.emplace_back(&flags, word);

    return beginGate();
}

bool
WavefrontGpu::Implementation::Recorder::closeGate()
{
    _current->endConditional();
    _gates.pop_back();

    return _gates.empty() || beginGate();
}

bool
WavefrontGpu::Implementation::Recorder::reserve(std::uint64_t work)
{
    if (_stop.load(std::memory_order_relaxed)) {
        return _imp.stopped();
    }
    // Gated work is recorded to the loops' bounds but seldom runs that deep; charged, it would split the pass
    // into submissions waited for, the very waits the gates are there to remove.
    if (!_gates.empty()) {
        work = 0;
    }
    if (_recorded > 0 && _recorded + work > _work && !next()) {
        return false;
    }
    _recorded += work;

    return true;
}

bool
WavefrontGpu::Implementation::Recorder::finish(const std::string& what)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::RecorderEnd);

    _ended = true;

    return submit(what);
}

bool
WavefrontGpu::Implementation::Recorder::defer(const std::string& what)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::RecorderEnd);

    _ended = true;

    if (!_imp.passTimeline) {
        std::shared_ptr<PassTimeline> timeline = std::make_shared<PassTimeline>(_imp.device);

        if (gpu::GpuStatus s = _imp.device.createTimelineSemaphore(0, timeline->semaphore); !s) {
            return _imp.fail("WavefrontGpu could not create the semaphore of its passes", s);
        }
        _imp.passTimeline = std::move(timeline);
    }
    _imp.retirePasses();

    std::unique_ptr<DeferredPass> pass(new DeferredPass);

    pass->timeline = _imp.passTimeline;
    pass->value = _imp.passTimeline->submitted + 1;
    pass->work = _recorded;
    pass->scratchBytes = _scratchBytes;
    pass->raster = _raster;
    pass->alone = _imp.deferred.empty();
    pass->submittedAt = std::chrono::steady_clock::now();
    pass->timestamp = _timestamp;
    pass->rasterTimestamps.swap(_rasterTimestamps);
    _rasterTimestamps.clear();
    pass->stageTimestamps.swap(_stageTimestamps);
    _stageTimestamps.clear();
    if (_timestamp != kNoTimestamp) {
        _current->writeTimestamp(_imp.timestamps, 2 * _timestamp + 1);
    }

    gpu::GpuStatus submitted;

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::GpuSubmitWait);

        submitted = _current->submit({}, gpu::TimelineValue { pass->timeline->semaphore, pass->value }, [this]() { return _stop.load(std::memory_order_relaxed); });
    }
    _imp.noteSubmission();
    // An aborted context still submits the signal; one never submitted signals nothing and frees at once.
    pass->signalled = submitted || submitted.aborted;
    if (pass->signalled) {
        pass->timeline->submitted = pass->value;
    }
    if (submitted && _tableCopies) {
        _tableCopies = false;
        _imp.tablesCopied = gpu::TimelineValue { pass->timeline->semaphore, pass->value };
        _imp.tablesCopiedHolder = pass->timeline;
    }
    pass->contexts = std::move(_submitted);
    pass->contexts.push_back(std::move(_current));
    _imp.deferred.push_back(std::move(pass));
    if (!submitted) {
        if (submitted.result == VK_INCOMPLETE && _stop.load(std::memory_order_relaxed)) {
            return _imp.stopped();
        }

        return _imp.fail(what, submitted);
    }

    return true;
}

void
WavefrontGpu::Implementation::learnSubmitWork(std::uint64_t work,
                                              std::uint64_t ns)
{
    // A submission far below the budget is mostly the fixed cost of a submit and a wait, which would teach a budget
    // smaller than the device can take.
    if (ns == 0 || work == 0 || work < submitWork / 4) {
        return;
    }

    const double sample = static_cast<double>(work) * static_cast<double>(kSubmitTargetNs) / static_cast<double>(ns);
    const std::uint64_t measured = sample >= static_cast<double>(kMaxLearnedSubmitWork) ? kMaxLearnedSubmitWork : std::max(kMaxSubmitWork, static_cast<std::uint64_t>(sample));

    submitWork = (submitWork * 3 + measured) / 4;
}

// The learned work scaled to the frame's submission time.
std::uint64_t
WavefrontGpu::Implementation::submitWorkFor(const WavefrontFrame& frame) const
{
    if (!frame.interactive) {
        return submitWork;
    }

    return std::max<std::uint64_t>(1, static_cast<std::uint64_t>(static_cast<double>(submitWork) * static_cast<double>(kInteractiveSubmitTargetNs) / static_cast<double>(kSubmitTargetNs)));
}

std::uint64_t
WavefrontGpu::Implementation::recordWorkFor(const WavefrontFrame& frame) const
{
    const std::uint64_t learned = submitWorkFor(frame);
    std::uint64_t work = learned;

    if (frame.raster && passNsPerWork[1] > 0.) {
        const double target = static_cast<double>(frame.interactive ? kInteractiveSubmitTargetNs : kSubmitTargetNs);
        const double timed = target / passNsPerWork[1];

        work = timed >= static_cast<double>(kMaxLearnedSubmitWork) ? kMaxLearnedSubmitWork : std::max(learned, static_cast<std::uint64_t>(timed));
    }

    return submitWorkForTests > 0 ? std::min(work, submitWorkForTests) : work;
}

bool
WavefrontGpu::Implementation::keepsOpen(const WavefrontFrame& frame,
                                        const Recorder& rec) const
{
    const std::size_t batches = std::max<std::size_t>(1, rec.batches());
    const std::uint64_t perBatch = rec.recorded() / batches;
    const double perWork = passNsPerWork[frame.raster ? 1 : 0];
    const std::uint64_t batchNs = perWork > 0. ? std::max<std::uint64_t>(1, static_cast<std::uint64_t>(static_cast<double>(perBatch) * perWork)) : 0;
    const std::uint64_t target = frame.interactive ? kInteractiveSubmitTargetNs : kSubmitTargetNs;

    const std::size_t most = rec.reuses() ? kMaxBatchesPerSubmission : kMaxUnsharedBatchesPerSubmission;

    // A batch that would not fit would split the submission, and wait for its first part, when it reserved its work.
    return (batches < wavefrontBatchesPerSubmission(batchNs, target, most)) && (rec.recorded() + perBatch <= rec.work());
}

void
WavefrontGpu::Implementation::retirePasses()
{
    if (deferred.empty()) {
        return;
    }

    const std::uint64_t reached = passTimeline->reached();

    while (!deferred.empty() && (!deferred.front()->signalled || deferred.front()->value <= reached)) {
        if (deferred.front()->signalled) {
            learnPassNs(*deferred.front(), readTimestamp(deferred.front()->timestamp));
        }
        deferred.pop_front();
    }
}

std::uint32_t
WavefrontGpu::Implementation::takeTimestamp()
{
    if (!timestampsTried) {
        timestampsTried = true;

        std::uint32_t families = 0;

        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &families, nullptr);

        std::vector<VkQueueFamilyProperties> properties(families);

        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &families, properties.data());

        const std::uint32_t family = device.queueFamily(gpu::QueueKind::Compute);
        const std::uint32_t bits = family < families ? properties[family].timestampValidBits : 0;
        VkPhysicalDeviceProperties limits;

        vkGetPhysicalDeviceProperties(device.physicalDevice(), &limits);
        if (bits != 0) {
            VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };

            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = 2 * kTimestampPairs;
            if (vkCreateQueryPool(device.device(), &info, nullptr, &timestamps) != VK_SUCCESS) {
                timestamps = VK_NULL_HANDLE;
            }
            timestampMask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
            timestampPeriodNs = limits.limits.timestampPeriod;
        }
    }
    if (timestamps == VK_NULL_HANDLE) {
        return kNoTimestamp;
    }

    const std::uint32_t pair = nextTimestamp;

    nextTimestamp = (nextTimestamp + 1) % kTimestampPairs;

    return pair;
}

std::uint64_t
WavefrontGpu::Implementation::readTimestamp(std::uint32_t pair)
{
    const std::uint64_t ns = readPair(timestamps, pair, timestampMask);

    if ((ns > 0) && utilityProfile::enabled()) {
        utilityProfile::addGpuTime(utilityProfile::Stage::GpuSubmitWait, static_cast<double>(ns) / 1e6);
    }

    return ns;
}

std::uint64_t
WavefrontGpu::Implementation::readPair(VkQueryPool pool,
                                       std::uint32_t pair,
                                       std::uint64_t mask) const
{
    if (pair == kNoTimestamp || pool == VK_NULL_HANDLE) {
        return 0;
    }

    std::uint64_t ticks[2] = { 0, 0 };

    if (vkGetQueryPoolResults(device.device(), pool, 2 * pair, 2, sizeof(ticks), ticks, sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return 0;
    }

    return static_cast<std::uint64_t>(static_cast<double>((ticks[1] - ticks[0]) & mask) * timestampPeriodNs);
}

std::uint32_t
WavefrontGpu::Implementation::takeRasterTimestamp()
{
    if (!rasterTimestampsTried) {
        rasterTimestampsTried = true;

        std::uint32_t families = 0;

        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &families, nullptr);

        std::vector<VkQueueFamilyProperties> properties(families);

        vkGetPhysicalDeviceQueueFamilyProperties(device.physicalDevice(), &families, properties.data());

        const std::uint32_t family = device.queueFamily(gpu::QueueKind::Graphics);
        const std::uint32_t bits = family < families ? properties[family].timestampValidBits : 0;
        VkPhysicalDeviceProperties limits;

        vkGetPhysicalDeviceProperties(device.physicalDevice(), &limits);
        if (bits != 0) {
            VkQueryPoolCreateInfo info { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };

            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = 2 * kTimestampPairs;
            if (vkCreateQueryPool(device.device(), &info, nullptr, &rasterTimestamps) != VK_SUCCESS) {
                rasterTimestamps = VK_NULL_HANDLE;
            }
            rasterTimestampMask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
            timestampPeriodNs = limits.limits.timestampPeriod;
            rasterTimestampHolders.resize(kTimestampPairs);
        }
    }
    if (rasterTimestamps == VK_NULL_HANDLE) {
        return kNoTimestamp;
    }

    const std::uint32_t pair = nextRasterTimestamp;

    nextRasterTimestamp = (nextRasterTimestamp + 1) % kTimestampPairs;

    return rasterTimestampHolders[pair].expired() ? pair : kNoTimestamp;
}

std::uint64_t
WavefrontGpu::Implementation::readRasterTimestamps(std::vector<std::uint32_t>& pairs)
{
    std::uint64_t total = 0;

    for (const std::uint32_t pair : pairs) {
        const std::uint64_t ns = readPair(rasterTimestamps, pair, rasterTimestampMask);

        total += ns;
        if ((ns > 0) && utilityProfile::enabled()) {
            utilityProfile::addRasterGpuTime(static_cast<double>(ns) / 1e6);
        }
    }
    pairs.clear();

    return total;
}

void
WavefrontGpu::Implementation::readStageTimestamps(std::vector<std::pair<std::uint32_t, utilityProfile::Stage>>& pairs)
{
    for (const std::pair<std::uint32_t, utilityProfile::Stage>& pair : pairs) {
        const std::uint64_t ns = readPair(timestamps, pair.first, timestampMask);

        if (ns > 0) {
            utilityProfile::addGpuTime(pair.second, static_cast<double>(ns) / 1e6);
        }
    }
    pairs.clear();
}

void
WavefrontGpu::Implementation::learnPassNs(DeferredPass& pass,
                                          std::uint64_t ns)
{
    readStageTimestamps(pass.stageTimestamps);

    const std::uint64_t rasterNs = readRasterTimestamps(pass.rasterTimestamps);
    double& learned = passNsPerWork[pass.raster ? 1 : 0];

    if (passTimeFixed) {
        return;
    }
    learned = wavefrontLearnPassNsPerWork(learned, ns, rasterNs, pass.work);
}

bool
WavefrontGpu::Implementation::waitPass(DeferredPass& pass,
                                       const std::atomic<bool>* stop)
{
    if (!pass.signalled) {
        return true;
    }
    if (pass.timeline->reached() >= pass.value) {
        learnPassNs(pass, readTimestamp(pass.timestamp));

        return true;
    }

    const auto start = std::chrono::steady_clock::now();
    gpu::GpuStatus waited;

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::GpuSubmitWait);

        for (;;) {
            if (stop && stop->load(std::memory_order_relaxed)) {
                return stopped();
            }
            waited = device.waitSemaphore(pass.timeline->semaphore, pass.value, stop ? kPassWaitSliceNs : kSubmitTimeoutNs);
            if (waited || (waited.result != VK_TIMEOUT) || !stop) {
                break;
            }
            if (std::chrono::steady_clock::now() - start >= std::chrono::nanoseconds(kSubmitTimeoutNs)) {
                break;
            }
        }
    }
    if (!waited) {
        return fail("WavefrontGpu could not wait for a pass", waited);
    }
    learnPassNs(pass, readTimestamp(pass.timestamp));
    // Waited for, the device was still on it, so the time since it went is what the work alone took.
    if (pass.alone) {
        learnSubmitWork(pass.work, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - pass.submittedAt).count()));
    }

    return true;
}

bool
WavefrontGpu::Implementation::throttlePasses(const std::atomic<bool>& stop)
{
    retirePasses();
    while (!deferred.empty()) {
        const std::uint64_t budget = pool.budget();
        const std::uint64_t live = pool.stats().liveBytes;
        // Half the free memory, as batchRaysFor() takes, for the next submission's scratch, which is about the
        // size of the last one's.
        const std::uint64_t spare = budget > live ? (budget - live) / 2 : 0;

        if (deferred.size() == 1 && deferred.back()->scratchBytes <= spare) {
            return true;
        }
        if (!waitPass(*deferred.front(), &stop)) {
            return false;
        }
        deferred.pop_front();
    }

    return true;
}

bool
WavefrontGpu::Implementation::finishPasses(const std::atomic<bool>* stop)
{
    if (open) {
        std::unique_ptr<Recorder> rec = std::move(open);

        if (stop && stop->load(std::memory_order_relaxed)) {
            return stopped();
        }
        if (!rec->defer("WavefrontGpu could not render the passes it held")) {
            return false;
        }
    }
    while (!deferred.empty()) {
        if (!waitPass(*deferred.front(), stop)) {
            return false;
        }
        deferred.pop_front();
    }

    return true;
}

// The device bytes renderBatch() asks for per ray of a batch, an upper bound for the frame's settings and for
// the AOVs its film binds.
std::uint64_t
WavefrontGpu::Implementation::batchBytesPerRay(const WavefrontFrame& frame,
                                               const WavefrontAovs& aovs) const
{
    const std::uint64_t f = sizeof(float);
    const bool holes = shadeTables.hasHoles();
    const bool transmission = shadeTables.hasTransmission();
    const bool resolveShadows = holes || transmission;
    const std::uint32_t limit = wavefrontBounceLimit(frame, transmission);
    const std::uint64_t lights = std::min<std::uint64_t>(shadeTables.lightCount(), kLightBatch);
    const std::uint64_t resolve = kRayArrays * f + 2 * kHitArrays * f;
    // The rays, weights, hits, hit ids, colours, depths, prim and instance ids, the visibility buffer, and the AOVs
    // with the light group planes, a Cryptomatte level's id among them; its ranks are kept on the host.
    std::uint64_t bytes = kRayArrays * f + f + 2 * kHitArrays * f + 4 * f + 3 * f + 2 * sizeof(std::uint32_t) + wavefrontAovFloats(aovs) * f;
    const std::uint64_t lobes = wavefrontSplitsLighting(aovs) ? kKernelShadowLobeWords * sizeof(std::uint32_t) : 0;

    if (holes) {
        bytes += resolve;
    }
    if (limit > 0) {
        bytes += (limit > 1 ? 2 : 1) * (kRayArrays * f + sizeof(KernelPathState)) + 2 * kHitArrays * f;
    }
    bytes += lights * (kRayArrays * f + 4 * f + 2 * sizeof(std::uint32_t) + lobes + (resolveShadows ? 2 * kHitArrays * f + resolve : 0));

    return bytes;
}

/**
 * @brief The rays a batch takes: the whole window when the device's free memory and the learned submission work
 * allow it, so that a pass is one submission, else fewer, each batch a submission of its own at least.
 **/
std::uint64_t
WavefrontGpu::Implementation::batchRaysFor(const WavefrontFrame& frame,
                                           const WavefrontAovs& aovs,
                                           std::uint64_t reusable) const
{
    const std::uint64_t window = static_cast<std::uint64_t>(frame.window.width) * static_cast<std::uint64_t>(frame.window.height);
    const std::uint64_t budget = pool.budget();
    const std::uint64_t held = pool.stats().liveBytes;
    const std::uint64_t live = held - std::min(held, reusable);
    // Half the free memory, as the pool rounds each request up to a size class and other nodes need some too.
    const std::uint64_t memoryRays = (budget > live ? (budget - live) / 2 : 0) / std::max<std::uint64_t>(batchBytesPerRay(frame, aovs), 1);
    const std::uint64_t latencyRays = std::max(kMinBatchRays, submitWork / kWorkPerBatchRay);

    return std::min({ window, memoryRays, latencyRays });
}

/**
 * @brief The passes drawn and shaded together: as many as the kernel takes, or limitRasterLayers() allows, when
 * a visibility buffer per pass over the whole window fits half the device's free memory, as batchRaysFor() leaves
 * the rest to other nodes, and one binding, and their work over the whole window fits one submission's; else as
 * many as do fit, and at least one.
 **/
std::uint32_t
WavefrontGpu::Implementation::rasterLayersFor(const WavefrontFrame& frame,
                                              int passesLeft) const
{
    const std::uint64_t window = static_cast<std::uint64_t>(frame.window.width) * static_cast<std::uint64_t>(frame.window.height);
    const std::uint64_t layerBytes = std::max<std::uint64_t>(window * 2 * sizeof(std::uint32_t), 1);
    const std::uint64_t budget = pool.budget();
    const std::uint64_t held = pool.stats().liveBytes;
    std::uint64_t spare = budget > held ? (budget - held) / 2 : 0;

    if (rasterLayerBudgetForTests > 0) {
        spare = std::min(spare, rasterLayerBudgetForTests);
    }

    const std::uint64_t fitting = std::min<std::uint64_t>(spare, device.info().maxStorageBufferRange) / layerBytes;
    const std::uint64_t most = rasterLayerLimit > 0 ? std::min(rasterLayerLimit, kKernelRasterShadeMaxLayers) : kKernelRasterShadeMaxLayers;
    const std::uint64_t left = static_cast<std::uint64_t>(std::max(passesLeft, 1));
    // shadeRasterBatch() reserves a batch's passes all at once, and a batch may be the whole window: more passes
    // than one submission's work holds would keep the device busy that much longer after a stop.
    const std::uint64_t timely = recordWorkFor(frame) / std::max<std::uint64_t>(3 * window, 1);

    return static_cast<std::uint32_t>(std::max<std::uint64_t>(1, std::min({ most, left, fitting, timely })));
}

bool
WavefrontGpu::Implementation::reserveResolve(Recorder& rec,
                                             std::size_t count,
                                             std::uint32_t maxCutouts,
                                             ResolveScratch& out)
{
    const std::string rayCount = std::to_string(count) + " rays";

    if (gpu::GpuStatus s = rec.scratch(kRayArrays * count * sizeof(float), out.retrace); !s) {
        return fail("WavefrontGpu could not hold the rays going on through holes of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(float), out.nextHitValues); !s) {
        return fail("WavefrontGpu could not hold the hits past holes of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(std::uint32_t), out.nextHitIds); !s) {
        return fail("WavefrontGpu could not hold the hit ids past holes of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch((maxCutouts + 1) * sizeof(std::uint32_t), out.pending); !s) {
        return fail("WavefrontGpu could not hold the pending flags of " + rayCount, s);
    }

    return true;
}

/**
 * @brief Records the passes that take count rays' hits on through holes: every pass resolves the whole
 * batch and traces it again, the rays already on a surface skipped by the tracer. The passes end once
 * one queues no ray. Where the recorder gates() the passes are all recorded, each skipped by the device
 * when the pass before queued nothing; elsewhere the host learns it only by waiting for the work so far,
 * so it looks after passes 1, 3, 7 and so on: each wait stalls the device, while a pass with no ray left
 * costs little. ResolveHits.slang tells what each pass does.
 **/
bool
WavefrontGpu::Implementation::recordResolve(Recorder& rec,
                                            const ResolveScratch& scratch,
                                            KernelResolveParams params,
                                            std::size_t count,
                                            std::uint32_t maxCutouts,
                                            const gpu::GpuBuffer& rays,
                                            const gpu::GpuBuffer& hitValues,
                                            const gpu::GpuBuffer& hitIds,
                                            const gpu::GpuBuffer& blocked,
                                            const gpu::GpuBuffer& rayLights,
                                            const gpu::GpuBuffer& shadowContributions)
{
    gpu::GpuBuffer& retrace = *scratch.retrace;
    gpu::GpuBuffer& nextHitValues = *scratch.nextHitValues;
    gpu::GpuBuffer& nextHitIds = *scratch.nextHitIds;
    gpu::GpuBuffer& pending = *scratch.pending;
    const std::array<gpu::GpuBinding, 15> bindings = {
        gpu::GpuBinding::storage(0, rays),
        gpu::GpuBinding::storage(1, hitValues),
        gpu::GpuBinding::storage(2, hitIds),
        gpu::GpuBinding::storage(3, nextHitValues),
        gpu::GpuBinding::storage(4, nextHitIds),
        gpu::GpuBinding::storage(5, retrace),
        gpu::GpuBinding::storage(6, blocked),
        gpu::GpuBinding::storage(7, rayLights),
        gpu::GpuBinding::storage(8, tables.addresses.buffer()),
        gpu::GpuBinding::storage(9, tables.materials.buffer()),
        gpu::GpuBinding::storage(10, tables.textureBindings.buffer()),
        gpu::GpuBinding::storage(11, tables.images.buffer()),
        gpu::GpuBinding::storage(12, tables.projections.buffer()),
        gpu::GpuBinding::storage(13, shadowContributions),
        gpu::GpuBinding::storage(14, pending),
    };
    const std::array<std::uint32_t, 3> threads = { static_cast<std::uint32_t>(count), 1, 1 };
    const std::uint32_t flags = params.flags;

    if (gpu::GpuStatus s = rec.ctx().fillBuffer(pending, (maxCutouts + 1) * sizeof(std::uint32_t), 0u); !s) {
        return fail("WavefrontGpu could not clear the pending flags", s);
    }
    params.count = static_cast<std::uint32_t>(count);
    for (std::uint32_t pass = 0; pass <= maxCutouts; ++pass) {
        params.flags = flags | (pass > 0 ? kKernelResolveMerge : 0u) | (pass == maxCutouts ? kKernelResolveLast : 0u);
        params.passIndex = pass;
        // Pass p traces and resolves what pass p - 1 queued, nothing when it queued no ray.
        if (pass > 0 && rec.gates()) {
            if (!rec.openGate(pending, pass - 1)) {
                return false;
            }
        } else if (pass > 1 && (pass & (pass - 1)) == 0) {
            const std::uint32_t* queued = nullptr;

            if (!readFlags(rec, pending, pass - 1, 1, queued)) {
                return false;
            }
            if (queued[0] == 0) {
                break;
            }
        }
        if (pass > 0) {
            if (!rec.reserve(count)) {
                return false;
            }
            if (gpu::GpuStatus s = tracer.recordIntersect(rec.ctx(), retrace, static_cast<std::uint32_t>(count), nextHitValues, nextHitIds); !s) {
                return fail("WavefrontGpu could not trace past holes", s);
            }
            rec.ctx().computeBarrier();
        }
        if (!rec.reserve(count)) {
            return false;
        }
        if (gpu::GpuStatus s = rec.ctx().dispatchBindings(resolveKernel, bindings, std::as_bytes(std::span(&params, 1)), threads); !s) {
            return fail("WavefrontGpu could not resolve the hits on holes", s);
        }
        rec.ctx().computeBarrier();
        if (pass > 0 && rec.gates() && !rec.closeGate()) {
            return false;
        }
    }

    return true;
}

/**
 * @brief Fills the batch's camera rays and their hits as RayGen and recordIntersect() would for one sample of
 * every pixel, at the pass's jitter and time: each tile of the batch, at most the device's image limit on a side,
 * is drawn into a visibility buffer and its hits rebuilt from it. With visible, each of the frames' passes draws
 * each tile into a buffer of its own, which follow one another. Where one queue does both graphics and compute,
 * the tiles are recorded into the batch's own context; elsewhere every tile goes in one raster context submitted
 * before the batch's compute context, which waits for it on the device. The buffers both read and write are shared
 * by the graphics and compute families, so no ownership changes hands.
 **/
bool
WavefrontGpu::Implementation::rasterHits(std::span<const WavefrontFrame> frames,
                                         const WavefrontRect& rect,
                                         Recorder& rec,
                                         gpu::GpuBuffer* rays,
                                         gpu::GpuBuffer* weights,
                                         gpu::GpuBuffer* hitValues,
                                         gpu::GpuBuffer* hitIds,
                                         bool cutouts,
                                         std::vector<VisibleTile>* visible)
{
    const WavefrontFrame& frame = frames.front();
    const std::size_t layers = frames.size();

    if ((layers > 1) && (!visible || analytic || approximate)) {
        outcome = Outcome { Status::Failed, "WavefrontGpu draws several passes into one batch only to shade them straight into the film" };

        return false;
    }

    std::shared_ptr<const GpuTracer::RasterScene> scene;

    if (gpu::GpuStatus s = tracer.rasterScene(scene); !s) {
        return fail("WavefrontGpu could not hold the scene for drawing", s);
    }

    const WavefrontRect& window = frame.window;
    const std::size_t count = static_cast<std::size_t>(rect.width) * rect.height;
    const WavefrontRasterPass& pass = frame.rasterPass;
    const KernelRayGenParams rayGen = makeRayGenParams(frame, rect);
    KernelRasterHitsParams params {};

    std::copy(std::begin(rayGen.nearAtCentre), std::end(rayGen.nearAtCentre), params.nearAtCentre);
    std::copy(std::begin(rayGen.nearPerX), std::end(rayGen.nearPerX), params.nearPerX);
    std::copy(std::begin(rayGen.nearPerY), std::end(rayGen.nearPerY), params.nearPerY);
    std::copy(std::begin(rayGen.farAtCentre), std::end(rayGen.farAtCentre), params.farAtCentre);
    std::copy(std::begin(rayGen.farPerX), std::end(rayGen.farPerX), params.farPerX);
    std::copy(std::begin(rayGen.farPerY), std::end(rayGen.farPerY), params.farPerY);
    params.time = pass.time;
    params.weight = pass.weight;
    params.jitterX = pass.jitter[0];
    params.jitterY = pass.jitter[1];
    params.count = static_cast<std::uint32_t>(count);
    params.batchRow = rect.y - window.y;
    params.windowWidth = window.width;
    params.windowHeight = window.height;
    storeAddress(scene->hitTables ? scene->hitTables->deviceAddress(device) : 0, params.tablesLow, params.tablesHigh);

    std::vector<PXR_NS::GfMatrix4d> viewProjections;

    viewProjections.reserve(layers);
    for (const WavefrontFrame& layer : frames) {
        viewProjections.push_back(layer.worldToView * layer.projection);
    }

    std::uint32_t side = std::max<std::uint32_t>(device.info().maxImageDimension2D, 1);

    if (rasterTileLimit > 0) {
        side = std::min(side, rasterTileLimit);
    }

    const int step = static_cast<int>(std::min<std::uint32_t>(side, static_cast<std::uint32_t>(std::numeric_limits<int>::max())));
    const std::atomic<bool>& stop = rec.stop();
    // Every call after a context's abort check has fired fails, not only the one that ran it: a stop that lands
    // between draws and the rebuild must still end the frame as stopped rather than as failed.
    const auto failUnlessStopped = [this, &stop](const std::string& what, const gpu::GpuStatus& s) {
        return (s.aborted || stop.load(std::memory_order_relaxed)) ? stopped() : fail(what, s);
    };
    // The parts of the batch, in pixels from its corner, drawn from this pass's visibility buffers: all of it, or
    // with a frame's lists only the tiles whose lists could not be trusted.
    std::vector<WavefrontRect> parts;

    if (analytic) {
        WavefrontAnalyticTarget target;
        bool halted = false;

        target.rays = rays;
        target.weights = weights;
        target.hitValues = hitValues;
        target.hitIds = hitIds;
        target.cutouts = cutouts;
        target.pass = analyticPass;
        if (utilityProfile::enabled()) {
            const bool plans = analyticPass == 0 && analytic->planSamples > 0;
            const std::uint32_t plan = plans ? takeTimestamp() : kNoTimestamp;
            const std::uint32_t resolve = takeTimestamp();

            target.timestamps = timestamps;
            if (plan != kNoTimestamp) {
                target.planTimestamp = 2 * plan;
                rec.addStageTimestamp(plan, utilityProfile::Stage::AnalyticPlan);
            }
            if (resolve != kNoTimestamp) {
                target.resolveTimestamp = 2 * resolve;
                rec.addStageTimestamp(resolve, utilityProfile::Stage::AnalyticResolve);
            }
        }
        if (cutouts) {
            target.cutoutTables = { &tables.addresses.buffer(), &tables.materials.buffer(), &tables.textureBindings.buffer(),
                                    &tables.images.buffer(), &tables.projections.buffer() };
        }
        if (gpu::GpuStatus s = wavefrontRecordAnalyticHits(rec.ctx(), analyticKernels, analytic, frame, rect, target, stop, parts, halted); !s || halted) {
            return halted ? stopped() : failUnlessStopped("WavefrontGpu could not rebuild a pass's hits from its lists", s);
        }
        if (parts.empty()) {
            return true;
        }
    } else {
        WavefrontRect whole;

        whole.width = rect.width;
        whole.height = rect.height;
        parts.push_back(whole);
    }

    std::vector<WavefrontRect> tiles;

    for (const WavefrontRect& part : parts) {
        for (int y = 0; y < part.height; y += step) {
            for (int x = 0; x < part.width; x += step) {
                WavefrontRect tile;

                tile.x = part.x + x;
                tile.y = part.y + y;
                tile.width = std::min(step, part.width - x);
                tile.height = std::min(step, part.height - y);
                tiles.push_back(tile);
            }
        }
    }

    // A frame's lists keep drawing the tiles they could not be trusted with in a submission of their own, so that
    // those hits and the ones the lists rebuild land in the order they always have.
    const bool fused = rec.fused() && !analytic;
    std::unique_ptr<gpu::GpuRecordContext> apart;

    if (stop.load(std::memory_order_relaxed)) {
        return stopped();
    }
    if (!fused) {
        if (gpu::GpuStatus s = gpu::GpuRecordContext::createRaster(registry, apart, &pool, pipelines); !s) {
            return fail("WavefrontGpu could not create a raster context", s);
        }
    }

    gpu::GpuRecordContext& ctx = fused ? rec.ctx() : *apart;
    const auto scratchFor = [fused, &rec, &ctx](VkDeviceSize bytes, gpu::GpuBuffer*& out) {
        return fused ? rec.scratch(bytes, out) : ctx.scratch(bytes, out);
    };
    // Cleared once the draws are recorded, so that the rest of the submission's work records as before.
    struct ClearsAbortCheck {
        explicit ClearsAbortCheck(gpu::GpuRecordContext& on)
            : ctx(on)
        {
        }
        ~ClearsAbortCheck() { ctx.setAbortCheck({}); }
        gpu::GpuRecordContext& ctx;
    };
    std::optional<ClearsAbortCheck> clearsCheck;

    ctx.setAbortCheck([&stop]() {
        return stop.load(std::memory_order_relaxed);
    });
    if (fused) {
        clearsCheck.emplace(ctx);
    }

    const std::uint32_t rasterTimestamp = fused ? kNoTimestamp : takeRasterTimestamp();
    const std::uint32_t fusedTimestamp = (fused && utilityProfile::enabled()) ? takeTimestamp() : kNoTimestamp;

    if (rasterTimestamp != kNoTimestamp) {
        if (device.info().hostQueryReset) {
            vkResetQueryPool(device.device(), rasterTimestamps, 2 * rasterTimestamp, 2);
        } else {
            ctx.resetQueries(rasterTimestamps, 2 * rasterTimestamp, 2);
        }
        ctx.writeTimestamp(rasterTimestamps, 2 * rasterTimestamp);
    }
    if (fusedTimestamp != kNoTimestamp) {
        ctx.resetQueries(timestamps, 2 * fusedTimestamp, 2);
        ctx.writeTimestamp(timestamps, 2 * fusedTimestamp);
    }

    std::vector<std::array<const gpu::GpuBuffer*, 6>> cutoutBuffers(layers);

    if (cutouts) {
        for (std::size_t layer = 0; layer < layers; ++layer) {
            KernelCutoutFrame cutoutFrame {};
            const KernelRayGenParams camera = makeRayGenParams(frames[layer], rect);
            const KernelShadeParams shade = makeShadeParams(frames[layer], static_cast<std::uint32_t>(count));
            gpu::GpuBuffer* frameBuffer = nullptr;

            std::copy(std::begin(camera.nearAtCentre), std::end(camera.nearAtCentre), cutoutFrame.nearAtCentre);
            std::copy(std::begin(camera.nearPerX), std::end(camera.nearPerX), cutoutFrame.nearPerX);
            std::copy(std::begin(camera.nearPerY), std::end(camera.nearPerY), cutoutFrame.nearPerY);
            std::copy(std::begin(camera.farAtCentre), std::end(camera.farAtCentre), cutoutFrame.farAtCentre);
            std::copy(std::begin(camera.farPerX), std::end(camera.farPerX), cutoutFrame.farPerX);
            std::copy(std::begin(camera.farPerY), std::end(camera.farPerY), cutoutFrame.farPerY);
            std::copy(std::begin(shade.pixelFootprint), std::end(shade.pixelFootprint), cutoutFrame.pixelFootprint);
            cutoutFrame.jitterX = frames[layer].rasterPass.jitter[0];
            cutoutFrame.jitterY = frames[layer].rasterPass.jitter[1];
            cutoutFrame.windowWidth = params.windowWidth;
            cutoutFrame.windowHeight = params.windowHeight;
            if (gpu::GpuStatus s = scratchFor(sizeof(cutoutFrame), frameBuffer); !s) {
                return fail("WavefrontGpu could not hold the camera of a visibility pass", s);
            }
            if (gpu::GpuStatus s = ctx.updateBuffer(*frameBuffer, 0, std::as_bytes(std::span(&cutoutFrame, 1))); !s) {
                return failUnlessStopped("WavefrontGpu could not set the camera of a visibility pass", s);
            }
            cutoutBuffers[layer] = { &tables.addresses.buffer(), &tables.materials.buffer(), &tables.textureBindings.buffer(),
                                     &tables.images.buffer(), &tables.projections.buffer(), frameBuffer };
        }
        // The draws read the tables, so their copies go ahead of them on the device. On the compute queue the
        // draws' own barrier orders them after the copies; another queue waits for them. Draws recorded after
        // the copies need neither.
        if (!fused && rec.holdsTableCopies() && !rec.submitTableCopies()) {
            return false;
        }
        if (!fused && tablesCopied && !device.info().graphicsSharesComputeQueue) {
            ctx.waitTimeline(tablesCopied);
            ctx.hold(tablesCopiedHolder);
        }
    }
    // The camera of the approximate step this pass draws, whose motion each tile writes beside its visibility.
    gpu::GpuBuffer* approximateFrame = nullptr;

    if (approximate) {
        KernelApproximateVelocityFrame velocityFrame = approximate->frame;

        std::copy(std::begin(params.nearAtCentre), std::end(params.nearAtCentre), velocityFrame.nearAtCentre);
        std::copy(std::begin(params.nearPerX), std::end(params.nearPerX), velocityFrame.nearPerX);
        std::copy(std::begin(params.nearPerY), std::end(params.nearPerY), velocityFrame.nearPerY);
        std::copy(std::begin(params.farAtCentre), std::end(params.farAtCentre), velocityFrame.farAtCentre);
        std::copy(std::begin(params.farPerX), std::end(params.farPerX), velocityFrame.farPerX);
        std::copy(std::begin(params.farPerY), std::end(params.farPerY), velocityFrame.farPerY);
        velocityFrame.time = pass.time;
        velocityFrame.jitterX = pass.jitter[0];
        velocityFrame.jitterY = pass.jitter[1];
        velocityFrame.window[0] = window.width;
        velocityFrame.window[1] = window.height;
        velocityFrame.tables[0] = params.tablesLow;
        velocityFrame.tables[1] = params.tablesHigh;
        if (gpu::GpuStatus s = scratchFor(sizeof(velocityFrame), approximateFrame); !s) {
            return fail("WavefrontGpu could not hold the camera of an approximate step", s);
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*approximateFrame, 0, std::as_bytes(std::span(&velocityFrame, 1))); !s) {
            return failUnlessStopped("WavefrontGpu could not set the camera of an approximate step", s);
        }
        // The step before may still be reading the motion this pass overwrites.
        ctx.computeBarrier();
        ctx.hold(approximate);
    }
    for (const WavefrontRect& tile : tiles) {
        const int tileX = tile.x;
        const int tileY = tile.y;
        const int tileWidth = tile.width;
        const int tileHeight = tile.height;
        const std::size_t texels = static_cast<std::size_t>(tileWidth) * tileHeight;

        if (stop.load(std::memory_order_relaxed)) {
            return stopped();
        }
        if (!visibilityColour || visibilityColour->desc().width != static_cast<std::uint32_t>(tileWidth) || visibilityColour->desc().height != static_cast<std::uint32_t>(tileHeight)) {
            // The tiles before this one drew into the attachments the context has recorded so far.
            if (visibilityColour) {
                ctx.hold(std::shared_ptr<gpu::GpuTexture>(std::move(visibilityColour)));
            }
            if (visibilityDepth) {
                ctx.hold(std::shared_ptr<gpu::GpuTexture>(std::move(visibilityDepth)));
            }
            visibilityColour.reset();
            visibilityDepth.reset();
            if (gpu::GpuStatus s = gpu::GpuTexture::createAttachment(device, tileWidth, tileHeight, VK_FORMAT_R32G32_UINT, visibilityColour); !s) {
                return fail("WavefrontGpu could not hold a visibility buffer", s);
            }
            if (gpu::GpuStatus s = gpu::GpuTexture::createDepthAttachment(device, tileWidth, tileHeight, visibilityDepth); !s) {
                visibilityColour.reset();

                return fail("WavefrontGpu could not hold the depth of a visibility buffer", s);
            }
        }

        const VkDeviceSize layerBytes = static_cast<VkDeviceSize>(texels) * 2 * sizeof(std::uint32_t);
        gpu::GpuBuffer* visibility = nullptr;

        if (gpu::GpuStatus s = scratchFor(layers * layerBytes, visibility); !s) {
            return fail("WavefrontGpu could not hold the visibility of " + std::to_string(texels) + " pixels", s);
        }
        for (std::size_t layer = 0; layer < layers; ++layer) {
            const WavefrontRasterPass& layerPass = frames[layer].rasterPass;
            GpuTracer::VisibilityPass visibilityPass;
            const PXR_NS::GfMatrix4d tileViewProjection = viewProjections[layer] * tileClip(window, tileX, rect.y - window.y + tileY, tileWidth, tileHeight);

            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    visibilityPass.viewProjection[r][c] = static_cast<float>(tileViewProjection[r][c]);
                }
            }
            visibilityPass.jitter[0] = layerPass.jitter[0];
            visibilityPass.jitter[1] = layerPass.jitter[1];
            visibilityPass.time = layerPass.time;
            if (cutouts) {
                visibilityPass.cutoutBuffers = cutoutBuffers[layer];
                visibilityPass.origin[0] = tileX;
                visibilityPass.origin[1] = params.batchRow + tileY;
            }
            if (gpu::GpuStatus s = ctx.beginRasterUint(*visibilityColour, { Tracer::kNoHit, Tracer::kNoHit, 0u, 0u }, visibilityDepth.get(), 1.0f); !s) {
                return failUnlessStopped("WavefrontGpu could not begin a visibility pass", s);
            }
            if (gpu::GpuStatus s = tracer.recordVisibility(ctx, visibilityPass); !s) {
                return failUnlessStopped("WavefrontGpu could not draw a visibility pass", s);
            }
            if (gpu::GpuStatus s = ctx.endRaster(); !s) {
                return failUnlessStopped("WavefrontGpu could not end a visibility pass", s);
            }
            if (gpu::GpuStatus s = ctx.copyToImage(*visibility, layer * layerBytes); !s) {
                return failUnlessStopped("WavefrontGpu could not read a visibility buffer", s);
            }
        }
        if (approximateFrame) {
            KernelApproximateVelocityParams velocityParams {};

            velocityParams.tileX = tileX;
            velocityParams.tileY = tileY;
            velocityParams.tileWidth = tileWidth;
            velocityParams.tileHeight = tileHeight;
            velocityParams.batchRow = params.batchRow;

            const std::array<gpu::GpuBinding, 3> velocityBindings = {
                gpu::GpuBinding::storage(0, *approximateFrame), gpu::GpuBinding::storage(1, *visibility),
                gpu::GpuBinding::storage(2, approximate->velocity.buffer())
            };

            if (gpu::GpuStatus s = ctx.dispatchBindings(approximateVelocityKernel, velocityBindings, std::as_bytes(std::span(&velocityParams, 1)), { static_cast<std::uint32_t>(texels), 1, 1 }); !s) {
                return failUnlessStopped("WavefrontGpu could not take the motion of a visibility pass", s);
            }
        }

        if (visible) {
            visible->push_back(VisibleTile { tile, visibility });
            continue;
        }

        params.tileX = tileX;
        params.tileY = tileY;
        params.tileWidth = tileWidth;
        params.tileHeight = tileHeight;

        const std::array<gpu::GpuBinding, 5> bindings = {
            gpu::GpuBinding::storage(0, *rays), gpu::GpuBinding::storage(1, *weights), gpu::GpuBinding::storage(2, *hitValues),
            gpu::GpuBinding::storage(3, *hitIds), gpu::GpuBinding::storage(4, *visibility)
        };

        const std::uint32_t hitsTimestamp = (fused && utilityProfile::enabled()) ? takeTimestamp() : kNoTimestamp;

        if (hitsTimestamp != kNoTimestamp) {
            ctx.resetQueries(timestamps, 2 * hitsTimestamp, 2);
            ctx.writeTimestamp(timestamps, 2 * hitsTimestamp);
        }
        {
            const utilityProfile::Scope timedHits(utilityProfile::Stage::RasterHits);

            if (gpu::GpuStatus s = ctx.dispatchBindings(rasterHitsKernel, bindings, std::as_bytes(std::span(&params, 1)), { static_cast<std::uint32_t>(texels), 1, 1 }); !s) {
                return failUnlessStopped("WavefrontGpu could not rebuild the hits of a visibility pass", s);
            }
        }
        if (hitsTimestamp != kNoTimestamp) {
            ctx.writeTimestamp(timestamps, 2 * hitsTimestamp + 1);
            rec.addStageTimestamp(hitsTimestamp, utilityProfile::Stage::RasterHits);
        }
    }

    if (fused) {
        if (fusedTimestamp != kNoTimestamp) {
            ctx.writeTimestamp(timestamps, 2 * fusedTimestamp + 1);
            rec.addStageTimestamp(fusedTimestamp, utilityProfile::Stage::Raster);
        }

        return true;
    }

    std::shared_ptr<PendingRaster> pending = std::make_shared<PendingRaster>(device);

    if (gpu::GpuStatus s = device.createTimelineSemaphore(0, pending->semaphore); !s) {
        return fail("WavefrontGpu could not create the semaphore of a visibility pass", s);
    }
    if (rasterTimestamp != kNoTimestamp) {
        ctx.writeTimestamp(rasterTimestamps, 2 * rasterTimestamp + 1);
        rasterTimestampHolders[rasterTimestamp] = pending;
    }

    const gpu::TimelineValue drawn { pending->semaphore, 1 };
    gpu::GpuStatus submitted;

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::RasterSubmitWait);

        submitted = ctx.submit({}, drawn, [&stop]() { return stop.load(std::memory_order_relaxed); });
    }
    noteSubmission();
    // An aborted context still submits the signal, and the semaphore must outlive it.
    pending->signalled = submitted || submitted.aborted;
    if (!submitted) {
        return failUnlessStopped("WavefrontGpu could not draw a visibility pass", submitted);
    }
    pending->ctx = std::move(apart);
    // The compute work waits on the device rather than the host, and holds the raster context until it is done.
    rec.ctx().waitTimeline(drawn);
    rec.ctx().hold(pending);
    if (rasterTimestamp != kNoTimestamp) {
        rec.addRasterTimestamp(rasterTimestamp);
    }

    return true;
}

bool
WavefrontGpu::Implementation::fusesRasterShading(const WavefrontFrame& frame,
                                                 const WavefrontAovs& hostAovs) const
{
    // A frame a light, a shadow or a bounce reaches needs the batch's hits for its later stages, and the host's
    // AOVs need its planes in memory to read back.
    return fusedRasterShading && rasterShadeKernel && frame.raster && untraced && !analytic && frame.mapping == WavefrontMapping::Camera && !hostAovs.any();
}

bool
WavefrontGpu::Implementation::shadeRasterBatch(std::span<const WavefrontFrame> frames,
                                               const WavefrontRect& rect,
                                               Recorder& rec,
                                               UtilityRenderBuffer& deviceColor,
                                               UtilityDeviceAovs* deviceAovs,
                                               std::uint32_t& deepest)
{
    const WavefrontFrame& frame = frames.front();
    const std::size_t layers = frames.size();
    const std::size_t count = static_cast<std::size_t>(rect.width) * rect.height;
    const std::string rayCount = std::to_string(count) + " rays";
    std::shared_ptr<const GpuTracer::RasterScene> scene;

    if (gpu::GpuStatus s = tracer.rasterScene(scene); !s) {
        return fail("WavefrontGpu could not hold the scene for drawing", s);
    }
    rec.beginBatch();
    if (layers > kKernelRasterShadeMaxLayers) {
        outcome = Outcome { Status::Failed, "WavefrontGpu shades at most " + std::to_string(kKernelRasterShadeMaxLayers) + " passes of a batch at once" };

        return false;
    }
    // Charged as the unfused batch's stages are, and all at once: a submission split between the draws and the
    // shading would free the visibility buffers it reads.
    if (!rec.reserve(3 * count * layers)) {
        return false;
    }

    std::vector<VisibleTile> visible;

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::Raster);

        if (!rasterHits(frames, rect, rec, nullptr, nullptr, nullptr, nullptr, shadeTables.hasHoles(), &visible)) {
            return false;
        }
    }

    std::vector<KernelRasterShadeFrame> values(layers);

    for (std::size_t layer = 0; layer < layers; ++layer) {
        const WavefrontFrame& at = frames[layer];
        const KernelRayGenParams rayGen = makeRayGenParams(at, rect);
        const KernelShadeParams shade = makeShadeParams(at, static_cast<std::uint32_t>(count));
        const WavefrontRasterPass& pass = at.rasterPass;
        KernelRasterShadeFrame& value = values[layer];

        std::copy(std::begin(rayGen.nearAtCentre), std::end(rayGen.nearAtCentre), value.nearAtCentre);
        std::copy(std::begin(rayGen.nearPerX), std::end(rayGen.nearPerX), value.nearPerX);
        std::copy(std::begin(rayGen.nearPerY), std::end(rayGen.nearPerY), value.nearPerY);
        std::copy(std::begin(rayGen.farAtCentre), std::end(rayGen.farAtCentre), value.farAtCentre);
        std::copy(std::begin(rayGen.farPerX), std::end(rayGen.farPerX), value.farPerX);
        std::copy(std::begin(rayGen.farPerY), std::end(rayGen.farPerY), value.farPerY);
        std::copy(std::begin(shade.projection), std::end(shade.projection), value.projection);
        std::copy(std::begin(shade.pixelFootprint), std::end(shade.pixelFootprint), value.pixelFootprint);
        value.time = pass.time;
        value.weight = pass.weight;
        value.jitterX = pass.jitter[0];
        value.jitterY = pass.jitter[1];
        value.viewZAtNear = shade.viewZAtNear;
        value.viewZAtFar = shade.viewZAtFar;
        value.window[0] = at.window.width;
        value.window[1] = at.window.height;
        value.window[2] = rect.y - at.window.y;
        value.window[3] = rect.x;
        storeAddress(scene->hitTables ? scene->hitTables->deviceAddress(device) : 0, value.scene[0], value.scene[1]);
        value.scene[2] = shadeTables.lightCount();
        value.scene[3] = (wavefrontShowsBackground(at, shadeTables) ? kKernelRasterShadeBackground : 0u) | (constantProject3D ? kKernelRasterShadeConstantPlate : 0u);
    }

    gpu::GpuBuffer* frameBuffer = nullptr;

    if (gpu::GpuStatus s = rec.scratch(layers * sizeof(KernelRasterShadeFrame), frameBuffer); !s) {
        return fail("WavefrontGpu could not hold the camera of " + rayCount, s);
    }

    gpu::GpuRecordContext& ctx = rec.ctx();
    const std::atomic<bool>& stop = rec.stop();
    bool halted = false;
    const auto record = [&](const UtilityDeviceFilmTarget& film, const UtilityDevicePicksTarget* picks) -> gpu::GpuStatus {
        for (KernelRasterShadeFrame& value : values) {
            std::copy(std::begin(film.clearValue), std::end(film.clearValue), value.clearValue);
            if (picks) {
                value.picks[0] = picks->first;
                value.picks[1] = picks->fresh;
                value.picks[2] = picks->pixels;
                value.picks[3] = static_cast<std::uint32_t>(rect.width);
                std::copy(std::begin(picks->planes), std::end(picks->planes), value.pickPlanes);
                std::copy(std::begin(picks->misses), std::end(picks->misses), value.pickMisses);
            }
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*frameBuffer, 0, std::as_bytes(std::span(values))); !s) {
            return s;
        }
        for (const VisibleTile& drawn : visible) {
            const WavefrontRect& tile = drawn.tile;
            const std::int64_t top = static_cast<std::int64_t>(rect.y) + tile.y;
            KernelRasterShadeParams params {};
            bool picked = picks == nullptr;

            if (stop.load(std::memory_order_relaxed)) {
                halted = true;

                return gpu::GpuStatus();
            }
            params.tileX = tile.x;
            params.tileY = tile.y;
            params.tileWidth = tile.width;
            params.tileHeight = tile.height;
            params.filmWidth = film.width;

            const auto dispatch = [&](std::uint32_t first, std::uint32_t rows, std::uint32_t writes) {
                const std::array<gpu::GpuBinding, 11> bindings = {
                    gpu::GpuBinding::storage(0, *frameBuffer),
                    gpu::GpuBinding::storage(1, *drawn.visibility),
                    gpu::GpuBinding::storage(2, tables.addresses.buffer()),
                    gpu::GpuBinding::storage(3, tables.materials.buffer()),
                    gpu::GpuBinding::storage(4, tables.textureBindings.buffer()),
                    gpu::GpuBinding::storage(5, tables.images.buffer()),
                    gpu::GpuBinding::storage(6, tables.projections.buffer()),
                    gpu::GpuBinding::storage(7, tables.lights.buffer()),
                    film.pixelsBand(8, first, rows),
                    film.accumulationBand(9, first, rows),
                    picks ? gpu::GpuBinding::storage(10, *picks->picks, 0, picks->bytes) : gpu::GpuBinding::storage(10, *frameBuffer),
                };

                params.filmRows = rows;
                params.filmY = static_cast<std::int32_t>(static_cast<std::int64_t>(rect.y) - first);
                params.writes = writes;
                params.layers = static_cast<std::uint32_t>(layers);

                return ctx.dispatchBindings(rasterShadeKernel, bindings, std::as_bytes(std::span(&params, 1)),
                                            { static_cast<std::uint32_t>(tile.width) * static_cast<std::uint32_t>(tile.height), 1, 1 });
            };

            // As the film's own scatter, one dispatch per band of the film the tile's rows reach.
            for (std::uint32_t first = 0; first < film.height; first += film.bandRows) {
                const std::uint32_t rows = std::min(film.bandRows, film.height - first);

                if ((top + tile.height <= first) || (top >= static_cast<std::int64_t>(first) + rows)) {
                    continue;
                }
                if (gpu::GpuStatus s = dispatch(first, rows, kKernelRasterShadeWritesFilm | (picked ? 0u : kKernelRasterShadeWritesPicks)); !s) {
                    return s;
                }
                picked = true;
            }
            if (!picked) {
                if (gpu::GpuStatus s = dispatch(0, std::min(film.bandRows, film.height), kKernelRasterShadeWritesPicks); !s) {
                    return s;
                }
            }
        }

        return gpu::GpuStatus();
    };

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::Shade);
        const std::uint32_t shadeTimestamp = utilityProfile::enabled() ? takeTimestamp() : kNoTimestamp;

        if (shadeTimestamp != kNoTimestamp) {
            ctx.resetQueries(timestamps, 2 * shadeTimestamp, 2);
            ctx.writeTimestamp(timestamps, 2 * shadeTimestamp);
        }

        const gpu::GpuStatus recorded = deviceColor.recordDeviceBatchWith(ctx, [&](const UtilityDeviceFilmTarget& film) {
            if (!deviceAovs) {
                return record(film, nullptr);
            }

            return deviceAovs->recordBatchWith(ctx, rect.y, rect.height, [&](const UtilityDevicePicksTarget& picks) {
                return record(film, &picks);
            });
        });

        if (halted || stop.load(std::memory_order_relaxed)) {
            return stopped();
        }
        if (!recorded) {
            return fail("WavefrontGpu could not shade a batch's visibility into the film", recorded);
        }
        if (shadeTimestamp != kNoTimestamp) {
            ctx.writeTimestamp(timestamps, 2 * shadeTimestamp + 1);
            rec.addStageTimestamp(shadeTimestamp, utilityProfile::Stage::Shade);
        }
    }
    ++fusedRasterBatches;
    deepest = 0;
    if (frame.passesMayRun) {
        rec.batchRecorded();
        if (keepsOpen(frame, rec)) {
            return true;
        }

        return rec.defer("WavefrontGpu could not render a batch of " + rayCount) && throttlePasses(rec.stop());
    }

    return rec.finish("WavefrontGpu could not render a batch of " + rayCount);
}

bool
WavefrontGpu::Implementation::buildAnalytic(const UtilityScene::Snapshot& snapshot,
                                            const std::vector<WavefrontFrame>& passes,
                                            const std::atomic<bool>& stop)
{
    std::vector<std::uint32_t> bins;

    analytic.reset();
    if (!wavefrontAnalyticBins(passes, bins)) {
        ++analyticStats.framesFallenBack;
        ++analyticStats.framesUnbinned;

        return true;
    }
    analyticKernels.registerWith(registry);

    const WavefrontRect window = passes.front().window;
    WavefrontAnalyticBuild build;

    build.device = &device;
    build.registry = &registry;
    build.pool = &pool;
    build.pipelines = pipelines;
    build.tracer = &tracer;
    build.kernels = analyticKernels;
    build.slotCount = analyticDrawn.slotCount;
    build.shading = analyticDrawn.shading;
    build.buckets = analyticDrawn.buckets;
    build.tileLimit = rasterTileLimit;
    build.tileSide = analyticDrawn.tileSide;
    build.jitters = analyticDrawn.jitters;
    build.spans = wavefrontAnalyticSpans(snapshot, static_cast<std::uint32_t>(bins.size()));
    // As rasterHits() is told for each pass.
    build.cutouts = untraced && shadeTables.hasHoles();
    build.tileClip = [window](int column, int row, int width, int height) {
        return tileClip(window, column, row, width, height);
    };

    const std::uint32_t timestamp = utilityProfile::enabled() ? takeRasterTimestamp() : kNoTimestamp;

    if (timestamp != kNoTimestamp) {
        build.timestamps = rasterTimestamps;
        build.firstTimestamp = 2 * timestamp;
    }

    std::shared_ptr<WavefrontAnalyticLists> lists;
    gpu::GpuStatus error;
    WavefrontAnalyticOutcome outcome;

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::AnalyticBuild);

        outcome = wavefrontBuildAnalyticLists(build, passes, bins, stop, lists, analyticStats, error);
    }
    switch (outcome) {
    case WavefrontAnalyticOutcome::Built:
        analytic = std::move(lists);
        ++analyticStats.frames;
        // The lists' draw was waited for, so its pair is written and free again.
        if (const std::uint64_t ns = readPair(rasterTimestamps, timestamp, rasterTimestampMask); ns > 0) {
            utilityProfile::addGpuTime(utilityProfile::Stage::AnalyticBuild, static_cast<double>(ns) / 1e6);
        }

        return true;
    case WavefrontAnalyticOutcome::FallBack:
        ++analyticStats.framesFallenBack;

        return true;
    case WavefrontAnalyticOutcome::Stopped:
        return stopped();
    case WavefrontAnalyticOutcome::Failed:
        break;
    }

    return fail("WavefrontGpu could not draw the lists of a motion-blurred frame", error);
}

bool
WavefrontGpu::Implementation::renderBatch(std::span<const WavefrontFrame> frames,
                                          const WavefrontRect& rect,
                                          Recorder& rec,
                                          WavefrontFilm& film,
                                          UtilityRenderBuffer* deviceColor,
                                          UtilityDeviceAovs* deviceAovs,
                                          std::uint32_t& deepest)
{
    const WavefrontFrame& frame = frames.front();

    const std::size_t count = static_cast<std::size_t>(rect.width) * rect.height;
    const std::array<std::uint32_t, 3> threads = { static_cast<std::uint32_t>(count), 1, 1 };
    WavefrontAovs aovs = film.aovs();

    aovs.mask &= wavefrontProducedAovs().mask;

    if (deviceColor) {
        aovs.set(UtilityAov::Color, false);
    }
    if (deviceAovs) {
        for (UtilityAov aov : { UtilityAov::Depth, UtilityAov::PrimId, UtilityAov::InstanceId }) {
            if (deviceAovs->layout().has(aov)) {
                aovs.set(aov, false);
            }
        }
    }
    if (deviceColor && fusesRasterShading(frame, aovs)) {
        return shadeRasterBatch(frames, rect, rec, *deviceColor, deviceAovs, deepest);
    }
    if (frames.size() > 1) {
        outcome = Outcome { Status::Failed, "WavefrontGpu draws several passes into one batch only to shade them straight into the film" };

        return false;
    }
    passShadedFused = false;
    if (!reserveReadback(count, aovs)) {
        return false;
    }
    rec.beginBatch();

    gpu::GpuBuffer* rays = nullptr;
    gpu::GpuBuffer* weights = nullptr;
    gpu::GpuBuffer* hitValues = nullptr;
    gpu::GpuBuffer* hitIds = nullptr;
    gpu::GpuBuffer* color = nullptr;
    gpu::GpuBuffer* depth = nullptr;
    gpu::GpuBuffer* primId = nullptr;
    gpu::GpuBuffer* instanceId = nullptr;
    const std::string rayCount = std::to_string(count) + " rays";

    if (gpu::GpuStatus s = rec.scratch(kRayArrays * count * sizeof(float), rays); !s) {
        return fail("WavefrontGpu could not hold a batch of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(count * sizeof(float), weights); !s) {
        return fail("WavefrontGpu could not hold the sample weights of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(float), hitValues); !s) {
        return fail("WavefrontGpu could not hold the hits of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(std::uint32_t), hitIds); !s) {
        return fail("WavefrontGpu could not hold the hit ids of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(count * 4 * sizeof(float), color); !s) {
        return fail("WavefrontGpu could not hold the colours of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(count * sizeof(float), depth); !s) {
        return fail("WavefrontGpu could not hold the depths of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(count * sizeof(std::int32_t), primId); !s) {
        return fail("WavefrontGpu could not hold the prim ids of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(count * sizeof(std::int32_t), instanceId); !s) {
        return fail("WavefrontGpu could not hold the instance ids of " + rayCount, s);
    }

    const std::uint32_t dataAovs = wavefrontDataAovs(aovs);
    const std::uint32_t lightGroups = wavefrontLightGroupCount(aovs);
    const bool splits = wavefrontSplitsLighting(aovs);
    gpu::GpuBuffer* aovOut = nullptr;
    gpu::GpuBuffer* cameraRows = nullptr;
    gpu::GpuBuffer* groupPlanes = nullptr;
    const std::array<float, kKernelCameraRows * 4> cameraRowValues = wavefrontCameraRows(frame);
    const std::vector<std::uint32_t> groupPlaneValues = lightGroups > 0 ? wavefrontLightGroupPlanes(shadeTables, aovs) : std::vector<std::uint32_t>(1, kKernelNoLightGroup);

    // Vulkan has no zero-sized buffer, and the shading binds these whether or not it writes them.
    if (gpu::GpuStatus s = rec.scratch(std::max<std::size_t>(count * wavefrontAovFloats(aovs), 4) * sizeof(float), aovOut); !s) {
        return fail("WavefrontGpu could not hold the AOVs of " + rayCount, s);
    }
    if (gpu::GpuStatus s = rec.scratch(sizeof(cameraRowValues), cameraRows); !s) {
        return fail("WavefrontGpu could not hold the camera of " + rayCount, s);
    }
    if (dataAovs != 0) {
        if (gpu::GpuStatus s = rec.ctx().updateBuffer(*cameraRows, 0, std::as_bytes(std::span(cameraRowValues))); !s) {
            return fail("WavefrontGpu could not set the camera of " + rayCount, s);
        }
    }
    if (gpu::GpuStatus s = rec.scratch(groupPlaneValues.size() * sizeof(std::uint32_t), groupPlanes); !s) {
        return fail("WavefrontGpu could not hold the light groups of " + rayCount, s);
    }
    if (lightGroups > 0) {
        if (gpu::GpuStatus s = rec.ctx().updateBuffer(*groupPlanes, 0, std::as_bytes(std::span(groupPlaneValues))); !s) {
            return fail("WavefrontGpu could not set the light groups of " + rayCount, s);
        }
    }

    const KernelRayGenParams rayGenParams = makeRayGenParams(frame, rect);

    if (!rec.reserve(2 * count)) {
        return false;
    }
    if (frame.mapping == WavefrontMapping::UvUnwrap) {
        const utilityProfile::Scope timed(utilityProfile::Stage::RayGenIntersect);
        const std::array<gpu::GpuBinding, 5> bindings = {
            gpu::GpuBinding::storage(0, *rays), gpu::GpuBinding::storage(1, *weights), gpu::GpuBinding::storage(2, *hitValues),
            gpu::GpuBinding::storage(3, *hitIds), gpu::GpuBinding::storage(4, unwrapAddresses.buffer())
        };

        if (gpu::GpuStatus s = rec.ctx().dispatchBindings(rayGenUvKernel, bindings, std::as_bytes(std::span(&rayGenParams, 1)), threads); !s) {
            return fail("WavefrontGpu could not generate rays", s);
        }
    } else if (frame.raster) {
        const utilityProfile::Scope timed(utilityProfile::Stage::Raster);

        if (!rasterHits(frames, rect, rec, rays, weights, hitValues, hitIds, untraced && shadeTables.hasHoles())) {
            return false;
        }
    } else {
        const utilityProfile::Scope timed(utilityProfile::Stage::RayGenIntersect);
        const std::array<gpu::GpuBinding, 3> bindings = { gpu::GpuBinding::storage(0, *rays), gpu::GpuBinding::storage(1, *weights), gpu::GpuBinding::storage(2, cameraStepsBuffer.buffer()) };

        if (gpu::GpuStatus s = rec.ctx().dispatchBindings(rayGenKernel, bindings, std::as_bytes(std::span(&rayGenParams, 1)), threads); !s) {
            return fail("WavefrontGpu could not generate rays", s);
        }
        rec.ctx().computeBarrier();
        if (gpu::GpuStatus s = tracer.recordIntersect(rec.ctx(), *rays, static_cast<std::uint32_t>(count), *hitValues, *hitIds); !s) {
            return fail("WavefrontGpu could not intersect", s);
        }
    }
    rec.ctx().computeBarrier();

    KernelShadeParams shadeParams = makeShadeParams(frame, static_cast<std::uint32_t>(count));
    // An untraced frame's visibility pass left its holes undrawn, and nothing its lights or bounces would add shows.
    const bool holes = !untraced && shadeTables.hasHoles();
    const bool transmission = shadeTables.hasTransmission();
    // Shadow rays then take closest hits, so that a hole or a transmissive surface lets them go on.
    const bool resolveShadows = !untraced && (holes || transmission);
    const std::uint32_t limit = untraced ? 0u : wavefrontBounceLimit(frame, transmission);
    KernelResolveParams resolveParams {};
    ResolveScratch scratch;

    if ((limit > 0 || resolveShadows) && !reserveFlagReadback(std::max<std::size_t>(limit, 1))) {
        return false;
    }

    resolveParams.linkWords = shadeTables.linkWords();
    if (holes) {
        const utilityProfile::Scope timed(utilityProfile::Stage::Resolve);

        std::copy(std::begin(shadeParams.pixelFootprint), std::end(shadeParams.pixelFootprint), std::begin(resolveParams.pixelFootprint));
        if (!reserveResolve(rec, count, frame.maxCutouts, scratch) || !recordResolve(rec, scratch, resolveParams, count, frame.maxCutouts, *rays, *hitValues, *hitIds, *rays, *rays, *rays)) {
            return false;
        }
    }

    // Each bounce reads its rays and paths from one queue and writes the next bounce's to the other.
    std::array<gpu::GpuBuffer*, 2> queueRays = { rays, rays };
    std::array<gpu::GpuBuffer*, 2> queuePaths = { rays, rays };
    gpu::GpuBuffer* bounceHitValues = rays;
    gpu::GpuBuffer* bounceHitIds = rays;
    // One word per bounce, ShadeSurface.slang's liveBounces.
    gpu::GpuBuffer* liveBounces = rays;

    if (limit > 0) {
        for (std::size_t q = 0; q < (limit > 1 ? 2u : 1u); ++q) {
            if (gpu::GpuStatus s = rec.scratch(kRayArrays * count * sizeof(float), queueRays[q]); !s) {
                return fail("WavefrontGpu could not hold the bounced rays of " + rayCount, s);
            }
            if (gpu::GpuStatus s = rec.scratch(count * sizeof(KernelPathState), queuePaths[q]); !s) {
                return fail("WavefrontGpu could not hold the paths of " + rayCount, s);
            }
        }
        if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(float), bounceHitValues); !s) {
            return fail("WavefrontGpu could not hold the bounced hits of " + rayCount, s);
        }
        if (gpu::GpuStatus s = rec.scratch(kHitArrays * count * sizeof(std::uint32_t), bounceHitIds); !s) {
            return fail("WavefrontGpu could not hold the bounced hit ids of " + rayCount, s);
        }
        if (holes && !scratch.retrace && !reserveResolve(rec, count, frame.maxCutouts, scratch)) {
            return false;
        }
        if (gpu::GpuStatus s = rec.scratch(limit * sizeof(std::uint32_t), liveBounces); !s) {
            return fail("WavefrontGpu could not hold the live flags of " + rayCount, s);
        }
        if (gpu::GpuStatus s = rec.ctx().fillBuffer(*liveBounces, limit * sizeof(std::uint32_t), 0u); !s) {
            return fail("WavefrontGpu could not clear the live flags", s);
        }
    }

    const std::uint32_t lightCount = shadeTables.lightCount();
    const std::uint64_t bindable = std::min(rec.ctx().maxScratchBytes(), rec.ctx().maxStorageBufferBytes()) / (kRayArrays * sizeof(float));
    const std::uint32_t batch = untraced ? 0u : static_cast<std::uint32_t>(std::min<std::uint64_t>({ lightCount, kLightBatch, std::max<std::uint64_t>(1, bindable / count) }));
    const std::size_t shadowCount = count * batch;
    gpu::GpuBuffer* shadowRays = rays;
    gpu::GpuBuffer* contributions = rays;
    gpu::GpuBuffer* shadowLights = rays;
    gpu::GpuBuffer* shadowLobes = rays;
    gpu::GpuBuffer* blocked = rays;
    gpu::GpuBuffer* shadowHitValues = rays;
    gpu::GpuBuffer* shadowHitIds = rays;
    ResolveScratch shadowScratch;

    if (batch > 0) {
        const std::string shadowRayCount = std::to_string(shadowCount) + " shadow rays";

        if (gpu::GpuStatus s = rec.scratch(kRayArrays * shadowCount * sizeof(float), shadowRays); !s) {
            return fail("WavefrontGpu could not hold a batch of " + shadowRayCount, s);
        }
        if (gpu::GpuStatus s = rec.scratch(shadowCount * 4 * sizeof(float), contributions); !s) {
            return fail("WavefrontGpu could not hold the contributions of " + shadowRayCount, s);
        }
        if (gpu::GpuStatus s = rec.scratch(shadowCount * sizeof(std::uint32_t), shadowLights); !s) {
            return fail("WavefrontGpu could not hold the lights of " + shadowRayCount, s);
        }
        if (splits) {
            if (gpu::GpuStatus s = rec.scratch(shadowCount * kKernelShadowLobeWords * sizeof(std::uint32_t), shadowLobes); !s) {
                return fail("WavefrontGpu could not hold the lobes of " + shadowRayCount, s);
            }
        }
        if (gpu::GpuStatus s = rec.scratch(shadowCount * sizeof(std::uint32_t), blocked); !s) {
            return fail("WavefrontGpu could not hold the occlusion of " + shadowRayCount, s);
        }
        if (resolveShadows) {
            if (gpu::GpuStatus s = rec.scratch(kHitArrays * shadowCount * sizeof(float), shadowHitValues); !s) {
                return fail("WavefrontGpu could not hold the hits of " + shadowRayCount, s);
            }
            if (gpu::GpuStatus s = rec.scratch(kHitArrays * shadowCount * sizeof(std::uint32_t), shadowHitIds); !s) {
                return fail("WavefrontGpu could not hold the hit ids of " + shadowRayCount, s);
            }
            if (!reserveResolve(rec, shadowCount, frame.maxCutouts, shadowScratch)) {
                return false;
            }
        }
    }

    shadeParams.lighting[1] = batch;
    shadeParams.lighting[2] = shadeTables.linkWords();
    shadeParams.lighting[3] = lightCount;
    shadeParams.pixels[0] = static_cast<std::uint32_t>(rect.x);
    shadeParams.pixels[1] = static_cast<std::uint32_t>(rect.y);
    shadeParams.pixels[2] = static_cast<std::uint32_t>(rect.width);
    shadeParams.bounce[1] = limit;
    shadeParams.aovs = dataAovs;
    shadeParams.aovLayout[1] = lightGroups;
    shadeParams.aovLayout[2] = lightGroups > 0 ? groupPlaneValues.back() : kKernelNoLightGroup;
    shadeParams.aovLayout[3] = constantProject3D ? 1u : 0u;

    const auto shadeBindingsOf = [&](const gpu::GpuBuffer& bounceRays,
                                     const gpu::GpuBuffer& bounceValues,
                                     const gpu::GpuBuffer& bounceIds,
                                     const gpu::GpuBuffer& paths,
                                     const gpu::GpuBuffer& nextRays,
                                     const gpu::GpuBuffer& nextPaths) {
        return std::array<gpu::GpuBinding, 24> {
            gpu::GpuBinding::storage(0, bounceRays),
            gpu::GpuBinding::storage(1, bounceValues),
            gpu::GpuBinding::storage(2, bounceIds),
            gpu::GpuBinding::storage(3, tables.addresses.buffer()),
            gpu::GpuBinding::storage(4, *color),
            gpu::GpuBinding::storage(5, *depth),
            gpu::GpuBinding::storage(6, *primId),
            gpu::GpuBinding::storage(7, *instanceId),
            gpu::GpuBinding::storage(8, tables.materials.buffer()),
            gpu::GpuBinding::storage(9, tables.textureBindings.buffer()),
            gpu::GpuBinding::storage(10, tables.images.buffer()),
            gpu::GpuBinding::storage(11, tables.projections.buffer()),
            gpu::GpuBinding::storage(12, tables.lights.buffer()),
            gpu::GpuBinding::storage(13, *shadowRays),
            gpu::GpuBinding::storage(14, *contributions),
            gpu::GpuBinding::storage(15, *shadowLights),
            gpu::GpuBinding::storage(16, paths),
            gpu::GpuBinding::storage(17, nextRays),
            gpu::GpuBinding::storage(18, nextPaths),
            gpu::GpuBinding::storage(19, *liveBounces),
            gpu::GpuBinding::storage(20, *aovOut),
            gpu::GpuBinding::storage(21, *cameraRows),
            gpu::GpuBinding::storage(22, *shadowLobes),
            gpu::GpuBinding::storage(23, *groupPlanes),
        };
    };
    const std::array<gpu::GpuBinding, 5> lightsBindings = {
        gpu::GpuBinding::storage(0, *color),
        gpu::GpuBinding::storage(1, *contributions),
        gpu::GpuBinding::storage(2, *blocked),
        gpu::GpuBinding::storage(3, *shadowLobes),
        gpu::GpuBinding::storage(4, *aovOut),
    };
    const KernelShadeLightsParams lightsParams { static_cast<std::uint32_t>(count), batch, dataAovs, lightGroups, static_cast<std::uint32_t>(count), { 0u, 0u, 0u } };
    const bool shadowLinked = shadeTables.occlusionFilter(nullptr).casterMasks != nullptr;
    const std::uint32_t linkWords = shadeTables.linkWords();
    // Shades a bounce's hits into the colour, every light batch, and on the first queues each path's next ray.
    const auto shade = [&](KernelShadeParams params, const std::array<gpu::GpuBinding, 24>& shadeBindings) -> bool {
        std::uint32_t first = 0;

        do {
            params.lighting[0] = first;
            if (!rec.reserve(count)) {
                return false;
            }
            if (gpu::GpuStatus s = rec.ctx().dispatchBindings(shadeKernel, shadeBindings, std::as_bytes(std::span(&params, 1)), threads); !s) {
                return fail("WavefrontGpu could not shade", s);
            }
            if (batch == 0) {
                break;
            }
            rec.ctx().computeBarrier();

            const std::uint32_t shadows = static_cast<std::uint32_t>(shadowCount);

            if (!rec.reserve(shadowCount)) {
                return false;
            }
            if (resolveShadows) {
                KernelResolveParams shadowParams = resolveParams;

                shadowParams.flags = kKernelResolveShadow | (shadowLinked ? kKernelResolveShadowLinked : 0u);
                if (gpu::GpuStatus s = tracer.recordIntersect(rec.ctx(), *shadowRays, shadows, *shadowHitValues, *shadowHitIds); !s) {
                    return fail("WavefrontGpu could not trace shadow rays", s);
                }
                rec.ctx().computeBarrier();
                if (!recordResolve(rec, shadowScratch, shadowParams, shadowCount, frame.maxCutouts, *shadowRays, *shadowHitValues, *shadowHitIds, *blocked, *shadowLights, *contributions)) {
                    return false;
                }
            } else {
                const gpu::GpuStatus traced = shadowLinked
                    ? tracer.recordOccludedFiltered(rec.ctx(), *shadowRays, shadows, *blocked, *shadowLights, tables.linkMasks.buffer(), 2 * linkWords, linkWords)
                    : tracer.recordOccluded(rec.ctx(), *shadowRays, shadows, *blocked);

                if (!traced) {
                    return fail("WavefrontGpu could not trace shadow rays", traced);
                }
                rec.ctx().computeBarrier();
            }
            if (!rec.reserve(count)) {
                return false;
            }
            if (gpu::GpuStatus s = rec.ctx().dispatchBindings(shadeLightsKernel, lightsBindings, std::as_bytes(std::span(&lightsParams, 1)), threads); !s) {
                return fail("WavefrontGpu could not add the lights", s);
            }
            rec.ctx().computeBarrier();
            first += batch;
        } while (first < lightCount);
        rec.ctx().computeBarrier();

        return true;
    };

    {
        const utilityProfile::Scope timed(utilityProfile::Stage::Shade);
        const std::uint32_t shadeTimestamp = utilityProfile::enabled() ? takeTimestamp() : kNoTimestamp;

        if (shadeTimestamp != kNoTimestamp) {
            rec.ctx().resetQueries(timestamps, 2 * shadeTimestamp, 2);
            rec.ctx().writeTimestamp(timestamps, 2 * shadeTimestamp);
        }
        if (!shade(shadeParams, shadeBindingsOf(*rays, *hitValues, *hitIds, *rays, *queueRays[0], *queuePaths[0]))) {
            return false;
        }
        if (shadeTimestamp != kNoTimestamp) {
            rec.ctx().writeTimestamp(timestamps, 2 * shadeTimestamp + 1);
            rec.addStageTimestamp(shadeTimestamp, utilityProfile::Stage::Shade);
        }
    }

    KernelResolveParams bounceResolve {};

    bounceResolve.linkWords = shadeTables.linkWords();
    // Bounce 1 goes ahead unread, so that a scene of one bounce waits only for the read after it.
    std::uint32_t ran = 0;
    std::optional<utilityProfile::Scope> timedBounces;

    if (limit > 0) {
        timedBounces.emplace(utilityProfile::Stage::Bounces);
    }
    for (std::uint32_t bounce = 1; bounce <= limit; ++bounce) {
        const std::size_t from = (bounce - 1) % 2;
        const std::size_t to = bounce % 2;
        KernelShadeParams bounceParams = shadeParams;

        if (bounce > 1 && rec.gates()) {
            if (!rec.openGate(*liveBounces, bounce - 1)) {
                return false;
            }
        } else if (bounce > 1) {
            const std::uint32_t* live = nullptr;

            if (!readFlags(rec, *liveBounces, bounce - 1, 1, live)) {
                return false;
            }
            if (live[0] == 0) {
                break;
            }
        }
        if (!rec.reserve(count)) {
            return false;
        }
        // A path that has ended has a ray the tracer misses, and which the shading ends again.
        if (gpu::GpuStatus s = tracer.recordIntersect(rec.ctx(), *queueRays[from], static_cast<std::uint32_t>(count), *bounceHitValues, *bounceHitIds); !s) {
            return fail("WavefrontGpu could not trace bounced rays", s);
        }
        rec.ctx().computeBarrier();
        if (holes && !recordResolve(rec, scratch, bounceResolve, count, frame.maxCutouts, *queueRays[from], *bounceHitValues, *bounceHitIds, *rays, *rays, *rays)) {
            return false;
        }
        bounceParams.bounce[0] = bounce;
        if (!shade(bounceParams, shadeBindingsOf(*queueRays[from], *bounceHitValues, *bounceHitIds, *queuePaths[from], *queueRays[to], *queuePaths[to]))) {
            return false;
        }
        if (bounce > 1 && rec.gates() && !rec.closeGate()) {
            return false;
        }
        ran = bounce;
    }
    timedBounces.reset();

    const std::uint32_t filmTimestamp = (utilityProfile::enabled() && (deviceColor || deviceAovs)) ? takeTimestamp() : kNoTimestamp;

    if (filmTimestamp != kNoTimestamp) {
        rec.ctx().resetQueries(timestamps, 2 * filmTimestamp, 2);
        rec.ctx().writeTimestamp(timestamps, 2 * filmTimestamp);
    }
    if (deviceColor) {
        const utilityProfile::Scope timed(utilityProfile::Stage::FilmAccumulate);

        if (gpu::GpuStatus s = deviceColor->recordDeviceBatch(rec.ctx(), *hitIds, *color, *weights, rect.x, rect.y, rect.width, rect.height, wavefrontShowsBackground(frame, shadeTables)); !s) {
            return fail("WavefrontGpu could not write a batch's colours to the film", s);
        }
    }
    if (deviceAovs) {
        const utilityProfile::Scope timed(utilityProfile::Stage::FilmAccumulate);

        if (gpu::GpuStatus s = deviceAovs->recordBatch(rec.ctx(), *hitIds, *weights, *depth, *primId, *instanceId, rect.y, rect.height); !s) {
            return fail("WavefrontGpu could not keep a batch's depth and ids on the device", s);
        }
    }
    if (filmTimestamp != kNoTimestamp) {
        rec.ctx().writeTimestamp(timestamps, 2 * filmTimestamp + 1);
        rec.addStageTimestamp(filmTimestamp, utilityProfile::Stage::FilmAccumulate);
    }

    // Nothing of a batch with no AOV to hand over is read on the host but the bounce flags, which only tell
    // bouncesTraced() how deep the rays went: it is left running, and counts the bounces recorded.
    const bool defers = frame.passesMayRun && !aovs.any();
    // The geometry array comes first in the hit ids, as Kernels/UtilityTypes.slang lays them out.
    const struct {
        bool wanted;
        const gpu::GpuBuffer* source;
        gpu::GpuBuffer* target;
        VkDeviceSize bytes;
    } copies[] = {
        { aovs.any(), hitIds, &readback.hitGeometry, count * sizeof(std::uint32_t) },
        { aovs.any(), weights, &readback.weight, count * sizeof(float) },
        { aovs.has(UtilityAov::Color), color, &readback.planes[utilityAovIndex(UtilityAov::Color)], count * utilityAovPixelBytes(UtilityAov::Color) },
        { aovs.has(UtilityAov::Depth), depth, &readback.planes[utilityAovIndex(UtilityAov::Depth)], count * utilityAovPixelBytes(UtilityAov::Depth) },
        { aovs.has(UtilityAov::PrimId), primId, &readback.planes[utilityAovIndex(UtilityAov::PrimId)], count * utilityAovPixelBytes(UtilityAov::PrimId) },
        { aovs.has(UtilityAov::InstanceId), instanceId, &readback.planes[utilityAovIndex(UtilityAov::InstanceId)], count * utilityAovPixelBytes(UtilityAov::InstanceId) },
        // Which of the bounces that ran had a path to trace.
        { ran > 0 && !defers, liveBounces, &flagReadback, ran * sizeof(std::uint32_t) },
    };

    {
        // Only the AOVs count as read back; the bounce flags are a few words every batch needs.
        std::optional<utilityProfile::Scope> timed;

        if (aovs.any()) {
            timed.emplace(utilityProfile::Stage::Readback);
        }
        for (const auto& copy : copies) {
            if (!copy.wanted) {
                continue;
            }
            if (gpu::GpuStatus s = rec.ctx().copyBuffer(*copy.source, 0, *copy.target, 0, copy.bytes); !s) {
                return fail("WavefrontGpu could not read a batch back", s);
            }
        }
        for (std::size_t index = 0; index < kUtilityAovCount && index < 32; ++index) {
            if (!((dataAovs >> index) & 1u)) {
                continue;
            }

            const UtilityAov aov = static_cast<UtilityAov>(index);
            const VkDeviceSize offset = wavefrontDataAovOffset(dataAovs, aov, count) * sizeof(float);

            if (gpu::GpuStatus s = rec.ctx().copyBuffer(*aovOut, offset, readback.planes[index], 0, count * wavefrontTilePlaneBytes(aov)); !s) {
                return fail("WavefrontGpu could not read a batch back", s);
            }
        }
        if (lightGroups > 0) {
            const VkDeviceSize offset = wavefrontLightGroupOffset(dataAovs, 0, count) * sizeof(float);

            if (gpu::GpuStatus s = rec.ctx().copyBuffer(*aovOut, offset, readback.lightGroups, 0, count * lightGroups * utilityAovPixelBytes(UtilityAov::LightGroup)); !s) {
                return fail("WavefrontGpu could not read a batch back", s);
            }
        }
    }
    if (defers) {
        deepest = ran;

        rec.batchRecorded();
        if (keepsOpen(frame, rec)) {
            return true;
        }

        return rec.defer("WavefrontGpu could not render a batch of " + rayCount) && throttlePasses(rec.stop());
    }
    if (!rec.finish("WavefrontGpu could not render a batch of " + rayCount)) {
        return false;
    }
    deepest = 0;
    for (std::uint32_t bounce = ran; bounce > 0; --bounce) {
        if (static_cast<const std::uint32_t*>(flagReadback.mapped())[bounce - 1] != 0) {
            deepest = bounce;
            break;
        }
    }
    if (!aovs.any()) {
        return true;
    }

    WavefrontTile tile;

    tile.rect = rect;
    tile.hitGeometry = static_cast<const std::uint32_t*>(readback.hitGeometry.mapped());
    tile.weight = static_cast<const float*>(readback.weight.mapped());
    for (std::size_t index = 0; index < kUtilityAovCount; ++index) {
        const UtilityAov aov = static_cast<UtilityAov>(index);

        if (aovs.has(aov) && aov != UtilityAov::LightGroup) {
            tile.setPlane(aov, readback.planes[index].mapped());
        }
    }
    if (lightGroups > 0) {
        tile.lightGroups = static_cast<const float*>(readback.lightGroups.mapped());
    }
    tile.background = wavefrontShowsBackground(frame, shadeTables);

    const utilityProfile::Scope timed(utilityProfile::Stage::WriteTile);

    film.writeTile(tile);

    return true;
}

WavefrontGpu::WavefrontGpu(gpu::GpuKernelRegistry& registry,
                           gpu::GpuBufferPool& pool,
                           const std::shared_ptr<void>& runtimeHold,
                           gpu::GpuPipelineCache* pipelines)
    : _imp(new Implementation(registry, pool, runtimeHold, pipelines))
{
    Implementation& imp = *_imp;

    if (const char* requested = std::getenv("NATRON_UTILITY_ANALYTIC_RASTER")) {
        imp.analyticListsPinned = wavefrontParseAnalyticRaster(requested, imp.analyticSlots, imp.analyticShading, imp.analyticBuckets);
    }
    if (const char* requested = std::getenv("NATRON_UTILITY_ANALYTIC_TILE")) {
        imp.analyticTileSidePinned = wavefrontParseWholeNumber(requested, imp.analyticTileSide);
    }
    if (const char* requested = std::getenv("NATRON_UTILITY_CONSTANT_PROJECT3D")) {
        imp.constantProject3D = std::strcmp(requested, "1") == 0;
    }
    if (const char* requested = std::getenv("NATRON_UTILITY_UNFUSED_RASTER")) {
        imp.fusedRasterShading = std::strcmp(requested, "1") != 0;
    }
    if (const char* requested = std::getenv("NATRON_UTILITY_ANALYTIC_JITTERS")) {
        imp.analyticJittersPinned = wavefrontParseWholeNumber(requested, imp.analyticJitters);
    }
    const Tracer::Outcome tracerStatus = imp.tracer.status();

    if (tracerStatus.status != Tracer::Status::Ok) {
        imp.unusable = tracerStatus;

        return;
    }

    std::unique_ptr<gpu::GpuKernel> kernel;

    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, rayGenDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its ray generation kernel: " + s.message };

        return;
    }
    imp.rayGenKernel = std::move(kernel);
    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, rayGenUvDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its UV ray generation kernel: " + s.message };

        return;
    }
    imp.rayGenUvKernel = std::move(kernel);
    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, shadeSurfaceDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its shading kernel: " + s.message };

        return;
    }
    imp.shadeKernel = std::move(kernel);
    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, shadeLightsDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its lighting kernel: " + s.message };

        return;
    }
    imp.shadeLightsKernel = std::move(kernel);
    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, resolveHitsDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its hole resolving kernel: " + s.message };

        return;
    }
    imp.resolveKernel = std::move(kernel);
    if (gpu::GpuStatus s = gpu::GpuKernel::create(imp.device, textureMipDesc(), kernel); !s) {
        imp.unusable = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu could not create its texture mip kernel: " + s.message };

        return;
    }
    imp.textureMipKernel = std::move(kernel);
    imp.shadeTables.setTexelsOnDevice(true);
    // Without it the executor still renders in Ray mode, and a frame in Raster mode fails.
    if (missingRasterSupport(imp.device.info()).empty() && gpu::GpuKernel::create(imp.device, rasterHitsDesc(), kernel)) {
        imp.rasterHitsKernel = std::move(kernel);
        if (gpu::GpuKernel::create(imp.device, rasterShadeAccumulateDesc(), kernel)) {
            imp.rasterShadeKernel = std::move(kernel);
        }
        if (gpu::GpuKernel::create(imp.device, approximateVelocityDesc(), kernel)) {
            imp.approximateVelocityKernel = std::move(kernel);
            if (gpu::GpuKernel::create(imp.device, approximateBlurDesc(), kernel)) {
                imp.approximateBlurKernel = std::move(kernel);
            } else {
                imp.approximateVelocityKernel.reset();
            }
        }
    }
    // Made with the executor rather than with the first film on the device, so that warm() compiles them too.
    imp.filmKernelsTried = true;

    gpu::GpuStatus filmStatus;

    imp.filmKernels = makeUtilityFilmKernels(imp.device, &filmStatus);
    imp.usable = true;
}

bool
WavefrontGpu::waitForWarmUps(const gpu::GpuDevice& device,
                             std::chrono::milliseconds timeout)
{
    WarmUpThreads& threads = warmUpThreads();
    std::unique_lock<std::mutex> l(threads.mutex);

    return threads.ended.wait_for(l, timeout, [&threads, &device]() {
        const auto found = threads.running.find(&device);

        return found == threads.running.end() || found->second == 0;
    });
}

WavefrontGpu::~WavefrontGpu()
{
}

std::string
WavefrontGpu::missingSupport(const gpu::GpuRuntime& runtime)
{
    return GpuTracer::missingRayQuerySupport(runtime.device());
}

std::string
WavefrontGpu::missingRasterSupport(const gpu::GpuDeviceInfo& info)
{
    if (!info.rasterVisibility) {
        return "the GPU cannot draw visibility buffers";
    }
    if (!info.rasterFloatBlend) {
        return "the GPU cannot blend float attachments";
    }

    return std::string();
}

std::string
WavefrontGpu::missingRasterSupport() const
{
    const std::string missing = missingRasterSupport(_imp->device.info());

    if (!missing.empty() || _imp->rasterHitsKernel) {
        return missing;
    }

    return "the GPU could not make the Raster mode kernel";
}

void
WavefrontGpu::limitRasterTile(std::uint32_t texels)
{
    _imp->rasterTileLimit = texels;
}

void
WavefrontGpu::alwaysTraceRasterFrames(bool on)
{
    _imp->alwaysTraceRaster = on;
}

void
WavefrontGpu::drawVisibilityApartForTesting(bool on)
{
    _imp->rasterApart = on;
}

bool
WavefrontGpu::drawsVisibilityInComputeSubmissions() const
{
    return _imp->fusesRaster();
}

void
WavefrontGpu::fixPassTimeForTesting(double nsPerWork)
{
    _imp->passNsPerWork[0] = nsPerWork;
    _imp->passNsPerWork[1] = nsPerWork;
    _imp->passTimeFixed = nsPerWork > 0.;
}

double
WavefrontGpu::passTimeForTesting(bool raster) const
{
    return _imp->passNsPerWork[raster ? 1 : 0];
}

bool
WavefrontGpu::drewUntraced() const
{
    return _imp->untraced;
}

bool
WavefrontGpu::prepareFrame(const UtilityScene::Snapshot& snapshot,
                           const WavefrontFrame& frame,
                           const std::atomic<bool>& stop,
                           int threads)
{
    Implementation& imp = *_imp;

    imp.outcome = Tracer::Outcome();
    imp.sceneFailed = false;
    imp.submissions = 0;
    imp.untraced = false;
    resetBouncesTraced();
    if (!imp.usable) {
        imp.outcome = imp.unusable;

        return false;
    }
    // Batches left recorded go on only into the passes of the frame that recorded them, which every render() of
    // shares its stop flag; a frame that ends before its last pass drops them along with its film.
    if (imp.open && (&imp.open->stop() != &stop)) {
        imp.open.reset();
    }
    if (imp.open && !frame.passesMayRun && !imp.finishPasses(&stop)) {
        return false;
    }

    ++imp.framesPrepared;

    if (!imp.warm(stop)) {
        return false;
    }
    // Another scene rebuilds the structures the passes left running trace.
    if ((imp.deferredVersion != snapshot.version) && !imp.settlePasses()) {
        return false;
    }
    imp.deferredVersion = snapshot.version;
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::ShadeTables);

        if (!imp.shadeTables.update(snapshot, &stop)) {
            return imp.stopped();
        }
    }

    // A Raster frame takes its camera hits from the visibility buffer, so only cutouts, shadows and bounces
    // trace; without them the structures, whose builds outweigh the draws, are left for a frame that does. When
    // no light or bounce changes a pixel, its cutouts are left undrawn by the visibility pass instead.
    const bool unlit = imp.shadeTables.shadesUnlit()
        || (imp.shadeTables.lightCount() == 0 && wavefrontBounceLimit(frame, imp.shadeTables.hasTransmission()) == 0);

    imp.untraced = frame.raster && frame.mapping == WavefrontMapping::Camera && unlit && !imp.alwaysTraceRaster;

    const bool traces = !frame.raster || (!imp.untraced && (imp.shadeTables.hasHoles() || imp.shadeTables.lightCount() > 0 || wavefrontBounceLimit(frame, imp.shadeTables.hasTransmission()) > 0));
    bool updated = false;

    // Switching between a tracing and a raster-only update may rebuild what the passes left running read.
    if ((imp.deferredTraces != traces) && !imp.settlePasses()) {
        return false;
    }
    imp.deferredTraces = traces;
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::TracerUpdate);

        updated = traces ? imp.tracer.update(snapshot, threads, &stop) : imp.tracer.updateForRaster(snapshot, &stop);
    }
    if (!updated) {
        imp.outcome = imp.tracer.status();
        if (imp.outcome.status == Tracer::Status::Ok) {
            return imp.stopped();
        }
        imp.sceneFailed = imp.outcome.status != Tracer::Status::Stopped;

        return false;
    }
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::Uploads);

        if (!imp.uploadTables(snapshot.version, frame.raster, stop)) {
            return false;
        }
        if (frame.mapping == WavefrontMapping::UvUnwrap) {
            if (stop.load(std::memory_order_relaxed)) {
                return imp.stopped();
            }
            if (!imp.uploadUnwrap(frame.unwrap)) {
                return false;
            }
        } else if (!imp.uploadCameraSteps(frame.cameraSteps)) {
            return false;
        }
    }
    if (frame.raster && frame.mapping != WavefrontMapping::Camera) {
        imp.outcome = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu draws only the Camera projection in Raster mode" };

        return false;
    }
    if (frame.raster && !imp.rasterHitsKernel) {
        imp.outcome = Tracer::Outcome { Tracer::Status::Unsupported, "WavefrontGpu cannot draw in Raster mode: " + missingRasterSupport() };

        return false;
    }

    return true;
}

bool
WavefrontGpu::recordPass(std::span<const WavefrontFrame> frames,
                         WavefrontFilm& film,
                         const std::atomic<bool>& stop)
{
    Implementation& imp = *_imp;
    const WavefrontFrame& frame = frames.front();

    imp.submissions = 0;
    imp.passShadedFused = true;
    resetBouncesTraced();

    const WavefrontRect& window = frame.window;
    UtilityRenderBuffer* deviceColor = imp.deviceColorOf(film);
    UtilityDeviceAovs* deviceAovs = nullptr;
    int row = 0;
    std::unique_ptr<Implementation::Recorder> recorder = std::move(imp.open);

    while (row < window.height) {
        if (stop.load(std::memory_order_relaxed)) {
            return imp.stopped();
        }
        if (recorder && recorder->pending()) {
            // The batches already recorded accumulate into the same film as this one.
            recorder->ctx().computeBarrier();
            ++imp.batchesJoined;
        } else {
            {
                const utilityProfile::Scope timed(utilityProfile::Stage::RecorderEnd);

                recorder.reset();
            }
            recorder = std::make_unique<Implementation::Recorder>(imp, stop, imp.recordWorkFor(frame), frame.raster);
            if (!recorder->begin()) {
                return false;
            }
        }

        Implementation::Recorder& rec = *recorder;
        if (deviceColor && (row == 0)) {
            bool halted = false;
            const auto record = [&rec, &halted](std::uint64_t work) -> gpu::GpuRecordContext* {
                if (!rec.reserve(work)) {
                    halted = true;

                    return nullptr;
                }

                return &rec.ctx();
            };

            bool superseded = false;
            const utilityProfile::Scope timed(utilityProfile::Stage::FilmBegin);

            if (gpu::GpuStatus s = deviceColor->beginDeviceFrame(record, rec.work(), imp.registry, imp.pool, imp.filmKernels, imp.runtimeHold, &superseded); !s) {
                // The recorder has already said why: the frame was stopped or a submission failed.
                if (halted) {
                    return false;
                }
                if (superseded) {
                    return imp.stopped();
                }

                return imp.fail("WavefrontGpu could not hold the film on the device", s);
            }
            if (UtilityDeviceAovs* aovs = imp.deviceAovsOf(film, rec.ctx(), window)) {
                if (gpu::GpuStatus s = aovs->beginPass(rec.ctx(), imp.pool, imp.filmKernels, imp.runtimeHold, window.x, window.y, window.width, window.height); !s) {
                    return imp.fail("WavefrontGpu could not keep the depth and ids on the device", s);
                }
                deviceAovs = aovs;
            }
            rec.ctx().computeBarrier();
        }

        const WavefrontAovs filmAovs = film.aovs();
        // The largest per-ray buffer a batch binds: the rays, or the AOVs when they hold more.
        const std::uint64_t widest = std::max<std::uint64_t>(kRayArrays, wavefrontAovFloats(filmAovs)) * sizeof(float);
        const std::uint64_t bindable = std::min(rec.ctx().maxScratchBytes(), rec.ctx().maxStorageBufferBytes()) / widest;
        // A row too wide for the memory or the latency cap still goes in one batch, so that any width renders.
        const std::uint64_t wanted = std::max(imp.batchRaysFor(frame, filmAovs, rec.scratchBytes()), static_cast<std::uint64_t>(window.width));
        const std::uint64_t batchRays = std::min({ bindable, kUtilityMaxDispatchRays, wanted });
        const std::uint64_t rows = std::min<std::uint64_t>(batchRays / static_cast<std::uint64_t>(window.width), window.height - row);

        if (rows == 0) {
            imp.outcome = Tracer::Outcome { Tracer::Status::Failed, "WavefrontGpu: the device binds no storage buffer large enough for the rays of one row of " + std::to_string(window.width) + " pixels" };

            return false;
        }

        WavefrontRect rect;

        rect.x = window.x;
        rect.y = window.y + row;
        rect.width = window.width;
        rect.height = static_cast<int>(rows);
        std::uint32_t deepest = 0;

        if (!imp.renderBatch(frames, rect, rec, film, deviceColor, deviceAovs, deepest)) {
            return false;
        }
        noteBounceTraced(deepest);
        row += rect.height;
    }
    if (deviceAovs) {
        deviceAovs->endPass();
    }
    if (recorder && recorder->pending()) {
        imp.open = std::move(recorder);
    } else if (recorder) {
        const utilityProfile::Scope timed(utilityProfile::Stage::RecorderEnd);

        recorder.reset();
    }

    return true;
}

bool
WavefrontGpu::render(const UtilityScene::Snapshot& snapshot,
                     const WavefrontFrame& frame,
                     WavefrontFilm& film,
                     const std::atomic<bool>& stop,
                     int threads)
{
    wavefrontRequireUnwrap(frame);

    Implementation::FrameGuard guard { *_imp };

    if (!prepareFrame(snapshot, frame, stop, threads) || !recordPass(std::span(&frame, 1), film, stop)) {
        return false;
    }
    guard.keep = true;

    return true;
}

bool
WavefrontGpu::renderPasses(const UtilityScene::Snapshot& snapshot,
                           const WavefrontFrame& frame,
                           const WavefrontPasses& passes,
                           WavefrontFilm& film,
                           const std::atomic<bool>& stop,
                           int threads)
{
    if (_imp->passesOneByOne) {
        return WavefrontExecutor::renderPasses(snapshot, frame, passes, film, stop, threads);
    }

    wavefrontRequireUnwrap(frame);

    Implementation& imp = *_imp;
    Implementation::FrameGuard guard { imp };
    WavefrontFrame pass = frame;
    const WavefrontAnalyticRaster& asked = frame.analyticRaster;

    imp.analyticDrawn.slotCount = (asked.requested && !imp.analyticListsPinned) ? asked.slotCount : imp.analyticSlots;
    imp.analyticDrawn.shading = (asked.requested && !imp.analyticListsPinned) ? asked.shading : imp.analyticShading;
    imp.analyticDrawn.buckets = (asked.requested && !imp.analyticListsPinned) ? asked.buckets : imp.analyticBuckets;
    imp.analyticDrawn.tileSide = (asked.requested && !imp.analyticTileSidePinned) ? asked.tileSide : imp.analyticTileSide;
    imp.analyticDrawn.jitters = (asked.requested && !imp.analyticJittersPinned) ? asked.jitters : imp.analyticJitters;

    // The lists draw every pass at once, so their frames are all made first.
    const bool analytic = imp.analyticDrawn.slotCount > 0 && frame.raster && frame.mapping == WavefrontMapping::Camera && passes.count >= 2 && passes.count <= static_cast<int>(kKernelAnalyticMaxBins);
    std::vector<WavefrontFrame> analyticPasses;
    // A frame's lists end with it, however it ends.
    struct AnalyticEnd {
        Implementation& imp;
        ~AnalyticEnd() { imp.analytic.reset(); }
    } analyticEnd { imp };

    if (passes.steps >= 2 && !analytic) {
        bool fellBack = false;

        if (renderApproximate(snapshot, frame, passes, film, stop, threads, fellBack)) {
            guard.keep = true;

            return true;
        }
        if (!fellBack) {
            return false;
        }
    }
    if (analytic) {
        analyticPasses.reserve(static_cast<std::size_t>(passes.count));
        for (int i = 0; i < passes.count; ++i) {
            passes.frameAt(i, pass);
            analyticPasses.push_back(pass);
        }
    }
    std::vector<WavefrontFrame> group;

    imp.rasterLayersDrawn = 0;
    for (int i = 0; i < passes.count;) {
        const utilityProfile::Pass timedPass;
        int layers = 1;

        if (analytic) {
            pass = analyticPasses[static_cast<std::size_t>(i)];
        } else {
            passes.frameAt(i, pass);
        }
        group.assign(1, pass);
        {
            const utilityProfile::Scope timed(utilityProfile::Stage::PassRender);

            if (i == 0) {
                if (!prepareFrame(snapshot, pass, stop, threads)) {
                    return false;
                }
                if (analytic && !imp.buildAnalytic(snapshot, analyticPasses, stop)) {
                    return false;
                }
            } else if (imp.open && !pass.passesMayRun && !imp.finishPasses(&stop)) {
                return false;
            }
            // The first pass, drawn alone, tells whether every batch of the frame shades straight into the film,
            // which alone draws several passes at once; it is shown as soon as it would be without them.
            if ((i > 0) && imp.passShadedFused && !imp.analytic && !imp.approximate) {
                layers = static_cast<int>(imp.rasterLayersFor(pass, passes.count - i));
                for (int k = 1; k < layers; ++k) {
                    passes.frameAt(i + k, pass);
                    group.push_back(pass);
                }
            }

            const bool draws = !imp.analytic || wavefrontAnalyticPassDraws(*imp.analytic, static_cast<std::uint32_t>(i));

            if (imp.analytic) {
                imp.analyticPass = static_cast<std::uint32_t>(i);
                ++(draws ? imp.analyticStats.shadedPasses : imp.analyticStats.skippedPasses);
            }
            // A pass that draws nothing still counts as drawn, so that the film ends the frame as it would.
            if (draws && !recordPass(group, film, stop)) {
                return false;
            }
        }
        imp.rasterLayersDrawn = std::max(imp.rasterLayersDrawn, static_cast<std::uint32_t>(layers));
        // A pass recorded in full leaves its batches recorded even when its film ends the frame, as render() does.
        guard.keep = true;
        for (int k = 0; k < layers; ++k) {
            if (!passes.drawn(i + k)) {
                return false;
            }
        }
        guard.keep = false;
        i += layers;
    }
    guard.keep = true;

    return true;
}

namespace {

void
storeClipRows(const WavefrontFrame& frame,
              float* rows)
{
    const PXR_NS::GfMatrix4d worldToClip = frame.worldToView * frame.projection;

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            rows[4 * r + c] = static_cast<float>(worldToClip[r][c]);
        }
    }
}

} // namespace

bool
WavefrontGpu::renderApproximate(const UtilityScene::Snapshot& snapshot,
                                const WavefrontFrame& frame,
                                const WavefrontPasses& passes,
                                WavefrontFilm& film,
                                const std::atomic<bool>& stop,
                                int threads,
                                bool& fellBack)
{
    Implementation& imp = *_imp;
    const WavefrontRect& window = frame.window;
    UtilityRenderBuffer* deviceColor = imp.deviceColorOf(film);

    fellBack = true;
    if (!imp.approximateVelocityKernel || !imp.approximateBlurKernel || !frame.raster || frame.mapping != WavefrontMapping::Camera || !deviceColor
        || window.width <= 0 || window.height <= 0 || !passes.stepAt || !passes.cameraAt) {
        ++imp.approximateStats.fallbacks;

        return false;
    }

    const std::uint64_t texels = static_cast<std::uint64_t>(window.width) * static_cast<std::uint64_t>(window.height);
    const std::uint32_t tilesX = (static_cast<std::uint32_t>(window.width) + kKernelApproximateTile - 1) / kKernelApproximateTile;
    const std::uint32_t tilesY = (static_cast<std::uint32_t>(window.height) + kKernelApproximateTile - 1) / kKernelApproximateTile;
    const std::uint64_t sumBytes = texels * kKernelApproximateSumBytes;
    const std::uint64_t velocityBytes = texels * kKernelApproximateVelocityBytes;
    const std::uint64_t tileBytes = 2ull * tilesX * tilesY * 4ull * sizeof(float);
    const std::uint64_t budget = imp.pool.budget();
    const std::uint64_t live = imp.pool.stats().liveBytes;
    // Half the free memory, as the analytic lists take: the steps' own batches need the rest.
    std::uint64_t spare = budget > live ? (budget - live) / 2 : 0;

    if (imp.approximateBudgetForTests > 0) {
        spare = std::min(spare, imp.approximateBudgetForTests);
    }
    if (2 * sumBytes + velocityBytes + tileBytes + sizeof(std::uint32_t) > spare || sumBytes > imp.device.info().maxStorageBufferRange) {
        ++imp.approximateStats.fallbacks;

        return false;
    }

    std::shared_ptr<Implementation::Approximate> state = std::make_shared<Implementation::Approximate>();

    if (!imp.pool.acquire(sumBytes, state->kept) || !imp.pool.acquire(sumBytes, state->step) || !imp.pool.acquire(velocityBytes, state->velocity)
        || !imp.pool.acquire(tileBytes, state->tiles) || !imp.pool.acquire(sizeof(std::uint32_t), state->longest)) {
        ++imp.approximateStats.fallbacks;

        return false;
    }
    fellBack = false;

    // The steps' buffers end with the frame, however it ends; the contexts that use them hold them until done.
    struct ApproximateEnd {
        Implementation& imp;
        ~ApproximateEnd() { imp.approximate.reset(); }
    } approximateEnd { imp };

    imp.approximate = state;
    ++imp.approximateStats.frames;

    const int steps = passes.steps;
    // Another queue draws the visibility, so a step's motion must not land while the step before still reads it.
    const bool waitsBetweenSteps = !imp.fusesRaster();
    WavefrontFrame step = frame;
    WavefrontFrame camera;
    int shown = 0;

    for (int i = 0; i < steps; ++i) {
        const utilityProfile::Pass timedPass;

        if (stop.load(std::memory_order_relaxed)) {
            return imp.stopped();
        }
        passes.stepAt(i, step);
        passes.cameraAt(static_cast<double>(i) / steps, camera);
        storeClipRows(camera, state->frame.startRows);
        passes.cameraAt(static_cast<double>(i + 1) / steps, camera);
        storeClipRows(camera, state->frame.endRows);
        state->frame.stepStart = static_cast<float>(i) / static_cast<float>(steps);
        state->frame.stepEnd = static_cast<float>(i + 1) / static_cast<float>(steps);
        {
            const utilityProfile::Scope timed(utilityProfile::Stage::PassRender);

            if (i == 0) {
                if (!prepareFrame(snapshot, step, stop, threads)) {
                    return false;
                }
            } else if (waitsBetweenSteps && !imp.finishPasses(&stop)) {
                return false;
            }
            if (!recordPass(std::span(&step, 1), film, stop)) {
                return false;
            }
        }
        ++imp.approximateStats.steps;

        std::unique_ptr<Implementation::Recorder> recorder = std::move(imp.open);

        if (!recorder || !recorder->pending()) {
            recorder = std::make_unique<Implementation::Recorder>(imp, stop, imp.recordWorkFor(step), false);
            if (!recorder->begin()) {
                return false;
            }
        }

        Implementation::Recorder& rec = *recorder;

        if (!rec.reserve(texels)) {
            return false;
        }

        gpu::GpuRecordContext& ctx = rec.ctx();
        KernelApproximateBlurParams params {};

        params.windowX = window.x;
        params.windowY = window.y;
        params.windowWidth = window.width;
        params.windowHeight = window.height;
        params.tilesX = tilesX;
        params.tilesY = tilesY;
        params.seed = frame.sampling.seed ^ (static_cast<std::uint32_t>(i) * 0x9e3779b9u);
        ctx.hold(state);

        const auto record = [&](const UtilityDeviceFilmTarget& target) -> gpu::GpuStatus {
            params.filmWidth = target.width;
            params.filmHeight = target.height;

            const auto dispatch = [&](std::uint32_t stage, std::uint64_t count, std::uint32_t first, std::uint32_t rows) {
                const std::array<gpu::GpuBinding, 7> bindings = {
                    target.pixelsBand(0, first, rows),
                    target.accumulationBand(1, first, rows),
                    gpu::GpuBinding::storage(2, state->kept.buffer()),
                    gpu::GpuBinding::storage(3, state->step.buffer()),
                    gpu::GpuBinding::storage(4, state->velocity.buffer()),
                    gpu::GpuBinding::storage(5, state->tiles.buffer()),
                    gpu::GpuBinding::storage(6, state->longest.buffer()),
                };
                const std::uint32_t across = static_cast<std::uint32_t>(std::min<std::uint64_t>(count, kUtilityMaxDispatchRays));
                const std::uint32_t down = static_cast<std::uint32_t>((count + kUtilityMaxDispatchRays - 1) / kUtilityMaxDispatchRays);

                params.stage = stage;
                params.filmY = static_cast<std::int32_t>(first);
                params.filmRows = rows;

                return ctx.dispatchBindings(imp.approximateBlurKernel, bindings, std::as_bytes(std::span(&params, 1)), { across, down, 1 });
            };
            const auto everyBand = [&](std::uint32_t stage) {
                for (std::uint32_t first = 0; first < target.height; first += target.bandRows) {
                    if (gpu::GpuStatus s = dispatch(stage, texels, first, std::min(target.bandRows, target.height - first)); !s) {
                        return s;
                    }
                }

                return gpu::GpuStatus();
            };
            const std::uint32_t firstBand = std::min(target.bandRows, target.height);
            const std::uint64_t tileCount = static_cast<std::uint64_t>(tilesX) * tilesY;

            if (i == 0) {
                if (gpu::GpuStatus s = ctx.fillBuffer(state->kept.buffer(), sumBytes, 0); !s) {
                    return s;
                }
            }
            if (gpu::GpuStatus s = ctx.fillBuffer(state->longest.buffer(), sizeof(std::uint32_t), 0); !s) {
                return s;
            }
            if (gpu::GpuStatus s = everyBand(eKernelApproximateDelta); !s) {
                return s;
            }
            ctx.computeBarrier();
            for (const std::uint32_t stage : { eKernelApproximateTileMax, eKernelApproximateSpreadX, eKernelApproximateSpreadY }) {
                if (gpu::GpuStatus s = dispatch(stage, tileCount, 0, firstBand); !s) {
                    return s;
                }
                ctx.computeBarrier();
            }
            if (gpu::GpuStatus s = dispatch(eKernelApproximateGather, texels, 0, firstBand); !s) {
                return s;
            }
            ctx.computeBarrier();

            return everyBand(eKernelApproximateResolve);
        };

        if (gpu::GpuStatus s = deviceColor->recordDeviceBatchWith(ctx, record); !s) {
            return (s.aborted || stop.load(std::memory_order_relaxed)) ? imp.stopped() : imp.fail("WavefrontGpu could not spread a step of an approximate frame", s);
        }
        ++imp.approximateStats.fills;
        rec.batchRecorded();
        if (!rec.defer("WavefrontGpu could not spread a step of an approximate frame") || !imp.throttlePasses(stop)) {
            return false;
        }
        recorder.reset();

        // The steps stand in for every pass, so that the frame's progress and its film's showing count as ever.
        const int through = static_cast<int>((static_cast<std::int64_t>(i) + 1) * passes.count / steps);

        for (; shown < through; ++shown) {
            if (!passes.drawn(shown)) {
                return false;
            }
        }
    }

    return true;
}

bool
WavefrontGpu::finishPasses(const std::atomic<bool>& stop)
{
    return _imp->finishPasses(&stop);
}

std::size_t
WavefrontGpu::submissions() const
{
    return _imp->submissions;
}

std::size_t
WavefrontGpu::batchesJoined() const
{
    return _imp->batchesJoined;
}

std::size_t
WavefrontGpu::framesPrepared() const
{
    return _imp->framesPrepared;
}

void
WavefrontGpu::renderPassesOneByOne(bool on)
{
    _imp->passesOneByOne = on;
}

void
WavefrontGpu::useAnalyticRaster(std::uint32_t slotCount,
                                WavefrontAnalyticShading shading,
                                std::uint32_t buckets)
{
    _imp->analyticSlots = slotCount;
    _imp->analyticShading = shading;
    _imp->analyticBuckets = buckets;
    _imp->analyticListsPinned = true;
}

void
WavefrontGpu::setAnalyticTileSide(std::uint32_t pixels)
{
    _imp->analyticTileSide = pixels;
    _imp->analyticTileSidePinned = true;
}

std::uint32_t
WavefrontGpu::analyticTileSide() const
{
    return _imp->analyticTileSide;
}

void
WavefrontGpu::setAnalyticJitters(std::uint32_t jitters)
{
    _imp->analyticJitters = jitters;
    _imp->analyticJittersPinned = true;
}

void
WavefrontGpu::setConstantProject3D(bool on)
{
    _imp->constantProject3D = on;
}

void
WavefrontGpu::setFusedRasterShading(bool on)
{
    _imp->fusedRasterShading = on;
}

bool
WavefrontGpu::fusedRasterShading() const
{
    return _imp->fusedRasterShading;
}

std::size_t
WavefrontGpu::fusedRasterBatches() const
{
    return _imp->fusedRasterBatches;
}

void
WavefrontGpu::limitRasterLayers(std::uint32_t passes)
{
    _imp->rasterLayerLimit = passes;
}

void
WavefrontGpu::setRasterLayerBudgetForTests(std::uint64_t bytes)
{
    _imp->rasterLayerBudgetForTests = bytes;
}

void
WavefrontGpu::setSubmitWorkForTests(std::uint64_t work)
{
    _imp->submitWorkForTests = work;
}

std::uint32_t
WavefrontGpu::rasterLayersDrawn() const
{
    return _imp->rasterLayersDrawn;
}

bool
WavefrontGpu::constantProject3D() const
{
    return _imp->constantProject3D;
}

std::uint32_t
WavefrontGpu::analyticJitters() const
{
    return _imp->analyticJitters;
}

bool
wavefrontParseWholeNumber(const char* text,
                          std::uint32_t& value)
{
    if (!text || !std::isdigit(static_cast<unsigned char>(*text))) {
        return false;
    }

    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 10);

    if (*end != '\0') {
        return false;
    }
    value = static_cast<std::uint32_t>(std::min<unsigned long long>(parsed, std::numeric_limits<std::uint32_t>::max()));

    return true;
}

bool
wavefrontParseAnalyticRaster(const char* text,
                             std::uint32_t& slotCount,
                             WavefrontAnalyticShading& shading,
                             std::uint32_t& buckets)
{
    const auto number = [](const char*& at, std::uint32_t& value) {
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(at, &end, 10);

        if (end == at || *at == '-' || *at == '+') {
            return false;
        }
        value = static_cast<std::uint32_t>(std::min<unsigned long long>(parsed, std::numeric_limits<std::uint32_t>::max()));
        at = end;

        return true;
    };
    const char* at = text;
    std::uint32_t parsedSlots = 0;
    WavefrontAnalyticShading variant = WavefrontAnalyticShading::EveryBin;
    std::uint32_t count = 8;

    if (!text || !number(at, parsedSlots)) {
        return false;
    }
    if (*at == ',') {
        switch (std::tolower(static_cast<unsigned char>(at[1]))) {
        case 'a':
            variant = WavefrontAnalyticShading::EveryBin;
            break;
        case 'b':
            variant = WavefrontAnalyticShading::Middle;
            break;
        case 'c':
            variant = WavefrontAnalyticShading::Ends;
            break;
        case 'd':
            variant = WavefrontAnalyticShading::Buckets;
            break;
        case 'e':
            variant = WavefrontAnalyticShading::Coarse;
            break;
        default:
            return false;
        }
        at += 2;
        if (*at == ',') {
            ++at;
            if (!number(at, count) || count == 0) {
                return false;
            }
        }
    }
    if (*at != '\0') {
        return false;
    }
    slotCount = parsedSlots;
    shading = variant;
    buckets = count;

    return true;
}

WavefrontAnalyticStats
WavefrontGpu::analyticRasterStats() const
{
    return _imp->analyticStats;
}

WavefrontApproximateStats
WavefrontGpu::approximateRasterStats() const
{
    return _imp->approximateStats;
}

void
WavefrontGpu::setApproximateBudgetForTests(std::uint64_t bytes)
{
    _imp->approximateBudgetForTests = bytes;
}

std::size_t
WavefrontGpu::shadeTablesUploaded() const
{
    return _imp->shadeTablesUploaded;
}

std::uint64_t
WavefrontGpu::texelBytesUploaded() const
{
    return _imp->texelBytesUploaded;
}

bool
WavefrontGpu::texelsForTesting(std::vector<unsigned char>* texels) const
{
    Implementation& imp = *_imp;

    texels->clear();
    if (!imp.tables.texels) {
        return false;
    }

    const VkDeviceSize bytes = imp.texelTotal * WavefrontShadeTables::kTexelUnitBytes;

    if (!bytes) {
        return true;
    }

    std::unique_ptr<gpu::GpuRecordContext> ctx;
    gpu::GpuBuffer readback;

    if (!gpu::GpuBuffer::createStaging(imp.device, bytes, gpu::kGpuBufferDefaultUsage, readback)
        || !gpu::GpuRecordContext::create(imp.registry, ctx, &imp.pool)
        || !ctx->copyBuffer(imp.tables.texels.buffer(), 0, readback, 0, bytes)
        || !ctx->submitAndWait(kSubmitTimeoutNs)) {
        return false;
    }
    texels->resize(bytes);
    std::memcpy(texels->data(), readback.mapped(), bytes);

    return true;
}

std::size_t
WavefrontGpu::shadeTableSetsKept() const
{
    return _imp->shadeTableSetsKept;
}

Tracer::Stats
WavefrontGpu::tracerStats() const
{
    return _imp->tracer.stats();
}

Tracer::Outcome
WavefrontGpu::status() const
{
    return _imp->outcome.status == Tracer::Status::Ok && !_imp->usable ? _imp->unusable : _imp->outcome;
}

bool
WavefrontGpu::sceneFailed() const
{
    return _imp->sceneFailed;
}

bool
WavefrontGpu::deviceLost() const
{
    return _imp->device.isLost();
}

std::string
WavefrontGpu::deviceName() const
{
    return _imp->device.info().name;
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
