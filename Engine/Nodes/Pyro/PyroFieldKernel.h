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

#ifndef Engine_Nodes_Pyro_PyroFieldKernel_h
#define Engine_Nodes_Pyro_PyroFieldKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define PLUGINID_NATRON_PYROFIELDKERNEL "PyroFieldKernel"

#define kPyroFieldKernelParamGroup "group"
#define kPyroFieldKernelParamSnippet "snippet"
#define kPyroFieldKernelParamWritableFields "writableFields"
#define kPyroFieldKernelParamCreateParameters "createParameters"

NATRON_NAMESPACE_ENTER

struct PyroFieldKernelLayout;
struct PyroFieldKernelGpuCompile;
struct PyroFieldKernelGpuForm;

inline constexpr int kPyroFieldKernelSideInput = 1;

inline constexpr InputSpec kPyroFieldKernelInputs[] = {
    InputSpec { .label = "Input", .kind = eDataKindNetwork, .optional = true },
    InputSpec { .label = "Side Input", .kind = eDataKindGeometry, .optional = true },
};

inline constexpr std::string_view kPyroFieldKernelSearchAliases[] = { "pyrofieldwrangle", "wrangle" };

constexpr NodeSpec
pyroFieldKernelSpec()
{
    NodeSpec spec = PyroMicrosolverNode::makeSpec(PLUGINID_NATRON_PYROFIELDKERNEL, "PyroFieldKernel",
                                                  "Runs a geometry kernel language snippet once per active voxel each substep, "
                                                  "reading and writing the simulation's fields by name. Chain it on the Forces "
                                                  "input of a PyroSolver.");
    spec.inputs = kPyroFieldKernelInputs;
    spec.icon = NATRON_IMAGES_PATH "NativeNodes/PyroFieldKernel.png";
    spec.searchAliases = kPyroFieldKernelSearchAliases;

    return spec;
}

class PyroFieldKernel
    : public PyroMicrosolverNode {
public:
    static constexpr NodeSpec kNodeSpec = pyroFieldKernelSpec();

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroFieldKernel(node);
    }

    explicit PyroFieldKernel(NodePtr node);

    virtual ~PyroFieldKernel();

    /**
     * @brief Null for a blank snippet. Throws std::runtime_error with the line and column of a
     * snippet that does not compile against the fields of inputs.field, after posting it on the node.
     **/
    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<int> sideInputs() const OVERRIDE FINAL;

    /** @brief As geoKernelCreateParameters() for the node's snippet. Main thread only. */
    std::vector<std::string> createParameters();

private:
    struct Compiled {
        std::shared_ptr<const KernelProgram> program;
        // The program's GPU plan and the state of its background compile.
        std::shared_ptr<PyroFieldKernelGpuForm> gpu;
        KernelCompileError error;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    std::shared_ptr<const Compiled> compile(const std::string& snippet,
                                            const PyroFieldKernelLayout& layout,
                                            const GeoKernelParameters& parameters) const;
    // The GPU compile state of source, made on first use. Under _compiledLock.
    std::shared_ptr<PyroFieldKernelGpuCompile> gpuCompileOf(const std::string& source) const;
    std::uint64_t errorGeneration() const WARN_UNUSED_RETURN;
    // Post or, for an empty message, take back the compile error of a makeStep() that read its
    // knobs at generation; one read before an edit since is stale and leaves the message alone.
    void postError(const std::string& message,
                   std::uint64_t generation) const;
    void retireError();

    KnobStringWPtr _group;
    KnobStringWPtr _snippet;
    KnobStringWPtr _writableFields;
    KnobButtonWPtr _createParameters;

    // One entry per layout key, least recently used first: the layout changes as fields become resident.
    mutable std::mutex _compiledLock;
    mutable std::vector<std::pair<std::string, std::shared_ptr<const Compiled>>> _compiled;
    // By GPU source, least recently used first.
    mutable std::vector<std::pair<std::string, std::shared_ptr<PyroFieldKernelGpuCompile>>> _gpuCompiles;

    // The compile error makeStep() last posted, so that a good compile clears only that text.
    mutable std::mutex _errorMutex;
    mutable std::string _error;
    std::uint64_t _errorGeneration = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroFieldKernel_h
