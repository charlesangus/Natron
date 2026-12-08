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

#include "NcnnBackend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>

#include <ncnn/allocator.h>
#include <ncnn/cpu.h>
#include <ncnn/gpu.h>
#include <ncnn/mat.h>
#include <ncnn/net.h>
#include <ncnn/option.h>

#include "Engine/GpuDeviceList.h"
#include "Global/FloatingPointExceptions.h"

NATRON_NAMESPACE_ENTER

namespace {

const char kParamSuffix[] = ".ncnn.param";

// ncnn reports a failure as a bare return code and logs any detail to stderr itself.
std::string
failureMessage(int ret)
{
    if (ret == -100) {
        return "ncnn ran out of memory";
    }

    return "ncnn failed with error " + std::to_string(ret);
}

void
throwIfAborted(const AiAbortPredicate& abort)
{
    if (abort && abort()) {
        throw AiAborted();
    }
}

const uint32_t kVendorNvidia = 0x10de;
const uint32_t kVendorAmd = 0x1002;

void
warnOnce(const std::string& message)
{
    static std::mutex mutex;
    static std::set<std::string> warned;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!warned.insert(message).second) {
            return;
        }
    }
    InferenceSession::logWarning(message);
}

const char*
deviceLabel(AiDeviceEnum device)
{
    switch (device) {
    case eAiDeviceAuto:
        return "Auto";
    case eAiDeviceCpu:
        return "CPU";
    case eAiDeviceCuda:
        return "CUDA";
    case eAiDeviceMigraphx:
        return "MIGraphX";
    case eAiDeviceRocm:
        return "ROCm";
    case eAiDeviceVulkan:
        return "Vulkan";
    }

    return "Unknown";
}

// The vendor whose GPUs a CUDA, MIGraphX or ROCm choice means, 0 for any vendor.
uint32_t
vendorOf(AiDeviceEnum device)
{
    switch (device) {
    case eAiDeviceCuda:
        return kVendorNvidia;
    case eAiDeviceMigraphx:
    case eAiDeviceRocm:
        return kVendorAmd;
    case eAiDeviceAuto:
    case eAiDeviceCpu:
    case eAiDeviceVulkan:
        break;
    }

    return 0;
}

bool
wantsGpu(AiDeviceEnum device)
{
    switch (device) {
    case eAiDeviceAuto:
    case eAiDeviceCuda:
    case eAiDeviceMigraphx:
    case eAiDeviceRocm:
    case eAiDeviceVulkan:
        return true;
    case eAiDeviceCpu:
        break;
    }

    return false;
}

struct VulkanGpu {
    // ncnn's index, which need not be the Vulkan enumeration index Natron counts by.
    int index = -1;
    // GpuInfo::type(): 0 discrete, 1 integrated, 2 virtual, 3 CPU, -1 anything else.
    int type = -1;
    uint32_t vendor = 0;
    std::string name;
    // uuidHex() of its VkPhysicalDeviceIDProperties::deviceUUID, empty when the driver cannot tell.
    std::string uuid;
};

bool
isHardware(const VulkanGpu& gpu)
{
    return (gpu.type >= 0) && (gpu.type <= 2);
}

// ncnn keeps the UUID to itself, so it is read from the physical device ncnn holds.
std::string
deviceUuid(const ::ncnn::GpuInfo& info)
{
    PFN_vkGetPhysicalDeviceProperties2KHR getProperties = nullptr;
    if (info.api_version() >= VK_MAKE_VERSION(1, 1, 0)) {
        getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(::ncnn::vkGetInstanceProcAddr(::ncnn::get_gpu_instance(), "vkGetPhysicalDeviceProperties2"));
    }
    if (!getProperties && ::ncnn::support_VK_KHR_get_physical_device_properties2) {
        getProperties = ::ncnn::vkGetPhysicalDeviceProperties2KHR;
    }
    if (!getProperties) {
        return std::string();
    }
    VkPhysicalDeviceIDProperties ids;
    std::memset(&ids, 0, sizeof(ids));
    ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2KHR properties;
    std::memset(&properties, 0, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR;
    properties.pNext = &ids;
    getProperties(info.physicalDevice(), &properties);

    std::array<uint8_t, 16> uuid {};
    std::memcpy(uuid.data(), ids.deviceUUID, uuid.size());
    if (uuid == std::array<uint8_t, 16> {}) {
        return std::string();
    }

    return uuidHex(uuid);
}

/**
 * @brief ncnn's Vulkan instance and its devices. The instance is created on the first request for
 * them, and a GPU network holds a lease for its lifetime, so that the instance is destroyed only
 * when no network still uses it.
 **/
class VulkanState {
public:
    static VulkanState& get()
    {
        // Never destroyed, like the session cache whose sessions hold leases on it.
        static VulkanState* state = new VulkanState();

        return *state;
    }

    // Empty without a usable Vulkan driver, and once released.
    std::vector<VulkanGpu> devices()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        if (!_created && !_released) {
            _created = true;
            const boost_adaptbx::floating_point::FpTrapGuard noTraps;
            if (::ncnn::create_gpu_instance() == 0) {
                for (int i = 0; i < ::ncnn::get_gpu_count(); ++i) {
                    const ::ncnn::GpuInfo& info = ::ncnn::get_gpu_info(i);
                    VulkanGpu gpu;
                    gpu.index = i;
                    gpu.type = info.type();
                    gpu.vendor = info.vendor_id();
                    gpu.name = info.device_name() ? info.device_name() : "";
                    gpu.uuid = deviceUuid(info);
                    _gpus.push_back(gpu);
                }
            }
        }

        return _released ? std::vector<VulkanGpu>() : _gpus;
    }

    bool acquire()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        if (_released) {
            return false;
        }
        ++_leases;

        return true;
    }

    void releaseLease()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        --_leases;
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        if (_released) {
            return;
        }
        _released = true;
        if (!_created) {
            return;
        }
        if (_leases > 0) {
            InferenceSession::logWarning(std::to_string(_leases) + " ncnn GPU sessions are still open; their Vulkan instance is left to ncnn to destroy at exit");

            return;
        }
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        ::ncnn::destroy_gpu_instance();
        _gpus.clear();
    }

private:
    VulkanState() = default;

    std::mutex _mutex;
    bool _created = false;
    bool _released = false;
    int _leases = 0;
    std::vector<VulkanGpu> _gpus;
};

class GpuLease {
public:
    GpuLease() = default;

    // Held, unless the GPU has been released for shutdown.
    static GpuLease take()
    {
        GpuLease lease;
        lease._held = VulkanState::get().acquire();

        return lease;
    }

    GpuLease(GpuLease&& other) noexcept
        : _held(std::exchange(other._held, false))
    {
    }

    GpuLease& operator=(GpuLease&& other) noexcept
    {
        if (this != &other) {
            reset();
            _held = std::exchange(other._held, false);
        }

        return *this;
    }

    GpuLease(const GpuLease&) = delete;
    GpuLease& operator=(const GpuLease&) = delete;

    ~GpuLease()
    {
        reset();
    }

    explicit operator bool() const
    {
        return _held;
    }

private:
    void reset()
    {
        if (_held) {
            VulkanState::get().releaseLease();
            _held = false;
        }
    }

    bool _held = false;
};

// Natron's Vulkan devices, numbered as the GPU device menu and the AI GPU Index count them.
const std::vector<GpuDeviceSummary>&
natronGpus()
{
    static const std::vector<GpuDeviceSummary> devices = enumerateGpuDevices();

    return devices;
}

/**
 * @brief The device an explicit GPU choice names among Natron's Vulkan devices: the gpuIndex-th
 * of them, or of the NVIDIA ones for CUDA and of the AMD ones for MIGraphX and ROCm. Null when
 * there is no such device.
 **/
const GpuDeviceSummary*
natronGpuFor(AiDeviceEnum device,
             int gpuIndex)
{
    const uint32_t vendor = vendorOf(device);
    int counted = 0;

    for (const GpuDeviceSummary& summary : natronGpus()) {
        if ((vendor != 0) && (summary.vendorID != vendor)) {
            continue;
        }
        if (counted++ == gpuIndex) {
            return &summary;
        }
    }

    return nullptr;
}

std::optional<VulkanGpu>
explicitGpu(const std::vector<VulkanGpu>& gpus,
            AiDeviceEnum device,
            int gpuIndex)
{
    // Without Natron's own list the choice counts ncnn's devices, enumerated by the same loader.
    if (natronGpus().empty()) {
        const uint32_t vendor = vendorOf(device);
        int counted = 0;
        for (const VulkanGpu& gpu : gpus) {
            if ((vendor != 0) && (gpu.vendor != vendor)) {
                continue;
            }
            if (counted++ == gpuIndex) {
                return gpu;
            }
        }

        return std::nullopt;
    }

    const GpuDeviceSummary* summary = natronGpuFor(device, gpuIndex);
    if (!summary) {
        return std::nullopt;
    }
    const std::string uuid = uuidHex(summary->uuid);
    for (const VulkanGpu& gpu : gpus) {
        const bool sameUuid = !gpu.uuid.empty() && (gpu.uuid == uuid);
        const bool samePosition = gpu.uuid.empty() && (gpu.index == summary->index) && (gpu.name == summary->name);
        if (sameUuid || samePosition) {
            VulkanGpu matched = gpu;
            matched.uuid = uuid;

            return matched;
        }
    }

    return std::nullopt;
}

/**
 * @brief Only the GPU Natron computes on, so that inference never lands on a device Natron chose
 * not to use, such as a discrete GPU while it computes on lavapipe or with GPU compute off.
 **/
std::optional<VulkanGpu>
autoGpu(const std::vector<VulkanGpu>& gpus,
        const std::string& uuid)
{
    if (uuid.empty()) {
        return std::nullopt;
    }
    for (const VulkanGpu& gpu : gpus) {
        if ((gpu.uuid == uuid) && isHardware(gpu)) {
            return gpu;
        }
    }

    return std::nullopt;
}

std::optional<VulkanGpu>
runGpu(const AiSessionOptions& options)
{
    if (!wantsGpu(options.device) || ((options.device == eAiDeviceAuto) && options.gpuUuid.empty())) {
        return std::nullopt;
    }
    const std::vector<VulkanGpu> gpus = VulkanState::get().devices();
    if (options.device == eAiDeviceAuto) {
        return autoGpu(gpus, options.gpuUuid);
    }
    std::optional<VulkanGpu> gpu = explicitGpu(gpus, options.device, options.gpuIndex);
    if (!gpu) {
        warnOnce(std::string("No Vulkan device matches AI Device ") + deviceLabel(options.device) + " with AI GPU Index " + std::to_string(options.gpuIndex) + "; models run in their ONNX format instead of with ncnn");
    }

    return gpu;
}

std::string
gateKey(const std::optional<VulkanGpu>& gpu)
{
    if (!gpu) {
        return "cpu";
    }

    return "vulkan:" + (gpu->uuid.empty() ? "ncnn" + std::to_string(gpu->index) : gpu->uuid);
}

// Must be applied before the network loads: ncnn builds each layer's pipeline for these options.
void
configure(::ncnn::Option& opt,
          const std::optional<VulkanGpu>& gpu,
          const AiSessionOptions& options)
{
    // ncnn optimises a network when it is converted, not when it loads, so options.optimization
    // has nothing to select here.
    opt.num_threads = (options.threads > 0) ? options.threads : std::max(1, ::ncnn::get_physical_cpu_count());
    opt.use_vulkan_compute = gpu.has_value();
    // ncnn defaults these on, which would store and run a float32 model at half precision.
    opt.use_fp16_packed = options.float16 || options.float16Storage;
    opt.use_fp16_storage = options.float16 || options.float16Storage;
    opt.use_fp16_arithmetic = options.float16;
    opt.use_fp16_uniform = options.float16;
}

/**
 * @brief The [N, C, H, W] shape of each input whose Input layer declares its width, height and
 * channels, by blob name. ncnn reads those sizes but never enforces them, and converters often
 * leave them out, so an input without all three is left fully dynamic.
 **/
std::map<std::string, std::vector<int64_t>>
declaredInputShapes(const std::string& paramPath)
{
    std::map<std::string, std::vector<int64_t>> shapes;
    std::ifstream in(paramPath);
    std::string line;

    // The magic number, then the layer and blob counts.
    for (int header = 0; header < 2 && std::getline(in, line); ++header) {
    }
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        std::string type;
        std::string name;
        int bottomCount = 0;
        int topCount = 0;
        if (!(fields >> type >> name >> bottomCount >> topCount) || (type != "Input")) {
            continue;
        }
        std::string token;
        for (int i = 0; (i < bottomCount) && (fields >> token); ++i) {
        }
        std::vector<std::string> tops;
        for (int i = 0; (i < topCount) && (fields >> token); ++i) {
            tops.push_back(token);
        }
        std::map<long, long> params;
        while (fields >> token) {
            const std::size_t equals = token.find('=');
            if (equals == std::string::npos) {
                continue;
            }
            char* end = nullptr;
            const long key = std::strtol(token.c_str(), &end, 10);
            if (end != token.c_str() + equals) {
                continue;
            }
            const long value = std::strtol(token.c_str() + equals + 1, &end, 10);
            if (*end == '\0') {
                params[key] = value;
            }
        }
        auto param = [&params](long key) {
            const auto found = params.find(key);

            return (found == params.end()) ? 0L : found->second;
        };
        // The Input layer's parameters 0, 1, 2 and 11 are its w, h, c and d.
        std::vector<int64_t> shape { -1, -1, -1, -1 };
        if ((param(11) <= 0) && (param(0) > 0) && (param(1) > 0) && (param(2) > 0)) {
            shape = { -1, (int64_t)param(2), (int64_t)param(1), (int64_t)param(0) };
        }
        for (const std::string& top : tops) {
            shapes[top] = shape;
        }
    }

    return shapes;
}

std::atomic<bool> gpuOpenFails(false);
std::atomic<int> inputLimitDevice(-1);
std::atomic<std::size_t> inputLimitBytes(0);

// Refuses what the input allocation limit set for testing forbids, as an exhausted heap would.
class LimitedAllocator
    : public ::ncnn::Allocator {
public:
    void* fastMalloc(size_t size) override
    {
        if (size > inputLimitBytes.load()) {
            return nullptr;
        }

        return ::ncnn::fastMalloc(size);
    }

    void fastFree(void* ptr) override
    {
        ::ncnn::fastFree(ptr);
    }
};

::ncnn::Allocator*
inputAllocator(AiDeviceEnum device)
{
    // Never destroyed: a Mat frees its data through the allocator that made it.
    static LimitedAllocator* limited = new LimitedAllocator();

    return ((inputLimitBytes.load() > 0) && (inputLimitDevice.load() == (int)device)) ? limited : nullptr;
}

// Batch item n of an NCHW tensor, as a CHW Mat. Empty when it cannot be allocated.
::ncnn::Mat
toMat(const Tensor& tensor,
      int64_t n,
      ::ncnn::Allocator* allocator)
{
    const int channels = (int)tensor.dim(1);
    const int height = (int)tensor.dim(2);
    const int width = (int)tensor.dim(3);
    ::ncnn::Mat mat(width, height, channels, (std::size_t)4u, allocator);

    if (mat.empty()) {
        return mat;
    }
    // Channels are cstep apart, which ncnn pads to an alignment, so a Tensor plane is not a Mat one.
    const std::size_t planeSize = (std::size_t)width * height;
    float* dst = static_cast<float*>(mat.data);
    for (int c = 0; c < channels; ++c) {
        const float* src = tensor.plane(n, c);
        std::copy(src, src + planeSize, dst + (std::size_t)c * mat.cstep);
    }

    return mat;
}

/**
 * @brief Appends a float32 Mat's values to values, in row-major order, and returns its shape: ncnn's
 * own dimensions, outermost first. Empty for a Mat no Tensor can hold.
 **/
std::vector<int64_t>
appendValues(const ::ncnn::Mat& mat,
             std::vector<float>* values)
{
    std::vector<int64_t> shape;

    if (mat.empty() || (mat.elemsize != 4u) || (mat.elempack != 1)) {
        return shape;
    }
    switch (mat.dims) {
    case 1:
        shape = { mat.w };
        break;
    case 2:
        shape = { mat.h, mat.w };
        break;
    case 3:
        shape = { mat.c, mat.h, mat.w };
        break;
    case 4:
        shape = { mat.c, mat.d, mat.h, mat.w };
        break;
    default:
        return shape;
    }
    const std::size_t planeSize = (std::size_t)mat.w * mat.h * mat.d;
    const float* data = static_cast<const float*>(mat.data);
    for (int c = 0; c < mat.c; ++c) {
        const float* src = data + (std::size_t)c * mat.cstep;
        values->insert(values->end(), src, src + planeSize);
    }

    return shape;
}

class NcnnInferenceSession
    : public InferenceBackendSession {
public:
    NcnnInferenceSession(GpuLease lease,
                         std::unique_ptr<::ncnn::Net> net,
                         const std::string& modelPath,
                         const AiSessionOptions& options,
                         AiDeviceEnum device,
                         const std::string& gateKey)
        : _lease(std::move(lease))
        , _net(std::move(net))
        , _modelPath(modelPath)
        , _options(options)
        , _device(device)
        , _gateKey(gateKey)
    {
    }

    void loadTensorInfos()
    {
        const std::map<std::string, std::vector<int64_t>> declared = declaredInputShapes(_modelPath);
        const std::vector<const char*>& inputNames = _net->input_names();
        const std::vector<int>& inputIndexes = _net->input_indexes();
        for (std::size_t i = 0; i < inputNames.size() && i < inputIndexes.size(); ++i) {
            AiTensorInfo info;
            info.name = inputNames[i];
            const auto found = declared.find(info.name);
            info.shape = (found != declared.end()) ? found->second : std::vector<int64_t> { -1, -1, -1, -1 };
            _inputs.push_back(info);
            _inputIndexes.push_back(inputIndexes[i]);
        }

        const std::vector<const char*>& outputNames = _net->output_names();
        const std::vector<int>& outputIndexes = _net->output_indexes();
        for (std::size_t i = 0; i < outputNames.size() && i < outputIndexes.size(); ++i) {
            AiTensorInfo info;
            info.name = outputNames[i];
            _outputs.push_back(info);
            _outputIndexes.push_back(outputIndexes[i]);
        }
    }

    AiDeviceEnum device() const override
    {
        return _device;
    }

    const std::vector<AiTensorInfo>& inputs() const override
    {
        return _inputs;
    }

    const std::vector<AiTensorInfo>& outputs() const override
    {
        return _outputs;
    }

    std::vector<Tensor> run(const std::vector<const Tensor*>& inputs,
                            const AiAbortPredicate& abort) const override;

private:
    // Declared before the network, so that the network releases its Vulkan objects first.
    GpuLease _lease;
    std::unique_ptr<::ncnn::Net> _net;
    std::string _modelPath;
    AiSessionOptions _options;
    AiDeviceEnum _device;
    std::string _gateKey;
    std::vector<AiTensorInfo> _inputs;
    std::vector<int> _inputIndexes;
    std::vector<AiTensorInfo> _outputs;
    std::vector<int> _outputIndexes;
};

std::vector<Tensor>
NcnnInferenceSession::run(const std::vector<const Tensor*>& inputs,
                          const AiAbortPredicate& abort) const
{
    const int64_t batch = inputs.empty() ? 1 : inputs.front()->dim(0);

    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i]->dim(0) != batch) {
            throw AiError(_modelPath + ": input '" + _inputs[i].name + "' has a batch of " + std::to_string(inputs[i]->dim(0)) + ", not " + std::to_string(batch) + " like the first input");
        }
    }

    std::vector<std::vector<int64_t>> itemShapes(_outputs.size());
    std::vector<std::vector<float>> values(_outputs.size());
    {
        InferenceBackend::DeviceLock gate(_gateKey, _device, _options.threads, abort);
        // ncnn's kernels and the Vulkan driver beneath them may raise floating-point exceptions
        // that render threads trap in debug builds.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        ::ncnn::Allocator* const allocator = inputAllocator(_device);

        for (int64_t n = 0; n < batch; ++n) {
            // An Extractor holds one run's blobs, so one per call keeps concurrent runs apart.
            ::ncnn::Extractor extractor = _net->create_extractor();
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const ::ncnn::Mat mat = toMat(*inputs[i], n, allocator);
                if (mat.empty()) {
                    InferenceBackend::throwFailure(_modelPath, failureMessage(-100));
                }
                const int ret = extractor.input(_inputIndexes[i], mat);
                if (ret != 0) {
                    InferenceBackend::throwFailure(_modelPath + ": input '" + _inputs[i].name + "'", failureMessage(ret));
                }
            }
            // ncnn has no hook inside a forward pass, so abort is only seen between the
            // extractions of whole outputs: a run stops at most one output's computation late.
            for (std::size_t o = 0; o < _outputs.size(); ++o) {
                throwIfAborted(abort);
                ::ncnn::Mat mat;
                const int ret = extractor.extract(_outputIndexes[o], mat);
                throwIfAborted(abort);
                if (ret != 0) {
                    InferenceBackend::throwFailure(_modelPath + ": output '" + _outputs[o].name + "'", failureMessage(ret));
                }
                const std::vector<int64_t> shape = appendValues(mat, &values[o]);
                if (shape.empty()) {
                    throw AiError(_modelPath + ": output '" + _outputs[o].name + "' came back empty or not as float32");
                }
                if ((n > 0) && (shape != itemShapes[o])) {
                    throw AiError(_modelPath + ": output '" + _outputs[o].name + "' is " + Tensor::shapeString(shape) + " for batch item " + std::to_string(n) + " but " + Tensor::shapeString(itemShapes[o]) + " for the first");
                }
                itemShapes[o] = shape;
            }
        }
    }

    std::vector<Tensor> results;
    results.reserve(_outputs.size());
    for (std::size_t o = 0; o < _outputs.size(); ++o) {
        std::vector<int64_t> shape { batch };
        shape.insert(shape.end(), itemShapes[o].begin(), itemShapes[o].end());
        results.emplace_back(std::move(shape), std::move(values[o]));
    }

    return results;
}

std::unique_ptr<InferenceBackendSession>
openOn(const std::string& modelPath,
       const std::string& weights,
       const AiSessionOptions& options,
       const std::optional<VulkanGpu>& gpu,
       GpuLease lease)
{
    // Loading builds the Vulkan pipelines, which runs the driver's shader compiler.
    const boost_adaptbx::floating_point::FpTrapGuard noTraps;
    std::unique_ptr<::ncnn::Net> net(new ::ncnn::Net);
    configure(net->opt, gpu, options);
    if (gpu) {
        net->set_vulkan_device(gpu->index);
    }
    int ret = net->load_param(modelPath.c_str());
    if (ret != 0) {
        InferenceBackend::throwFailure(modelPath, "the network description could not be read: " + failureMessage(ret));
    }
    // ncnn quietly loads on the CPU when the Vulkan device cannot be created.
    if (gpu && !net->opt.use_vulkan_compute) {
        throw AiError(modelPath + ": ncnn could not create a Vulkan device on " + gpu->name);
    }
    ret = net->load_model(weights.c_str());
    if (ret != 0) {
        InferenceBackend::throwFailure(modelPath, "the weights " + weights + " could not be read: " + failureMessage(ret));
    }

    const AiDeviceEnum device = gpu ? eAiDeviceVulkan : eAiDeviceCpu;
    std::unique_ptr<NcnnInferenceSession> session(new NcnnInferenceSession(std::move(lease), std::move(net), modelPath, options, device, gateKey(gpu)));
    session->loadTensorInfos();
    if (session->inputs().empty()) {
        throw AiError(modelPath + ": the network has no Input layer");
    }
    if (session->outputs().empty()) {
        throw AiError(modelPath + ": the network has no output");
    }

    return session;
}

} // namespace

NcnnBackend::NcnnBackend()
    : _available(true)
{
}

NcnnBackend::NcnnBackend(const std::string& reason)
    : _available(false)
    , _unavailableReason(reason)
{
}

NcnnBackend::~NcnnBackend() = default;

bool
NcnnBackend::isModelPath(const std::string& modelPath)
{
    return modelPath.ends_with(kParamSuffix);
}

std::string
NcnnBackend::weightsPath(const std::string& modelPath)
{
    static const std::string paramExtension(".param");
    const std::string stem = modelPath.ends_with(paramExtension) ? modelPath.substr(0, modelPath.size() - paramExtension.size()) : modelPath;

    return stem + ".bin";
}

bool
NcnnBackend::available() const
{
    return _available;
}

std::string
NcnnBackend::unavailableReason() const
{
    return _available ? std::string() : _unavailableReason;
}

std::string
NcnnBackend::name() const
{
    if (!_available) {
        return std::string();
    }
#ifdef NCNN_VERSION_STRING
    return std::string("ncnn ") + NCNN_VERSION_STRING;
#else
    return std::string("ncnn");
#endif
}

void
NcnnBackend::setInputAllocationLimitForTesting(AiDeviceEnum device,
                                               std::size_t maxBytes)
{
    inputLimitDevice = (int)device;
    inputLimitBytes = maxBytes;
}

void
NcnnBackend::setGpuOpenFailureForTesting(bool fail)
{
    gpuOpenFails = fail;
}

bool
NcnnBackend::runsOnGpu(const AiSessionOptions& options)
{
    return runGpu(options).has_value();
}

void
NcnnBackend::releaseGpu()
{
    VulkanState::get().release();
}

std::vector<AiDeviceEnum>
NcnnBackend::devices() const
{
    if (!_available) {
        return std::vector<AiDeviceEnum>();
    }
    std::vector<AiDeviceEnum> result { eAiDeviceCpu };
    if (!VulkanState::get().devices().empty()) {
        result.push_back(eAiDeviceVulkan);
    }

    return result;
}

std::vector<std::string>
NcnnBackend::detectedProviders() const
{
    if (!_available) {
        return std::vector<std::string>();
    }
    std::vector<std::string> result { "CPU" };
    for (const VulkanGpu& gpu : VulkanState::get().devices()) {
        result.push_back("Vulkan " + std::to_string(gpu.index) + ": " + gpu.name);
    }

    return result;
}

/**
 * @brief Every CPU choice shares the key every backend gives the CPU, so CPU runs share its cores
 * whichever library runs them. A GPU choice is keyed by the UUID of the Vulkan device it names
 * among Natron's own, without creating ncnn's instance. Auto is keyed as the CPU because the GPU it
 * takes depends on AiSessionOptions::gpuUuid, which this is not given; sessions gate on the key of
 * the device they opened on, never on this one.
 **/
std::string
NcnnBackend::deviceGateKey(AiDeviceEnum device,
                           int gpuIndex) const
{
    if (!wantsGpu(device) || (device == eAiDeviceAuto)) {
        return "cpu";
    }
    const GpuDeviceSummary* summary = natronGpuFor(device, gpuIndex);
    if (summary) {
        return "vulkan:" + uuidHex(summary->uuid);
    }

    return std::string("vulkan:") + deviceLabel(device) + std::to_string(gpuIndex);
}

std::unique_ptr<InferenceBackendSession>
NcnnBackend::openSession(const std::string& modelPath,
                         const AiSessionOptions& options) const
{
    if (!available()) {
        throw AiError(unavailableReason());
    }
    const std::string weights = weightsPath(modelPath);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(modelPath, ec)) {
        throw AiError(modelPath + ": no such network description");
    }
    if (!std::filesystem::is_regular_file(weights, ec)) {
        throw AiError(modelPath + ": its weights " + weights + " are missing");
    }

    std::optional<VulkanGpu> gpu = runGpu(options);
    if (gpu) {
        GpuLease lease = GpuLease::take();
        if (lease) {
            try {
                if (gpuOpenFails) {
                    throw AiError(modelPath + ": the Vulkan open failed for testing");
                }

                return openOn(modelPath, weights, options, gpu, std::move(lease));
            } catch (const AiError& e) {
                warnOnce(std::string(e.what()) + "; " + modelPath + " runs on the CPU instead of with Vulkan on " + gpu->name);
            }
        }
    }
    if (!options.cpuModelPath.empty()) {
        throw AiGpuUnavailable(modelPath + " has no GPU to run on");
    }

    return openOn(modelPath, weights, options, std::nullopt, GpuLease());
}

NATRON_NAMESPACE_EXIT
