#pragma once

#include <vulkan/vulkan.h>

#include "vk_mem_alloc.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gpu {

struct GpuStatus {
    VkResult result = VK_SUCCESS;
    std::string message;
    // Set when the caller can retry the same request through a staging copy instead of treating it as fatal.
    bool fallbackToStaging = false;
    // Set on an out-of-memory from the buffer pool when the request fits its budget but the buffers held by their
    // owners fill it: the device itself did not refuse, and the room comes back as the owners release them.
    bool budgetContention = false;
    // Set when a GpuRecordContext stopped recording because its abort check fired; result is VK_INCOMPLETE.
    bool aborted = false;

    bool ok() const { return result == VK_SUCCESS; }
    explicit operator bool() const { return ok(); }
};

enum class QueueKind {
    Compute,
    Upload,
    Download,
    // Only on a device with GpuDeviceInfo::graphicsQueue.
    Graphics,
};

using GpuDebugMessageFn = std::function<void(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT types, const char* message)>;

// Makes one chosen operation fail with the VkResult a driver would return, so the real error handling runs.
// Operations are counted from 1 per device: every GpuDevice::submit and every GpuRuntime::acquire.
// The fault fires once, on exactly operation `atOperation`.
struct GpuFaultPlan {
    enum class Kind {
        Off,
        DeviceLost,
        OutOfMemory,
    };
    Kind kind = Kind::Off;
    uint64_t atOperation = 0;

    // Only the operations a thread makes while a GpuRegionFaultScope lives on it are counted, so that the fault lands
    // in a GPU region's run whatever start-up, hand-offs and other work did before.
    bool regionOnly = false;

    // Parses "lost@N", "oom@N", "lost@region:N" or "oom@region:N" with N >= 1.
    static bool parse(const std::string& text, GpuFaultPlan& out);
};

// Marks the calling thread as running a GPU region, for a fault plan with regionOnly set. Scopes nest.
class GpuRegionFaultScope {
public:
    GpuRegionFaultScope();
    ~GpuRegionFaultScope();
    GpuRegionFaultScope(const GpuRegionFaultScope&) = delete;
    GpuRegionFaultScope& operator=(const GpuRegionFaultScope&) = delete;

    static bool active();

private:
    bool previous_;
};

struct GpuDeviceOptions {
    // Empty means: consult NATRON_GPU_DEVICE, then fall back to the ranked pick, which never chooses a CPU-type
    // device (lavapipe, llvmpipe); naming one here or in NATRON_GPU_DEVICE is the only way to get it.
    std::string deviceSelector;
    // NATRON_GPU_VALIDATION=1 also enables it. Silently off when the Khronos layer is not installed.
    bool enableValidation = false;
    // Uses per-kernel descriptor pools even where VK_KHR_push_descriptor is available.
    bool disablePushDescriptor = false;
    // Receives VK_EXT_debug_utils messages (validation layer and loader) from whichever thread made
    // the Vulkan call. Unset means no messenger is installed.
    GpuDebugMessageFn debugMessage;
    // Test override: caps the reported maxStorageBufferRange when smaller than the device limit. 0 = none.
    uint64_t maxStorageBufferRange = 0;
    // Test override: caps the reported maxMemoryAllocationSize when smaller than the device limit. 0 = none.
    uint64_t maxMemoryAllocationSize = 0;
    // Size of one host<->device copy chunk.
    uint64_t copyChunkSize = 512ull << 20;
    GpuFaultPlan fault;
    // Runs once, on the thread that first sees VK_ERROR_DEVICE_LOST, with no device lock held.
    std::function<void()> onDeviceLost;
};

struct GpuDeviceInfo {
    std::string name;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint32_t apiVersion = 0;
    uint32_t physicalDeviceIndex = 0;
    // VkPhysicalDeviceIDProperties::deviceUUID, which names the same device in every Vulkan instance, ncnn's included.
    std::array<uint8_t, VK_UUID_SIZE> uuid {};
    std::string driverVersion;
    // Why this device was chosen: the explicit selector that named it, or the ranking that put it first.
    std::string selectionReason;

    uint32_t computeFamily = 0;
    // Family of the upload and download queues: a transfer-only family when the device has one, else computeFamily.
    uint32_t transferFamily = 0;
    // Index within its family of the queue each QueueKind submits to. Kinds with the same family and index share
    // one VkQueue.
    uint32_t computeQueueIndex = 0;
    uint32_t uploadQueueIndex = 0;
    uint32_t downloadQueueIndex = 0;
    // True when uploads and downloads submit to the very VkQueue compute does, so they cannot overlap it.
    bool transferSharesComputeQueue = false;
    // A family with graphics and compute, which raster record contexts submit to. When it is computeFamily the
    // graphics queue is the compute queue itself; otherwise it is the first queue of graphicsFamily.
    bool graphicsQueue = false;
    uint32_t graphicsFamily = 0;
    uint32_t graphicsQueueIndex = 0;
    bool graphicsSharesComputeQueue = false;

    bool validationEnabled = false;
    bool debugMessenger = false;
    bool shaderFloat16 = false;
    // Double-precision arithmetic in shaders, enabled whenever the device offers it.
    bool shaderFloat64 = false;
    // The shaderInt64 feature, enabled whenever the device offers it. A device without it is still used; a kernel
    // using 64-bit integers cannot be created on it.
    bool shaderInt64 = false;
    bool externalMemoryFd = false;
    bool externalSemaphoreFd = false;
    bool externalMemoryHost = false;
    bool memoryBudget = false;
    bool pushDescriptor = false;
    // Acceleration structures, ray queries and buffer device address are all present and enabled; see
    // GpuDevice::supportsRayQuery().
    bool rayQuery = false;
    // Vulkan 1.3 dynamic rendering, enabled whenever the device offers it.
    bool dynamicRendering = false;
    // Storage writes and atomics from the vertex and fragment stages, enabled whenever the device offers them.
    bool vertexPipelineStores = false;
    bool fragmentStores = false;
    // graphicsQueue, dynamicRendering, vertexPipelineStores and fragmentStores, plus colour-attachment blending of
    // R32G32B32A32_SFLOAT and R32_SFLOAT. The stores are required because a raster's storage buffers are bound
    // to both stages and may be written from either. Raster users take their CPU path when it is false.
    bool rasterFloatBlend = false;
    // The geometryShader feature, enabled whenever the device offers it. A fragment shader reads the id of its
    // triangle through the Geometry capability, which needs it.
    bool geometryShader = false;
    // graphicsQueue, dynamicRendering, vertexPipelineStores, fragmentStores and geometryShader, plus D32_SFLOAT as
    // a depth attachment and R32G32_UINT and R32G32B32A32_UINT as colour attachments that can be cleared and
    // copied from: what a visibility buffer of instance and triangle ids behind a depth test needs. The uint
    // formats are never blended, so it does not imply rasterFloatBlend. Raster users take their CPU path when it
    // is false.
    bool rasterVisibility = false;
    // Vulkan 1.2 hostQueryReset, enabled whenever the device offers it: query pools reset with vkResetQueryPool
    // from the host instead of through a submission waited for.
    bool hostQueryReset = false;
    // VK_EXT_conditional_rendering with its conditionalRendering feature, enabled whenever the device offers it,
    // which also gives every pooled buffer the conditional-rendering usage. NATRON_GPU_NO_CONDITIONAL_RENDERING=1
    // forces false.
    bool conditionalRendering = false;
    // Without it an indirect draw of several commands is recorded as one draw per command.
    bool multiDrawIndirect = false;
    uint32_t maxDrawIndirectCount = 1;
    // The widest and tallest 2D image, attachments included; the Vulkan minimum until the device reports its own.
    uint32_t maxImageDimension2D = 4096;

    // Effective values: the device limit, or the GpuDeviceOptions override when that is smaller.
    uint64_t maxStorageBufferRange = 0;
    uint64_t minStorageBufferOffsetAlignment = 1;
    uint64_t copyChunkSize = 0;
    // 0 when VK_EXT_external_memory_host is absent.
    uint64_t minImportedHostPointerAlignment = 0;
    uint64_t deviceLocalHeapSize = 0;
    uint64_t maxMemoryAllocationSize = 0;
    // See isUnifiedMemory().
    bool unifiedMemory = false;
};

// Whether the device's memory is the host's RAM, so that a host-device transfer moves nothing over a bus: an integrated
// GPU, or a CPU implementation such as lavapipe. A discrete card with Resizable BAR also exposes a device-local,
// host-visible type covering its whole heap, but reaching that memory still crosses PCIe.
bool isUnifiedMemory(VkPhysicalDeviceType type);

struct GpuDeviceCandidate {
    uint32_t index = 0;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    // Size of the largest device-local memory heap.
    uint64_t deviceLocalHeapSize = 0;
    std::string name;
    bool meetsRequirements = false;
};

struct GpuAutoPick {
    // Position in the candidate list, not GpuDeviceCandidate::index.
    size_t candidate = 0;
    std::string reason;
};

// The automatic choice: best type (discrete, integrated, virtual, cpu, other), then the larger device-local heap, then
// the lower index, so it does not depend on the loader's enumeration order. Candidates that fail the requirements are
// never picked. A CPU-type device is picked when nothing better qualifies; GpuDevice::create excludes them
// before calling this. Empty when no candidate qualifies.
std::optional<GpuAutoPick> pickAutoDevice(const std::vector<GpuDeviceCandidate>& candidates);

// The queues a device opens and the one each QueueKind submits to; the fields match GpuDeviceInfo's.
struct GpuQueuePlan {
    uint32_t computeFamily = 0;
    uint32_t transferFamily = 0;
    uint32_t computeQueueIndex = 0;
    uint32_t uploadQueueIndex = 0;
    uint32_t downloadQueueIndex = 0;
    // Queues to open in each family. transferQueues is 0 when transferFamily is computeFamily.
    uint32_t computeQueues = 0;
    uint32_t transferQueues = 0;
    bool transferSharesComputeQueue = false;
    // graphicsQueues is 0 when there is no graphics family or it is computeFamily, whose compute queue it then shares.
    bool graphics = false;
    uint32_t graphicsFamily = 0;
    uint32_t graphicsQueueIndex = 0;
    uint32_t graphicsQueues = 0;
    bool graphicsSharesComputeQueue = false;
};

// Routes uploads and downloads to the first transfer-only family when there is one, else to extra queues of the
// compute family, which itself is the first one without graphics, else the first with compute. Empty when no family
// has compute. The graphics queue is in the compute family when that has graphics, else in the first family with
// graphics and compute; the compute choice never depends on it.
std::optional<GpuQueuePlan> planQueues(std::span<const VkQueueFamilyProperties> families);

// A RADV_PERFTEST-style list (current may be null) with token appended, unless it already holds token.
std::string withPerftestToken(const char* current, std::string_view token);

// Adds the transfer_queue token to RADV_PERFTEST, once per process. It edits the environment, so call it from the
// main thread before any thread that reads the environment is started; GpuDevice::create calls it too for programs
// without that early call.
void requestTransferOnlyFamily();

// The type of each Vulkan physical device, in the order GpuDevice's numeric selector indexes them, read through a
// throwaway instance. Empty when there is no loader or no device.
std::vector<VkPhysicalDeviceType> enumeratePhysicalDeviceTypes();

class GpuDevice {
public:
    static GpuStatus create(const GpuDeviceOptions& options, std::unique_ptr<GpuDevice>& out);

    ~GpuDevice();
    GpuDevice(const GpuDevice&) = delete;
    GpuDevice& operator=(const GpuDevice&) = delete;

    const GpuDeviceInfo& info() const { return info_; }
    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physicalDevice() const { return physical_; }
    VkDevice device() const { return device_; }
    VmaAllocator allocator() const { return allocator_; }
    uint32_t queueFamily(QueueKind kind) const;

    // True when the device exposes VK_KHR_acceleration_structure, VK_KHR_ray_query and
    // VK_KHR_deferred_host_operations with bufferDeviceAddress, and they were enabled, which also makes VMA allocate
    // with device addresses. NATRON_GPU_NO_RAY_QUERY=1 forces false.
    bool supportsRayQuery() const { return info_.rayQuery; }
    bool supportsConditionalRendering() const { return info_.conditionalRendering; }
    bool supportsInt64() const { return info_.shaderInt64; }

    // GpuDeviceInfo::rasterFloatBlend, unless setRasterFloatBlendOffForTests() turned it off. Nodes that draw ask
    // this rather than the info, so a test can place them as a device without the capability would.
    bool rasterFloatBlend() const;

    // Makes rasterFloatBlend() false on every device while `off` is true.
    static void setRasterFloatBlendOffForTests(bool off);
    PFN_vkCmdBeginConditionalRenderingEXT beginConditionalRenderingFn() const { return beginConditionalRendering_; }
    PFN_vkCmdEndConditionalRenderingEXT endConditionalRenderingFn() const { return endConditionalRendering_; }

    bool isLost() const { return lost_.load(std::memory_order_acquire); }

    GpuStatus submit(QueueKind kind, std::span<const VkSubmitInfo2> submits, VkFence fence);
    // As submit(), without counting an operation: for background work whose submissions must not move the operation
    // a fault plan fires on.
    GpuStatus submitUncounted(QueueKind kind, std::span<const VkSubmitInfo2> submits, VkFence fence);

    GpuStatus createTimelineSemaphore(uint64_t initialValue, VkSemaphore& out);
    GpuStatus waitSemaphore(VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs);
    GpuStatus waitIdle();

    GpuStatus queryBudget(std::vector<VmaBudget>& out);

    // Funnels a raw Vulkan result through the lost-device latch.
    GpuStatus check(VkResult result, const char* what);

    // Counts one operation against the fault plan and returns the injected failure when it is due.
    GpuStatus countOperation();

    // Replaces the fault plan with one firing on the `inOperations`-th operation counted from now, for tests that
    // need a fault at a point of a workload rather than at a count from creation. Kind::Off disarms it.
    void injectFault(GpuFaultPlan::Kind kind, uint64_t inOperations);

    // Waits until every queue is idle even once a loss was latched: an injected loss leaves the device running
    // the work submitted before it, which may still read or write host memory its owner is about to free. On a
    // device that is really lost the wait returns at once, and after abandonInFlightWork() it is skipped. Holds
    // every queue lock for the wait.
    void drainQueues();

    // Latches a loss for work that was submitted but did not finish in time. Vulkan cannot cancel it and it may
    // never finish, so from then on nothing waits for the queues and nothing it may use is destroyed: buffers,
    // textures and the device itself leak instead, and their owners park what they hold with parkForever().
    void abandonInFlightWork(const char* what);
    bool hasAbandonedWork() const { return abandoned_.load(std::memory_order_acquire); }

    // Keeps `object` alive until the process exits, without ever destroying it.
    static void parkForever(std::shared_ptr<void> object);

    // Takes over `fence`, of submitted work nobody waits for any more, and keeps `holdings` alive until it signals;
    // a reap then destroys the fence and releases them. `buffers` are what the work reads or writes, whose pooled
    // releases retiringMark() holds back. A fence that reports the device lost, and every fence once
    // abandonInFlightWork() runs, has its holdings parked with parkForever() instead.
    void retireWhenSignalled(VkFence fence, std::shared_ptr<void> holdings, std::vector<VkBuffer> buffers = {});

    // Reaps every retiring fence that has signalled and releases what they held. Every submit and drainQueues() reap
    // too, but leave the release to the next call of this, of finishRetiring() or of a buffer pool's acquire(), as
    // their callers may hold locks that the holdings' destructors take. Returns at once when another thread is
    // reaping.
    void reapRetired();

    // Waits, 30 s at most in all, for every fence retiring now, then reaps and releases them, for the owner of
    // something the holdings refer to, before it goes away. A fence still pending then is handled as
    // GpuRecordContext::submitAndWait handles one, through abandonInFlightWork().
    void finishRetiring();

    bool hasRetiringWork() const { return retiringCount_.load(std::memory_order_acquire) != 0; }
    // Fences every device of the process is retiring now, for profiles.
    static size_t retiringFencesInProcess();

    // Runs `destroy` once every fence retiring now has been reaped, as what it destroys may be used by their work, or
    // at once when none is retiring.
    void destroyWhenRetired(std::function<void()> destroy);

    // For `buffer` released now: 0 when no retiring work uses it, else a mark that retiredThrough() accepts once
    // every fence retiring now that uses it has been reaped.
    uint64_t retiringMark(VkBuffer buffer) const;
    bool retiredThrough(uint64_t mark) const;

private:
    struct Queue {
        VkQueue handle = VK_NULL_HANDLE;
        std::mutex mutex;
    };

    // Shared with finishRetiring() while it waits unlocked, so that a reap meanwhile does not destroy it.
    struct RetiringFence {
        VkDevice device = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        ~RetiringFence();
    };

    struct Retiring {
        uint64_t serial = 0;
        std::shared_ptr<RetiringFence> fence;
        std::shared_ptr<void> holdings;
        std::vector<std::shared_ptr<void>> deferred;
        // Sorted.
        std::vector<VkBuffer> buffers;
    };

    GpuDevice() = default;

    Queue& queueFor(QueueKind kind);
    GpuStatus lostStatus() const;
    VkResult waitIdleLocked();
    void collectSignalled(bool block);
    void releaseReaped();
    void parkRetiringLocked();

    GpuDeviceInfo info_;
    GpuDebugMessageFn debugMessage_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    PFN_vkCmdBeginConditionalRenderingEXT beginConditionalRendering_ = nullptr;
    PFN_vkCmdEndConditionalRenderingEXT endConditionalRendering_ = nullptr;
    VmaAllocator allocator_ = nullptr;
    uint32_t memoryHeapCount_ = 0;

    // The distinct VkQueues, each with the lock Vulkan's external synchronization of vkQueueSubmit2 needs, and
    // the one each QueueKind submits to.
    std::array<Queue, 4> queues_;
    std::array<Queue*, 4> route_ {};

    // The fault plan, written by injectFault() while other threads count operations; faultAt_ 0 means none.
    std::atomic<GpuFaultPlan::Kind> faultKind_ { GpuFaultPlan::Kind::Off };
    std::atomic<uint64_t> faultAt_ { 0 };
    std::atomic<bool> faultRegionOnly_ { false };
    std::atomic<uint64_t> operations_ { 0 };
    std::atomic<uint64_t> regionOperations_ { 0 };
    std::function<void()> onDeviceLost_;
    std::atomic<bool> lost_ { false };
    std::atomic<bool> abandoned_ { false };

    mutable std::mutex retiringMutex_;
    std::vector<Retiring> retiring_;
    uint64_t nextRetiringSerial_ = 0;
    std::atomic<size_t> retiringCount_ { 0 };
    void setRetiringCount(size_t count);
    // What reaped entries held, released by the next releaseReaped().
    std::vector<std::shared_ptr<void>> reaped_;
    std::atomic<size_t> reapedCount_ { 0 };
};

} // namespace gpu
