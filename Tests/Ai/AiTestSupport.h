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

#ifndef Tests_Ai_AiTestSupport_h
#define Tests_Ai_AiTestSupport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/NcnnBackend.h"
#include "Engine/Ai/OrtLoader.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace AiTest {

// A model written by tools/ai/make-test-models.py.
inline std::string
modelPath(const char* name)
{
    return std::string(NATRON_TESTS_FIXTURES_DIR "/ai/") + name;
}

// A fixture's bytes, or none when it cannot be read.
inline std::vector<uint8_t>
fixtureBytes(const char* name)
{
    std::ifstream in(modelPath(name), std::ios::binary);

    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The directory fetch-assets.sh unpacks the pinned ONNX Runtime release into.
inline std::string
ortDir()
{
    return NATRON_TESTS_ONNXRUNTIME_DIR;
}

/**
 * @brief The build tree's ONNX Runtime, loaded once for the whole process, independently of the
 * Preferences "AI Enabled" switch that InferenceBackend::process() obeys.
 **/
inline const std::shared_ptr<const OrtLoader>&
loader()
{
    static const std::shared_ptr<const OrtLoader> loaded = OrtLoader::load({ OrtLoader::Candidate { ortDir(), true } });

    return loaded;
}

// The inference backend on loader(), created once so that sessions opened through it share the cache.
inline const std::shared_ptr<const InferenceBackend>&
backend()
{
    static const std::shared_ptr<const InferenceBackend> wrapped = OrtLoader::backend(loader());

    return wrapped;
}

/**
 * @brief An ncnn backend, created once, independently of the Preferences "AI Enabled" switch that
 * InferenceBackend::ncnn() obeys, so sessions opened through it share the cache.
 **/
inline const std::shared_ptr<const InferenceBackend>&
ncnnBackend()
{
    static const std::shared_ptr<const InferenceBackend> created = std::make_shared<const NcnnBackend>();

    return created;
}

inline AiSessionOptions
cpuOptions(int threads = 0)
{
    AiSessionOptions options;

    options.device = eAiDeviceCpu;
    options.threads = threads;

    return options;
}

// CI points the Vulkan loader at lavapipe, so a missing Vulkan device there is a broken ncnn build.
inline bool
vulkanRequired()
{
    const char* icd = std::getenv("VK_ICD_FILENAMES");
    if (!icd) {
        return false;
    }
    std::istringstream files(icd);
    std::string file;
    while (std::getline(files, file, ':')) {
        std::error_code ec;
        if (!file.empty() && std::filesystem::is_regular_file(file, ec)) {
            return true;
        }
    }

    return false;
}

inline bool
haveVulkan()
{
    const std::vector<AiDeviceEnum> devices = ncnnBackend()->devices();
    if (std::find(devices.begin(), devices.end(), eAiDeviceVulkan) != devices.end()) {
        return true;
    }
    if (vulkanRequired()) {
        ADD_FAILURE() << "VK_ICD_FILENAMES names a Vulkan driver, but ncnn finds no Vulkan device";
    } else {
        std::cout << "No Vulkan device is available; the Vulkan check passes vacuously" << std::endl;
    }

    return false;
}

// Sets Preferences' "AI Enabled" for the life of the guard, for the backends that obey it.
class AiEnabledSetting {
public:
    explicit AiEnabledSetting(bool enabled)
        : _knob(appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("aiEnabled"))
        , _was(_knob->getValue())
    {
        _knob->setValue(enabled);
    }

    ~AiEnabledSetting()
    {
        _knob->setValue(_was);
    }

    AiEnabledSetting(const AiEnabledSetting&) = delete;
    AiEnabledSetting& operator=(const AiEnabledSetting&) = delete;

private:
    KnobBoolPtr _knob;
    bool _was;
};

class EnabledAi
    : public AiEnabledSetting {
public:
    EnabledAi()
        : AiEnabledSetting(true)
    {
    }
};

class DisabledAi
    : public AiEnabledSetting {
public:
    DisabledAi()
        : AiEnabledSetting(false)
    {
    }
};

// Installs a failure injector for the life of the guard.
class InjectorGuard {
public:
    explicit InjectorGuard(InferenceSession::FailureInjector injector)
    {
        InferenceSession::setFailureInjectorForTesting(std::move(injector));
    }

    ~InjectorGuard()
    {
        InferenceSession::setFailureInjectorForTesting(InferenceSession::FailureInjector());
    }

    InjectorGuard(const InjectorGuard&) = delete;
    InjectorGuard& operator=(const InjectorGuard&) = delete;
};

} // namespace AiTest

NATRON_NAMESPACE_EXIT

#endif // Tests_Ai_AiTestSupport_h
