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

#ifndef Engine_Nodes_Particles_PopAttract_h
#define Engine_Nodes_Particles_PopAttract_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Particles/PopForceCommon.h"

#define PLUGINID_NATRON_POPATTRACT "PopAttract"

#define kPopAttractParamMode "mode"
#define kPopAttractParamGoal "goal"
#define kPopAttractParamMatch "match"
#define kPopAttractParamStrength "strength"
#define kPopAttractParamDamping "damping"

NATRON_NAMESPACE_ENTER

enum PopAttractModeEnum {
    // Every particle is pulled to one goal position.
    ePopAttractModeGoal = 0,
    // Each particle is pulled to a point of the Targets input.
    ePopAttractModeTargets,
};

enum PopAttractMatchEnum {
    // The target whose id is the particle's id.
    ePopAttractMatchId = 0,
    // The target point nearest the particle.
    ePopAttractMatchNearest,
};

/** @brief PopAttract's own controls; the defaults are the knobs' defaults. */
struct PopAttractParams {
    PopAttractModeEnum mode = ePopAttractModeGoal;
    std::array<double, 3> goal = { 0., 0., 0. };
    PopAttractMatchEnum match = ePopAttractMatchId;
    // Force per unit of distance to the target.
    double strength = 4.;
    // Force per unit of velocity, against the motion; 2 * sqrt(strength * mass) settles fastest
    // without overshooting.
    double damping = 4.;
};

/**
 * @brief Pulls each particle to a target with a damped spring: force += scale * (strength *
 * (target - P) - damping * v). The target is the goal position, or the Targets point matched by
 * id or as the nearest.
 **/
class PopAttract
    : public PopForceNode,
      public PopGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Targets", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_POPATTRACT,
        .label = "PopAttract",
        .description = "Pulls the particles to targets with a damped spring inside a particle solver. The target is a "
                       "goal position, or a point of the Targets input matched to each particle by id or as the "
                       "nearest. Strength pulls the particles in and Damping stops them overshooting.",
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
        return new PopAttract(node);
    }

    explicit PopAttract(NodePtr node);
    virtual ~PopAttract();

    /**
     * @brief Adds the springs' force. In Targets mode @p targets holds the target points; null or
     * without points, nothing changes and result->info says why. A particle matched to no target
     * takes no force. False with @p error set as popForceApply() fails or an id is not numeric.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const PopForceCommonParams& common,
                      const PopAttractParams& params,
                      const GeoDetail* targets,
                      PopForceResult* result,
                      std::string* error);

    /**
     * @brief apply() on the particles resident on the device, as PopGpuForm::recordGpuForm()
     * records it, with the same @p targets, except that no info is shown without target points.
     **/
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const PopForceCommonParams& common,
                                           const PopAttractParams& params,
                                           const GeoDetail* targets,
                                           std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool gpuReadsSideInputs(double time,
                                    ViewSpec view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    PopAttractParams readParams(double time,
                                ViewSpec view) const WARN_UNUSED_RETURN;

    void updateVisibility();

    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _goal;
    KnobChoiceWPtr _match;
    KnobDoubleWPtr _strength;
    KnobDoubleWPtr _damping;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopAttract_h
