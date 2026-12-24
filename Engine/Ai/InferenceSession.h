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

#ifndef Engine_Ai_InferenceSession_h
#define Engine_Ai_InferenceSession_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "Engine/Ai/Tensor.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

class InferenceBackend;
class InferenceBackendSession;

// Any inference failure. what() carries the backend's own message when it produced one.
class AiError
    : public std::runtime_error {
public:
    explicit AiError(const std::string& message)
        : std::runtime_error(message)
    {
    }
};

// The device ran out of memory. The tiler retries with smaller tiles, then on the CPU.
class AiOutOfMemory
    : public AiError {
public:
    explicit AiOutOfMemory(const std::string& message)
        : AiError(message)
    {
    }
};

/**
 * @brief An ncnn model that has an ONNX counterpart found no GPU to run on or failed to open on
 * it. InferenceSession::open() catches it and opens the counterpart with OpenVINO instead, so that
 * the CPU always runs the ONNX format.
 **/
class AiGpuUnavailable
    : public AiError {
public:
    explicit AiGpuUnavailable(const std::string& message)
        : AiError(message)
    {
    }
};

// The abort predicate fired. Whatever the run produced is incomplete and must be discarded.
class AiAborted
    : public AiError {
public:
    AiAborted()
        : AiError("Inference was aborted")
    {
    }
};

/**
 * @brief Polled from a thread of its own while a run is in progress, so it must not rely on
 * thread-local state such as the calling render's TLS: capture what it needs (for example the
 * render's AbortableRenderInfo) instead.
 **/
typedef std::function<bool()> AiAbortPredicate;

struct AiModelEntry;
enum class AiModelFormat;

struct AiSessionOptions {
    // eAiDeviceAuto tries the GPU devices the backend chooses for Auto, in its order, then the CPU.
    AiDeviceEnum device = eAiDeviceAuto;
    int gpuIndex = 0;
    // Intra-op threads on the CPU. 0 lets the backend choose.
    int threads = 0;
    /**
     * @brief The Vulkan device, as 32 lowercase hex characters of its UUID, that ncnn models run on
     * under eAiDeviceAuto when it is a hardware device. Empty, or naming a software device, runs
     * them on the CPU. An explicit device ignores it and goes by gpuIndex.
     **/
    std::string gpuUuid;
    // Whether the GPU may store and compute in float16. Off keeps a float32 model's precision.
    bool float16 = false;
    // Whether the GPU may store the weights as float16 while computing in float32.
    bool float16Storage = false;
    /**
     * @brief For an ncnn model, its ONNX counterpart. When set, the ncnn model only ever runs on a
     * GPU: without one, the counterpart runs on the CPU with OpenVINO, under cpuModelOptions().
     **/
    std::string cpuModelPath;

    // device, gpuIndex and threads from Preferences, with its NATRON_AI_DEVICE override applied.
    static AiSessionOptions fromPreferences();

    /**
     * @brief fromPreferences() for modelPath, a file of entry in the format formatFor() picked.
     * For an ncnn file it adds the float16 choices entry's ncnn package allows, gpuUuid naming the
     * GPU Natron computes on (the running GPU context's device, the GPU device Preferences names
     * while that context is still starting, none while GPU compute is off or failed) and
     * cpuModelPath when the ONNX counterpart is installed. ONNX files leave gpuUuid empty, so that a
     * GPU context starting or stopping does not reopen their sessions.
     **/
    static AiSessionOptions forModel(const AiModelEntry& entry,
                                     const std::string& modelPath);

    // The CPU with the same threads, everything else left at its default.
    AiSessionOptions cpuModelOptions() const;

    bool operator<(const AiSessionOptions& other) const;
};

struct AiTensorInfo {
    std::string name;
    // False for float32, true for float16. Other element types are refused when the model opens.
    bool float16 = false;
    // -1 marks a dynamic dimension.
    std::vector<int64_t> shape;
};

/**
 * @brief One model opened by an InferenceBackend, on the device the options and the backend allow.
 * Sessions are shared through a process-wide cache, and run() may be called from several threads
 * at once.
 **/
class InferenceSession {
public:
    /**
     * @brief The cached session for modelPath, created on first use. The cache is keyed by the
     * model's path and modification time, the options and the backend, and keeps the most
     * recently used kCacheCapacity sessions. Throws AiError when the backend is unavailable, or the
     * model cannot be opened even on the CPU. Concurrent first opens of one key create one session.
     **/
    static std::shared_ptr<InferenceSession> open(const std::string& modelPath,
                                                  const AiSessionOptions& options);

    /**
     * @brief As above, with an explicit backend instead of InferenceBackend::forModel(). When the
     * backend throws AiGpuUnavailable, returns the session of options.cpuModelPath opened with
     * InferenceBackend::openvino(), cached under this key too so the GPU is not tried again.
     *
     * With an abort predicate the model opens on a thread of its own, and the call, like a call
     * waiting for another's open of the same key, throws AiAborted once abort fires. The open
     * itself goes on, and its session stays cached for the next call.
     **/
    static std::shared_ptr<InferenceSession> open(const std::string& modelPath,
                                                  const AiSessionOptions& options,
                                                  const std::shared_ptr<const InferenceBackend>& backend,
                                                  const AiAbortPredicate& abort = AiAbortPredicate());

    /**
     * @brief The format entry runs in under options: ncnn when entry has an ncnn package and
     * ncnn finds a GPU for options (InferenceBackend::ncnn() available, a hardware Vulkan device
     * matching gpuUuid under Auto, the device an explicit choice names otherwise), ONNX otherwise.
     **/
    static AiModelFormat formatFor(const AiModelEntry& entry,
                                   const AiSessionOptions& options);

    // formatFor() under Preferences, with gpuUuid as forModel() sets it for an ncnn file.
    static AiModelFormat formatFor(const AiModelEntry& entry);

    // The options formatFor(entry) picks the format under.
    static AiSessionOptions formatChoiceOptions();

    /**
     * @brief formatFor(entry) without waiting for ncnn's Vulkan instance or Natron's device list,
     * for the main thread. Nothing while they are not listed yet: the listing is then started as
     * prepareFormatChoice() starts it, and every node hash is invalidated once it is done.
     **/
    static std::optional<AiModelFormat> formatForWithoutWaiting(const AiModelEntry& entry);

    /**
     * @brief Lists, on a pool thread, the Vulkan devices formatFor() would ask ncnn for under
     * Preferences, so that a later call on the main thread, as from a node's hash, finds them
     * listed instead of waiting for the Vulkan instance. Does nothing when formatFor() has no GPU
     * to look for.
     **/
    static void prepareFormatChoice();

    static constexpr std::size_t kCacheCapacity = 8;

    static void clearCache();
    static std::size_t cacheSize();

    /**
     * @brief A test hook called at the start of every run with the shapes of the model's inputs, in
     * the model's order. A non-empty return value is treated as the message of a failed backend
     * run, so error classification and the tiler's recovery can be exercised without a
     * device that fails. An empty function removes the hook.
     **/
    typedef std::function<std::string(const InferenceSession& session, const std::vector<std::vector<int64_t>>& inputShapes)> FailureInjector;
    static void setFailureInjectorForTesting(FailureInjector injector);

    // Writes to the error log, or stderr when there is no application, under an "AI" heading.
    static void logWarning(const std::string& message);

    // Whether a backend failure message describes a device or host running out of memory.
    static bool isOutOfMemoryMessage(const std::string& message);

    ~InferenceSession();

    InferenceSession(const InferenceSession&) = delete;
    InferenceSession& operator=(const InferenceSession&) = delete;

    /**
     * @brief Runs the model on inputs named as the model names them, every model input given,
     * and returns every float32 or float16 output by name, shaped as the run produced it. Blocks
     * while the device already runs as many inferences as it allows. Throws AiAborted when abort
     * fires, before or during the run, AiOutOfMemory when memory runs out, and AiError otherwise.
     **/
    std::map<std::string, Tensor> run(const std::map<std::string, Tensor>& inputs,
                                      const AiAbortPredicate& abort = AiAbortPredicate()) const;

    // run() for a model with one input, returning its first output.
    Tensor run(const Tensor& input,
               const AiAbortPredicate& abort = AiAbortPredicate()) const;

    const std::string& modelPath() const
    {
        return _modelPath;
    }

    // The options the session was asked for.
    const AiSessionOptions& requestedOptions() const
    {
        return _options;
    }

    // The device the session actually runs on, after any fallback.
    AiDeviceEnum device() const
    {
        return _device;
    }

    bool isGpu() const
    {
        return _device != eAiDeviceCpu;
    }

    const std::shared_ptr<const InferenceBackend>& backend() const
    {
        return _backend;
    }

    const std::vector<AiTensorInfo>& inputs() const
    {
        return _inputs;
    }

    const std::vector<AiTensorInfo>& outputs() const
    {
        return _outputs;
    }

    /**
     * @brief The CPU session that runs take instead of this GPU session once its smallest tile ran
     * out of memory, or null. Kept on the session, so that it lasts as long as the cached session
     * for these options and model files does.
     **/
    std::shared_ptr<InferenceSession> cpuFallback() const;
    void setCpuFallback(const std::shared_ptr<InferenceSession>& session) const;

private:
    InferenceSession();

    // Opens modelPath uncached, rerouting AiGpuUnavailable as open() describes.
    static std::shared_ptr<InferenceSession> create(const std::string& modelPath,
                                                    const AiSessionOptions& options,
                                                    const std::shared_ptr<const InferenceBackend>& backend);

    std::map<std::string, Tensor> runNamed(const std::map<std::string, const Tensor*>& inputs,
                                           const AiAbortPredicate& abort) const;

    std::shared_ptr<const InferenceBackend> _backend;
    std::unique_ptr<InferenceBackendSession> _impl;
    std::string _modelPath;
    AiSessionOptions _options;
    AiDeviceEnum _device = eAiDeviceCpu;
    std::vector<AiTensorInfo> _inputs;
    std::vector<AiTensorInfo> _outputs;
    mutable std::mutex _fallbackMutex;
    mutable std::shared_ptr<InferenceSession> _cpuFallback;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_InferenceSession_h
