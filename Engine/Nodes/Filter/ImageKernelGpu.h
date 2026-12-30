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

#ifndef Engine_Nodes_Filter_ImageKernelGpu_h
#define Engine_Nodes_Filter_ImageKernelGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Global/EdgeMode.h"
#include "Global/Enums.h"

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Filter/ImageKernelCook.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/ImageKernelBinding.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A compiled image program lowered to a compute shader that computes one output plane, a
 * thread per pixel. It does not depend on the size, scale or placement of any image.
 **/
struct ImageKernelGpuPlan {
    /** @brief A layer of an input the shader reads. */
    struct View {
        int input = 0;
        // Its place in the input's ImageKernelLayout.
        std::size_t index = 0;
        ImageLayerDesc layer;
    };

    // Empty when the plane can be computed on the GPU.
    std::string cpuOnlyReason;
    // The builtin, function or variable that keeps the program on the CPU, when one does.
    std::string cpuOnlyName;
    std::shared_ptr<const ImageKernelCook::Compiled> compiled;
    // The program the shader runs: compiled's, or an empty one for a plane it does not write.
    std::shared_ptr<const KernelProgram> program;
    ImageLayerDesc target;
    std::vector<View> views;
    KernelGpuPlan kernel;
    bool loops = false;

    bool runsOnGpu() const
    {
        return cpuOnlyReason.empty();
    }
};

/**
 * @brief The layers of input the GPU render of plane reads: for input 0 the one holding plane, if
 * any, comes first. Empty when it does not read the input.
 **/
std::vector<ImageLayerDesc> imageKernelGpuLayers(const ImageKernelCook::Compiled& compiled,
                                                 int input,
                                                 const ImageLayerDesc& plane) WARN_UNUSED_RETURN;

/** @brief Whether backward jumps, and so a cost no instruction count bounds, occur in program. */
bool imageKernelLoops(const KernelProgram& program) WARN_UNUSED_RETURN;

/**
 * @brief The plans of one node's program, one per plane, kept while the program stays the same.
 * Thread-safe.
 **/
class ImageKernelGpuPlans {
public:
    /**
     * @brief The plan computing target, the colour storage plane or a layer as the program writes
     * it. compiled must have a program.
     **/
    std::shared_ptr<const ImageKernelGpuPlan> plan(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                                                   const ImageLayerDesc& target) const;

private:
    mutable std::mutex _lock;
    mutable std::vector<std::shared_ptr<const ImageKernelGpuPlan>> _plans;
};

/** @brief The shader source the GPU compiles for plan: plan.kernel.source unless a test replaced it. */
std::string imageKernelGpuSource(const ImageKernelGpuPlan& plan) WARN_UNUSED_RETURN;

/**
 * @brief Has imageKernelGpuSource() answer replace(plan.kernel.source) until called with an empty
 * function, so that a test can hand the driver a shader it rejects.
 **/
void setImageKernelGpuSourceForTests(std::function<std::string(const std::string&)> replace);

/** @brief What a recorded run reads beside its plan. */
struct ImageKernelGpuInputs {
    // One per ImageKernelGpuPlan::views; one without a buffer reads zero.
    std::vector<GpuImageView> views;
    // One per input of the program.
    std::vector<EdgeMode> edgeModes;
};

/**
 * @brief Records plan over options.window of destination, which holds plan's target there and
 * nothing the run reads, followed by a compute barrier. When the program loops, args rejects the
 * result of a pixel that ran past the jump budget, and calls onOverrun, when given, as
 * GpuRenderArgs::rejectResultIfSet() describes its callback.
 **/
StatusEnum recordImageKernelGpu(const ImageKernelGpuPlan& plan,
                                const GpuRenderArgs& args,
                                const ImageKernelRunOptions& options,
                                const ImageKernelGpuInputs& inputs,
                                const GpuImageView& destination,
                                std::function<void()> onOverrun = std::function<void()>()) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ImageKernelGpu_h
