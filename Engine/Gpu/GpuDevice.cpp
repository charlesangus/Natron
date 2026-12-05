#include "GpuDevice.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>

#include "Global/FloatingPointExceptions.h"

namespace gpu {

namespace {

    GpuStatus fail(VkResult r, std::string msg)
    {
        return GpuStatus { r, std::move(msg) };
    }

    std::string lower(std::string_view s)
    {
        std::string out(s);
        std::transform(out.begin(), out.end(), out.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    }

    bool hasName(const std::vector<VkExtensionProperties>& exts, const char* name)
    {
        return std::any_of(exts.begin(), exts.end(), [&](const VkExtensionProperties& e) {
            return std::strcmp(e.extensionName, name) == 0;
        });
    }

    int typeRank(VkPhysicalDeviceType t)
    {
        switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return 0;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return 1;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return 2;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return 3;
        default:
            return 4;
        }
    }

    const char* typeName(VkPhysicalDeviceType t)
    {
        switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return "cpu";
        default:
            return "other";
        }
    }

    std::string sizeText(uint64_t bytes)
    {
        constexpr uint64_t kGiB = 1ull << 30;
        constexpr uint64_t kMiB = 1ull << 20;
        if (bytes >= kGiB) {
            return std::to_string((bytes + kGiB / 2) / kGiB) + " GiB";
        }
        return std::to_string((bytes + kMiB / 2) / kMiB) + " MiB";
    }

    // NVIDIA packs driverVersion as 10.8.8.6 bits rather than the Vulkan 7.10.12 layout.
    std::string driverVersionText(const VkPhysicalDeviceProperties& p)
    {
        const uint32_t v = p.driverVersion;
        if (p.vendorID == 0x10DE) {
            return std::to_string(v >> 22) + "." + std::to_string((v >> 14) & 0xff) + "."
                + std::to_string((v >> 6) & 0xff);
        }
        return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "."
            + std::to_string(VK_API_VERSION_PATCH(v));
    }

    uint64_t largestDeviceLocalHeap(VkPhysicalDevice pd)
    {
        VkPhysicalDeviceMemoryProperties mem {};
        vkGetPhysicalDeviceMemoryProperties(pd, &mem);
        uint64_t localHeap = 0;
        for (uint32_t i = 0; i < mem.memoryHeapCount; ++i) {
            if (mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                localHeap = std::max<uint64_t>(localHeap, mem.memoryHeaps[i].size);
            }
        }
        return localHeap;
    }

    struct Features {
        VkPhysicalDeviceVulkan11Features f11 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        VkPhysicalDeviceVulkan12Features f12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceVulkan13Features f13 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceAccelerationStructureFeaturesKHR accel { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
        VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT };
        VkPhysicalDeviceFeatures2 f2 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        void** tail = &f13.pNext;

        Features()
        {
            f2.pNext = &f11;
            f11.pNext = &f12;
            f12.pNext = &f13;
        }
        // The extension structs may only be chained on a device that exposes their extensions.
        void chainRayQuery()
        {
            *tail = &accel;
            accel.pNext = &rayQuery;
            tail = &rayQuery.pNext;
        }
        void chainConditionalRendering()
        {
            *tail = &conditional;
            tail = &conditional.pNext;
        }
        Features(const Features&) = delete;
        Features& operator=(const Features&) = delete;
    };

    bool formatBlendsAsAttachment(VkPhysicalDevice pd, VkFormat format)
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(pd, format, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
            | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT
            | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        return (fp.optimalTilingFeatures & need) == need;
    }

    bool formatHasFeatures(VkPhysicalDevice pd, VkFormat format, VkFormatFeatureFlags need)
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(pd, format, &fp);
        return (fp.optimalTilingFeatures & need) == need;
    }

    bool meetsRequirements(VkPhysicalDevice pd, const VkPhysicalDeviceProperties& props)
    {
        if (props.apiVersion < VK_API_VERSION_1_3) {
            return false;
        }
        Features f;
        vkGetPhysicalDeviceFeatures2(pd, &f.f2);
        return f.f12.timelineSemaphore && f.f13.synchronization2 && f.f11.storageBuffer16BitAccess;
    }

    GpuStatus enumeratePhysical(VkInstance inst, std::vector<VkPhysicalDevice>& out)
    {
        uint32_t n = 0;
        // lavapipe initialises while the devices are enumerated, and Mesa's compilers raise FE_INVALID,
        // which debug builds trap on the thread making the call.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        VkResult r = vkEnumeratePhysicalDevices(inst, &n, nullptr);
        if (r != VK_SUCCESS) {
            return fail(r, "vkEnumeratePhysicalDevices failed");
        }
        out.resize(n);
        r = vkEnumeratePhysicalDevices(inst, &n, out.data());
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
            return fail(r, "vkEnumeratePhysicalDevices failed");
        }
        out.resize(n);
        return {};
    }

    bool layerPresent(const char* name)
    {
        uint32_t n = 0;
        if (vkEnumerateInstanceLayerProperties(&n, nullptr) != VK_SUCCESS) {
            return false;
        }
        std::vector<VkLayerProperties> layers(n);
        if (vkEnumerateInstanceLayerProperties(&n, layers.data()) < 0) {
            return false;
        }
        return std::any_of(layers.begin(), layers.end(), [&](const VkLayerProperties& l) {
            return std::strcmp(l.layerName, name) == 0;
        });
    }

    bool instanceExtensionPresent(const char* layer, const char* name)
    {
        uint32_t n = 0;
        if (vkEnumerateInstanceExtensionProperties(layer, &n, nullptr) != VK_SUCCESS) {
            return false;
        }
        std::vector<VkExtensionProperties> exts(n);
        if (vkEnumerateInstanceExtensionProperties(layer, &n, exts.data()) < 0) {
            return false;
        }
        return hasName(exts, name);
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL forwardDebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                       VkDebugUtilsMessageTypeFlagsEXT types,
                                                       const VkDebugUtilsMessengerCallbackDataEXT* data, void* user)
    {
        const auto* fn = static_cast<const GpuDebugMessageFn*>(user);
        (*fn)(severity, types, data && data->pMessage ? data->pMessage : "");
        return VK_FALSE;
    }

    VkDebugUtilsMessengerCreateInfoEXT messengerInfo(const GpuDebugMessageFn& fn)
    {
        VkDebugUtilsMessengerCreateInfoEXT ci { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
            | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        ci.pfnUserCallback = forwardDebugMessage;
        ci.pUserData = const_cast<GpuDebugMessageFn*>(&fn);
        return ci;
    }

    bool envFlag(const char* name)
    {
        const char* v = std::getenv(name);
        return v && std::strcmp(v, "1") == 0;
    }

    GpuStatus createInstance(bool wantValidation, const GpuDebugMessageFn& debug, VkInstance& inst,
                             bool& validationOn, bool& messengerOn)
    {
        requestTransferOnlyFamily();
        VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "natron-gpu";
        app.apiVersion = VK_API_VERSION_1_3;

        static const char* kValidation = "VK_LAYER_KHRONOS_validation";
        validationOn = wantValidation && layerPresent(kValidation);
        messengerOn = debug && (instanceExtensionPresent(nullptr, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) || (validationOn && instanceExtensionPresent(kValidation, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)));

        VkInstanceCreateInfo ci { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        ci.pApplicationInfo = &app;
        if (validationOn) {
            ci.enabledLayerCount = 1;
            ci.ppEnabledLayerNames = &kValidation;
        }
        static const char* kDebugUtils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        // Chained so messages from vkCreateInstance and vkDestroyInstance reach the callback too.
        VkDebugUtilsMessengerCreateInfoEXT mci {};
        if (messengerOn) {
            mci = messengerInfo(debug);
            ci.pNext = &mci;
            ci.enabledExtensionCount = 1;
            ci.ppEnabledExtensionNames = &kDebugUtils;
        }
        VkResult r;
        {
            // The loader and Mesa's drivers do float work of their own here, which debug builds trap.
            const boost_adaptbx::floating_point::FpTrapGuard noTraps;
            r = vkCreateInstance(&ci, nullptr, &inst);
        }
        if (r != VK_SUCCESS) {
            return fail(r, "vkCreateInstance failed");
        }
        return {};
    }

    std::atomic<size_t> gRetiringInProcess { 0 };

} // namespace

size_t
GpuDevice::retiringFencesInProcess()
{
    return gRetiringInProcess.load(std::memory_order_relaxed);
}

void
GpuDevice::setRetiringCount(size_t count)
{
    const size_t before = retiringCount_.exchange(count, std::memory_order_acq_rel);
    // Wraps through unsigned arithmetic when the count falls.
    gRetiringInProcess.fetch_add(count - before, std::memory_order_relaxed);
}

bool
isUnifiedMemory(VkPhysicalDeviceType type)
{
    return (type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) || (type == VK_PHYSICAL_DEVICE_TYPE_CPU);
}

std::optional<GpuAutoPick>
pickAutoDevice(const std::vector<GpuDeviceCandidate>& candidates)
{
    std::vector<size_t> order;
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].meetsRequirements) {
            order.push_back(i);
        }
    }
    if (order.empty()) {
        return std::nullopt;
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const GpuDeviceCandidate& x = candidates[a];
        const GpuDeviceCandidate& y = candidates[b];
        if (typeRank(x.type) != typeRank(y.type)) {
            return typeRank(x.type) < typeRank(y.type);
        }
        if (x.deviceLocalHeapSize != y.deviceLocalHeapSize) {
            return x.deviceLocalHeapSize > y.deviceLocalHeapSize;
        }
        return x.index < y.index;
    });

    const GpuDeviceCandidate& best = candidates[order.front()];
    GpuAutoPick pick;
    pick.candidate = order.front();
    pick.reason = std::string("auto: ") + typeName(best.type) + ", " + sizeText(best.deviceLocalHeapSize);
    for (size_t k = 1; k < order.size(); ++k) {
        const GpuDeviceCandidate& other = candidates[order[k]];
        pick.reason += (k == 1 ? ", over " : ", ") + other.name;
        if (other.type == best.type) {
            pick.reason += " (" + sizeText(other.deviceLocalHeapSize) + ")";
        } else {
            pick.reason += std::string(" (") + typeName(other.type) + ")";
        }
    }
    return pick;
}

// RADV exposes its SDMA engines as a transfer-only queue family only under RADV_PERFTEST=transfer_queue, which it
// reads as each instance is created. Copies there run several times faster than on the compute queue and stop
// contending with kernels; other drivers ignore the variable.
void
requestTransferOnlyFamily()
{
#ifndef _WIN32
    static std::once_flag once;
    std::call_once(once, [] {
        const char* current = std::getenv("RADV_PERFTEST");
        const std::string value = withPerftestToken(current, "transfer_queue");
        if (!current || value != current) {
            setenv("RADV_PERFTEST", value.c_str(), 1);
        }
    });
#endif
}

std::string
withPerftestToken(const char* current, std::string_view token)
{
    std::string value = current ? current : "";
    // Mesa splits these lists on commas and spaces alike.
    std::string_view rest = value;
    while (!rest.empty()) {
        const size_t skip = rest.find_first_not_of(", ");
        if (skip == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(skip);
        const size_t end = rest.find_first_of(", ");
        if (rest.substr(0, end) == token) {
            return value;
        }
        rest = (end == std::string_view::npos) ? std::string_view() : rest.substr(end);
    }
    if (!value.empty()) {
        value += ',';
    }
    value += token;
    return value;
}

std::optional<GpuQueuePlan>
planQueues(std::span<const VkQueueFamilyProperties> families)
{
    // Prefer a compute family without graphics so compute work does not share a hardware queue with it.
    int compute = -1;
    for (size_t i = 0; i < families.size(); ++i) {
        if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
            continue;
        }
        if (compute < 0 || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            compute = static_cast<int>(i);
            if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                break;
            }
        }
    }
    if (compute < 0) {
        return std::nullopt;
    }
    int transfer = -1;
    for (size_t i = 0; i < families.size(); ++i) {
        if ((families[i].queueFlags & VK_QUEUE_TRANSFER_BIT)
            && !(families[i].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT))) {
            transfer = static_cast<int>(i);
            break;
        }
    }
    // Uploads and downloads get queues of their own, so that both overlap compute and each other, as far as the
    // families have queues to give: without a transfer-only family they come out of the compute family, and with
    // only two queues there they share the second.
    GpuQueuePlan plan;
    plan.computeFamily = static_cast<uint32_t>(compute);
    plan.computeQueueIndex = 0;
    plan.computeQueues = 1;
    if (transfer >= 0) {
        plan.transferFamily = static_cast<uint32_t>(transfer);
        plan.transferQueues = std::min<uint32_t>(std::max<uint32_t>(families[transfer].queueCount, 1), 2);
        plan.uploadQueueIndex = 0;
        plan.downloadQueueIndex = plan.transferQueues - 1;
    } else {
        plan.transferFamily = plan.computeFamily;
        plan.computeQueues = std::min<uint32_t>(std::max<uint32_t>(families[compute].queueCount, 1), 3);
        plan.uploadQueueIndex = plan.computeQueues > 1 ? 1 : 0;
        plan.downloadQueueIndex = plan.computeQueues - 1;
    }
    plan.transferSharesComputeQueue = transfer < 0 && plan.computeQueues == 1;

    constexpr VkQueueFlags graphicsAndCompute = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    if ((families[compute].queueFlags & graphicsAndCompute) == graphicsAndCompute) {
        plan.graphics = true;
        plan.graphicsFamily = plan.computeFamily;
        plan.graphicsQueueIndex = plan.computeQueueIndex;
        plan.graphicsSharesComputeQueue = true;
    } else {
        for (size_t i = 0; i < families.size(); ++i) {
            if ((families[i].queueFlags & graphicsAndCompute) == graphicsAndCompute && families[i].queueCount > 0) {
                plan.graphics = true;
                plan.graphicsFamily = static_cast<uint32_t>(i);
                plan.graphicsQueueIndex = 0;
                plan.graphicsQueues = 1;
                break;
            }
        }
    }
    return plan;
}

std::vector<VkPhysicalDeviceType>
enumeratePhysicalDeviceTypes()
{
    std::vector<VkPhysicalDeviceType> types;
    VkApplicationInfo app {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    // The loader and Mesa's drivers do float work of their own here, which debug builds trap.
    const boost_adaptbx::floating_point::FpTrapGuard noTraps;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
        return types;
    }
    std::vector<VkPhysicalDevice> pds;
    if (enumeratePhysical(instance, pds)) {
        for (VkPhysicalDevice pd : pds) {
            VkPhysicalDeviceProperties props {};
            vkGetPhysicalDeviceProperties(pd, &props);
            types.push_back(props.deviceType);
        }
    }
    vkDestroyInstance(instance, nullptr);
    return types;
}

GpuStatus
GpuDevice::create(const GpuDeviceOptions& options, std::unique_ptr<GpuDevice>& out)
{
    out.reset();
    std::unique_ptr<GpuDevice> dev(new GpuDevice);
    dev->debugMessage_ = options.debugMessage;
    if (options.fault.kind != GpuFaultPlan::Kind::Off) {
        dev->faultKind_.store(options.fault.kind);
        dev->faultAt_.store(options.fault.atOperation);
        dev->faultRegionOnly_.store(options.fault.regionOnly);
    }
    dev->onDeviceLost_ = options.onDeviceLost;

    if (GpuStatus s = createInstance(options.enableValidation || envFlag("NATRON_GPU_VALIDATION"),
                                     dev->debugMessage_, dev->instance_, dev->info_.validationEnabled,
                                     dev->info_.debugMessenger);
        !s) {
        return s;
    }
    if (dev->info_.debugMessenger) {
        auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(dev->instance_, "vkCreateDebugUtilsMessengerEXT"));
        const VkDebugUtilsMessengerCreateInfoEXT mci = messengerInfo(dev->debugMessage_);
        if (!create) {
            return fail(VK_ERROR_EXTENSION_NOT_PRESENT, "vkCreateDebugUtilsMessengerEXT unavailable");
        }
        if (VkResult r = create(dev->instance_, &mci, nullptr, &dev->messenger_); r != VK_SUCCESS) {
            return fail(r, "vkCreateDebugUtilsMessengerEXT failed");
        }
    }

    std::vector<VkPhysicalDevice> pds;
    if (GpuStatus s = enumeratePhysical(dev->instance_, pds); !s) {
        return s;
    }
    if (pds.empty()) {
        return fail(VK_ERROR_INITIALIZATION_FAILED, "no Vulkan physical devices");
    }

    std::string selector = options.deviceSelector;
    std::string selectionReason;
    if (!selector.empty()) {
        selectionReason = "device selector " + selector;
    } else if (const char* env = std::getenv("NATRON_GPU_DEVICE")) {
        selector = env;
        selectionReason = std::string("NATRON_GPU_DEVICE=") + env;
    }

    std::vector<VkPhysicalDeviceProperties> props(pds.size());
    for (size_t i = 0; i < pds.size(); ++i) {
        vkGetPhysicalDeviceProperties(pds[i], &props[i]);
    }

    int pick = -1;
    if (!selector.empty()) {
        const bool numeric = std::all_of(selector.begin(), selector.end(),
                                         [](unsigned char c) { return std::isdigit(c); });
        if (numeric) {
            const unsigned long idx = std::strtoul(selector.c_str(), nullptr, 10);
            if (idx < pds.size()) {
                pick = static_cast<int>(idx);
            }
        } else {
            const std::string needle = lower(selector);
            for (size_t i = 0; i < pds.size(); ++i) {
                if (lower(props[i].deviceName).find(needle) != std::string::npos) {
                    pick = static_cast<int>(i);
                    break;
                }
            }
        }
        if (pick < 0) {
            return fail(VK_ERROR_INITIALIZATION_FAILED,
                        "NATRON_GPU_DEVICE '" + selector + "' matches no device");
        }
        if (!meetsRequirements(pds[pick], props[pick])) {
            return fail(VK_ERROR_FEATURE_NOT_PRESENT,
                        std::string("device '") + props[pick].deviceName
                            + "' lacks Vulkan 1.3, timelineSemaphore, synchronization2 or storageBuffer16BitAccess");
        }
    } else {
        std::vector<GpuDeviceCandidate> candidates(pds.size());
        std::string skippedCpu;
        std::string skippedFeatures;
        for (size_t i = 0; i < pds.size(); ++i) {
            candidates[i].index = static_cast<uint32_t>(i);
            candidates[i].type = props[i].deviceType;
            candidates[i].deviceLocalHeapSize = largestDeviceLocalHeap(pds[i]);
            candidates[i].name = props[i].deviceName;
            candidates[i].meetsRequirements = meetsRequirements(pds[i], props[i]);
            if (!candidates[i].meetsRequirements && props[i].deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
                skippedFeatures += (skippedFeatures.empty() ? "" : ", ") + candidates[i].name;
            }
            if (props[i].deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                // A software rasteriser is only ever used when the user names it.
                if (candidates[i].meetsRequirements) {
                    skippedCpu += (skippedCpu.empty() ? "" : ", ") + candidates[i].name;
                }
                candidates[i].meetsRequirements = false;
            }
        }
        if (const std::optional<GpuAutoPick> best = pickAutoDevice(candidates)) {
            pick = static_cast<int>(candidates[best->candidate].index);
            selectionReason = best->reason;
        }
        if (pick < 0) {
            if (!skippedFeatures.empty()) {
                std::string message = "no GPU meets the required features (" + skippedFeatures + ")";
                if (!skippedCpu.empty()) {
                    message += "; CPU devices (" + skippedCpu + ") need NATRON_GPU_DEVICE";
                }
                return fail(VK_ERROR_FEATURE_NOT_PRESENT, message);
            }
            if (!skippedCpu.empty()) {
                return fail(VK_ERROR_FEATURE_NOT_PRESENT,
                            "only CPU Vulkan devices (" + skippedCpu
                                + ") are present; set NATRON_GPU_DEVICE to use one");
            }
            return fail(VK_ERROR_FEATURE_NOT_PRESENT, "no device meets the required features");
        }
    }

    dev->physical_ = pds[pick];
    const VkPhysicalDeviceProperties& pp = props[pick];
    dev->info_.name = pp.deviceName;
    dev->info_.type = pp.deviceType;
    dev->info_.apiVersion = pp.apiVersion;
    dev->info_.physicalDeviceIndex = static_cast<uint32_t>(pick);
    dev->info_.driverVersion = driverVersionText(pp);
    dev->info_.selectionReason = std::move(selectionReason);

    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(dev->physical_, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> fams(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(dev->physical_, &nf, fams.data());

    const std::optional<GpuQueuePlan> queues = planQueues(fams);
    if (!queues) {
        return fail(VK_ERROR_FEATURE_NOT_PRESENT, "no compute queue family");
    }
    dev->info_.computeFamily = queues->computeFamily;
    dev->info_.transferFamily = queues->transferFamily;
    dev->info_.computeQueueIndex = queues->computeQueueIndex;
    dev->info_.uploadQueueIndex = queues->uploadQueueIndex;
    dev->info_.downloadQueueIndex = queues->downloadQueueIndex;
    dev->info_.transferSharesComputeQueue = queues->transferSharesComputeQueue;
    dev->info_.graphicsQueue = queues->graphics;
    dev->info_.graphicsFamily = queues->graphicsFamily;
    dev->info_.graphicsQueueIndex = queues->graphicsQueueIndex;
    dev->info_.graphicsSharesComputeQueue = queues->graphicsSharesComputeQueue;

    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(dev->physical_, nullptr, &ne, nullptr);
    std::vector<VkExtensionProperties> exts(ne);
    vkEnumerateDeviceExtensionProperties(dev->physical_, nullptr, &ne, exts.data());

    std::vector<const char*> enabled;
    auto optional = [&](const char* name, bool& flag) {
        flag = hasName(exts, name);
        if (flag) {
            enabled.push_back(name);
        }
    };
    optional(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, dev->info_.externalMemoryFd);
    optional(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, dev->info_.externalSemaphoreFd);
    optional(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, dev->info_.externalMemoryHost);
    optional(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME, dev->info_.memoryBudget);
    const bool rayQueryExtensions = hasName(exts, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)
        && hasName(exts, VK_KHR_RAY_QUERY_EXTENSION_NAME)
        && hasName(exts, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    if (!options.disablePushDescriptor) {
        optional(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, dev->info_.pushDescriptor);
    }

    VkSampleCountFlags idSampleCounts = 0;
    {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hostProps {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT
        };
        VkPhysicalDeviceVulkan11Properties p11 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES };
        VkPhysicalDeviceVulkan12Properties p12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        p2.pNext = &p11;
        p11.pNext = &p12;
        if (dev->info_.externalMemoryHost) {
            p12.pNext = &hostProps;
        }
        vkGetPhysicalDeviceProperties2(dev->physical_, &p2);
        idSampleCounts = p12.framebufferIntegerColorSampleCounts & p2.properties.limits.framebufferDepthSampleCounts
            & p2.properties.limits.sampledImageIntegerSampleCounts;

        uint64_t range = p2.properties.limits.maxStorageBufferRange;
        if (options.maxStorageBufferRange != 0) {
            range = std::min<uint64_t>(range, options.maxStorageBufferRange);
        }
        dev->info_.maxStorageBufferRange = range;
        dev->info_.minStorageBufferOffsetAlignment = std::max<uint64_t>(p2.properties.limits.minStorageBufferOffsetAlignment, 1);
        dev->info_.maxDrawIndirectCount = std::max<uint32_t>(p2.properties.limits.maxDrawIndirectCount, 1);
        dev->info_.maxImageDimension2D = std::max<uint32_t>(p2.properties.limits.maxImageDimension2D, 1);
        dev->info_.copyChunkSize = std::max<uint64_t>(options.copyChunkSize, 1);
        dev->info_.maxMemoryAllocationSize = p11.maxMemoryAllocationSize;
        if (options.maxMemoryAllocationSize != 0) {
            dev->info_.maxMemoryAllocationSize = std::min<uint64_t>(p11.maxMemoryAllocationSize, options.maxMemoryAllocationSize);
        }
        dev->info_.minImportedHostPointerAlignment
            = dev->info_.externalMemoryHost ? hostProps.minImportedHostPointerAlignment : 0;

        dev->info_.deviceLocalHeapSize = largestDeviceLocalHeap(dev->physical_);
        dev->info_.unifiedMemory = isUnifiedMemory(dev->info_.type);
    }

    const bool conditionalExtension = hasName(exts, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
    Features avail;
    if (rayQueryExtensions) {
        avail.chainRayQuery();
    }
    if (conditionalExtension) {
        avail.chainConditionalRendering();
    }
    vkGetPhysicalDeviceFeatures2(dev->physical_, &avail.f2);
    dev->info_.shaderFloat16 = avail.f12.shaderFloat16 == VK_TRUE;
    // Every kernel other than the ray-traced ones runs without these, so a device lacking any of them stays on the
    // plain feature set and keeps allocations free of device-address flags.
    dev->info_.rayQuery = rayQueryExtensions && !envFlag("NATRON_GPU_NO_RAY_QUERY")
        && avail.accel.accelerationStructure == VK_TRUE && avail.rayQuery.rayQuery == VK_TRUE
        && avail.f12.bufferDeviceAddress == VK_TRUE;
    dev->info_.conditionalRendering = conditionalExtension && !envFlag("NATRON_GPU_NO_CONDITIONAL_RENDERING")
        && avail.conditional.conditionalRendering == VK_TRUE;
    dev->info_.dynamicRendering = avail.f13.dynamicRendering == VK_TRUE;
    dev->info_.multiDrawIndirect = avail.f2.features.multiDrawIndirect == VK_TRUE;
    if (!dev->info_.multiDrawIndirect) {
        dev->info_.maxDrawIndirectCount = 1;
    }
    dev->info_.vertexPipelineStores = avail.f2.features.vertexPipelineStoresAndAtomics == VK_TRUE;
    dev->info_.fragmentStores = avail.f2.features.fragmentStoresAndAtomics == VK_TRUE;
    dev->info_.rasterFloatBlend = dev->info_.graphicsQueue && dev->info_.dynamicRendering
        && dev->info_.vertexPipelineStores && dev->info_.fragmentStores
        && formatBlendsAsAttachment(dev->physical_, VK_FORMAT_R32G32B32A32_SFLOAT)
        && formatBlendsAsAttachment(dev->physical_, VK_FORMAT_R32_SFLOAT);
    dev->info_.geometryShader = avail.f2.features.geometryShader == VK_TRUE;
    dev->info_.hostQueryReset = avail.f12.hostQueryReset == VK_TRUE;
    {
        constexpr VkFormatFeatureFlags idTarget = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
            | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        dev->info_.rasterVisibility = dev->info_.graphicsQueue && dev->info_.dynamicRendering
            && dev->info_.vertexPipelineStores && dev->info_.fragmentStores && dev->info_.geometryShader
            && formatHasFeatures(dev->physical_, VK_FORMAT_D32_SFLOAT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            && formatHasFeatures(dev->physical_, VK_FORMAT_R32G32_UINT, idTarget)
            && formatHasFeatures(dev->physical_, VK_FORMAT_R32G32B32A32_UINT, idTarget);
    }
    dev->info_.sampleRateShading = avail.f2.features.sampleRateShading == VK_TRUE;
    if (dev->info_.rasterVisibility) {
        VkImageFormatProperties ids {};
        VkImageFormatProperties depth {};
        const bool idsOffered = vkGetPhysicalDeviceImageFormatProperties(
                                    dev->physical_, VK_FORMAT_R32G32_UINT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                        | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                    0, &ids)
            == VK_SUCCESS;
        const bool depthOffered = vkGetPhysicalDeviceImageFormatProperties(
                                      dev->physical_, VK_FORMAT_D32_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, &depth)
            == VK_SUCCESS;
        const bool idsSampled = formatHasFeatures(dev->physical_, VK_FORMAT_R32G32_UINT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
        dev->info_.rasterSampleCounts = VK_SAMPLE_COUNT_1_BIT;
        if (idsOffered && depthOffered && idsSampled) {
            dev->info_.rasterSampleCounts |= idSampleCounts & ids.sampleCounts & depth.sampleCounts;
        }
    }

    Features want;
    want.f11.storageBuffer16BitAccess = VK_TRUE;
    want.f12.timelineSemaphore = VK_TRUE;
    want.f12.shaderFloat16 = avail.f12.shaderFloat16;
    want.f12.hostQueryReset = avail.f12.hostQueryReset;
    want.f13.synchronization2 = VK_TRUE;
    if (dev->info_.rayQuery) {
        want.chainRayQuery();
        want.accel.accelerationStructure = VK_TRUE;
        want.rayQuery.rayQuery = VK_TRUE;
        want.f12.bufferDeviceAddress = VK_TRUE;
        enabled.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        enabled.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        enabled.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }
    if (dev->info_.conditionalRendering) {
        want.chainConditionalRendering();
        want.conditional.conditionalRendering = VK_TRUE;
        enabled.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
    }
    want.f13.dynamicRendering = avail.f13.dynamicRendering;
    want.f2.features.multiDrawIndirect = avail.f2.features.multiDrawIndirect;
    want.f2.features.vertexPipelineStoresAndAtomics = avail.f2.features.vertexPipelineStoresAndAtomics;
    want.f2.features.fragmentStoresAndAtomics = avail.f2.features.fragmentStoresAndAtomics;
    want.f2.features.geometryShader = avail.f2.features.geometryShader;
    want.f2.features.sampleRateShading = avail.f2.features.sampleRateShading;

    const float prios[3] = { 1.0f, 1.0f, 1.0f };
    std::vector<VkDeviceQueueCreateInfo> qcis;
    auto addQueues = [&](uint32_t family, uint32_t count) {
        VkDeviceQueueCreateInfo q { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        q.queueFamilyIndex = family;
        q.queueCount = count;
        q.pQueuePriorities = prios;
        qcis.push_back(q);
    };
    addQueues(queues->computeFamily, queues->computeQueues);
    if (queues->transferQueues > 0) {
        addQueues(queues->transferFamily, queues->transferQueues);
    }
    if (queues->graphicsQueues > 0) {
        addQueues(queues->graphicsFamily, queues->graphicsQueues);
    }

    VkDeviceCreateInfo dci { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &want.f2;
    dci.queueCreateInfoCount = static_cast<uint32_t>(qcis.size());
    dci.pQueueCreateInfos = qcis.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    dci.ppEnabledExtensionNames = enabled.data();
    VkResult r;
    {
        // lavapipe builds its blitter shaders while the device is created, and Mesa's compilers raise
        // FE_INVALID, which debug builds trap on this thread.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        r = vkCreateDevice(dev->physical_, &dci, nullptr, &dev->device_);
    }
    if (r != VK_SUCCESS) {
        return fail(r, "vkCreateDevice failed on " + dev->info_.name + " (VkResult " + std::to_string(static_cast<int>(r)) + ")");
    }
    if (dev->info_.conditionalRendering) {
        dev->beginConditionalRendering_ = reinterpret_cast<PFN_vkCmdBeginConditionalRenderingEXT>(
            vkGetDeviceProcAddr(dev->device_, "vkCmdBeginConditionalRenderingEXT"));
        dev->endConditionalRendering_ = reinterpret_cast<PFN_vkCmdEndConditionalRenderingEXT>(
            vkGetDeviceProcAddr(dev->device_, "vkCmdEndConditionalRenderingEXT"));
        dev->info_.conditionalRendering = dev->beginConditionalRendering_ && dev->endConditionalRendering_;
    }

    {
        const struct {
            QueueKind kind;
            uint32_t family;
            uint32_t index;
        } routes[] = {
            { QueueKind::Compute, dev->info_.computeFamily, dev->info_.computeQueueIndex },
            { QueueKind::Upload, dev->info_.transferFamily, dev->info_.uploadQueueIndex },
            { QueueKind::Download, dev->info_.transferFamily, dev->info_.downloadQueueIndex },
            { QueueKind::Graphics, dev->info_.graphicsFamily, dev->info_.graphicsQueueIndex },
        };
        size_t used = 0;
        for (const auto& r : routes) {
            if (r.kind == QueueKind::Graphics && !dev->info_.graphicsQueue) {
                continue;
            }
            VkQueue handle = VK_NULL_HANDLE;
            vkGetDeviceQueue(dev->device_, r.family, r.index, &handle);
            Queue* q = nullptr;
            for (size_t i = 0; i < used; ++i) {
                if (dev->queues_[i].handle == handle) {
                    q = &dev->queues_[i];
                }
            }
            if (!q) {
                q = &dev->queues_[used++];
                q->handle = handle;
            }
            dev->route_[static_cast<size_t>(r.kind)] = q;
        }
    }

    VmaAllocatorCreateInfo aci {};
    aci.instance = dev->instance_;
    aci.physicalDevice = dev->physical_;
    aci.device = dev->device_;
    aci.vulkanApiVersion = VK_API_VERSION_1_3;
    if (dev->info_.memoryBudget) {
        aci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    }
    if (dev->info_.rayQuery) {
        aci.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    }
    r = vmaCreateAllocator(&aci, &dev->allocator_);
    if (r != VK_SUCCESS) {
        return fail(r, "vmaCreateAllocator failed");
    }

    const VkPhysicalDeviceMemoryProperties* mp = nullptr;
    vmaGetMemoryProperties(dev->allocator_, &mp);
    dev->memoryHeapCount_ = mp->memoryHeapCount;

    out = std::move(dev);
    return {};
}

GpuDevice::~GpuDevice()
{
    if (hasAbandonedWork()) {
        return;
    }
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        std::vector<std::shared_ptr<void>> released;
        {
            std::lock_guard<std::mutex> lock(retiringMutex_);
            released.swap(reaped_);
            for (Retiring& r : retiring_) {
                released.push_back(std::move(r.holdings));
                for (std::shared_ptr<void>& d : r.deferred) {
                    released.push_back(std::move(d));
                }
            }
            retiring_.clear();
            setRetiringCount(0);
            reapedCount_.store(0, std::memory_order_release);
        }
        released.clear();
    }
    if (allocator_) {
        vmaDestroyAllocator(allocator_);
    }
    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
    }
    if (messenger_ != VK_NULL_HANDLE) {
        auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy) {
            destroy(instance_, messenger_, nullptr);
        }
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
    }
}

uint32_t
GpuDevice::queueFamily(QueueKind kind) const
{
    switch (kind) {
    case QueueKind::Compute:
        return info_.computeFamily;
    case QueueKind::Graphics:
        return info_.graphicsFamily;
    case QueueKind::Upload:
    case QueueKind::Download:
        break;
    }
    return info_.transferFamily;
}

GpuDevice::Queue&
GpuDevice::queueFor(QueueKind kind)
{
    return *route_[static_cast<size_t>(kind)];
}

GpuStatus
GpuDevice::lostStatus() const
{
    return fail(VK_ERROR_DEVICE_LOST, "device is lost");
}

GpuStatus
GpuDevice::check(VkResult result, const char* what)
{
    if (result == VK_ERROR_DEVICE_LOST && !lost_.exchange(true, std::memory_order_acq_rel) && onDeviceLost_) {
        onDeviceLost_();
    }
    if (result < 0) {
        return fail(result, std::string(what) + " failed");
    }
    return {};
}

GpuStatus
GpuDevice::countOperation()
{
    uint64_t n = operations_.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t at = faultAt_.load(std::memory_order_acquire);
    if (at == 0) {
        return {};
    }
    if (faultRegionOnly_.load(std::memory_order_acquire)) {
        if (!GpuRegionFaultScope::active()) {
            return {};
        }
        n = regionOperations_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    if (n != at) {
        return {};
    }
    const GpuFaultPlan::Kind kind = faultKind_.load(std::memory_order_acquire);
    if (kind == GpuFaultPlan::Kind::Off) {
        return {};
    }
    if (kind == GpuFaultPlan::Kind::DeviceLost) {
        return check(VK_ERROR_DEVICE_LOST, "injected fault");
    }
    return check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "injected fault");
}

void
GpuDevice::injectFault(GpuFaultPlan::Kind kind, uint64_t inOperations)
{
    if (kind == GpuFaultPlan::Kind::Off || inOperations == 0) {
        faultAt_.store(0, std::memory_order_release);
        faultKind_.store(GpuFaultPlan::Kind::Off, std::memory_order_release);
        return;
    }
    faultRegionOnly_.store(false, std::memory_order_release);
    faultKind_.store(kind, std::memory_order_release);
    faultAt_.store(operations_.load(std::memory_order_relaxed) + inOperations, std::memory_order_release);
}

void
GpuDevice::drainQueues()
{
    if ((device_ == VK_NULL_HANDLE) || hasAbandonedWork()) {
        return;
    }
    waitIdleLocked();
    collectSignalled(true);
}

void
GpuDevice::abandonInFlightWork(const char* what)
{
    // Set before the loss is latched, so that whoever sees the loss also sees there is nothing to drain.
    abandoned_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(retiringMutex_);
        parkRetiringLocked();
    }
    check(VK_ERROR_DEVICE_LOST, what);
}

namespace {
    // Set while releaseReaped() releases holdings, whose destructors may reach a reap again.
    thread_local bool tReaping = false;

    constexpr std::chrono::nanoseconds kRetiringTimeout = std::chrono::seconds(30);
}

GpuDevice::RetiringFence::~RetiringFence()
{
    vkDestroyFence(device, fence, nullptr);
}

void
GpuDevice::parkRetiringLocked()
{
    for (Retiring& r : retiring_) {
        // The work may never finish, so its fence is leaked with the rest.
        parkForever(std::move(r.fence));
        parkForever(std::move(r.holdings));
        for (std::shared_ptr<void>& d : r.deferred) {
            parkForever(std::move(d));
        }
    }
    retiring_.clear();
    setRetiringCount(0);
    // Their work finished, but nothing may release them once the device is abandoned: its destructor skips the
    // release, and what they refer to is parked by its owners.
    for (std::shared_ptr<void>& h : reaped_) {
        parkForever(std::move(h));
    }
    reaped_.clear();
    reapedCount_.store(0, std::memory_order_release);
}

void
GpuDevice::retireWhenSignalled(VkFence fence, std::shared_ptr<void> holdings, std::vector<VkBuffer> buffers)
{
    std::lock_guard<std::mutex> lock(retiringMutex_);
    if (hasAbandonedWork()) {
        parkForever(std::move(holdings));
        return;
    }
    std::sort(buffers.begin(), buffers.end());
    buffers.erase(std::unique(buffers.begin(), buffers.end()), buffers.end());
    Retiring r;
    r.serial = ++nextRetiringSerial_;
    r.fence = std::make_shared<RetiringFence>();
    r.fence->device = device_;
    r.fence->fence = fence;
    r.holdings = std::move(holdings);
    r.buffers = std::move(buffers);
    retiring_.push_back(std::move(r));
    setRetiringCount(retiring_.size());
}

void
GpuDevice::reapRetired()
{
    if (hasRetiringWork()) {
        collectSignalled(false);
    }
    releaseReaped();
}

void
GpuDevice::collectSignalled(bool block)
{
    VkResult lost = VK_SUCCESS;
    {
        std::unique_lock<std::mutex> lock(retiringMutex_, std::defer_lock);
        if (block) {
            lock.lock();
        } else if (!lock.try_lock()) {
            return;
        }
        for (auto it = retiring_.begin(); it != retiring_.end();) {
            const VkResult status = vkGetFenceStatus(device_, it->fence->fence);
            if (status == VK_NOT_READY) {
                ++it;
                continue;
            }
            if (status == VK_SUCCESS) {
                reaped_.push_back(std::move(it->holdings));
                for (std::shared_ptr<void>& d : it->deferred) {
                    reaped_.push_back(std::move(d));
                }
            } else {
                // The work may still be pending on a lost device, so its fence and holdings are leaked.
                lost = status;
                parkForever(std::move(it->fence));
                parkForever(std::move(it->holdings));
                for (std::shared_ptr<void>& d : it->deferred) {
                    parkForever(std::move(d));
                }
            }
            it = retiring_.erase(it);
        }
        setRetiringCount(retiring_.size());
        reapedCount_.store(reaped_.size(), std::memory_order_release);
    }
    if (lost != VK_SUCCESS) {
        check(lost, "vkGetFenceStatus");
    }
}

void
GpuDevice::releaseReaped()
{
    if (tReaping || (reapedCount_.load(std::memory_order_acquire) == 0)) {
        return;
    }
    std::vector<std::shared_ptr<void>> released;
    {
        std::lock_guard<std::mutex> lock(retiringMutex_);
        released.swap(reaped_);
        reapedCount_.store(0, std::memory_order_release);
    }
    // Released with no lock held: the holdings return buffers to their pool and end their registry's recording.
    tReaping = true;
    released.clear();
    tReaping = false;
}

void
GpuDevice::finishRetiring()
{
    if ((device_ == VK_NULL_HANDLE) || hasAbandonedWork()) {
        return;
    }
    if (hasRetiringWork()) {
        std::vector<std::shared_ptr<RetiringFence>> fences;
        {
            std::lock_guard<std::mutex> lock(retiringMutex_);
            for (const Retiring& r : retiring_) {
                fences.push_back(r.fence);
            }
        }
        const auto deadline = std::chrono::steady_clock::now() + kRetiringTimeout;
        bool timedOut = false;
        for (const std::shared_ptr<RetiringFence>& f : fences) {
            const auto left = std::max(std::chrono::steady_clock::duration::zero(), deadline - std::chrono::steady_clock::now());
            const uint64_t leftNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(left).count());
            const VkResult waited = vkWaitForFences(device_, 1, &f->fence, VK_TRUE, leftNs);
            if (waited == VK_TIMEOUT) {
                timedOut = true;
                break;
            }
            if (waited != VK_SUCCESS) {
                // The reap below finds the loss.
                break;
            }
        }
        if (timedOut) {
            std::fprintf(stderr, "GpuDevice: stopped device work did not finish within %llu ms; the GPU device is treated as lost\n",
                         static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(kRetiringTimeout).count()));
            // Parks the fences before this drops its references to them, so that none is destroyed while pending.
            abandonInFlightWork("vkWaitForFences");
            return;
        }
        fences.clear();
        collectSignalled(true);
    }
    releaseReaped();
}

void
GpuDevice::destroyWhenRetired(std::function<void()> destroy)
{
    if (!destroy) {
        return;
    }
    if (hasRetiringWork()) {
        std::lock_guard<std::mutex> lock(retiringMutex_);
        if (!retiring_.empty()) {
            // Shared by every entry retiring now, so that it runs when the last of them is reaped.
            std::shared_ptr<void> deferred(nullptr, [destroy = std::move(destroy)](void*) { destroy(); });
            for (Retiring& r : retiring_) {
                r.deferred.push_back(deferred);
            }
            return;
        }
    }
    destroy();
}

uint64_t
GpuDevice::retiringMark(VkBuffer buffer) const
{
    if ((buffer == VK_NULL_HANDLE) || !hasRetiringWork()) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(retiringMutex_);
    for (auto it = retiring_.rbegin(); it != retiring_.rend(); ++it) {
        if (std::binary_search(it->buffers.begin(), it->buffers.end(), buffer)) {
            return it->serial;
        }
    }
    return 0;
}

bool
GpuDevice::retiredThrough(uint64_t mark) const
{
    if ((mark == 0) || !hasRetiringWork()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(retiringMutex_);
    for (const Retiring& r : retiring_) {
        if (r.serial <= mark) {
            return false;
        }
    }
    return true;
}

void
GpuDevice::parkForever(std::shared_ptr<void> object)
{
    // Heap-allocated and never freed, so that exit runs no destructor on what is parked.
    static std::mutex* const mutex = new std::mutex;
    static std::vector<std::shared_ptr<void>>* const parked = new std::vector<std::shared_ptr<void>>;
    std::lock_guard<std::mutex> lock(*mutex);
    parked->push_back(std::move(object));
}

VkResult
GpuDevice::waitIdleLocked()
{
    // Vulkan requires every queue of the device to be externally synchronized across vkDeviceWaitIdle.
    std::scoped_lock lock(queues_[0].mutex, queues_[1].mutex, queues_[2].mutex, queues_[3].mutex);
    return vkDeviceWaitIdle(device_);
}

bool
GpuFaultPlan::parse(const std::string& text, GpuFaultPlan& out)
{
    const size_t at = text.find('@');
    if (at == std::string::npos) {
        return false;
    }
    const std::string kind = text.substr(0, at);
    std::string num = text.substr(at + 1);
    const std::string regionPrefix = "region:";
    const bool regionOnly = num.compare(0, regionPrefix.size(), regionPrefix) == 0;
    if (regionOnly) {
        num = num.substr(regionPrefix.size());
    }
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos || num.size() > 18) {
        return false;
    }
    const uint64_t n = std::stoull(num);
    if (n == 0) {
        return false;
    }
    if (kind == "lost") {
        out = { Kind::DeviceLost, n, regionOnly };
    } else if (kind == "oom") {
        out = { Kind::OutOfMemory, n, regionOnly };
    } else {
        return false;
    }
    return true;
}

namespace {
    thread_local bool tInGpuRegion = false;
}

GpuRegionFaultScope::GpuRegionFaultScope()
    : previous_(tInGpuRegion)
{
    tInGpuRegion = true;
}

GpuRegionFaultScope::~GpuRegionFaultScope()
{
    tInGpuRegion = previous_;
}

bool
GpuRegionFaultScope::active()
{
    return tInGpuRegion;
}

GpuStatus
GpuDevice::submit(QueueKind kind, std::span<const VkSubmitInfo2> submits, VkFence fence)
{
    if (isLost()) {
        return lostStatus();
    }
    if (GpuStatus injected = countOperation(); !injected) {
        return injected;
    }
    return submitUncounted(kind, submits, fence);
}

GpuStatus
GpuDevice::submitUncounted(QueueKind kind, std::span<const VkSubmitInfo2> submits, VkFence fence)
{
    if (isLost()) {
        return lostStatus();
    }
    if (!route_[static_cast<size_t>(kind)]) {
        return fail(VK_ERROR_FEATURE_NOT_PRESENT, "the device has no queue of that kind");
    }
    if (hasRetiringWork()) {
        collectSignalled(false);
    }
    Queue& q = queueFor(kind);
    std::lock_guard<std::mutex> lock(q.mutex);
    return check(vkQueueSubmit2(q.handle, static_cast<uint32_t>(submits.size()), submits.data(), fence),
                 "vkQueueSubmit2");
}

GpuStatus
GpuDevice::createTimelineSemaphore(uint64_t initialValue, VkSemaphore& out)
{
    if (isLost()) {
        return lostStatus();
    }
    VkSemaphoreTypeCreateInfo type { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = initialValue;
    VkSemaphoreCreateInfo ci { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    ci.pNext = &type;
    return check(vkCreateSemaphore(device_, &ci, nullptr, &out), "vkCreateSemaphore");
}

GpuStatus
GpuDevice::waitSemaphore(VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs)
{
    if (isLost()) {
        return lostStatus();
    }
    VkSemaphoreWaitInfo wi { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
    wi.semaphoreCount = 1;
    wi.pSemaphores = &semaphore;
    wi.pValues = &value;
    const VkResult r = vkWaitSemaphores(device_, &wi, timeoutNs);
    if (r == VK_TIMEOUT) {
        return fail(VK_TIMEOUT, "vkWaitSemaphores timed out");
    }
    return check(r, "vkWaitSemaphores");
}

GpuStatus
GpuDevice::waitIdle()
{
    if (isLost()) {
        return lostStatus();
    }
    return check(waitIdleLocked(), "vkDeviceWaitIdle");
}

GpuStatus
GpuDevice::queryBudget(std::vector<VmaBudget>& out)
{
    if (isLost()) {
        return lostStatus();
    }
    out.assign(memoryHeapCount_, VmaBudget {});
    vmaGetHeapBudgets(allocator_, out.data());
    return {};
}

} // namespace gpu
