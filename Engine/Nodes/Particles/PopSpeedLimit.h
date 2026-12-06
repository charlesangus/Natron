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

#ifndef Engine_Nodes_Particles_PopSpeedLimit_h
#define Engine_Nodes_Particles_PopSpeedLimit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Particles/PopForceCommon.h"

#define PLUGINID_NATRON_POPSPEEDLIMIT "PopSpeedLimit"

#define kPopSpeedLimitParamMinimumSpeed "minimumSpeed"
#define kPopSpeedLimitParamMaximumSpeed "maximumSpeed"

NATRON_NAMESPACE_ENTER

/** @brief PopSpeedLimit's own controls; the defaults are the knobs' defaults. */
struct PopSpeedLimitParams {
    // Units per second; 0 for no minimum.
    double minimumSpeed = 0.;
    // Units per second.
    double maximumSpeed = 10.;
};

/**
 * @brief Clamps the length of every particle's v between minimumSpeed and maximumSpeed, keeping
 * its direction, then blends with the unclamped v by the scale attribute clamped to [0, 1]:
 * v' = mix(v, clamped(v), clamp(scale, 0, 1)), so 0 leaves a particle alone. In the body of a solver it acts before the substep's
 * integration, so the clamped v is the one that moves the particle.
 **/
class PopSpeedLimit
    : public PopForceNode,
      public PopGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_POPSPEEDLIMIT,
        .label = "PopSpeedLimit",
        .description = "Keeps the particles' speed between a minimum and a maximum inside a particle solver. It "
                       "changes the length of each particle's velocity, not its direction, before the solver moves "
                       "the particle, so the forces of the substep still act after it. A particle at rest stays at "
                       "rest whatever the minimum.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kPopForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PopSpeedLimit(node);
    }

    explicit PopSpeedLimit(NodePtr node);
    virtual ~PopSpeedLimit();

    /** @brief Clamps the speeds; false with @p error set as popForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const PopForceCommonParams& common,
                      const PopSpeedLimitParams& params,
                      PopForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as PopGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const PopForceCommonParams& common,
                                           const PopSpeedLimitParams& params,
                                           std::string* error);

    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    PopSpeedLimitParams readParams(double time,
                                   ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _minimumSpeed;
    KnobDoubleWPtr _maximumSpeed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopSpeedLimit_h
