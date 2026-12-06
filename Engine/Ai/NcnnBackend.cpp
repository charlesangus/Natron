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
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <utility>

#include <ncnn/cpu.h>
#include <ncnn/mat.h>
#include <ncnn/net.h>
#include <ncnn/option.h>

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

// ncnn is only offered on the CPU, so every request, Auto and GPU ones included, runs there.
AiDeviceEnum
runDevice([[maybe_unused]] AiDeviceEnum requested)
{
    return eAiDeviceCpu;
}

// Must be applied before the network loads: ncnn builds each layer's pipeline for these options.
void
configure(::ncnn::Option& opt,
          AiDeviceEnum device,
          const AiSessionOptions& options)
{
    // ncnn optimises a network when it is converted, not when it loads, so options.optimization
    // has nothing to select here.
    opt.num_threads = (options.threads > 0) ? options.threads : std::max(1, ::ncnn::get_physical_cpu_count());
    if (device == eAiDeviceCpu) {
        opt.use_vulkan_compute = false;
    }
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

// Batch item n of an NCHW tensor, as a CHW Mat. Empty when it cannot be allocated.
::ncnn::Mat
toMat(const Tensor& tensor,
      int64_t n)
{
    const int channels = (int)tensor.dim(1);
    const int height = (int)tensor.dim(2);
    const int width = (int)tensor.dim(3);
    ::ncnn::Mat mat(width, height, channels, (std::size_t)4u);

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
    NcnnInferenceSession(std::unique_ptr<::ncnn::Net> net,
                         const std::string& modelPath,
                         const AiSessionOptions& options,
                         AiDeviceEnum device,
                         const std::string& gateKey)
        : _net(std::move(net))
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

        for (int64_t n = 0; n < batch; ++n) {
            // An Extractor holds one run's blobs, so one per call keeps concurrent runs apart.
            ::ncnn::Extractor extractor = _net->create_extractor();
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const ::ncnn::Mat mat = toMat(*inputs[i], n);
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

std::vector<AiDeviceEnum>
NcnnBackend::devices() const
{
    return _available ? std::vector<AiDeviceEnum> { eAiDeviceCpu } : std::vector<AiDeviceEnum>();
}

std::vector<std::string>
NcnnBackend::detectedProviders() const
{
    return _available ? std::vector<std::string> { "CPU" } : std::vector<std::string>();
}

// The key every backend gives the CPU, so CPU runs share its cores whichever library runs them.
std::string
NcnnBackend::deviceGateKey([[maybe_unused]] AiDeviceEnum device,
                           [[maybe_unused]] int gpuIndex) const
{
    return "cpu";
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

    const AiDeviceEnum device = runDevice(options.device);
    std::unique_ptr<::ncnn::Net> net(new ::ncnn::Net);
    configure(net->opt, device, options);
    int ret = net->load_param(modelPath.c_str());
    if (ret != 0) {
        InferenceBackend::throwFailure(modelPath, "the network description could not be read: " + failureMessage(ret));
    }
    ret = net->load_model(weights.c_str());
    if (ret != 0) {
        InferenceBackend::throwFailure(modelPath, "the weights " + weights + " could not be read: " + failureMessage(ret));
    }

    std::unique_ptr<NcnnInferenceSession> session(new NcnnInferenceSession(std::move(net), modelPath, options, device, deviceGateKey(device, options.gpuIndex)));
    session->loadTensorInfos();
    if (session->inputs().empty()) {
        throw AiError(modelPath + ": the network has no Input layer");
    }
    if (session->outputs().empty()) {
        throw AiError(modelPath + ": the network has no output");
    }

    return session;
}

NATRON_NAMESPACE_EXIT
