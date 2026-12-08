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

#ifndef Engine_Ai_OpenVinoBackend_h
#define Engine_Ai_OpenVinoBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/Ai/InferenceBackend.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Intel OpenVINO on the CPU, reading <name>.onnx models directly. Every session computes
 * in float32, whatever the CPU's own default precision, with one latency-oriented stream whose
 * threads are not pinned to cores, and is compiled once for the model's declared shapes, dynamic
 * dimensions included. A run can be cancelled while the model executes.
 *
 * Every device choice runs on the CPU here.
 **/
class OpenVinoBackend
    : public InferenceBackend {
public:
    // Available, running models on the CPU.
    OpenVinoBackend();

    // Unavailable for reason, loading nothing.
    explicit OpenVinoBackend(const std::string& reason);

    ~OpenVinoBackend() override;

    /**
     * @brief Destroys OpenVINO's core, which is created on first use and otherwise kept until exit.
     * Sessions already opened keep running; a session opened afterwards creates a new core.
     **/
    static void releaseCore();

    bool available() const override;

    std::string unavailableReason() const override;

    std::string name() const override;

    std::vector<AiDeviceEnum> devices() const override;

    std::vector<std::string> detectedProviders() const override;

    std::string deviceGateKey(AiDeviceEnum device, int gpuIndex) const override;

    std::unique_ptr<InferenceBackendSession> openSession(const std::string& modelPath,
                                                         const AiSessionOptions& options) const override;

private:
    const bool _available;
    const std::string _unavailableReason;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_OpenVinoBackend_h
