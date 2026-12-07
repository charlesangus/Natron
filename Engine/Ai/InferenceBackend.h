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

#ifndef Engine_Ai_InferenceBackend_h
#define Engine_Ai_InferenceBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/Tensor.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One model opened by a backend on one device. InferenceSession validates the inputs and
 * runs the failure injector before calling run(), so an implementation only executes the model.
 * run() may be called from several threads at once.
 **/
class InferenceBackendSession {
public:
    virtual ~InferenceBackendSession();

    // The device the model actually runs on, after any fallback.
    virtual AiDeviceEnum device() const = 0;

    virtual const std::vector<AiTensorInfo>& inputs() const = 0;

    virtual const std::vector<AiTensorInfo>& outputs() const = 0;

    /**
     * @brief Runs the model on one tensor per input, in the order of inputs(), each already checked
     * against its shape, and returns one tensor per output, in the order of outputs(). Holds an
     * InferenceBackend::DeviceLock while the model executes. Throws AiAborted when abort fires,
     * AiOutOfMemory when memory runs out, and AiError otherwise.
     **/
    virtual std::vector<Tensor> run(const std::vector<const Tensor*>& inputs,
                                    const AiAbortPredicate& abort) const
        = 0;
};

/**
 * @brief An inference engine every AI caller goes through, so that callers never depend on which
 * library runs the models.
 **/
class InferenceBackend {
public:
    /**
     * @brief ONNX Runtime, loaded from the library Preferences names. While "AI Enabled" is off in
     * Preferences it loads nothing, is unavailable and its reason is disabledReason(). The same
     * instance is returned for as long as the underlying engine stays loaded, so sessions cached
     * against it are reused.
     **/
    static std::shared_ptr<const InferenceBackend> process();

    /**
     * @brief The ncnn backend, which runs <name>.ncnn.param models. It obeys "AI Enabled" exactly
     * like process(), and returns one instance per state so sessions cached against it are reused.
     **/
    static std::shared_ptr<const InferenceBackend> ncnn();

    /**
     * @brief The OpenVINO backend, which runs <name>.onnx models on the CPU. It obeys "AI Enabled"
     * exactly like process(), and returns one instance per state so sessions cached against it are
     * reused.
     **/
    static std::shared_ptr<const InferenceBackend> openvino();

    /**
     * @brief The backend that runs modelPath under options: ncnn() for an ncnn network
     * description; for an ONNX model, process() when options name CUDA, MIGraphX or ROCm, which
     * only ONNX Runtime drives, and openvino() otherwise.
     **/
    static std::shared_ptr<const InferenceBackend> forModel(const std::string& modelPath,
                                                            const AiSessionOptions& options);

    /**
     * @brief Releases every cached session, then the GPU instance ncnn holds and OpenVINO's core,
     * once no render can run any more. ncnn sessions opened afterwards run on the CPU. Called at
     * application shutdown.
     **/
    static void shutdown();

    // The reason process(), ncnn() and openvino() give while AI is disabled in Preferences.
    static const char* disabledReason();

    /**
     * @brief Throws AiOutOfMemory when message describes running out of memory
     * (InferenceSession::isOutOfMemoryMessage()), AiError otherwise, with context prefixed.
     **/
    [[noreturn]] static void throwFailure(const std::string& context,
                                          const std::string& message);

    /**
     * @brief Holds a share of the physical device named by gateKey, a deviceGateKey() of the
     * backend running on device, for its lifetime, so parallel renders queue instead of exhausting
     * the device's memory or oversubscribing its cores. A GPU runs one inference at a time; a CPU
     * run takes threads cores, or all of them for 0. Throws AiAborted when abort fires while
     * waiting.
     **/
    class DeviceLock {
    public:
        class Gate;

        DeviceLock(const std::string& gateKey,
                   AiDeviceEnum device,
                   int threads,
                   const AiAbortPredicate& abort);
        ~DeviceLock();

        DeviceLock(const DeviceLock&) = delete;
        DeviceLock& operator=(const DeviceLock&) = delete;

    private:
        Gate& _gate;
        const int _cost;
    };

    virtual ~InferenceBackend();

    virtual bool available() const = 0;

    virtual std::string unavailableReason() const = 0;

    // The engine and its version, for example "ONNX Runtime 1.31.1". Empty while unavailable.
    virtual std::string name() const = 0;

    // The devices this backend can run models on, always including the CPU while available.
    virtual std::vector<AiDeviceEnum> devices() const = 0;

    /**
     * @brief Everything the engine reports it can run on, by the engine's own names, for
     * Preferences. Unlike devices() it includes what no AiDeviceEnum names, for example
     * AzureExecutionProvider. Empty while unavailable.
     **/
    virtual std::vector<std::string> detectedProviders() const = 0;

    /**
     * @brief The physical device a run on device and gpuIndex occupies, for example "amd:0" for
     * both MIGraphX and ROCm on the first AMD GPU. Runs whose keys match share one DeviceLock gate,
     * and every CPU run shares one key. Answered whether or not the backend is available.
     **/
    virtual std::string deviceGateKey(AiDeviceEnum device, int gpuIndex) const = 0;

    /**
     * @brief Opens modelPath on the device options ask for, falling back towards the CPU when that
     * device cannot open it. Uncached: InferenceSession::open() is the cached entry point. Throws
     * AiError when the model cannot be opened even on the CPU, or has an input other than a float32
     * or float16 tensor, or no such output.
     **/
    virtual std::unique_ptr<InferenceBackendSession> openSession(const std::string& modelPath,
                                                                 const AiSessionOptions& options) const
        = 0;

protected:
    InferenceBackend() = default;

private:
    InferenceBackend(const InferenceBackend&) = delete;
    InferenceBackend& operator=(const InferenceBackend&) = delete;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_InferenceBackend_h
