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

#ifndef Engine_Nodes_Particles_ParticleInteract_h
#define Engine_Nodes_Particles_ParticleInteract_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"

#define PLUGINID_NATRON_PARTICLEINTERACT "ParticleInteract"

#define kParticleInteractParamRadius "radius"
#define kParticleInteractParamSeparation "separation"
#define kParticleInteractParamAttraction "attraction"
#define kParticleInteractParamAttractionRadius "attractionRadius"
#define kParticleInteractParamUsePscale "usePscale"

NATRON_NAMESPACE_ENTER

/** @brief ParticleInteract's own controls; the defaults are the knobs' defaults. */
struct ParticleInteractParams {
    // The distance under which two particles push apart; 2 is where two particles touch when
    // pscale is each one's radius.
    double radius = 2.;
    // The push between two particles at the same place; it falls linearly to 0 at radius.
    double separation = 10.;
    // The peak pull between two particles in the band from radius to attractionRadius; 0 for none.
    double attraction = 0.;
    // The outer edge of the attraction band.
    double attractionRadius = 4.;
    // Whether both distances are multiplied by the mean pscale of the pair.
    bool usePscale = true;
};

/**
 * @brief Pushes particles closer than a radius apart, and optionally pulls those in a band past
 * it together. Each pair of selected particles with a mass above 0 exerts equal and opposite
 * forces on each other, so the forces sum to zero. Neighbours come from a GeoHashGrid with cells
 * as wide as the widest interaction; each particle sums its own neighbours in a fixed order, so
 * the result does not depend on the number of threads. The GPU form builds the same grid on the
 * device and sums in the same order, in float rather than double.
 *
 * For two particles at distance d, with s the mean pscale of the pair (1 without pscale or with
 * usePscale off), w the mean of their Scale Attribute values, r = radius * s and
 * R = attractionRadius * s, each takes along the direction away from the other:
 *     w * separation * (1 - d / r)                 for d < r,
 *     -w * attraction * (1 - |2 (d - r) / (R - r) - 1|)  for r <= d < R.
 **/
class ParticleInteract
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLEINTERACT,
        .label = "ParticleInteract",
        .description = "Makes the particles inside a particle solver push each other apart when they come closer "
                       "than Radius, and with Attraction above 0 pull together those a little farther apart. "
                       "Every push and pull is equal and opposite between the two particles, so the particles' "
                       "total momentum is kept.",
        .grouping = PLUGIN_GROUP_3D "/Particles",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-interact.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleInteract(node);
    }

    explicit ParticleInteract(NodePtr node);
    virtual ~ParticleInteract();

    /** @brief True to stop; called from any thread while the forces are gathered. */
    typedef std::function<bool()> AbortFunc;

    /**
     * @brief Adds the interaction forces. Only the selected particles with a mass above 0, a
     * finite position and a pscale of 0 or more interact, with each other. False with @p error
     * set as particleForceApply() fails, for a pscale that is not numeric, and for a non-finite
     * Radius or Attraction Radius. False with @p error untouched when @p aborted returns true
     * during the gather: no force has been written then, though v and force may have been added.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleInteractParams& params,
                      ParticleForceResult* result,
                      std::string* error,
                      const AbortFunc& aborted = AbortFunc());

    /**
     * @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm()
     * records it, with the particles of every chunk interacting. Fails where apply() fails, and
     * when the grid's buffers exceed the device's storage buffer range. A cell width that
     * overflows float leaves the forces alone where apply() fails.
     **/
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleInteractParams& params,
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
    ParticleInteractParams readParams(double time,
                                      ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _separation;
    KnobDoubleWPtr _attraction;
    KnobDoubleWPtr _attractionRadius;
    KnobBoolWPtr _usePscale;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleInteract_h
