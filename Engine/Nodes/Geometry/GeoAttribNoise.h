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

#ifndef Engine_Nodes_Geometry_GeoAttribNoise_h
#define Engine_Nodes_Geometry_GeoAttribNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBNOISE "GeoAttribNoise"

#define kGeoAttribNoiseParamGroup "group"
#define kGeoAttribNoiseParamAttributeClass "attributeClass"
#define kGeoAttribNoiseParamAttributes "attributes"
#define kGeoAttribNoiseParamSize "size"
#define kGeoAttribNoiseParamNoiseType "noiseType"
#define kGeoAttribNoiseParamOperation "operation"
#define kGeoAttribNoiseParamAmplitude "amplitude"
#define kGeoAttribNoiseParamComponentAmplitude "componentAmplitude"
#define kGeoAttribNoiseParamRange "range"
#define kGeoAttribNoiseParamFrequency "frequency"
#define kGeoAttribNoiseParamOffset "offset"
#define kGeoAttribNoiseParamAnimationSpeed "animationSpeed"
#define kGeoAttribNoiseParamFractal "fractal"
#define kGeoAttribNoiseParamOctaves "octaves"
#define kGeoAttribNoiseParamLacunarity "lacunarity"
#define kGeoAttribNoiseParamRoughness "roughness"
#define kGeoAttribNoiseParamSeed "seed"
#define kGeoAttribNoiseParamPositionAttribute "positionAttribute"

NATRON_NAMESPACE_ENTER

// Streams of one attribute's components are spaced this far apart in the seed so that the
// octaves of one component (which use seed + k) never meet those of another.
constexpr std::uint32_t kGeoAttribNoiseStreamStride = 1013u;

// The curl's finite-difference step, in noise space.
constexpr double kGeoAttribNoiseCurlStep = 0.01;

enum GeoAttribNoiseTypeEnum {
    eGeoAttribNoisePerlin = 0,
    eGeoAttribNoiseSimplex,
    eGeoAttribNoiseWorley,
    eGeoAttribNoiseCurl,
};

enum GeoAttribNoiseOperationEnum {
    eGeoAttribNoiseSet = 0,
    eGeoAttribNoiseAdd,
    eGeoAttribNoiseSubtract,
    eGeoAttribNoiseMultiply,
    eGeoAttribNoiseMinimum,
    eGeoAttribNoiseMaximum,
};

enum GeoAttribNoiseRangeEnum {
    eGeoAttribNoiseZeroCentred = 0,
    eGeoAttribNoisePositive,
};

enum GeoAttribNoiseFractalEnum {
    eGeoAttribNoiseFractalNone = 0,
    eGeoAttribNoiseFractalFBm,
    eGeoAttribNoiseFractalBillow,
    eGeoAttribNoiseFractalRidged,
    eGeoAttribNoiseFractalHybrid,
};

struct GeoAttribNoiseParams {
    // Read over the elements of attributeClass (see geoSelectGroupAs()); empty selects all.
    std::string group;
    GeoAttribClassEnum attributeClass = eGeoAttribClassPoint;
    // Space-separated attribute names. One that is missing is created as float32 with
    // `size` components and starts at zero; an existing one keeps its own description.
    std::string attributes = "noise";
    int size = 1;
    GeoAttribNoiseTypeEnum noiseType = eGeoAttribNoisePerlin;
    GeoAttribNoiseOperationEnum operation = eGeoAttribNoiseSet;
    double amplitude = 1.;
    // Scales the first four components on top of amplitude.
    std::array<double, 4> componentAmplitude = { 1., 1., 1., 1. };
    GeoAttribNoiseRangeEnum range = eGeoAttribNoiseZeroCentred;
    std::array<double, 3> frequency = { 1., 1., 1. };
    std::array<double, 3> offset = { 0., 0., 0. };
    // Noise-space distance the pattern moves along its fourth axis per unit of time.
    double animationSpeed = 0.;
    double time = 0.;
    GeoAttribNoiseFractalEnum fractal = eGeoAttribNoiseFractalNone;
    int octaves = 4;
    double lacunarity = 2.;
    // The amplitude ratio between octaves.
    double roughness = 0.5;
    int seed = 0;
    // Where each element samples the noise: this attribute of the class, or else the point
    // attribute of that name read through the element's points.
    std::string positionAttribute = GeoDetail::kPositionName;
};

/**
 * @brief Combines a procedural noise field with the named attributes of the selected elements.
 * Every component of every attribute gets an independent noise stream, so the same inputs and
 * parameters always give the same values, whatever the thread count. Integer attributes round
 * the result. Curl noise is the divergence-free curl of a vector potential made of three Perlin
 * fields; each group of three components is one such vector, and the range setting does not
 * apply to it.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, a missing position attribute or
 * a text or array attribute, naming the attribute.
 **/
bool geoAttribNoise(GeoDetailBuilder& detail,
                    const GeoAttribNoiseParams& params,
                    std::string* errorMessage);

/**
 * @brief Adds procedural noise to attributes of points, vertices, primitives or the detail.
 **/
class GeoAttribNoise
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBNOISE,
        .label = "GeoAttribNoise",
        .description = "Set or combine attributes with procedural noise sampled at each element's "
                       "position: Perlin, Simplex, Worley or Curl, optionally as a fractal sum of "
                       "octaves and animated over time.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribNoise.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribNoiseParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribNoise(node);
    }

    explicit GeoAttribNoise(NodePtr node);

    virtual ~GeoAttribNoise();

private:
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

    GeoAttribNoiseParams readParams(double time,
                                    ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _attributeClass;
    KnobStringWPtr _attributes;
    KnobIntWPtr _size;
    KnobChoiceWPtr _noiseType;
    KnobChoiceWPtr _operation;
    KnobDoubleWPtr _amplitude;
    KnobDoubleWPtr _componentAmplitude;
    KnobChoiceWPtr _range;
    KnobDoubleWPtr _frequency;
    KnobDoubleWPtr _offset;
    KnobDoubleWPtr _animationSpeed;
    KnobChoiceWPtr _fractal;
    KnobIntWPtr _octaves;
    KnobDoubleWPtr _lacunarity;
    KnobDoubleWPtr _roughness;
    KnobIntWPtr _seed;
    KnobStringWPtr _positionAttribute;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribNoise_h
