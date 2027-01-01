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

#ifndef Engine_Nodes_Network_CurveNet_CurveKernelCook_h
#define Engine_Nodes_Network_CurveNet_CurveKernelCook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The cook of curve kernel programs for a node that owns them: the compile cache, the
 * parameter reads and the run over the scoped curves of an input. Runs are on the CPU only.
 * Thread-safe.
 **/
class CurveKernelCook {
public:
    struct Compiled {
        // Null when the source does not compile; error then says why.
        std::shared_ptr<const KernelProgram> program;
        KernelCompileError error;
    };

    /** @brief The program a curve of input 0 runs, by its index there; null leaves it as it is. */
    typedef std::function<const KernelProgram*(std::size_t curve)> ProgramOf;

    CurveKernelCook();

    /**
     * @brief The compiled program for source against the names and kinds of parameters, reused
     * while both keep their key. A non-null holder makes it an error, at the name, for source
     * to read a parameter that parameters lack and that cannot be a user parameter of holder.
     **/
    std::shared_ptr<const Compiled> compile(const KnobHolder* holder,
                                            const std::string& source,
                                            const CurveKernelParameters& parameters) const;

    /** @brief "line L, column C: message" for a compile error. */
    static std::string compileErrorText(const KernelCompileError& error);

    /**
     * @brief Fills parameter->perSample with knob read over the samples of each curve of input
     * whose name scope matches, as CurveNetNode::sampleKnob() reads it. Component c reads
     * dimension c, or dimension 0 for a knob of one dimension; components past the knob's
     * dimensions keep their constant values. False when cancelled, or with *error set.
     **/
    static bool sampleKnob(const CurveNetCookContext& context,
                           const CurveNetSampleSetConstPtr& input,
                           const std::string& scope,
                           const KnobIPtr& knob,
                           CurveKernelParameter* parameter,
                           std::string* error);

    /**
     * @brief The user knobs of holder, the parameters the ch functions may read. Main thread: the
     * list grows as parameters are added, so a cook reads the list taken here.
     **/
    static std::vector<KnobIPtr> userKnobsOf(const KnobHolder& holder);

    /**
     * @brief The parameters knobs hold, by name, with their kinds and component counts but no
     * values: enough to compile against. Any thread.
     **/
    static CurveKernelParameters parameterKinds(const std::vector<KnobIPtr>& knobs);

    /**
     * @brief The parameters knobs hold, as the ch functions read them: numbers (floats, integers,
     * choices and switches) over the samples of each scoped curve of input, strings and ramps as
     * they are. False when cancelled, or with *error set.
     **/
    static bool readUserParameters(const std::vector<KnobIPtr>& knobs,
                                   const CurveNetCookContext& context,
                                   const CurveNetSampleSetConstPtr& input,
                                   const std::string& scope,
                                   CurveKernelParameters* parameters,
                                   std::string* error);

    /**
     * @brief Cooks the curves of input into *out (an empty set), in input order. Each curve whose
     * name scope matches and that programOf gives a program starts as the input curve with the
     * operator Curve page applied (CurveNetOperator::applyCurvePage()) and is then run by its
     * program; every other curve is copied as it is. Input 1 of the kernels is second, which may
     * be null. A null input gives an empty set. False when cancelled, or with *error set.
     **/
    static bool cook(const CurveNetCookContext& context,
                     const CurveNetSampleSetConstPtr& input,
                     const CurveNetSampleSetConstPtr& second,
                     const std::string& scope,
                     const ProgramOf& programOf,
                     const CurveKernelParameters& parameters,
                     CurveNetSampleSet* out,
                     std::string* error);

private:
    mutable std::mutex _compiledLock;
    mutable std::map<std::string, std::shared_ptr<const Compiled>> _compiled;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveKernelCook_h
