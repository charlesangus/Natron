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

#ifndef Engine_Nodes_Particles_PopWind_h
#define Engine_Nodes_Particles_PopWind_h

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

#define PLUGINID_NATRON_POPWIND "PopWind"

#define kPopWindParamWind "wind"
#define kPopWindParamAirResistance "airResistance"

NATRON_NAMESPACE_ENTER

/** @brief PopWind's own controls; the defaults are the knobs' defaults. */
struct PopWindParams {
    // The velocity of the air, in units per second.
    std::array<double, 3> wind = { 1., 0., 0. };
    // How strongly the particles are pulled to the wind's velocity.
    double airResistance = 1.;
};

/**
 * @brief Pulls the particles' velocity toward a wind velocity: force += scale * airResistance *
 * (wind - v). A particle left in the wind long enough moves with it.
 **/
class PopWind
    : public PopForceNode,
      public PopGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_POPWIND,
        .label = "PopWind",
        .description = "Blows the particles along with a wind inside a particle solver. Each particle takes a force "
                       "of Air Resistance times the difference between the wind's velocity and its own, so it "
                       "speeds up or slows down until it moves with the wind; heavier particles take longer.",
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
        return new PopWind(node);
    }

    explicit PopWind(NodePtr node);
    virtual ~PopWind();

    /** @brief Adds the wind's force; false with @p error set as popForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const PopForceCommonParams& common,
                      const PopWindParams& params,
                      PopForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as PopGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const PopForceCommonParams& common,
                                           const PopWindParams& params,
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
    PopWindParams readParams(double time,
                             ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _wind;
    KnobDoubleWPtr _airResistance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_PopWind_h
