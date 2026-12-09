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

#ifndef Engine_Nodes_Particles_ParticleNoise_h
#define Engine_Nodes_Particles_ParticleNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"
#include "Engine/Nodes/Particles/ParticleNoiseField.h"

#define PLUGINID_NATRON_PARTICLENOISE "ParticleNoise"

#define kParticleNoiseParamMode "mode"
#define kParticleNoiseParamBlend "blend"
#define kParticleNoiseParamField "field"
#define kParticleNoiseParamAmplitude "amplitude"
#define kParticleNoiseParamPixelAmplitude "pixelAmplitude"
#define kParticleNoiseParamFrequency "frequency"
#define kParticleNoiseParamPixelFrequency "pixelFrequency"
#define kParticleNoiseParamOffset "offset"
#define kParticleNoiseParamAnimationSpeed "animationSpeed"
#define kParticleNoiseParamType "type"
#define kParticleNoiseParamFractal "fractal"
#define kParticleNoiseParamOctaves "octaves"
#define kParticleNoiseParamLacunarity "lacunarity"
#define kParticleNoiseParamGain "gain"
#define kParticleNoiseParamWeightedStrength "weightedStrength"
#define kParticleNoiseParamMetric "metric"
#define kParticleNoiseParamOutput "output"
#define kParticleNoiseParamRank0 "rank0"
#define kParticleNoiseParamRank1 "rank1"
#define kParticleNoiseParamJitter "jitter"
#define kParticleNoiseParamSmoothness "smoothness"
#define kParticleNoiseParamWarpType "warpType"
#define kParticleNoiseParamWarpAmount "warpAmount"
#define kParticleNoiseParamWarpFrequency "warpFrequency"
#define kParticleNoiseParamSeed "seed"

NATRON_NAMESPACE_ENTER

enum ParticleNoiseModeEnum {
    // Adds amplitude * field to force.
    eParticleNoiseModeForce = 0,
    // Blends v toward amplitude * field.
    eParticleNoiseModeVelocity,
};

/** @brief ParticleNoise's own controls; the defaults are the knobs' defaults. */
struct ParticleNoiseParams {
    ParticleNoiseModeEnum mode = eParticleNoiseModeForce;
    // In velocity mode, the fraction of the way v moves to the field each substep.
    double blend = 1.;
    ParticleNoiseFieldEnum field = eParticleNoiseFieldCurl;
    // For a solver in 3D space.
    double amplitude = 1.;
    // For a solver in 2D space, where the field's length unit is the pixel.
    double pixelAmplitude = 100.;
    // Noise cells per scene unit, for a solver in 3D space.
    std::array<double, 3> frequency = { 1., 1., 1. };
    // Noise cells per pixel, for a solver in 2D space.
    std::array<double, 3> pixelFrequency = { 0.01, 0.01, 0.01 };
    // Whether the enclosing solver's Space is 2D, which takes the pixel amplitude and frequency.
    bool planar = false;
    // In noise cells.
    std::array<double, 3> offset = { 0., 0., 0. };
    // Noise cells the field moves along its time axis per second.
    double animationSpeed = 1.;
    int type = NoiseCore::kNoiseTypePerlin;
    int fractal = NoiseCore::kNoiseFractalFBm;
    int octaves = 3;
    double lacunarity = 2.;
    double gain = 0.5;
    double weightedStrength = 0.;
    int metric = NoiseCore::defaultNoiseParams().cellularMetric;
    int output = NoiseCore::defaultNoiseParams().cellularOutput;
    int rank0 = NoiseCore::defaultNoiseRanks().index0;
    int rank1 = NoiseCore::defaultNoiseRanks().index1;
    double jitter = NoiseCore::defaultNoiseParams().jitter;
    double smoothness = NoiseCore::defaultNoiseParams().smoothness;
    int warpType = NoiseCore::defaultNoiseParams().warpType;
    double warpAmount = 0.5;
    double warpFrequency = NoiseCore::defaultNoiseParams().warpFrequency;
    int seed = 0;
    // Seconds; the solver's substep time, so the animation does not step at frames.
    double time = 0.;
};

/**
 * @brief Moves the particles with a field read from the shared noise core: the curl of a
 * three-channel noise, three noise channels as a vector, or the gradient of one channel (see
 * particleNoiseField()). As a force it adds scale * amplitude * field(P, time) to force; as a
 * velocity it moves v toward amplitude * field(P, time) by scale * blend, clamped to [0, 1]. When
 * planar the pixel amplitude and frequency stand in for amplitude and frequency.
 **/
class ParticleNoise
    : public ParticleForceNode,
      public ParticleGpuForm {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Particles", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PARTICLENOISE,
        .label = "ParticleNoise",
        .description = "Moves the particles with a noise field inside a particle solver. Field picks how the noise is "
                       "read: Curl swirls the particles without bunching them up or thinning them out, Vector pushes "
                       "each axis by its own noise, and Gradient drives them uphill on one noise. Every basis, fractal, "
                       "cellular option and domain warp of the noise generator is available. The field animates "
                       "smoothly through the substeps. It can push the particles as a force or steer their velocity "
                       "toward the field.",
        .grouping = PLUGIN_GROUP_PARTICLES "/Forces",
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/particle-noise.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kParticleForceParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ParticleNoise(node);
    }

    explicit ParticleNoise(NodePtr node);
    virtual ~ParticleNoise();

    /** @brief What particleNoiseField() reads for @p params, with the pixel controls when planar. */
    static ParticleNoiseFieldParams fieldParams(const ParticleNoiseParams& params) WARN_UNUSED_RETURN;

    /** @brief Applies the field; false with @p error set as particleForceApply() fails. */
    static bool apply(GeoDetailBuilder& builder,
                      const ParticleForceCommonParams& common,
                      const ParticleNoiseParams& params,
                      ParticleForceResult* result,
                      std::string* error);

    /** @brief apply() on the particles resident on the device, as ParticleGpuForm::recordGpuForm() records it. */
    static ParticleGpuStatusEnum recordGpu(ParticleGpuState& state,
                                           gpu::GpuRecordContext& context,
                                           const ParticleForceCommonParams& common,
                                           const ParticleNoiseParams& params,
                                           std::string* error);

    /**
     * @brief Whether recordGpu() can run @p params: false with @p reason naming the option for
     * the options the GPU noise core lacks.
     **/
    static bool gpuSupports(const ParticleNoiseParams& params,
                            std::string* reason) WARN_UNUSED_RETURN;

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
    ParticleNoiseParams readParams(double time,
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
    KnobDoubleWPtr _blend;
    KnobChoiceWPtr _field;
    KnobDoubleWPtr _amplitude;
    KnobDoubleWPtr _pixelAmplitude;
    KnobDoubleWPtr _frequency;
    KnobDoubleWPtr _pixelFrequency;
    KnobDoubleWPtr _offset;
    KnobDoubleWPtr _animationSpeed;
    KnobChoiceWPtr _type;
    KnobChoiceWPtr _fractal;
    KnobIntWPtr _octaves;
    KnobDoubleWPtr _lacunarity;
    KnobDoubleWPtr _gain;
    KnobDoubleWPtr _weightedStrength;
    KnobChoiceWPtr _metric;
    KnobChoiceWPtr _output;
    KnobIntWPtr _rank0;
    KnobIntWPtr _rank1;
    KnobDoubleWPtr _jitter;
    KnobDoubleWPtr _smoothness;
    KnobChoiceWPtr _warpType;
    KnobDoubleWPtr _warpAmount;
    KnobDoubleWPtr _warpFrequency;
    KnobIntWPtr _seed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleNoise_h
