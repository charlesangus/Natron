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

#ifndef Engine_Nodes_Geometry_GeoKernelCook_h
#define Engine_Nodes_Geometry_GeoKernelCook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The cook of a geometry kernel program, for a node that owns one: the compile cache, the
 * run options and the run, free of the node's knobs. The node hands in the source text, the run-over
 * class, the group and the parameters, and reports the outcome itself. Thread-safe.
 **/
class GeoKernelCook {
public:
    /** @brief A compiled program with the GPU plan and rejection memo that belong to it. */
    struct Compiled {
        std::shared_ptr<const KernelProgram> program;
        KernelCompileError error;
        KernelGpuPlan gpuPlan;
        // The GPU compiler's rejection of gpuPlan.source, met by an earlier cook: later cooks go
        // straight to the CPU with it.
        mutable std::mutex gpuRejectionLock;
        mutable std::string gpuRejection;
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
        // Why a run went to the CPU, empty when it did not need to or ran on the GPU.
        std::string fallback;
        // Set when status is eOk.
        GeoDetailConstPtr detail;
    };

    /** @brief What a cook needs from its node. */
    struct RunContext {
        // The render's abort info, if any: polled from pool threads.
        AbortableRenderInfoPtr render;
        // The node's own abort check, called only from the thread that calls run().
        std::function<bool()> nodeAborted;
    };

    GeoKernelCook();

    /**
     * @brief The compiled program for (source, runOver, parameters), reused while all three keep
     * their key. A non-null holder checks that every parameter source reads exists or can be a user
     * parameter of holder (geoWrangleCheckParameterNames).
     **/
    std::shared_ptr<const Compiled> compile(const KnobHolder* holder,
                                            const std::string& source,
                                            GeoAttribClassEnum runOver,
                                            const GeoKernelParameters& parameters) const;

    /** @brief "line L, column C: message" for a compile error. */
    static std::string compileErrorText(const KernelCompileError& error);

    /**
     * @brief Fills options as a cook of effect at time sees it: frame, time, timeInc from the
     * solver substep open on the calling thread (loop.dt) and group (empty for Detail). aborted
     * is left to run(); options.parameters points at parameters, which must outlive the run.
     **/
    static void fillRunOptions(const EffectInstance& effect,
                               double time,
                               GeoAttribClassEnum runOver,
                               const std::string& group,
                               const GeoKernelParameters& parameters,
                               GeoKernelRunOptions* options);

    /**
     * @brief Runs compiled over inputs (the first is the primary geometry, never null), on the GPU
     * when placement and the rejection memo allow. Sets options.aborted: a run stops on
     * noteEdit(), on the render's abort and on nodeAborted from the calling thread.
     **/
    Outcome run(const Compiled& compiled,
                GeoAttribClassEnum runOver,
                std::span<const GeoDetail* const> inputs,
                GeoKernelRunOptions& options,
                const RunContext& context) const;

    /** @brief Stops a run started before it, even when the render carries no abort information. */
    void noteEdit()
    {
        _editGeneration.fetch_add(1, std::memory_order_relaxed);
    }

private:
    mutable std::mutex _compiledLock;
    mutable std::string _compiledKey;
    mutable std::shared_ptr<const Compiled> _compiled;

    std::atomic<std::uint64_t> _editGeneration { 0 };
};

/** @brief What a cook of a geometry kernel runs: the program and the options it runs with. */
struct GeoKernelSetup {
    GeoKernelSetup() = default;
    GeoKernelSetup(const GeoKernelSetup&) = delete;
    GeoKernelSetup& operator=(const GeoKernelSetup&) = delete;

    // A blank kernel passes its input through.
    bool blank = true;
    GeoAttribClassEnum runOver = eGeoAttribClassPoint;
    // Null when the kernel does not compile; compileError then says why.
    std::shared_ptr<const KernelProgram> program;
    std::string compileError;
    GeoKernelParameters parameters;
    // Every option but aborted; options.parameters points at parameters.
    GeoKernelRunOptions options;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoKernelCook_h
