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

#ifndef Engine_Nodes_Filter_ImageKernelCook_h
#define Engine_Nodes_Filter_ImageKernelCook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Image/ImageKernelBinding.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The cook of an image kernel program, for a node that owns one: the compile cache, what
 * the program reads and writes, the run options and the run, free of the node's knobs. The node
 * hands in the source text, the layers of its inputs and the parameters, and reports the outcome
 * itself. Thread-safe.
 **/
class ImageKernelCook {
public:
    /** @brief What a program uses of one input. */
    struct InputUse {
        // The layers, as the input's layout has them, that an attribute or sample() reads.
        std::list<ImageLayerDesc> layers;
        // Whether sample() reads the input, and the filters its calls name.
        bool sampled = false;
        std::vector<Resampler::FilterEnum> filters;
    };

    /** @brief A compiled program with what a node plans from it. */
    struct Compiled {
        // Null when the source does not compile; error then says why.
        std::shared_ptr<const KernelProgram> program;
        KernelCompileError error;
        std::vector<ImageKernelLayout> layouts;
        // One per layout.
        std::vector<InputUse> inputs;
        // The layers other than colour the program writes, and the colour channels it writes.
        std::list<ImageLayerDesc> writtenLayers;
        std::bitset<4> writtenColor;
        bool readsTime = false;
        // The GPU compiler's rejection of the program's shader, set by the first render that met
        // it: later renders go straight to the CPU with it. Empty until then.
        mutable std::mutex gpuRejectionLock;
        mutable std::string gpuRejection;

        /**
         * @brief Notes that a loop of the program ran past the GPU's iteration budget in a render of the
         * frame at time and view, whose node state hashes to hash. How many iterations a pixel takes
         * depends on the pixel, the knob values and the frame, so this never rules the GPU out for the
         * program: loopOverran() answers true for that frame and state only, and a frame rendered
         * again as it was then goes straight to the CPU rather than to the GPU and back. Any edit
         * changes the hash and so starts afresh. The last kMaxLoopOverruns frames are remembered.
         * Thread-safe.
         **/
        void noteLoopOverrun(std::uint64_t hash,
                             double time,
                             ViewIdx view) const;

        /** @brief Whether noteLoopOverrun() was called for this frame and state, and not forgotten since. */
        bool loopOverran(std::uint64_t hash,
                         double time,
                         ViewIdx view) const WARN_UNUSED_RETURN;

        static const std::size_t kMaxLoopOverruns = 32;

        struct LoopOverrun {
            std::uint64_t hash;
            double time;
            int view;
        };

        // Oldest first; guarded by gpuRejectionLock.
        mutable std::vector<LoopOverrun> loopOverruns;

        /** @brief Whether the program writes any channel of plane, an output plane of the node. */
        bool writes(const ImageLayerDesc& plane) const;
    };

    enum class Status {
        eOk,
        eAborted,
        eFailed,
    };

    struct Outcome {
        Status status = Status::eFailed;
        // The run's error when status is eFailed.
        std::string error;
    };

    /** @brief How a run learns that its render is no longer wanted. */
    struct RunContext {
        // The render's abort info, if any: polled from pool threads.
        AbortableRenderInfoPtr render;
        // The node's own abort check, called only from the thread that calls run().
        std::function<bool()> nodeAborted;
    };

    ImageKernelCook();

    /**
     * @brief The compiled program for (source, layouts, parameters), reused while all three keep
     * their key. A non-null holder checks that every parameter source reads exists or can be a user
     * parameter of holder (geoWrangleCheckParameterNames).
     **/
    std::shared_ptr<const Compiled> compile(const KnobHolder* holder,
                                            const std::string& source,
                                            const std::vector<ImageKernelLayout>& layouts,
                                            const GeoKernelParameters& parameters) const;

    /** @brief "line L, column C: message" for a compile error. */
    static std::string compileErrorText(const KernelCompileError& error);

    /**
     * @brief How many pixels at the render scale (scale is below 1 for a proxy) around a window
     * the program may read of input, 0 when sampleRadius is 0 or it samples nothing of it.
     **/
    static double windowGrowth(const Compiled& compiled,
                               int input,
                               double sampleRadius,
                               const Resampler::FilterSpec& filter,
                               double scale);

    /**
     * @brief Fills frame, time, resolution and parameters of options as a render of effect at time
     * and view sees them. options.parameters points at parameters, which must outlive the run.
     **/
    static void fillRunOptions(const EffectInstance& effect,
                               double time,
                               ViewIdx view,
                               const GeoKernelParameters& parameters,
                               ImageKernelRunOptions* options);

    /**
     * @brief Runs compiled, which must have a program, over options.window. sources goes with
     * compiled.layouts. Sets options.aborted from context.
     **/
    Outcome run(const Compiled& compiled,
                std::span<const ImageKernelSource> sources,
                std::span<const ImageKernelTarget> targets,
                ImageKernelRunOptions& options,
                const RunContext& context) const;

private:
    mutable std::mutex _compiledLock;
    mutable std::string _compiledKey;
    mutable std::shared_ptr<const Compiled> _compiled;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ImageKernelCook_h
