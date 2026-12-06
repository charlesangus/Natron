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

#ifndef Engine_Nodes_Particles_ParticleCurlNoise_h
#define Engine_Nodes_Particles_ParticleCurlNoise_h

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

#define PLUGINID_NATRON_PARTICLECURLNOISE "ParticleCurlNoise"

#define kParticleCurlNoiseParamMode "mode"
#define kParticleCurlNoiseParamAmplitude "amplitude"
#define kParticleCurlNoiseParamPixelAmplitude "pixelAmplitude"
#define kParticleCurlNoiseParamBlend "blend"
#define kParticleCurlNoiseParamFrequency "frequency"
#define kParticleCurlNoiseParamPixelFrequency "pixelFrequency"
#define kParticleCurlNoiseParamOffset "offset"
#define kParticleCurlNoiseParamAnimationSpeed "animationSpeed"
#define kParticleCurlNoiseParamOctaves "octaves"
#define kParticleCurlNoiseParamLacunarity "lacunarity"
#define kParticleCurlNoiseParamRoughness "roughness"
#define kParticleCurlNoiseParamSeed "seed"

NATRON_NAMESPACE_ENTER

enum ParticleCurlNoiseModeEnum {
    // Adds amplitude * noise to force.
    eParticleCurlNoiseModeForce = 0,
    // Blends v toward amplitude * noise.
    eParticleCurlNoiseModeVelocity,
};

/** @brief ParticleCurlNoise's own controls; the defaults are the knobs' defaults. */
struct ParticleCurlNoiseParams {
    ParticleCurlNoiseModeEnum mode = eParticleCurlNoiseModeForce;
    // For a solver in 3D space.
    double amplitude = 1.;
    // For a solver in 2D space, where the field's length unit is the pixel.
    double pixelAmplitude = 10000.;
    // In velocity mode, the fraction of the way v moves to the noise each substep.
    double blend = 1.;
    // Eddies per scene unit, for a solver in 3D space.
    std::array<double, 3> frequency = { 1., 1., 1. };
    // Eddies per pixel, for a solver in 2D space.
    std::array<double, 3> pixelFrequency = { 0.01, 0.01, 0.01 };
    // Whether the enclosing solver's Space is 2D, which takes the pixel amplitude and frequency.
    bool planar = false;
    std::array<double, 3> offset = { 0., 0., 0. };
    // Noise-space distance the field moves along its time axis per second.
    double animationSpeed = 1.;
    int octaves = 3;
    double lacunarity = 2.;
    double roughness = 0.5;
    int seed = 0;
    // Seconds; the solver's substep time, so the animation does not step at frames.
    double time = 0.;
};

/**
 * @brief Moves the particles with a curl noise field: the curl of a vector noise potential, so
 * the field has no sources or sinks and the particles swirl without bunching up. As a force it
 * adds scale * amplitude * noise(P, time) to force; as a velocity it moves v toward amplitude *
 * noise(P, time) by scale * blend, clamped to [0, 1]. When planar the pixel amplitude and
 * frequency stand in for amplitude and frequency.
 **/
class ParticleCurlNoise
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLECURLNOISE,
        .label = "ParticleCurlNoise",
        .description = "Swirls the particles with a curl noise field inside a particle solver. The field is the curl "
                       "of a smooth vector noise, so it has no sources or sinks: particles follow its eddies without "
                       "bunching up or thinning out. It animates smoothly through the substeps. It can push the "
                       "particles as a force or steer their velocity toward the field.",
        .grouping = PLUGIN_GROUP_3D "/Particles/Forces",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-curl-noise.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleCurlNoise(node);
    }

    explicit ParticleCurlNoise(NodePtr node);
    virtual ~ParticleCurlNoise();

    /** @brief Applies the field; false with @p error set as the noise or particleForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleCurlNoiseParams& params,
                      ParticleForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleCurlNoiseParams& params,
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
    ParticleCurlNoiseParams readParams(double time,
                                       ViewSpec view) const WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();

    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _amplitude;
    KnobDoubleWPtr _pixelAmplitude;
    KnobDoubleWPtr _blend;
    KnobDoubleWPtr _frequency;
    KnobDoubleWPtr _pixelFrequency;
    KnobDoubleWPtr _offset;
    KnobDoubleWPtr _animationSpeed;
    KnobIntWPtr _octaves;
    KnobDoubleWPtr _lacunarity;
    KnobDoubleWPtr _roughness;
    KnobIntWPtr _seed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleCurlNoise_h
