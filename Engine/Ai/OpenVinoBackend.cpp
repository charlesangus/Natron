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

#include "OpenVinoBackend.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <utility>

#include <openvino/core/version.hpp>
#include <openvino/runtime/compiled_model.hpp>
#include <openvino/runtime/core.hpp>
#include <openvino/runtime/infer_request.hpp>
#include <openvino/runtime/properties.hpp>
#include <openvino/runtime/tensor.hpp>

#include "Global/FloatingPointExceptions.h"

NATRON_NAMESPACE_ENTER

namespace {
/**
 * @brief The CPU's model name from /proc/cpuinfo, empty when it has none. Preferences shows it on
 * the main thread, where asking OpenVINO would load its CPU plugin.
 **/
std::string
cpuModelName()
{
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    while (std::getline(cpuinfo, line)) {
        if (line.rfind("model name", 0) != 0) {
            continue;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::size_t start = line.find_first_not_of(" \t", colon + 1);

        return (start == std::string::npos) ? std::string() : line.substr(start);
    }

    return std::string();
}

const char kDevice[] = "CPU";
const char kGateKey[] = "cpu";

// Short enough for a run to stop promptly, long enough not to wake a busy render thread often.
const std::chrono::milliseconds kAbortPollInterval(5);

// The release, such as "2026.5.0", without the build number and commit OpenVINO appends.
std::string
versionString()
{
    const ov::Version version = ov::get_openvino_version();
    const std::string build = version.buildNumber ? version.buildNumber : "";

    return build.substr(0, build.find('-'));
}

/**
 * @brief OpenVINO's core, created on first use. Never destroyed at exit, like the session cache
 * whose compiled models came from it: OpenVINO's plugins and TBB must not be torn down by static
 * destructors running in an unknown order.
 **/
class CoreState {
public:
    static CoreState& get()
    {
        static CoreState* state = new CoreState();

        return *state;
    }

    std::shared_ptr<ov::Core> core()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        if (!_core) {
            _core = std::make_shared<ov::Core>();
        }

        return _core;
    }

    void release()
    {
        std::shared_ptr<ov::Core> released;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            released = std::move(_core);
        }
    }

private:
    CoreState() = default;

    std::mutex _mutex;
    std::shared_ptr<ov::Core> _core;
};

/**
 * @brief Calls f, turning anything OpenVINO or the allocator throws into AiError, or AiOutOfMemory
 * when it describes running out of memory. AiError, AiAborted included, passes through.
 **/
template <typename F>
auto
mapFailures(const std::string& context,
            F&& f) -> decltype(f())
{
    try {
        return f();
    } catch (const AiError&) {
        throw;
    } catch (const std::bad_alloc& e) {
        InferenceBackend::throwFailure(context, std::string("bad_alloc: ") + e.what());
    } catch (const std::exception& e) {
        InferenceBackend::throwFailure(context, e.what());
    }
}

std::string
portName(const ov::Output<const ov::Node>& port,
         const char* kind)
{
    if (port.get_names().empty()) {
        return std::string(kind) + " " + std::to_string(port.get_index());
    }

    return port.get_any_name();
}

std::vector<int64_t>
declaredShape(const ov::PartialShape& shape)
{
    std::vector<int64_t> result;

    if (shape.rank().is_dynamic()) {
        return result;
    }
    for (std::size_t d = 0; d < shape.size(); ++d) {
        const ov::Dimension& dim = shape[(std::ptrdiff_t)d];
        result.push_back((dim.is_static() && (dim.get_length() > 0)) ? (int64_t)dim.get_length() : -1);
    }

    return result;
}

bool
isFloat(const ov::element::Type& type)
{
    return (type == ov::element::f32) || (type == ov::element::f16);
}

class OpenVinoInferenceSession
    : public InferenceBackendSession {
public:
    OpenVinoInferenceSession(ov::CompiledModel compiled,
                             const std::string& modelPath,
                             const AiSessionOptions& options)
        : _compiled(std::move(compiled))
        , _modelPath(modelPath)
        , _options(options)
    {
    }

    // Kept out of the constructor so that a model refused here still has its compiled model released.
    void loadTensorInfos()
    {
        const std::vector<ov::Output<const ov::Node>>& inputs = _compiled.inputs();
        for (const ov::Output<const ov::Node>& port : inputs) {
            AiTensorInfo info;
            info.name = portName(port, "input");
            if (!isFloat(port.get_element_type())) {
                throw AiError(_modelPath + ": input '" + info.name + "' is not a float32 or float16 tensor");
            }
            info.float16 = (port.get_element_type() == ov::element::f16);
            info.shape = declaredShape(port.get_partial_shape());
            _inputs.push_back(info);
        }

        const std::vector<ov::Output<const ov::Node>>& outputs = _compiled.outputs();
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            const ov::Output<const ov::Node>& port = outputs[i];
            // A Tensor cannot hold any other element type, so such outputs are left out.
            if (!isFloat(port.get_element_type())) {
                continue;
            }
            AiTensorInfo info;
            info.name = portName(port, "output");
            info.float16 = (port.get_element_type() == ov::element::f16);
            info.shape = declaredShape(port.get_partial_shape());
            _outputs.push_back(info);
            _outputIndexes.push_back(i);
        }
    }

    AiDeviceEnum device() const override
    {
        return eAiDeviceCpu;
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
    // An InferRequest runs one inference at a time, so concurrent runs each take one of their own.
    ov::InferRequest takeRequest() const
    {
        std::lock_guard<std::mutex> lock(_poolMutex);

        if (_pool.empty()) {
            return _compiled.create_infer_request();
        }
        ov::InferRequest request = std::move(_pool.back());
        _pool.pop_back();

        return request;
    }

    void returnRequest(ov::InferRequest request) const
    {
        std::lock_guard<std::mutex> lock(_poolMutex);
        _pool.push_back(std::move(request));
    }

    std::vector<Tensor> runOn(ov::InferRequest& request,
                              const std::vector<const Tensor*>& inputs,
                              const AiAbortPredicate& abort) const;

    // Declared before the pool, so that the requests are released before the model they run.
    mutable ov::CompiledModel _compiled;
    std::string _modelPath;
    AiSessionOptions _options;
    std::vector<AiTensorInfo> _inputs;
    std::vector<AiTensorInfo> _outputs;
    std::vector<std::size_t> _outputIndexes;
    mutable std::mutex _poolMutex;
    mutable std::vector<ov::InferRequest> _pool;
};

std::vector<Tensor>
OpenVinoInferenceSession::runOn(ov::InferRequest& request,
                                const std::vector<const Tensor*>& inputs,
                                const AiAbortPredicate& abort) const
{
    std::vector<std::vector<uint16_t>> halfInputs;
    halfInputs.reserve(_inputs.size());
    for (std::size_t i = 0; i < _inputs.size(); ++i) {
        const Tensor& tensor = *inputs.at(i);
        const ov::Shape shape(tensor.shape().begin(), tensor.shape().end());
        if (_inputs[i].float16) {
            halfInputs.emplace_back(tensor.size());
            std::vector<uint16_t>& half = halfInputs.back();
            const float* src = tensor.data();
            for (std::size_t j = 0; j < half.size(); ++j) {
                half[j] = floatToHalf(src[j]);
            }
            request.set_input_tensor(i, ov::Tensor(ov::element::f16, shape, static_cast<void*>(half.data())));
        } else {
            // OpenVINO only reads its inputs, and a read-only tensor would make the CPU plugin copy it.
            request.set_input_tensor(i, ov::Tensor(ov::element::f32, shape, static_cast<void*>(const_cast<float*>(tensor.data()))));
        }
    }

    {
        InferenceBackend::DeviceLock gate(kGateKey, eAiDeviceCpu, _options.threads, abort);
        // Threads OpenVINO starts from this one inherit its floating-point environment, and its
        // kernels may raise exceptions that render threads trap in debug builds.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;

        request.start_async();
        if (abort) {
            while (!request.wait_for(kAbortPollInterval)) {
                if (abort()) {
                    request.cancel();
                    try {
                        request.wait();
                    } catch (const std::exception&) {
                        // A cancelled request reports ov::Cancelled, which is the abort itself.
                    }
                    throw AiAborted();
                }
            }
        } else {
            request.wait();
        }
    }
    // A run that finishes between the abort firing and the next poll still returns outputs, which
    // must not reach a caller that has given up on them.
    if (abort && abort()) {
        throw AiAborted();
    }

    std::vector<Tensor> results;
    results.reserve(_outputs.size());
    for (std::size_t o = 0; o < _outputs.size(); ++o) {
        const ov::Tensor produced = request.get_output_tensor(_outputIndexes[o]);
        const ov::Shape& producedShape = produced.get_shape();
        const std::vector<int64_t> shape(producedShape.begin(), producedShape.end());
        if (std::any_of(shape.begin(), shape.end(), [](int64_t d) { return d < 1; })) {
            throw AiError(_modelPath + ": output '" + _outputs[o].name + "' came back empty, shaped " + Tensor::shapeString(shape));
        }
        Tensor tensor(shape);
        float* dst = tensor.data();
        if (produced.get_element_type() == ov::element::f16) {
            const uint16_t* src = static_cast<const uint16_t*>(produced.data());
            for (std::size_t j = 0; j < tensor.size(); ++j) {
                dst[j] = halfToFloat(src[j]);
            }
        } else if (produced.get_element_type() == ov::element::f32) {
            const float* src = static_cast<const float*>(produced.data());
            std::copy(src, src + tensor.size(), dst);
        } else {
            throw AiError(_modelPath + ": output '" + _outputs[o].name + "' is not a float32 or float16 tensor");
        }
        results.push_back(std::move(tensor));
    }

    return results;
}

std::vector<Tensor>
OpenVinoInferenceSession::run(const std::vector<const Tensor*>& inputs,
                              const AiAbortPredicate& abort) const
{
    return mapFailures(_modelPath, [&]() {
        ov::InferRequest request = takeRequest();
        // Only a request that completed goes back to the pool: one that failed or was cancelled is
        // dropped rather than trusted with the next run.
        std::vector<Tensor> results = runOn(request, inputs, abort);
        returnRequest(std::move(request));

        return results;
    });
}

} // namespace

OpenVinoBackend::OpenVinoBackend()
    : _available(true)
{
}

OpenVinoBackend::OpenVinoBackend(const std::string& reason)
    : _available(false)
    , _unavailableReason(reason)
{
}

OpenVinoBackend::~OpenVinoBackend() = default;

void
OpenVinoBackend::releaseCore()
{
    CoreState::get().release();
}

bool
OpenVinoBackend::available() const
{
    return _available;
}

std::string
OpenVinoBackend::unavailableReason() const
{
    return _available ? std::string() : _unavailableReason;
}

std::string
OpenVinoBackend::name() const
{
    return _available ? "OpenVINO " + versionString() : std::string();
}

std::vector<AiDeviceEnum>
OpenVinoBackend::devices() const
{
    return _available ? std::vector<AiDeviceEnum> { eAiDeviceCpu } : std::vector<AiDeviceEnum>();
}

std::vector<std::string>
OpenVinoBackend::detectedProviders() const
{
    if (!_available) {
        return std::vector<std::string>();
    }
    std::string provider = "OpenVINO " + versionString() + " CPU";
    const std::string name = cpuModelName();
    if (!name.empty()) {
        provider += " (" + name + ")";
    }

    return std::vector<std::string> { provider };
}

std::string
OpenVinoBackend::deviceGateKey(AiDeviceEnum,
                               int) const
{
    return kGateKey;
}

std::unique_ptr<InferenceBackendSession>
OpenVinoBackend::openSession(const std::string& modelPath,
                             const AiSessionOptions& options) const
{
    if (!available()) {
        throw AiError(unavailableReason());
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(modelPath, ec)) {
        throw AiError(modelPath + ": no such model");
    }

    return mapFailures(modelPath, [&]() -> std::unique_ptr<InferenceBackendSession> {
        const std::shared_ptr<ov::Core> core = CoreState::get().core();
        const std::shared_ptr<ov::Model> model = core->read_model(modelPath);

        ov::AnyMap properties;
        properties.insert(ov::hint::performance_mode(ov::hint::PerformanceMode::LATENCY));
        properties.insert(ov::num_streams(1));
        // CPUs with AVX512-BF16 or AMX otherwise default to bfloat16, which loses the precision
        // the models were validated at.
        properties.insert(ov::hint::inference_precision(ov::element::f32));
        // Natron's render threads share the cores, so OpenVINO's must be free to move.
        properties.insert(ov::hint::enable_cpu_pinning(false));
        if (options.threads > 0) {
            properties.insert(ov::inference_num_threads(options.threads));
        }

        // Compiling generates the CPU kernels, which may raise floating-point exceptions.
        const boost_adaptbx::floating_point::FpTrapGuard noTraps;
        ov::CompiledModel compiled = core->compile_model(model, kDevice, properties);

        std::unique_ptr<OpenVinoInferenceSession> session(new OpenVinoInferenceSession(std::move(compiled), modelPath, options));
        session->loadTensorInfos();
        if (session->outputs().empty()) {
            throw AiError(modelPath + ": the model has no float32 or float16 output");
        }

        return session;
    });
}

NATRON_NAMESPACE_EXIT
