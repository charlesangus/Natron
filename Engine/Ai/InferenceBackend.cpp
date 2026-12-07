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

#include "InferenceBackend.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "Engine/Ai/NcnnBackend.h"
#include "Engine/Ai/OpenVinoBackend.h"
#include "Engine/Ai/OrtLoader.h"
#include "Engine/AppManager.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace {

const std::chrono::milliseconds kAbortPollInterval(20);

int
cpuCores()
{
    return std::max<int>(1, (int)std::thread::hardware_concurrency());
}

// The share of a device's capacity one run takes. A CPU run takes as many cores as its session's
// thread count, so a change to the AI Threads preference applies to the sessions opened after it
// while runs already in flight keep their own; left to the backend, a run takes them all.
int
runCost(AiDeviceEnum device,
        int threads)
{
    if (device != eAiDeviceCpu) {
        return 1;
    }

    return threads > 0 ? threads : cpuCores();
}

SettingsPtr
enabledSettings()
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    return (settings && settings->isAiEnabled()) ? settings : SettingsPtr();
}

} // namespace

/**
 * @brief Caps what one device runs at once. Each run reserves a cost out of the device's capacity,
 * and one run is always let through when nothing else holds any. Waiting is abortable.
 **/
class InferenceBackend::DeviceLock::Gate {
public:
    explicit Gate(int capacity)
        : _capacity(std::max(1, capacity))
    {
    }

    static Gate& forDevice(const std::string& key,
                           AiDeviceEnum device)
    {
        static std::mutex mutex;
        static std::map<std::string, std::unique_ptr<Gate>>* gates = new std::map<std::string, std::unique_ptr<Gate>>();
        std::lock_guard<std::mutex> lock(mutex);
        std::unique_ptr<Gate>& gate = (*gates)[key];

        if (!gate) {
            // A GPU runs one inference at a time. The CPU's capacity is its cores.
            gate.reset(new Gate((device == eAiDeviceCpu) ? cpuCores() : 1));
        }

        return *gate;
    }

    void acquire(int cost,
                 const AiAbortPredicate& abort)
    {
        cost = std::min(std::max(1, cost), _capacity);
        std::unique_lock<std::mutex> lock(_mutex);
        auto blocked = [this, cost]() {
            return (_used > 0) && (_used + cost > _capacity);
        };

        while (blocked()) {
            if (abort) {
                _cond.wait_for(lock, kAbortPollInterval);
                if (blocked() && abort()) {
                    throw AiAborted();
                }
            } else {
                _cond.wait(lock);
            }
        }
        _used += cost;
    }

    void release(int cost)
    {
        cost = std::min(std::max(1, cost), _capacity);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _used -= cost;
        }
        // Waiters ask for different costs, so any of them may now fit.
        _cond.notify_all();
    }

private:
    std::mutex _mutex;
    std::condition_variable _cond;
    const int _capacity;
    int _used = 0;
};

InferenceBackend::DeviceLock::DeviceLock(const std::string& gateKey,
                                         AiDeviceEnum device,
                                         int threads,
                                         const AiAbortPredicate& abort)
    : _gate(Gate::forDevice(gateKey, device))
    , _cost(runCost(device, threads))
{
    _gate.acquire(_cost, abort);
}

InferenceBackend::DeviceLock::~DeviceLock()
{
    _gate.release(_cost);
}

InferenceBackendSession::~InferenceBackendSession() = default;

InferenceBackend::~InferenceBackend() = default;

const char*
InferenceBackend::disabledReason()
{
    return "AI is disabled in Preferences";
}

void
InferenceBackend::throwFailure(const std::string& context,
                               const std::string& message)
{
    const std::string what = context + ": " + message;

    if (InferenceSession::isOutOfMemoryMessage(message)) {
        throw AiOutOfMemory(what);
    }
    throw AiError(what);
}

std::shared_ptr<const InferenceBackend>
InferenceBackend::process()
{
    const SettingsPtr settings = enabledSettings();
    if (!settings) {
        static const std::shared_ptr<const InferenceBackend> disabled = OrtLoader::backend(std::shared_ptr<const OrtLoader>(), disabledReason());

        return disabled;
    }

    static std::mutex mutex;
    // Never destroyed, like the loader it wraps. The backend holds its loader, so a loader address
    // is never reused while it is the one remembered here.
    static std::shared_ptr<const InferenceBackend>* current = new std::shared_ptr<const InferenceBackend>();
    static const OrtLoader* currentLoader = nullptr;
    // The loader is fetched under the same lock as the swap, so a thread holding a loader that has
    // since been replaced cannot swap it back in and make the session cache reopen every model.
    std::lock_guard<std::mutex> lock(mutex);
    const std::shared_ptr<const OrtLoader> loader = OrtLoader::process(settings->getAiOrtLibraryPath());
    if (!*current || (currentLoader != loader.get())) {
        *current = OrtLoader::backend(loader);
        currentLoader = loader.get();
    }

    return *current;
}

std::shared_ptr<const InferenceBackend>
InferenceBackend::ncnn()
{
    // Never destroyed, like process()'s backend, for the sessions the cache keeps until exit.
    static const std::shared_ptr<const InferenceBackend>* const disabled = new std::shared_ptr<const InferenceBackend>(std::make_shared<NcnnBackend>(disabledReason()));
    static const std::shared_ptr<const InferenceBackend>* const enabled = new std::shared_ptr<const InferenceBackend>(std::make_shared<NcnnBackend>());

    return enabledSettings() ? *enabled : *disabled;
}

std::shared_ptr<const InferenceBackend>
InferenceBackend::openvino()
{
    // Never destroyed, like ncnn()'s backends, for the sessions the cache keeps until exit.
    static const std::shared_ptr<const InferenceBackend>* const disabled = new std::shared_ptr<const InferenceBackend>(std::make_shared<OpenVinoBackend>(disabledReason()));
    static const std::shared_ptr<const InferenceBackend>* const enabled = new std::shared_ptr<const InferenceBackend>(std::make_shared<OpenVinoBackend>());

    return enabledSettings() ? *enabled : *disabled;
}

void
InferenceBackend::shutdown()
{
    InferenceSession::clearCache();
    NcnnBackend::releaseGpu();
    OpenVinoBackend::releaseCore();
}

std::shared_ptr<const InferenceBackend>
InferenceBackend::forModel(const std::string& modelPath,
                           const AiSessionOptions& options)
{
    if (NcnnBackend::isModelPath(modelPath)) {
        return ncnn();
    }
    switch (options.device) {
    case eAiDeviceCuda:
    case eAiDeviceMigraphx:
    case eAiDeviceRocm:
        return process();
    case eAiDeviceAuto:
    case eAiDeviceCpu:
    case eAiDeviceVulkan:
        break;
    }

    return openvino();
}

NATRON_NAMESPACE_EXIT
