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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <onnxruntime_c_api.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/OrtLoader.h"

NATRON_NAMESPACE_ENTER

namespace {

const std::chrono::milliseconds kAbortPollInterval(20);

std::string
statusMessage(const OrtApi* api,
              OrtStatus* status)
{
    std::string message = api->GetErrorMessage(status);
    api->ReleaseStatus(status);

    return message;
}

void
check(const OrtApi* api,
      OrtStatus* status,
      const std::string& context)
{
    if (status) {
        InferenceBackend::throwFailure(context, statusMessage(api, status));
    }
}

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

GraphOptimizationLevel
ortOptimizationLevel(AiGraphOptimization level)
{
    switch (level) {
    case AiGraphOptimization::eDisabled:
        return ORT_DISABLE_ALL;
    case AiGraphOptimization::eBasic:
        return ORT_ENABLE_BASIC;
    case AiGraphOptimization::eExtended:
        return ORT_ENABLE_EXTENDED;
    case AiGraphOptimization::eAll:
        break;
    }

    return ORT_ENABLE_ALL;
}

// Appends a GPU execution provider through key/value options, or functions taking plain
// arguments, never through a provider options struct: a library older than these headers may lay
// its structs out differently. Every function used here is in OrtApi version
// OrtLoader::kMinimumApiVersion. Null on success or for the CPU, which needs no append.
OrtStatus*
appendProvider(const OrtLoader& loader,
               OrtSessionOptions* sessionOptions,
               AiDeviceEnum device,
               int gpuIndex)
{
    const OrtApi* api = loader.api();
    const std::string deviceId = std::to_string(gpuIndex);
    const char* deviceIdKeys[] = { "device_id" };
    const char* deviceIdValues[] = { deviceId.c_str() };
    OrtStatus* status = nullptr;

    switch (device) {
    case eAiDeviceCuda: {
        OrtCUDAProviderOptionsV2* cuda = nullptr;
        status = api->CreateCUDAProviderOptions(&cuda);
        if (!status) {
            status = api->UpdateCUDAProviderOptions(cuda, deviceIdKeys, deviceIdValues, 1);
        }
        if (!status) {
            status = api->SessionOptionsAppendExecutionProvider_CUDA_V2(sessionOptions, cuda);
        }
        api->ReleaseCUDAProviderOptions(cuda);
        break;
    }
    case eAiDeviceRocm: {
        // Created and filled by the library itself, so only its own layout is ever read.
        OrtROCMProviderOptions* rocm = nullptr;
        status = api->CreateROCMProviderOptions(&rocm);
        if (!status) {
            status = api->UpdateROCMProviderOptions(rocm, deviceIdKeys, deviceIdValues, 1);
        }
        if (!status) {
            status = api->SessionOptionsAppendExecutionProvider_ROCM(sessionOptions, rocm);
        }
        api->ReleaseROCMProviderOptions(rocm);
        break;
    }
    case eAiDeviceMigraphx: {
        // Libraries whose generic append does not know MIGraphX still export the device-id-only
        // append, which leaves every other option at the library's own default.
        status = api->SessionOptionsAppendExecutionProvider(sessionOptions, "MIGraphX", deviceIdKeys, deviceIdValues, 1);
        if (status) {
            typedef OrtStatus*(ORT_API_CALL * AppendMigraphxFn)(OrtSessionOptions*, int);
            AppendMigraphxFn appendMigraphx = reinterpret_cast<AppendMigraphxFn>(loader.symbol("OrtSessionOptionsAppendExecutionProvider_MIGraphX"));
            if (appendMigraphx) {
                const std::string genericError = statusMessage(api, status);
                status = appendMigraphx(sessionOptions, gpuIndex);
                if (status) {
                    status = api->CreateStatus(ORT_FAIL, (genericError + "; " + statusMessage(api, status)).c_str());
                }
            }
        }
        break;
    }
    case eAiDeviceOpenvino: {
        const std::string deviceType = gpuIndex > 0 ? "GPU." + deviceId : std::string("GPU");
        const char* keys[] = { "device_type" };
        const char* values[] = { deviceType.c_str() };
        status = api->SessionOptionsAppendExecutionProvider(sessionOptions, "OpenVINO", keys, values, 1);
        break;
    }
    case eAiDeviceAuto:
    case eAiDeviceCpu:
    case eAiDeviceVulkan:
        break;
    }

    return status;
}

// Creates a session on one execution provider. Null, with ONNX Runtime's message in *error, when
// the provider cannot be appended or the session cannot be created on it.
OrtSession*
createOn(const OrtLoader& loader,
         const std::string& modelPath,
         const AiSessionOptions& options,
         AiDeviceEnum device,
         std::string* error)
{
    const OrtApi* api = loader.api();
    OrtSessionOptions* sessionOptions = nullptr;
    OrtStatus* status = api->CreateSessionOptions(&sessionOptions);

    if (status) {
        *error = statusMessage(api, status);

        return nullptr;
    }
    std::unique_ptr<OrtSessionOptions, std::function<void(OrtSessionOptions*)>> guard(sessionOptions, [api](OrtSessionOptions* p) {
        api->ReleaseSessionOptions(p);
    });

    if (options.threads > 0) {
        status = api->SetIntraOpNumThreads(sessionOptions, options.threads);
    }
    if (!status) {
        status = api->SetSessionGraphOptimizationLevel(sessionOptions, ortOptimizationLevel(options.optimization));
    }
    if (!status) {
        status = appendProvider(loader, sessionOptions, device, options.gpuIndex);
    }
    OrtSession* session = nullptr;
    if (!status) {
        status = api->CreateSession(loader.env(), modelPath.c_str(), sessionOptions, &session);
    }
    if (status) {
        *error = statusMessage(api, status);

        return nullptr;
    }

    return session;
}

// The model's inputs or outputs. Non-tensor and non-float entries are refused for inputs and
// skipped for outputs, since a Tensor can neither feed nor hold them.
std::vector<AiTensorInfo>
readTensorInfos(const OrtApi* api,
                OrtSession* session,
                bool inputs,
                const std::string& context)
{
    OrtAllocator* allocator = nullptr;

    check(api, api->GetAllocatorWithDefaultOptions(&allocator), context);

    std::size_t count = 0;
    check(api, inputs ? api->SessionGetInputCount(session, &count) : api->SessionGetOutputCount(session, &count), context);

    std::vector<AiTensorInfo> infos;
    for (std::size_t i = 0; i < count; ++i) {
        AiTensorInfo info;
        char* name = nullptr;
        check(api, inputs ? api->SessionGetInputName(session, i, allocator, &name) : api->SessionGetOutputName(session, i, allocator, &name), context);
        info.name = name;
        OrtStatus* freed = api->AllocatorFree(allocator, name);
        if (freed) {
            api->ReleaseStatus(freed);
        }

        OrtTypeInfo* typeInfo = nullptr;
        check(api, inputs ? api->SessionGetInputTypeInfo(session, i, &typeInfo) : api->SessionGetOutputTypeInfo(session, i, &typeInfo), context);
        std::unique_ptr<OrtTypeInfo, std::function<void(OrtTypeInfo*)>> guard(typeInfo, [api](OrtTypeInfo* p) {
            api->ReleaseTypeInfo(p);
        });

        ONNXType onnxType = ONNX_TYPE_UNKNOWN;
        check(api, api->GetOnnxTypeFromTypeInfo(typeInfo, &onnxType), context);
        ONNXTensorElementDataType elementType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        const OrtTensorTypeAndShapeInfo* tensorInfo = nullptr;
        if (onnxType == ONNX_TYPE_TENSOR) {
            check(api, api->CastTypeInfoToTensorInfo(typeInfo, &tensorInfo), context);
            check(api, api->GetTensorElementType(tensorInfo, &elementType), context);
        }
        if ((elementType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) && (elementType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16)) {
            if (inputs) {
                throw AiError(context + ": input '" + info.name + "' is not a float32 or float16 tensor");
            }
            continue;
        }
        info.float16 = (elementType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16);

        std::size_t rank = 0;
        check(api, api->GetDimensionsCount(tensorInfo, &rank), context);
        info.shape.resize(rank);
        if (rank) {
            check(api, api->GetDimensions(tensorInfo, info.shape.data(), rank), context);
        }
        for (int64_t& d : info.shape) {
            if (d <= 0) {
                d = -1;
            }
        }
        infos.push_back(info);
    }

    return infos;
}

class ValueList {
public:
    explicit ValueList(const OrtApi* api)
        : _api(api)
    {
    }

    ~ValueList()
    {
        for (OrtValue* v : values) {
            if (v) {
                _api->ReleaseValue(v);
            }
        }
    }

    std::vector<OrtValue*> values;

private:
    const OrtApi* _api;
};

class OrtInferenceSession
    : public InferenceBackendSession {
public:
    OrtInferenceSession(const std::shared_ptr<const OrtLoader>& loader,
                        OrtSession* session,
                        const std::string& modelPath,
                        const AiSessionOptions& options,
                        AiDeviceEnum device,
                        const std::string& gateKey)
        : _loader(loader)
        , _session(session)
        , _modelPath(modelPath)
        , _options(options)
        , _device(device)
        , _gateKey(gateKey)
    {
    }

    // Kept out of the constructor so that a model refused here still has its session released.
    void loadTensorInfos()
    {
        _inputs = readTensorInfos(_loader->api(), _session, true, _modelPath);
        _outputs = readTensorInfos(_loader->api(), _session, false, _modelPath);
    }

    ~OrtInferenceSession() override
    {
        _loader->api()->ReleaseSession(_session);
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
    std::shared_ptr<const OrtLoader> _loader;
    OrtSession* _session;
    std::string _modelPath;
    AiSessionOptions _options;
    AiDeviceEnum _device;
    std::string _gateKey;
    std::vector<AiTensorInfo> _inputs;
    std::vector<AiTensorInfo> _outputs;
};

std::vector<Tensor>
OrtInferenceSession::run(const std::vector<const Tensor*>& inputs,
                         const AiAbortPredicate& abort) const
{
    const OrtApi* api = _loader->api();

    OrtMemoryInfo* memoryInfo = nullptr;
    check(api, api->CreateCpuMemoryInfo(OrtDeviceAllocator, OrtMemTypeDefault, &memoryInfo), _modelPath);
    std::unique_ptr<OrtMemoryInfo, std::function<void(OrtMemoryInfo*)>> memoryGuard(memoryInfo, [api](OrtMemoryInfo* p) {
        api->ReleaseMemoryInfo(p);
    });

    std::vector<const char*> inputNames;
    ValueList inputValues(api);
    std::vector<std::vector<uint16_t>> halfInputs;
    halfInputs.reserve(_inputs.size());
    for (std::size_t n = 0; n < _inputs.size(); ++n) {
        const AiTensorInfo& info = _inputs[n];
        const Tensor& tensor = *inputs.at(n);
        OrtValue* value = nullptr;
        if (info.float16) {
            halfInputs.emplace_back(tensor.size());
            std::vector<uint16_t>& half = halfInputs.back();
            const float* src = tensor.data();
            for (std::size_t i = 0; i < half.size(); ++i) {
                half[i] = floatToHalf(src[i]);
            }
            check(api, api->CreateTensorWithDataAsOrtValue(memoryInfo, half.data(), half.size() * sizeof(uint16_t), tensor.shape().data(), tensor.rank(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, &value), _modelPath);
        } else {
            // ONNX Runtime only reads its inputs, so lending it the const buffer is safe.
            check(api, api->CreateTensorWithDataAsOrtValue(memoryInfo, const_cast<float*>(tensor.data()), tensor.size() * sizeof(float), tensor.shape().data(), tensor.rank(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &value), _modelPath);
        }
        inputValues.values.push_back(value);
        inputNames.push_back(info.name.c_str());
    }

    std::vector<const char*> outputNames;
    for (const AiTensorInfo& info : _outputs) {
        outputNames.push_back(info.name.c_str());
    }
    ValueList outputValues(api);
    outputValues.values.assign(_outputs.size(), nullptr);

    OrtRunOptions* runOptions = nullptr;
    check(api, api->CreateRunOptions(&runOptions), _modelPath);
    std::unique_ptr<OrtRunOptions, std::function<void(OrtRunOptions*)>> runOptionsGuard(runOptions, [api](OrtRunOptions* p) {
        api->ReleaseRunOptions(p);
    });

    OrtStatus* status = nullptr;
    std::atomic<bool> terminated(false);
    {
        InferenceBackend::DeviceLock gate(_gateKey, _device, _options.threads, abort);

        std::mutex watchMutex;
        std::condition_variable watchCond;
        bool finished = false;
        std::thread watcher;
        if (abort) {
            watcher = std::thread([&]() {
                std::unique_lock<std::mutex> lock(watchMutex);
                while (!watchCond.wait_for(lock, kAbortPollInterval, [&finished]() { return finished; })) {
                    if (abort()) {
                        terminated = true;
                        OrtStatus* s = api->RunOptionsSetTerminate(runOptions);
                        if (s) {
                            api->ReleaseStatus(s);
                        }

                        return;
                    }
                }
            });
        }
        status = api->Run(_session, runOptions, inputNames.data(), inputValues.values.data(), inputValues.values.size(),
                          outputNames.data(), outputNames.size(), outputValues.values.data());
        if (abort) {
            {
                std::lock_guard<std::mutex> lock(watchMutex);
                finished = true;
            }
            watchCond.notify_one();
            watcher.join();
        }
    }

    // A run that finishes between the abort firing and the watcher's next poll still returns
    // outputs, which must not reach a caller that has given up on them.
    if (terminated || (abort && abort())) {
        if (status) {
            api->ReleaseStatus(status);
        }
        throw AiAborted();
    }
    check(api, status, _modelPath);

    std::vector<Tensor> results;
    results.reserve(_outputs.size());
    for (std::size_t i = 0; i < _outputs.size(); ++i) {
        OrtValue* value = outputValues.values[i];
        OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;
        check(api, api->GetTensorTypeAndShape(value, &shapeInfo), _modelPath);
        std::unique_ptr<OrtTensorTypeAndShapeInfo, std::function<void(OrtTensorTypeAndShapeInfo*)>> shapeGuard(shapeInfo, [api](OrtTensorTypeAndShapeInfo* p) {
            api->ReleaseTensorTypeAndShapeInfo(p);
        });
        ONNXTensorElementDataType elementType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        check(api, api->GetTensorElementType(shapeInfo, &elementType), _modelPath);
        std::size_t rank = 0;
        check(api, api->GetDimensionsCount(shapeInfo, &rank), _modelPath);
        std::vector<int64_t> shape(rank);
        if (rank) {
            check(api, api->GetDimensions(shapeInfo, shape.data(), rank), _modelPath);
        }
        if (std::any_of(shape.begin(), shape.end(), [](int64_t d) { return d < 1; })) {
            throw AiError(_modelPath + ": output '" + _outputs[i].name + "' came back empty, shaped " + Tensor::shapeString(shape));
        }
        void* data = nullptr;
        check(api, api->GetTensorMutableData(value, &data), _modelPath);

        Tensor tensor(shape);
        float* dst = tensor.data();
        if (elementType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
            const uint16_t* src = static_cast<const uint16_t*>(data);
            for (std::size_t j = 0; j < tensor.size(); ++j) {
                dst[j] = halfToFloat(src[j]);
            }
        } else if (elementType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
            std::copy(static_cast<const float*>(data), static_cast<const float*>(data) + tensor.size(), dst);
        } else {
            throw AiError(_modelPath + ": output '" + _outputs[i].name + "' is not a float32 or float16 tensor");
        }
        results.push_back(std::move(tensor));
    }

    return results;
}

class OrtBackend
    : public InferenceBackend {
public:
    OrtBackend(const std::shared_ptr<const OrtLoader>& loader,
               const std::string& reasonWithoutLoader)
        : _loader(loader)
        , _reasonWithoutLoader(reasonWithoutLoader)
    {
    }

    bool available() const override
    {
        return _loader && _loader->available();
    }

    std::string unavailableReason() const override
    {
        return _loader ? _loader->unavailableReason() : _reasonWithoutLoader;
    }

    std::string name() const override
    {
        return available() ? "ONNX Runtime " + _loader->versionString() : std::string();
    }

    // The devices whose execution provider the library offers, in the library's own order.
    std::vector<AiDeviceEnum> devices() const override
    {
        std::vector<AiDeviceEnum> result;

        if (!available()) {
            return result;
        }
        for (const std::string& provider : _loader->providers()) {
            for (AiDeviceEnum device : { eAiDeviceCpu, eAiDeviceCuda, eAiDeviceMigraphx, eAiDeviceRocm, eAiDeviceOpenvino }) {
                if ((provider == OrtLoader::providerName(device)) && (std::find(result.begin(), result.end(), device) == result.end())) {
                    result.push_back(device);
                }
            }
        }

        return result;
    }

    std::vector<std::string> detectedProviders() const override
    {
        return available() ? _loader->providers() : std::vector<std::string>();
    }

    // MIGraphX and ROCm both drive the same AMD GPU.
    std::string deviceGateKey(AiDeviceEnum device,
                              int gpuIndex) const override
    {
        const std::string index = std::to_string(gpuIndex);

        switch (device) {
        case eAiDeviceCuda:
            return "nvidia:" + index;
        case eAiDeviceMigraphx:
        case eAiDeviceRocm:
            return "amd:" + index;
        case eAiDeviceOpenvino:
            return "intel:" + index;
        case eAiDeviceAuto:
        case eAiDeviceCpu:
        case eAiDeviceVulkan:
            break;
        }

        return "cpu";
    }

    std::unique_ptr<InferenceBackendSession> openSession(const std::string& modelPath,
                                                         const AiSessionOptions& options) const override;

private:
    const std::shared_ptr<const OrtLoader> _loader;
    const std::string _reasonWithoutLoader;
};

std::unique_ptr<InferenceBackendSession>
OrtBackend::openSession(const std::string& modelPath,
                        const AiSessionOptions& options) const
{
    if (!available()) {
        throw AiError(unavailableReason());
    }
    std::string missing;
    const std::vector<AiDeviceEnum> order = OrtLoader::providerOrder(options.device, _loader->providers(), &missing);

    if (!missing.empty()) {
        warnOnce("The ONNX Runtime at " + _loader->libraryPath() + " has no " + missing + "; AI inference runs on the CPU instead");
    }

    std::vector<std::string> failures;
    for (AiDeviceEnum device : order) {
        std::string error;
        OrtSession* raw = createOn(*_loader, modelPath, options, device, &error);
        if (!raw) {
            if (device == eAiDeviceCpu) {
                InferenceBackend::throwFailure(modelPath, error);
            }
            failures.push_back(std::string(OrtLoader::providerName(device)) + ": " + error);
            continue;
        }

        std::unique_ptr<OrtInferenceSession> session(new OrtInferenceSession(_loader, raw, modelPath, options, device, deviceGateKey(device, options.gpuIndex)));
        session->loadTensorInfos();
        if (session->outputs().empty()) {
            throw AiError(modelPath + ": the model has no float32 or float16 output");
        }
        for (const std::string& failure : failures) {
            InferenceSession::logWarning(modelPath + " could not be opened on " + failure + "; using " + OrtLoader::providerName(device) + " instead");
        }

        return session;
    }

    throw AiError(modelPath + ": no execution provider could open the model");
}

} // namespace

std::shared_ptr<const InferenceBackend>
OrtLoader::backend(const std::shared_ptr<const OrtLoader>& loader,
                   const std::string& reasonWithoutLoader)
{
    return std::make_shared<OrtBackend>(loader, reasonWithoutLoader);
}

NATRON_NAMESPACE_EXIT
