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

#ifndef Engine_Nodes_Particles_ParticleForce_h
#define Engine_Nodes_Particles_ParticleForce_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"

#define PLUGINID_NATRON_PARTICLEFORCE "ParticleForce"

#define kParticleForceParamGravity "gravity"
#define kParticleForceParamPixelGravity "pixelGravity"
#define kParticleForceParamForce "force"

NATRON_NAMESPACE_ENTER

/** @brief ParticleForce's own controls; the defaults are the knobs' defaults. */
struct ParticleForceParams {
    // An acceleration: every particle takes mass times it, so all fall alike. In scene units per
    // second squared, for a solver in 3D space.
    std::array<double, 3> gravity = { 0., -9.8, 0. };
    // The same in pixels per second squared, for a solver in 2D space.
    std::array<double, 3> pixelGravity = { 0., -200., 0. };
    // Whether the enclosing solver's Space is 2D, which takes pixelGravity in place of gravity.
    bool planar = false;
    // A force: lighter particles accelerate more under it.
    std::array<double, 3> force = { 0., 0., 0. };
};

/**
 * @brief Adds gravity and a constant force to the particles' force: force += scale * (mass *
 * gravity + force), with pixelGravity as the gravity when planar.
 **/
class ParticleForce
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEFORCE,
        .label = "ParticleForce",
        .description = "Adds gravity and a constant force to the particles inside a particle solver. Gravity is an "
                       "acceleration, so every particle falls alike whatever its mass; Force is a force, so lighter "
                       "particles move more. Particles with a mass of 0 or less take neither.",
        .grouping = PLUGIN_GROUP_3D "/Particles/Forces",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-force.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleForce(node);
    }

    explicit ParticleForce(NodePtr node);
    virtual ~ParticleForce();

    /** @brief Adds the force; false with @p error set as particleForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleForceParams& params,
                      ParticleForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleForceParams& params,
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
    ParticleForceParams readParams(double time,
                                   ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _gravity;
    KnobDoubleWPtr _pixelGravity;
    KnobDoubleWPtr _force;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleForce_h
