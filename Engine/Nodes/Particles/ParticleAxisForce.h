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

#ifndef Engine_Nodes_Particles_ParticleAxisForce_h
#define Engine_Nodes_Particles_ParticleAxisForce_h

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

#define PLUGINID_NATRON_PARTICLEAXISFORCE "ParticleAxisForce"

#define kParticleAxisForceParamCenter "center"
#define kParticleAxisForceParamPixelCenter "pixelCenter"
#define kParticleAxisForceParamAxis "axis"
#define kParticleAxisForceParamPixelAxis "pixelAxis"
#define kParticleAxisForceParamRadius "radius"
#define kParticleAxisForceParamPixelRadius "pixelRadius"
#define kParticleAxisForceParamFalloff "falloff"
#define kParticleAxisForceParamPixelFalloff "pixelFalloff"
#define kParticleAxisForceParamOrbitSpeed "orbitSpeed"
#define kParticleAxisForceParamPixelOrbitSpeed "pixelOrbitSpeed"
#define kParticleAxisForceParamSuctionSpeed "suctionSpeed"
#define kParticleAxisForceParamPixelSuctionSpeed "pixelSuctionSpeed"
#define kParticleAxisForceParamLiftSpeed "liftSpeed"
#define kParticleAxisForceParamPixelLiftSpeed "pixelLiftSpeed"
#define kParticleAxisForceParamAirResistance "airResistance"

NATRON_NAMESPACE_ENTER

/** @brief ParticleAxisForce's own controls; the defaults are the knobs' defaults. */
struct ParticleAxisForceParams {
    // A point on the axis.
    std::array<double, 3> center = { 0., 0., 0. };
    // The same in pixels, for a solver in 2D space.
    std::array<double, 3> pixelCenter = { 0., 0., 0. };
    // The axis's direction; any length but 0.
    std::array<double, 3> axis = { 0., 1., 0. };
    // The same for a solver in 2D space; along z the orbit turns in the image plane.
    std::array<double, 3> pixelAxis = { 0., 0., 1. };
    // Distance from the axis inside which the field is at full strength, in scene units, for a
    // solver in 3D space.
    double radius = 1.;
    // The same in pixels, for a solver in 2D space.
    double pixelRadius = 100.;
    // Whether the enclosing solver's Space is 2D, which takes the pixel controls in place of those in scene units.
    bool planar = false;
    // Width beyond radius over which the field fades to nothing; 0 for a hard edge.
    double falloff = 1.;
    // The same in pixels, for a solver in 2D space.
    double pixelFalloff = 100.;
    // Units per second around the axis, counterclockwise looking down it from its tip.
    double orbitSpeed = 1.;
    // The same in pixels per second, for a solver in 2D space.
    double pixelOrbitSpeed = 100.;
    // Units per second toward the axis.
    double suctionSpeed = 0.;
    // The same in pixels per second, for a solver in 2D space.
    double pixelSuctionSpeed = 0.;
    // Units per second along the axis.
    double liftSpeed = 0.;
    // The same in pixels per second, for a solver in 2D space.
    double pixelLiftSpeed = 0.;
    // How strongly the particles are pulled to the field's velocity.
    double airResistance = 1.;
};

/**
 * @brief A swirl about an axis, as a wind whose velocity is orbitSpeed around the axis,
 * suctionSpeed toward it and liftSpeed along it, with w the fade by distance from the axis (1
 * within radius, 0 beyond radius + falloff): force += w * scale * airResistance * (wind(P) - v).
 * Particles beyond radius + falloff take no force. When planar the pixel controls stand in for
 * the ones in scene units.
 **/
class ParticleAxisForce
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEAXISFORCE,
        .label = "ParticleAxisForce",
        .description = "Swirls the particles about an axis inside a particle solver, as a vortex: the air turns "
                       "around the axis, can draw the particles toward it and lift them along it, and fades with "
                       "distance from the axis. Each particle is pulled to the air's velocity where it is, as with "
                       "ParticleWind.",
        .grouping = PLUGIN_GROUP_3D "/Particles/Forces",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-axis-force.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleAxisForce(node);
    }

    explicit ParticleAxisForce(NodePtr node);
    virtual ~ParticleAxisForce();

    /** @brief Adds the swirl's force; false with @p error set for a zero axis or as particleForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleAxisForceParams& params,
                      ParticleForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleAxisForceParams& params,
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
    ParticleAxisForceParams readParams(double time,
                                       ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _center;
    KnobDoubleWPtr _pixelCenter;
    KnobDoubleWPtr _axis;
    KnobDoubleWPtr _pixelAxis;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _pixelRadius;
    KnobDoubleWPtr _falloff;
    KnobDoubleWPtr _pixelFalloff;
    KnobDoubleWPtr _orbitSpeed;
    KnobDoubleWPtr _pixelOrbitSpeed;
    KnobDoubleWPtr _suctionSpeed;
    KnobDoubleWPtr _pixelSuctionSpeed;
    KnobDoubleWPtr _liftSpeed;
    KnobDoubleWPtr _pixelLiftSpeed;
    KnobDoubleWPtr _airResistance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleAxisForce_h
