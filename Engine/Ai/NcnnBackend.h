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

#ifndef Engine_Ai_NcnnBackend_h
#define Engine_Ai_NcnnBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Engine/Ai/InferenceBackend.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Tencent ncnn, linked statically. A model is a text network description <name>.ncnn.param
 * with its weights in the sibling <name>.ncnn.bin. Every input is an NCHW float32 tensor, run one
 * batch item at a time; its channels and size are known when the description declares them on its
 * Input layer, and are dynamic otherwise. Outputs carry no shape until a run produces one, and come
 * back with the batch dimension prepended to ncnn's own: [N, W], [N, H, W], [N, C, H, W] or
 * [N, C, D, H, W].
 *
 * A model runs with Vulkan when a GPU is asked for, on the CPU otherwise: eAiDeviceAuto takes the
 * GPU named by AiSessionOptions::gpuUuid when it is a hardware one, else the CPU; eAiDeviceVulkan
 * takes the Vulkan device AiSessionOptions::gpuIndex counts to, software devices such as lavapipe
 * included. Devices are matched to ncnn's own by their Vulkan UUID. A model whose
 * AiSessionOptions::cpuModelPath is set never opens on the CPU here: openSession() throws
 * AiGpuUnavailable instead, and InferenceSession opens that ONNX file with OpenVINO.
 **/
class NcnnBackend
    : public InferenceBackend {
public:
    // Available, running models with Vulkan or on the CPU.
    NcnnBackend();

    // Unavailable for reason, loading nothing.
    explicit NcnnBackend(const std::string& reason);

    ~NcnnBackend() override;

    static bool isModelPath(const std::string& modelPath);

    // The weights file beside the network description modelPath.
    static std::string weightsPath(const std::string& modelPath);

    /**
     * @brief Destroys ncnn's Vulkan instance, which is created on the first GPU request, once
     * every session holding a GPU network is gone; while one is left, ncnn's own exit handler
     * destroys it instead. Sessions opened afterwards run on the CPU.
     **/
    static void releaseGpu();

    /**
     * @brief Makes every input copy of a session on device larger than maxBytes fail to allocate,
     * as ncnn reports an exhausted heap, so that out-of-memory recovery can be tested without
     * exhausting one. 0 removes the limit.
     **/
    static void setInputAllocationLimitForTesting(AiDeviceEnum device, std::size_t maxBytes);

    /**
     * @brief Makes every Vulkan open fail as a device that cannot hold the model does, so that the
     * fallback to the CPU can be tested on any Vulkan device.
     **/
    static void setGpuOpenFailureForTesting(bool fail);

    // The reduced-precision switches a network opened under options is configured with.
    struct Precision {
        bool fp16Packed = false;
        bool fp16Storage = false;
        bool fp16Arithmetic = false;
        bool fp16Uniform = false;
        bool bf16Packed = false;
        bool bf16Storage = false;
    };

    static Precision precisionForTesting(const AiSessionOptions& options);

    /**
     * @brief Whether options name a Vulkan device ncnn models open on: under Auto the hardware
     * device whose UUID is gpuUuid, otherwise the device the explicit choice and gpuIndex name.
     * Creates ncnn's Vulkan instance unless the answer is plain from options alone.
     **/
    static bool runsOnGpu(const AiSessionOptions& options);

    // runsOnGpu() without waiting: nothing while the devices it needs are not listed yet.
    static std::optional<bool> runsOnGpuIfListed(const AiSessionOptions& options);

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

#endif // Engine_Ai_NcnnBackend_h
