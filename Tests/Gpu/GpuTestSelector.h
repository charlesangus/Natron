#pragma once

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifdef NATRON_HAVE_GPU
#include "GpuDevice.h"
#endif

namespace gputest {

// The ranked device pick never chooses a CPU device, so a host whose Vulkan devices are all CPU or none of whose
// hardware devices qualify (CI with lavapipe) has to name the CPU device. Returns its index when the ranked pick
// fails for missing features, NATRON_GPU_DEVICE is unset and NATRON_TEST_REQUIRE_GPU_HARDWARE is not 1;
// otherwise, and always without GPU support, empty, which leaves the choice to GpuDevice.
inline std::string
cpuFallbackSelector()
{
#ifdef NATRON_HAVE_GPU
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GPU_HARDWARE");
    if (require && std::strcmp(require, "1") == 0) {
        return std::string();
    }
    const char* selected = std::getenv("NATRON_GPU_DEVICE");
    if (selected && *selected) {
        return std::string();
    }
    // Not cached: tests point the Vulkan loader at other driver files (VK_ICD_FILENAMES), so the answer
    // depends on the environment at each call.
    const std::vector<VkPhysicalDeviceType> types = gpu::enumeratePhysicalDeviceTypes();
    int cpuIndex = -1;
    for (size_t i = 0; i < types.size(); ++i) {
        if (types[i] == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            cpuIndex = static_cast<int>(i);
            break;
        }
    }
    if (cpuIndex < 0) {
        return std::string();
    }
    std::unique_ptr<gpu::GpuDevice> probe;
    gpu::GpuDeviceOptions o;
    if (gpu::GpuDevice::create(o, probe).result != VK_ERROR_FEATURE_NOT_PRESENT) {
        return std::string();
    }
    return std::to_string(cpuIndex);
#else
    return std::string();
#endif
}

} // namespace gputest
