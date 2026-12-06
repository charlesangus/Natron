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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoAttribNoise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

// Streams of one attribute's components are spaced this far apart in the seed so that the
// octaves of one component (which use seed + k) never meet those of another.
constexpr std::uint32_t kStreamStride = 1013u;
// Curl noise draws its components in groups of three streams, so a full-width attribute reaches past kMaxTupleSize.
constexpr int kStreamsPerAttribute = (GeoAttribute::kMaxTupleSize + 2) / 3 * 3;

// The curl's finite-difference step, in noise space.
constexpr double kCurlStep = 0.01;

struct Sampler {
    NoiseCore::NoiseParams base;
    bool curl;
    bool positive;
    Vec3 frequency;
    Vec3 offset;
    double w;
};

NoiseCore::NoiseParams
noiseParamsFor(const GeoAttribNoiseParams& p)
{
    NoiseCore::NoiseParams n = NoiseCore::defaultNoiseParams();
    switch (p.noiseType) {
    case eGeoAttribNoiseSimplex:
        n.type = NoiseCore::kNoiseTypeSimplex;
        break;
    case eGeoAttribNoiseWorley:
        n.type = NoiseCore::kNoiseTypeCellular;
        n.cellularOutput = NoiseCore::kNoiseCellularF1;
        break;
    default:
        n.type = NoiseCore::kNoiseTypePerlin;
        break;
    }
    switch (p.fractal) {
    case eGeoAttribNoiseFractalFBm:
        n.fractal = NoiseCore::kNoiseFractalFBm;
        break;
    case eGeoAttribNoiseFractalBillow:
        n.fractal = NoiseCore::kNoiseFractalBillow;
        break;
    case eGeoAttribNoiseFractalRidged:
        n.fractal = NoiseCore::kNoiseFractalRidged;
        break;
    case eGeoAttribNoiseFractalHybrid:
        n.fractal = NoiseCore::kNoiseFractalHybrid;
        break;
    default:
        n.fractal = NoiseCore::kNoiseFractalNone;
        break;
    }
    n.octaves = std::clamp(p.octaves, 1, NoiseCore::kNoiseMaxOctaves);
    n.lacunarity = (float)p.lacunarity;
    n.gain = (float)p.roughness;
    n.seed = (std::uint32_t)p.seed;

    return n;
}

float
sampleAt(const Sampler& s,
         int stream,
         const Vec3& q)
{
    NoiseCore::NoiseParams n = s.base;
    n.seed += (std::uint32_t)stream * kStreamStride;

    return NoiseCore::noise4(n, noise4d::coordFromFloats((float)q[0], (float)q[1], (float)q[2], (float)s.w));
}

// The curl of the potential (A0, A1, A2), the three Perlin fields from streams first .. first + 2,
// in the units of the position.
Vec3
curlAt(const Sampler& s,
       int first,
       const Vec3& q)
{
    double d[3][3];
    for (int field = 0; field < 3; ++field) {
        for (int axis = 0; axis < 3; ++axis) {
            Vec3 hi = q;
            Vec3 lo = q;
            hi[(std::size_t)axis] += kCurlStep;
            lo[(std::size_t)axis] -= kCurlStep;
            d[field][axis] = ((double)sampleAt(s, first + field, hi) - (double)sampleAt(s, first + field, lo)) / (2. * kCurlStep)
                * s.frequency[(std::size_t)axis];
        }
    }

    return { d[2][1] - d[1][2], d[0][2] - d[2][0], d[1][0] - d[0][1] };
}

// The noise values of the first `count` components of one attribute at world position p.
void
sampleElement(const Sampler& s,
              int streamBase,
              const Vec3& p,
              int count,
              double* out)
{
    const Vec3 q = { p[0] * s.frequency[0] + s.offset[0], p[1] * s.frequency[1] + s.offset[1], p[2] * s.frequency[2] + s.offset[2] };
    if (s.curl) {
        for (int c = 0; c < count; c += 3) {
            const Vec3 v = curlAt(s, streamBase + c, q);
            for (int k = 0; k < 3 && c + k < count; ++k) {
                out[c + k] = v[(std::size_t)k];
            }
        }

        return;
    }
    for (int c = 0; c < count; ++c) {
        const double v = sampleAt(s, streamBase + c, q);
        out[c] = s.positive ? (v + 1.) * 0.5 : v;
    }
}

double
combine(GeoAttribNoiseOperationEnum op,
        double current,
        double value)
{
    switch (op) {
    case eGeoAttribNoiseAdd:
        return current + value;
    case eGeoAttribNoiseSubtract:
        return current - value;
    case eGeoAttribNoiseMultiply:
        return current * value;
    case eGeoAttribNoiseMinimum:
        return std::min(current, value);
    case eGeoAttribNoiseMaximum:
        return std::max(current, value);
    default:
        return value;
    }
}
} // anonymous namespace

bool
geoAttribNoise(GeoDetailBuilder& builder,
               const GeoAttribNoiseParams& params,
               std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        const std::vector<std::string> names = GeoAttribOps::splitNames(params.attributes);
        if (names.empty()) {
            return fail("GeoAttribNoise needs at least one attribute name.");
        }
        if (names.size() * (std::size_t)kStreamsPerAttribute > (std::size_t)INT32_MAX / kStreamStride) {
            return fail("GeoAttribNoise was given too many attributes.");
        }
        const GeoAttribClassEnum cls = params.attributeClass;

        std::string error;
        GeoElementMask mask;
        if (!GeoAttribOps::selectElements(builder.detail(), cls, params.group, &mask, &error)) {
            return fail(error);
        }
        std::vector<Vec3> positions;
        if (!GeoAttribOps::elementPositions(builder.detail(), cls, params.positionAttribute, mask, positions, &error)) {
            return fail(error);
        }

        Sampler sampler;
        sampler.base = noiseParamsFor(params);
        sampler.curl = params.noiseType == eGeoAttribNoiseCurl;
        sampler.positive = params.range == eGeoAttribNoisePositive;
        sampler.frequency = params.frequency;
        sampler.offset = params.offset;
        sampler.w = params.time * params.animationSpeed;
        if (sampler.curl) {
            sampler.base.type = NoiseCore::kNoiseTypePerlin;
        }

        const int size = std::clamp(params.size, 1, GeoAttribute::kMaxTupleSize);
        for (std::size_t a = 0; a < names.size(); ++a) {
            GeoAttributeDesc desc;
            desc.name = names[a];
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = size;
            desc.typeInfo = size == 3 ? eGeoTypeInfoVector : eGeoTypeInfoNone;
            GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, cls, desc, &error);
            if (!attribute) {
                return fail(error);
            }
            const int count = attribute->tupleSize();
            const int streamBase = (int)a * kStreamsPerAttribute;
            std::array<double, GeoAttribute::kMaxTupleSize> values;
            GeoAttribOps::editSelected(*attribute, mask, [&](std::size_t offset, double* tuple) {
                sampleElement(sampler, streamBase, positions[offset], count, values.data());
                for (int c = 0; c < count; ++c) {
                    const double scale = params.amplitude * (c < 4 ? params.componentAmplitude[(std::size_t)c] : 1.);
                    tuple[c] = combine(params.operation, tuple[c], values[(std::size_t)c] * scale);
                }
            });
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoAttribNoise

GeoAttribNoise::GeoAttribNoise(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribNoise::~GeoAttribNoise()
{
}

const NodeSpec*
GeoAttribNoise::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribNoise::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoAttribNoiseParamGroup,
                                 tr("The elements that receive noise: a group pattern read over the Attribute Class (group names, globs, "
                                    "element numbers, @attr comparisons, ! and ^). Empty is every element."),
                                 std::string());
    _attributeClass = geoOpsAddChoiceKnob(this, page, tr("Attribute Class"), kGeoAttribNoiseParamAttributeClass,
                                          tr("The kind of element the attributes belong to."), attributeClassOptions(), 0);
    _attributes = geoOpsAddStringKnob(this, page, tr("Attributes"), kGeoAttribNoiseParamAttributes,
                                      tr("The attributes to change, separated by spaces. One that does not exist is created. Text and array "
                                         "attributes cannot take noise."),
                                      "noise");
    _size = geoOpsAddIntKnob(this, page, tr("Size"), kGeoAttribNoiseParamSize,
                             tr("The number of components of an attribute that is created. Existing attributes keep their own."),
                             1, 1, GeoAttribute::kMaxTupleSize, 4);

    geoOpsAddSeparator(this, page, "operationSeparator");
    std::vector<ChoiceOption> operations;
    operations.push_back(ChoiceOption("set", tr("Set").toStdString(), tr("Replace the value with the noise.").toStdString()));
    operations.push_back(ChoiceOption("add", tr("Add").toStdString(), tr("Add the noise to the value.").toStdString()));
    operations.push_back(ChoiceOption("subtract", tr("Subtract").toStdString(), tr("Subtract the noise from the value.").toStdString()));
    operations.push_back(ChoiceOption("multiply", tr("Multiply").toStdString(), tr("Multiply the value by the noise.").toStdString()));
    operations.push_back(ChoiceOption("minimum", tr("Minimum").toStdString(), tr("Keep the smaller of the value and the noise.").toStdString()));
    operations.push_back(ChoiceOption("maximum", tr("Maximum").toStdString(), tr("Keep the larger of the value and the noise.").toStdString()));
    _operation = geoOpsAddChoiceKnob(this, page, tr("Operation"), kGeoAttribNoiseParamOperation,
                                     tr("How the noise combines with the attribute's current value. A new attribute starts at zero."),
                                     operations, 0);

    _amplitude = geoOpsAddDoubleKnob(this, page, tr("Amplitude"), kGeoAttribNoiseParamAmplitude,
                                     tr("Scales the noise."), 1, 1., 0., 10.);
    _componentAmplitude = geoOpsAddDoubleKnob(this, page, tr("Component Amplitude"), kGeoAttribNoiseParamComponentAmplitude,
                                              tr("Scales the first four components of the attribute on top of the Amplitude. Later components are not scaled."),
                                              4, 1., 0., 10.);

    std::vector<ChoiceOption> ranges;
    ranges.push_back(ChoiceOption("zeroCentred", tr("Zero Centred").toStdString(), tr("Noise values run from -1 to 1.").toStdString()));
    ranges.push_back(ChoiceOption("positive", tr("Positive").toStdString(), tr("Noise values run from 0 to 1.").toStdString()));
    _range = geoOpsAddChoiceKnob(this, page, tr("Range"), kGeoAttribNoiseParamRange,
                                 tr("The range of the noise before the Amplitude. It does not apply to Curl."), ranges, 0);

    const KnobGroupPtr noiseGroup = geoOpsAddGroup(this, page, tr("Noise"), "noise", true);
    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("perlin", tr("Perlin").toStdString(), tr("Smooth gradient noise.").toStdString()));
    types.push_back(ChoiceOption("simplex", tr("Simplex").toStdString(), tr("Smooth gradient noise with fewer directional artefacts.").toStdString()));
    types.push_back(ChoiceOption("worley", tr("Worley").toStdString(), tr("Distance to the nearest feature point of a jittered grid.").toStdString()));
    types.push_back(ChoiceOption("curl", tr("Curl").toStdString(),
                                 tr("The curl of a vector noise field: smooth, divergence-free vectors. Every three components are one vector.").toStdString()));
    _noiseType = geoOpsAddChoiceKnob(this, noiseGroup, tr("Noise Type"), kGeoAttribNoiseParamNoiseType,
                                     tr("The noise to sample."), types, 0);

    _frequency = geoOpsAddDoubleKnob(this, noiseGroup, tr("Frequency"), kGeoAttribNoiseParamFrequency,
                                     tr("How many noise cells fit in one unit along each axis of the position."), 3, 1., 0., 10.);
    _offset = geoOpsAddDoubleKnob(this, noiseGroup, tr("Offset"), kGeoAttribNoiseParamOffset,
                                  tr("Moves the noise pattern, in noise cells."), 3, 0., -10., 10.);
    _animationSpeed = geoOpsAddDoubleKnob(this, noiseGroup, tr("Animation Speed"), kGeoAttribNoiseParamAnimationSpeed,
                                          tr("How far the pattern evolves in its fourth dimension per frame. 0 holds it still."),
                                          1, 0., 0., 1.);

    _seed = geoOpsAddIntKnob(this, noiseGroup, tr("Seed"), kGeoAttribNoiseParamSeed,
                             tr("Selects a different noise pattern."), 0, -2147483647, 2147483647, 100);
    _positionAttribute = geoOpsAddStringKnob(this, noiseGroup, tr("Position Attribute"), kGeoAttribNoiseParamPositionAttribute,
                                             tr("Where each element samples the noise: this attribute of the Attribute Class, or else the point "
                                                "attribute of that name read through the element's points (their mean for primitives)."),
                                             GeoDetail::kPositionName);

    const KnobGroupPtr fractalDetailGroup = geoOpsAddGroup(this, page, tr("Fractal Detail"), "fractalDetail", false);
    std::vector<ChoiceOption> fractals;
    fractals.push_back(ChoiceOption("none", tr("None").toStdString(), tr("A single octave.").toStdString()));
    fractals.push_back(ChoiceOption("fbm", tr("fBm").toStdString(), tr("Octaves summed with falling amplitude.").toStdString()));
    fractals.push_back(ChoiceOption("billow", tr("Billow").toStdString(), tr("fBm of the absolute value, giving soft billows.").toStdString()));
    fractals.push_back(ChoiceOption("ridged", tr("Ridged").toStdString(), tr("Sharp ridges where the noise crosses zero.").toStdString()));
    fractals.push_back(ChoiceOption("hybrid", tr("Hybrid").toStdString(), tr("Detail only where the lower octaves are high.").toStdString()));
    _fractal = geoOpsAddChoiceKnob(this, fractalDetailGroup, tr("Fractal"), kGeoAttribNoiseParamFractal,
                                   tr("How octaves of the noise are combined."), fractals, 0);
    _octaves = geoOpsAddIntKnob(this, fractalDetailGroup, tr("Octaves"), kGeoAttribNoiseParamOctaves,
                                tr("The number of octaves summed."), 4, 1, NoiseCore::kNoiseMaxOctaves, 8);
    _lacunarity = geoOpsAddDoubleKnob(this, fractalDetailGroup, tr("Lacunarity"), kGeoAttribNoiseParamLacunarity,
                                      tr("The frequency ratio between one octave and the next."), 1, 2., 1., 4.);
    _roughness = geoOpsAddDoubleKnob(this, fractalDetailGroup, tr("Roughness"), kGeoAttribNoiseParamRoughness,
                                     tr("The amplitude ratio between one octave and the next."), 1, 0.5, 0., 1.);

    updateEnabled();
} // GeoAttribNoise::initializeKnobs

void
GeoAttribNoise::updateEnabled()
{
    if (const KnobChoicePtr fractal = _fractal.lock()) {
        const bool on = fractal->getValue() != (int)eGeoAttribNoiseFractalNone;
        if (const KnobIntPtr octaves = _octaves.lock()) {
            octaves->setAllDimensionsEnabled(on);
        }
        if (const KnobDoublePtr lacunarity = _lacunarity.lock()) {
            lacunarity->setAllDimensionsEnabled(on);
        }
        if (const KnobDoublePtr roughness = _roughness.lock()) {
            roughness->setAllDimensionsEnabled(on);
        }
    }
    if (const KnobChoicePtr type = _noiseType.lock()) {
        if (const KnobChoicePtr range = _range.lock()) {
            range->setAllDimensionsEnabled(type->getValue() != (int)eGeoAttribNoiseCurl);
        }
    }
    if (const KnobChoicePtr cls = _attributeClass.lock()) {
        if (const KnobStringPtr group = _group.lock()) {
            group->setAllDimensionsEnabled(GeoAttribOps::attributeClassFromIndex(cls->getValue()) != eGeoAttribClassDetail);
        }
    }
}

void
GeoAttribNoise::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoAttribNoise::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr fractal = _fractal.lock();
    const KnobChoicePtr type = _noiseType.lock();
    const KnobChoicePtr cls = _attributeClass.lock();
    if ((fractal && k == fractal.get()) || (type && k == type.get()) || (cls && k == cls.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoAttribNoiseParams
GeoAttribNoise::readParams(double time,
                           ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoAttribNoiseParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.attributeClass = GeoAttribOps::attributeClassFromIndex(valueAt<KnobChoice, int>(_attributeClass, 0, time, view));
    p.attributes = valueAt<KnobString, std::string>(_attributes, p.attributes, time, view);
    p.size = valueAt<KnobInt, int>(_size, p.size, time, view);
    p.noiseType = (GeoAttribNoiseTypeEnum)std::clamp(valueAt<KnobChoice, int>(_noiseType, 0, time, view), (int)eGeoAttribNoisePerlin, (int)eGeoAttribNoiseCurl);
    p.operation = (GeoAttribNoiseOperationEnum)std::clamp(valueAt<KnobChoice, int>(_operation, 0, time, view), (int)eGeoAttribNoiseSet, (int)eGeoAttribNoiseMaximum);
    p.amplitude = valueAt<KnobDouble, double>(_amplitude, p.amplitude, time, view);
    for (int d = 0; d < 4; ++d) {
        p.componentAmplitude[(std::size_t)d] = valueAt<KnobDouble, double>(_componentAmplitude, 1., time, view, d);
    }
    p.range = (GeoAttribNoiseRangeEnum)std::clamp(valueAt<KnobChoice, int>(_range, 0, time, view), (int)eGeoAttribNoiseZeroCentred, (int)eGeoAttribNoisePositive);
    for (int d = 0; d < 3; ++d) {
        p.frequency[(std::size_t)d] = valueAt<KnobDouble, double>(_frequency, 1., time, view, d);
        p.offset[(std::size_t)d] = valueAt<KnobDouble, double>(_offset, 0., time, view, d);
    }
    p.animationSpeed = valueAt<KnobDouble, double>(_animationSpeed, p.animationSpeed, time, view);
    p.time = time;
    p.fractal = (GeoAttribNoiseFractalEnum)std::clamp(valueAt<KnobChoice, int>(_fractal, 0, time, view), (int)eGeoAttribNoiseFractalNone, (int)eGeoAttribNoiseFractalHybrid);
    p.octaves = valueAt<KnobInt, int>(_octaves, p.octaves, time, view);
    p.lacunarity = valueAt<KnobDouble, double>(_lacunarity, p.lacunarity, time, view);
    p.roughness = valueAt<KnobDouble, double>(_roughness, p.roughness, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    p.positionAttribute = valueAt<KnobString, std::string>(_positionAttribute, p.positionAttribute, time, view);

    return p;
}

StatusEnum
GeoAttribNoise::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoAttribNoiseParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoAttribNoise(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
