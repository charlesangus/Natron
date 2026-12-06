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

#ifndef Engine_Nodes_Particles_ParticleWind_h
#define Engine_Nodes_Particles_ParticleWind_h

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

#define PLUGINID_NATRON_PARTICLEWIND "ParticleWind"

#define kParticleWindParamWind "wind"
#define kParticleWindParamPixelWind "pixelWind"
#define kParticleWindParamAirResistance "airResistance"

NATRON_NAMESPACE_ENTER

/** @brief ParticleWind's own controls; the defaults are the knobs' defaults. */
struct ParticleWindParams {
    // The velocity of the air, in scene units per second, for a solver in 3D space.
    std::array<double, 3> wind = { 1., 0., 0. };
    // The same in pixels per second, for a solver in 2D space.
    std::array<double, 3> pixelWind = { 100., 0., 0. };
    // Whether the enclosing solver's Space is 2D, which takes pixelWind in place of wind.
    bool planar = false;
    // How strongly the particles are pulled to the wind's velocity.
    double airResistance = 1.;
};

/**
 * @brief Pulls the particles' velocity toward a wind velocity: force += scale * airResistance *
 * (wind - v). A particle left in the wind long enough moves with it.
 **/
class ParticleWind
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEWIND,
        .label = "ParticleWind",
        .description = "Blows the particles along with a wind inside a particle solver. Each particle takes a force "
                       "of Air Resistance times the difference between the wind's velocity and its own, so it "
                       "speeds up or slows down until it moves with the wind; heavier particles take longer.",
        .grouping = PLUGIN_GROUP_3D "/Particles/Forces",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-wind.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleWind(node);
    }

    explicit ParticleWind(NodePtr node);
    virtual ~ParticleWind();

    /** @brief Adds the wind's force; false with @p error set as particleForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleWindParams& params,
                      ParticleForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleWindParams& params,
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
    ParticleWindParams readParams(double time,
                                  ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _wind;
    KnobDoubleWPtr _pixelWind;
    KnobDoubleWPtr _airResistance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleWind_h
