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

#include "PopCurlNoise.h"

#include <algorithm>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
// Where the field is sampled before it is applied; removed before the node returns.
const char kFieldAttribute[] = "__popCurlNoiseField";
} // anonymous namespace

bool
PopCurlNoise::apply(GeoDetailBuilder& builder,
                    const PopForceCommonParams& common,
                    const PopCurlNoiseParams& params,
                    PopForceResult* result,
                    std::string* error)
{
    if (!common.enable) {
        return true;
    }
    if (!PopForceCommon::preparePoints(builder, error)) {
        return false;
    }
    if (builder.detail().findAttribute(eGeoAttribClassPoint, kFieldAttribute)) {
        builder.removeAttribute(eGeoAttribClassPoint, kFieldAttribute);
    }

    GeoAttribNoiseParams noise;
    noise.group = common.group;
    noise.attributeClass = eGeoAttribClassPoint;
    noise.attributes = kFieldAttribute;
    noise.size = 3;
    noise.noiseType = eGeoAttribNoiseCurl;
    noise.operation = eGeoAttribNoiseSet;
    noise.amplitude = 1.;
    noise.frequency = params.frequency;
    noise.offset = params.offset;
    noise.animationSpeed = params.animationSpeed;
    noise.time = params.time;
    noise.fractal = eGeoAttribNoiseFractalFBm;
    noise.octaves = params.octaves;
    noise.lacunarity = params.lacunarity;
    noise.roughness = params.roughness;
    noise.seed = params.seed;
    if (!geoAttribNoise(builder, noise, error)) {
        return false;
    }

    const GeoAttribute* field = builder.detail().findAttribute(eGeoAttribClassPoint, kFieldAttribute);
    bool ok = true;
    if (field) {
        const bool force = params.mode == ePopCurlNoiseModeForce;
        if (force) {
            ok = popForceApply(builder, common, ePopForceWritesForce, [&](const PopForcePoint& point, float* out) {
                const double k = point.scale * params.amplitude;
                for (int c = 0; c < 3; ++c) {
                    out[c] += (float)(k * (double)field->get<float>((std::size_t)point.offset, c));
                } }, result, error);
        } else {
            ok = popForceApply(builder, common, ePopForceWritesVelocity, [&](const PopForcePoint& point, float* v) {
                const double w = std::clamp(point.scale * params.blend, 0., 1.);
                for (int c = 0; c < 3; ++c) {
                    const double target = params.amplitude * (double)field->get<float>((std::size_t)point.offset, c);
                    v[c] = (float)((double)v[c] + (target - (double)v[c]) * w);
                } }, result, error);
        }
    }
    builder.removeAttribute(eGeoAttribClassPoint, kFieldAttribute);

    return ok;
} // PopCurlNoise::apply

PopCurlNoise::PopCurlNoise(NodePtr node)
    : PopForceNode(node)
{
}

PopCurlNoise::~PopCurlNoise()
{
}

const NodeSpec*
PopCurlNoise::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopCurlNoise::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the noise"));

    const PopCurlNoiseParams defaults;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("force", tr("Force").toStdString(),
                                       tr("Adds Amplitude times the field to the particles' force: they speed up along it, "
                                          "heavier ones more slowly, and keep their momentum.")
                                           .toStdString()));
        options.push_back(ChoiceOption("velocity", tr("Velocity").toStdString(),
                                       tr("Moves the particles' velocity toward Amplitude times the field by Blend each "
                                          "substep: they follow the field closely whatever their mass.")
                                           .toStdString()));
        _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kPopCurlNoiseParamMode,
                                    tr("How the field moves the particles."), options, (int)defaults.mode);
    }
    _amplitude = geoOpsAddDoubleKnob(this, page, tr("Amplitude"), kPopCurlNoiseParamAmplitude,
                                     tr("Multiplies the field: a force in Force mode, a velocity in units per second in "
                                        "Velocity mode. The field's own strength grows with Frequency."),
                                     1, defaults.amplitude, 0., 10.);
    _blend = geoOpsAddDoubleKnob(this, page, tr("Blend"), kPopCurlNoiseParamBlend,
                                 tr("In Velocity mode, how far the velocity moves toward the field each substep: 1 sets "
                                    "it to the field, 0 leaves it. Multiplied by Scale Attribute and clamped to 0 to 1. "
                                    "The result depends on the number of substeps."),
                                 1, defaults.blend, 0., 1.);
    KnobDoublePtr frequency = geoOpsAddDoubleKnob(this, page, tr("Frequency"), kPopCurlNoiseParamFrequency,
                                                  tr("How many eddies per unit along each axis. Higher values give smaller, "
                                                     "faster-changing swirls."),
                                                  3, 1., 0., 10.);
    for (int d = 0; d < 3; ++d) {
        frequency->setDefaultValue(defaults.frequency[(std::size_t)d], d);
    }
    _frequency = frequency;
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kPopCurlNoiseParamOffset,
                                  tr("Moves the field, in noise units, to pick another part of it."),
                                  3, 0., -10., 10.);
    _animationSpeed = geoOpsAddDoubleKnob(this, page, tr("Animation Speed"), kPopCurlNoiseParamAnimationSpeed,
                                          tr("How fast the field changes over time, in noise units per second. The field is "
                                             "sampled at each substep's time, so it changes smoothly between frames. 0 "
                                             "freezes it."),
                                          1, defaults.animationSpeed, 0., 5.);
    _octaves = geoOpsAddIntKnob(this, page, tr("Octaves"), kPopCurlNoiseParamOctaves,
                                tr("How many layers of finer noise are added to the field. 1 gives the smoothest field."),
                                defaults.octaves, 1, 8, 8);
    _lacunarity = geoOpsAddDoubleKnob(this, page, tr("Lacunarity"), kPopCurlNoiseParamLacunarity,
                                      tr("How much finer each octave is than the one before."),
                                      1, defaults.lacunarity, 1., 4.);
    _roughness = geoOpsAddDoubleKnob(this, page, tr("Roughness"), kPopCurlNoiseParamRoughness,
                                     tr("How strong each octave is against the one before: higher values give a rougher "
                                        "field."),
                                     1, defaults.roughness, 0., 1.);
    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kPopCurlNoiseParamSeed,
                             tr("Picks another field of the same character."),
                             defaults.seed, 0, 2147483647, 100);

    updateVisibility();
}

void
PopCurlNoise::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobDoublePtr blend = _blend.lock();
    if (!mode || !blend) {
        return;
    }
    blend->setSecret(mode->getValue() != (int)ePopCurlNoiseModeVelocity);
}

void
PopCurlNoise::onKnobsLoaded()
{
    updateVisibility();
}

bool
PopCurlNoise::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
PopCurlNoise::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    using GeoAttribOps::valueAt;

    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    PopCurlNoiseParams p;
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, args.time, args.view);
    p.mode = mode == (int)ePopCurlNoiseModeVelocity ? ePopCurlNoiseModeVelocity : ePopCurlNoiseModeForce;
    p.amplitude = valueAt<KnobDouble, double>(_amplitude, p.amplitude, args.time, args.view);
    p.blend = valueAt<KnobDouble, double>(_blend, p.blend, args.time, args.view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t k = (std::size_t)d;
        p.frequency[k] = valueAt<KnobDouble, double>(_frequency, p.frequency[k], args.time, args.view, d);
        p.offset[k] = valueAt<KnobDouble, double>(_offset, p.offset[k], args.time, args.view, d);
    }
    p.animationSpeed = valueAt<KnobDouble, double>(_animationSpeed, p.animationSpeed, args.time, args.view);
    p.octaves = valueAt<KnobInt, int>(_octaves, p.octaves, args.time, args.view);
    p.lacunarity = valueAt<KnobDouble, double>(_lacunarity, p.lacunarity, args.time, args.view);
    p.roughness = valueAt<KnobDouble, double>(_roughness, p.roughness, args.time, args.view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, args.time, args.view);
    // Inside a solver body args.time is the substep's own, fractional time.
    const double fps = framesPerSecond();
    p.time = fps > 0. ? args.time / fps : args.time;

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
