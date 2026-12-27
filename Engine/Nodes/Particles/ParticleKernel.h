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

#ifndef Engine_Nodes_Particles_ParticleKernel_h
#define Engine_Nodes_Particles_ParticleKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/Nodes/Particles/ParticleKernelGpuForm.h"

#define PLUGINID_NATRON_PARTICLEKERNEL "ParticleKernel"

#define kParticleKernelDefaultSnippet "v@force += {0, -9.8, 0};"

NATRON_NAMESPACE_ENTER

inline constexpr std::string_view kParticleKernelSearchAliases[] = { "particlewrangle", "wrangle" };

/**
 * @brief A GeoKernel for the body of a particle solver: it always runs over points, has the
 * Second input, and starts with a snippet adding gravity to force. Everything else, @TimeInc
 * included, is GeoKernel's.
 **/
class ParticleKernel
    : public GeoKernel,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false },
        InputSpec { .label = "Second", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEKERNEL,
        .label = "ParticleKernel",
        .description = "Runs a snippet of the geometry kernel language over every particle inside a particle "
                       "loop, to add to force, edit v or any other attribute, or set dead to remove a particle. "
                       "@TimeInc is the substep's length in seconds. Second reads a second geometry. The ch "
                       "functions read the node's user parameters; Create Parameters adds the ones the snippet "
                       "names.",
        .grouping = PLUGIN_GROUP_PARTICLES,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-kernel.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoKernelParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
        .searchAliases = kParticleKernelSearchAliases,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleKernel(node);
    }

    explicit ParticleKernel(NodePtr node);
    virtual ~ParticleKernel();

    /** @brief Holds every GPU compile of a snippet back by @p milliseconds before it starts. For tests. */
    static void delayGpuCompileForTests(int milliseconds);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string defaultSnippet() const OVERRIDE FINAL;

    virtual std::string kernelContextId() const OVERRIDE FINAL;
    virtual bool runsOverPointsOnly() const OVERRIDE FINAL;

    virtual void gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const OVERRIDE FINAL;
    virtual bool gpuReadsSideInputs(double time,
                                    ViewSpec view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum gpuFormReady(double time,
                                               ViewSpec view,
                                               const std::function<bool()>& aborted,
                                               std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    ParticleKernelGpuForm _gpuForm;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleKernel_h
