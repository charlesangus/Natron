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

#include "InferenceSession.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <system_error>
#include <thread>
#include <tuple>

#include <QThreadPool>

#include "Engine/Ai/AiLog.h"
#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/Ai/NcnnBackend.h"
#include "Engine/AppManager.h"
#include "Engine/GpuContext.h"
#include "Engine/Node.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace {

const std::chrono::milliseconds kOpenAbortPollInterval(20);

std::mutex&
injectorMutex()
{
    static std::mutex mutex;

    return mutex;
}

InferenceSession::FailureInjector&
injector()
{
    static InferenceSession::FailureInjector* hook = new InferenceSession::FailureInjector();

    return *hook;
}

struct CacheKey {
    std::string path;
    int64_t mtime;
    // An ncnn model's weights file, which can be replaced on its own. 0 for other models.
    int64_t weightsMtime;
    // A Vulkan failure caches the fallback session under this key, so a reinstalled fallback
    // model must change it. 0 without AiSessionOptions::cpuModelPath.
    int64_t cpuModelMtime;
    AiSessionOptions options;
    const InferenceBackend* backend;

    bool operator<(const CacheKey& other) const
    {
        if (path != other.path) {
            return path < other.path;
        }
        if (mtime != other.mtime) {
            return mtime < other.mtime;
        }
        if (weightsMtime != other.weightsMtime) {
            return weightsMtime < other.weightsMtime;
        }
        if (cpuModelMtime != other.cpuModelMtime) {
            return cpuModelMtime < other.cpuModelMtime;
        }
        if (options < other.options) {
            return true;
        }
        if (other.options < options) {
            return false;
        }

        return std::less<const InferenceBackend*>()(backend, other.backend);
    }
};

struct CacheEntry {
    std::shared_future<std::shared_ptr<InferenceSession>> session;
    uint64_t lastUse = 0;
};

struct Cache {
    std::mutex mutex;
    std::map<CacheKey, CacheEntry> entries;
    uint64_t clock = 0;
};

Cache&
cache()
{
    // Never destroyed, like the backend: sessions must not be released after the inference
    // library's own static state is gone at exit.
    static Cache* c = new Cache();

    return *c;
}

std::string
natronComputeGpuUuid(const Settings& settings)
{
    if (settings.getGpuComputeMode() == eGpuComputeModeOff) {
        return std::string();
    }
    const GpuContext* gpu = appPTR->getGpuContext();
    if (gpu && gpu->isAvailable()) {
        return gpu->deviceUuid();
    }
    if (!gpu || gpu->isInitializing()) {
        return settings.getGpuDevice();
    }

    return std::string();
}

} // namespace

AiSessionOptions
AiSessionOptions::fromPreferences()
{
    AiSessionOptions options;

    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
    if (settings) {
        options.device = settings->getAiDevice();
        options.gpuIndex = settings->getAiGpuIndex();
        options.threads = settings->getAiThreads();
    } else {
        options.device = Settings::resolveAiDevice(eAiDeviceAuto, std::getenv("NATRON_AI_DEVICE"));
    }

    return options;
}

AiSessionOptions
AiSessionOptions::forModel(const AiModelEntry& entry,
                           const std::string& modelPath)
{
    AiSessionOptions options = fromPreferences();
    const AiModelPackageRef* ncnn = entry.package(AiModelFormat::eNcnn);

    if (ncnn && NcnnBackend::isModelPath(modelPath)) {
        options.float16 = ncnn->fp16;
        options.float16Storage = ncnn->fp16Storage;
        SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();
        if (settings) {
            options.gpuUuid = natronComputeGpuUuid(*settings);
        }
        const std::string onnx = aiOnnxCounterpart(entry, modelPath);
        std::error_code ec;
        if (!onnx.empty() && std::filesystem::is_regular_file(onnx, ec)) {
            options.cpuModelPath = onnx;
        }
    }

    return options;
}

AiSessionOptions
AiSessionOptions::cpuModelOptions() const
{
    AiSessionOptions cpu;

    cpu.device = eAiDeviceCpu;
    cpu.threads = threads;

    return cpu;
}

bool
AiSessionOptions::operator<(const AiSessionOptions& other) const
{
    return std::tie(device, gpuIndex, threads, gpuUuid, float16, float16Storage, cpuModelPath) < std::tie(other.device, other.gpuIndex, other.threads, other.gpuUuid, other.float16, other.float16Storage, other.cpuModelPath);
}

AiModelFormat
InferenceSession::formatFor(const AiModelEntry& entry,
                            const AiSessionOptions& options)
{
    if (!entry.package(AiModelFormat::eNcnn) || !InferenceBackend::ncnn()->available()) {
        return AiModelFormat::eOnnx;
    }

    return NcnnBackend::runsOnGpu(options) ? AiModelFormat::eNcnn : AiModelFormat::eOnnx;
}

namespace {
std::atomic<int> formatProbes(0);
// Set by a formatForWithoutWaiting() that found no answer, before it looked, so that a probe
// finishing meanwhile still invalidates the hashes it left without a format.
std::atomic<bool> formatAwaited(false);

AiSessionOptions
preferenceOptions()
{
    AiSessionOptions options = AiSessionOptions::fromPreferences();
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    if (settings) {
        options.gpuUuid = natronComputeGpuUuid(*settings);
    }

    return options;
}
} // anonymous namespace

AiModelFormat
InferenceSession::formatFor(const AiModelEntry& entry)
{
    return formatFor(entry, preferenceOptions());
}

AiSessionOptions
InferenceSession::formatChoiceOptions()
{
    return preferenceOptions();
}

std::optional<AiModelFormat>
InferenceSession::formatForWithoutWaiting(const AiModelEntry& entry)
{
    if (!entry.package(AiModelFormat::eNcnn) || !InferenceBackend::ncnn()->available()) {
        return AiModelFormat::eOnnx;
    }
    const AiSessionOptions options = preferenceOptions();
    formatAwaited = true;
    const std::optional<bool> gpu = NcnnBackend::runsOnGpuIfListed(options);
    if (gpu) {
        return *gpu ? AiModelFormat::eNcnn : AiModelFormat::eOnnx;
    }
    if (formatProbes.load() == 0) {
        prepareFormatChoice();
    }

    return std::nullopt;
}

void
InferenceSession::prepareFormatChoice()
{
    if (!InferenceBackend::ncnn()->available()) {
        return;
    }
    const AiSessionOptions options = preferenceOptions();
    ++formatProbes;
    QThreadPool::globalInstance()->start([options]() {
        (void)NcnnBackend::runsOnGpu(options);
        --formatProbes;
        if (formatAwaited.exchange(false)) {
            Node::invalidateAllHashes("the AI model format became known");
        }
    });
}

void
InferenceSession::logWarning(const std::string& message)
{
    AiLog::warning(message);
}

bool
InferenceSession::isOutOfMemoryMessage(const std::string& message)
{
    std::string lower(message);

    for (char& c : lower) {
        c = (char)std::tolower((unsigned char)c);
    }
    // GPU driver and runtime errors, allocation statuses of the inference libraries and
    // std::bad_alloc caught inside them.
    static const char* const markers[] = {
        "out of memory",
        "outofmemory",
        "out_of_memory",
        "memoryallocation",
        "alloc_failed",
        "failed to allocate memory",
        "bad_alloc",
    };
    for (const char* marker : markers) {
        if (lower.find(marker) != std::string::npos) {
            return true;
        }
    }

    return false;
}

void
InferenceSession::setFailureInjectorForTesting(FailureInjector hook)
{
    std::lock_guard<std::mutex> lock(injectorMutex());
    injector() = std::move(hook);
}

std::shared_ptr<InferenceSession>
InferenceSession::open(const std::string& modelPath,
                       const AiSessionOptions& options)
{
    return open(modelPath, options, InferenceBackend::forModel(modelPath));
}

std::shared_ptr<InferenceSession>
InferenceSession::open(const std::string& modelPath,
                       const AiSessionOptions& options,
                       const std::shared_ptr<const InferenceBackend>& backend,
                       const AiAbortPredicate& abort)
{
    if (!backend || !backend->available()) {
        throw AiError(backend ? backend->unavailableReason() : std::string("No inference backend is loaded"));
    }
    std::error_code ec;
    const std::filesystem::file_time_type mtime = std::filesystem::last_write_time(modelPath, ec);
    if (ec) {
        throw AiError(modelPath + ": " + ec.message());
    }
    int64_t weightsMtime = 0;
    if (NcnnBackend::isModelPath(modelPath)) {
        const std::filesystem::file_time_type weights = std::filesystem::last_write_time(NcnnBackend::weightsPath(modelPath), ec);
        if (ec) {
            throw AiError(modelPath + ": " + ec.message());
        }
        weightsMtime = (int64_t)weights.time_since_epoch().count();
    }
    int64_t cpuModelMtime = 0;
    if (!options.cpuModelPath.empty()) {
        const std::filesystem::file_time_type cpuModel = std::filesystem::last_write_time(options.cpuModelPath, ec);
        cpuModelMtime = ec ? 0 : (int64_t)cpuModel.time_since_epoch().count();
    }
    const CacheKey key { modelPath, (int64_t)mtime.time_since_epoch().count(), weightsMtime, cpuModelMtime, options, backend.get() };
    Cache& c = cache();
    std::shared_future<std::shared_ptr<InferenceSession>> pending;
    std::shared_ptr<std::promise<std::shared_ptr<InferenceSession>>> promise;
    {
        std::unique_lock<std::mutex> lock(c.mutex);
        auto found = c.entries.find(key);
        if (found != c.entries.end()) {
            found->second.lastUse = ++c.clock;
            pending = found->second.session;
        } else {
            promise = std::make_shared<std::promise<std::shared_ptr<InferenceSession>>>();
            CacheEntry& entry = c.entries[key];
            entry.session = promise->get_future().share();
            entry.lastUse = ++c.clock;
            pending = entry.session;
        }
    }

    if (promise) {
        auto fulfil = [key, modelPath, options, backend, promise]() {
            Cache& c = cache();
            std::shared_ptr<InferenceSession> session;
            try {
                session = create(modelPath, options, backend);
            } catch (...) {
                promise->set_exception(std::current_exception());
                std::lock_guard<std::mutex> lock(c.mutex);
                c.entries.erase(key);

                return;
            }
            promise->set_value(session);

            std::lock_guard<std::mutex> lock(c.mutex);
            while (c.entries.size() > kCacheCapacity) {
                auto oldest = c.entries.end();
                for (auto it = c.entries.begin(); it != c.entries.end(); ++it) {
                    const bool ready = it->second.session.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                    if (ready && ((oldest == c.entries.end()) || (it->second.lastUse < oldest->second.lastUse))) {
                        oldest = it;
                    }
                }
                if (oldest == c.entries.end()) {
                    break;
                }
                c.entries.erase(oldest);
            }
        };
        if (abort) {
            // Detached: an abandoned open must still finish and fulfil the promise its waiters share.
            std::thread(fulfil).detach();
        } else {
            fulfil();
        }
    }

    if (abort) {
        while (pending.wait_for(kOpenAbortPollInterval) != std::future_status::ready) {
            if (abort()) {
                throw AiAborted();
            }
        }
    }

    return pending.get();
} // InferenceSession::open

std::shared_ptr<InferenceSession>
InferenceSession::create(const std::string& modelPath,
                         const AiSessionOptions& options,
                         const std::shared_ptr<const InferenceBackend>& backend)
{
    try {
        std::shared_ptr<InferenceSession> session(new InferenceSession);
        session->_impl = backend->openSession(modelPath, options);
        session->_backend = backend;
        session->_modelPath = modelPath;
        session->_options = options;
        session->_device = session->_impl->device();
        session->_inputs = session->_impl->inputs();
        session->_outputs = session->_impl->outputs();

        return session;
    } catch (const AiGpuUnavailable&) {
        if (options.cpuModelPath.empty()) {
            throw;
        }

        return open(options.cpuModelPath, options.cpuModelOptions(), InferenceBackend::openvino());
    }
}

void
InferenceSession::clearCache()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);

    for (auto it = c.entries.begin(); it != c.entries.end();) {
        if (it->second.session.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            it = c.entries.erase(it);
        } else {
            ++it;
        }
    }
}

std::size_t
InferenceSession::cacheSize()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);

    return c.entries.size();
}

InferenceSession::InferenceSession() = default;

std::shared_ptr<InferenceSession>
InferenceSession::cpuFallback() const
{
    std::lock_guard<std::mutex> lock(_fallbackMutex);

    return _cpuFallback;
}

void
InferenceSession::setCpuFallback(const std::shared_ptr<InferenceSession>& session) const
{
    std::lock_guard<std::mutex> lock(_fallbackMutex);
    _cpuFallback = session;
}

InferenceSession::~InferenceSession() = default;

std::map<std::string, Tensor>
InferenceSession::run(const std::map<std::string, Tensor>& inputs,
                      const AiAbortPredicate& abort) const
{
    std::map<std::string, const Tensor*> named;

    for (const auto& given : inputs) {
        if (std::none_of(_inputs.begin(), _inputs.end(), [&given](const AiTensorInfo& info) { return info.name == given.first; })) {
            throw AiError(_modelPath + ": the model has no input '" + given.first + "'");
        }
        named[given.first] = &given.second;
    }

    return runNamed(named, abort);
}

std::map<std::string, Tensor>
InferenceSession::runNamed(const std::map<std::string, const Tensor*>& inputs,
                           const AiAbortPredicate& abort) const
{
    if (abort && abort()) {
        throw AiAborted();
    }

    std::vector<const Tensor*> ordered;
    ordered.reserve(_inputs.size());
    for (const AiTensorInfo& info : _inputs) {
        auto given = inputs.find(info.name);
        if (given == inputs.end()) {
            throw AiError(_modelPath + ": input '" + info.name + "' was not given");
        }
        const Tensor& tensor = *given->second;
        bool shapeMatches = (tensor.rank() == info.shape.size());
        for (std::size_t d = 0; shapeMatches && d < info.shape.size(); ++d) {
            shapeMatches = (info.shape[d] < 0) || (info.shape[d] == tensor.dim(d));
        }
        if (!shapeMatches || tensor.empty()) {
            throw AiError(_modelPath + ": input '" + info.name + "' is " + Tensor::shapeString(tensor.shape()) + " but the model takes " + Tensor::shapeString(info.shape));
        }
        ordered.push_back(&tensor);
    }

    FailureInjector inject;
    {
        std::lock_guard<std::mutex> lock(injectorMutex());
        inject = injector();
    }
    if (inject) {
        std::vector<std::vector<int64_t>> shapes;
        for (const Tensor* tensor : ordered) {
            shapes.push_back(tensor->shape());
        }
        const std::string injected = inject(*this, shapes);
        if (!injected.empty()) {
            InferenceBackend::throwFailure(_modelPath, injected);
        }
    }

    std::vector<Tensor> produced = _impl->run(ordered, abort);
    if (produced.size() != _outputs.size()) {
        throw AiError(_modelPath + ": the run returned " + std::to_string(produced.size()) + " outputs, not " + std::to_string(_outputs.size()));
    }
    std::map<std::string, Tensor> results;
    for (std::size_t i = 0; i < _outputs.size(); ++i) {
        results.emplace(_outputs[i].name, std::move(produced[i]));
    }

    return results;
}

Tensor
InferenceSession::run(const Tensor& input,
                      const AiAbortPredicate& abort) const
{
    if (_inputs.size() != 1) {
        throw AiError(_modelPath + ": the model takes " + std::to_string(_inputs.size()) + " inputs, not one");
    }
    std::map<std::string, const Tensor*> inputs;
    inputs.emplace(_inputs.front().name, &input);
    std::map<std::string, Tensor> outputs = runNamed(inputs, abort);

    return std::move(outputs.at(_outputs.front().name));
}

NATRON_NAMESPACE_EXIT
