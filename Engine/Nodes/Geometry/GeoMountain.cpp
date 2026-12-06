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

#include "GeoMountain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

const char kNormalName[] = "N";

std::vector<Vec3>
readPointNormals(const GeoDetail& d,
                 const GeoAttribute& normal)
{
    std::vector<Vec3> out((std::size_t)d.pointMap().offsetSize(), Vec3 { 0., 0., 0. });
    std::vector<double> n(static_cast<std::size_t>(normal.tupleSize()));
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        geoReadNumeric(normal, (std::size_t)point, std::span<double>(n));
        out[(std::size_t)point] = { n[0], n[1], n[2] };
    });

    return out;
}

bool
pointNormals(const GeoDetailBuilder& builder,
             std::vector<Vec3>* out,
             std::string* error)
{
    const GeoAttribute* normal = builder.detail().findAttribute(eGeoAttribClassPoint, kNormalName);
    if (normal && geoIsNumeric(*normal) && normal->tupleSize() >= 3) {
        *out = readPointNormals(builder.detail(), *normal);

        return true;
    }
    GeoDetailBuilder scratch(builder.detail());
    GeoNormalsParams normals;
    normals.target = eGeoNormalsTargetPoints;
    if (!GeoNormals::computeNormals(scratch, normals, error)) {
        return false;
    }
    const GeoAttribute* computed = scratch.detail().findAttribute(eGeoAttribClassPoint, kNormalName);
    if (!computed || !geoIsNumeric(*computed) || computed->tupleSize() < 3) {
        *error = "The geometry has no polygons to take normals from.";

        return false;
    }
    *out = readPointNormals(scratch.detail(), *computed);

    return true;
}

double
noiseAt(const NoiseCore::NoiseParams& noise,
        const GeoMountainParams& params,
        const Vec3& p)
{
    const double inverseSize = 1. / params.elementSize;
    const float x = (float)(p[0] * inverseSize + params.offset[0]);
    const float y = (float)(p[1] * inverseSize + params.offset[1]);
    const float z = (float)(p[2] * inverseSize + params.offset[2]);
    const float w = (float)(params.time * params.animationSpeed);
    const double value = (double)NoiseCore::noise4(noise, noise4d::coordFromFloats(x, y, z, w));

    return params.centerNoise ? value : (value + 1.) * 0.5;
}
} // anonymous namespace

bool
geoMountain(GeoDetailBuilder& builder,
            const GeoMountainParams& params,
            std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        if (!(params.elementSize > 0.) || !std::isfinite(params.elementSize)) {
            return fail("GeoMountain needs a positive Element Size.");
        }
        std::string error;
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &mask, &error)) {
            return fail(error);
        }

        std::vector<Vec3> directions;
        Vec3 fixed = params.directionVector;
        if (params.direction == eGeoMountainFixed) {
            const double length = std::sqrt(fixed[0] * fixed[0] + fixed[1] * fixed[1] + fixed[2] * fixed[2]);
            if (!(length > 0.) || !std::isfinite(length)) {
                return fail("GeoMountain needs a Direction Vector that is not zero.");
            }
            for (double& c : fixed) {
                c /= length;
            }
        } else if (!pointNormals(builder, &directions, &error)) {
            return fail(error);
        }

        NoiseCore::NoiseParams noise = NoiseCore::defaultNoiseParams();
        noise.type = std::clamp(params.noiseType, NoiseCore::kNoiseTypePerlin, NoiseCore::kNoiseTypeWhite);
        noise.fractal = std::clamp(params.fractal, NoiseCore::kNoiseFractalNone, NoiseCore::kNoiseFractalHybrid);
        noise.octaves = std::clamp(params.octaves, 1, NoiseCore::kNoiseMaxOctaves);
        noise.lacunarity = (float)params.lacunarity;
        noise.gain = (float)params.roughness;
        noise.seed = (std::uint32_t)params.seed;

        const std::vector<Vec3> positions = geoPointPositions(builder.detail());
        std::vector<std::pair<GeoOffset, Vec3>> moved;
        for (std::size_t offset = 0; offset < mask.size(); ++offset) {
            if (!mask[offset]) {
                continue;
            }
            Vec3 direction = fixed;
            if (params.direction == eGeoMountainAlongNormal) {
                direction = directions[offset];
                const double length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
                if (!(length > 0.) || !std::isfinite(length)) {
                    continue;
                }
                for (double& c : direction) {
                    c /= length;
                }
            }
            const Vec3& p = positions[offset];
            const double distance = params.height * noiseAt(noise, params, p);
            moved.emplace_back((GeoOffset)offset, Vec3 { p[0] + direction[0] * distance, p[1] + direction[1] * distance, p[2] + direction[2] * distance });
        }
        for (const auto& [point, p] : moved) {
            builder.setPointPosition(point, p[0], p[1], p[2]);
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoMountain

GeoMountain::GeoMountain(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMountain::~GeoMountain()
{
}

const NodeSpec*
GeoMountain::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMountain::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoMountainParamGroup,
                                 tr("The points to displace: a group pattern read over the points (group names, globs, point numbers, "
                                    "@attr comparisons, ! and ^). Empty is every point."),
                                 std::string());

    geoOpsAddSeparator(this, page, "noiseSeparator");
    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("perlin", tr("Perlin").toStdString(), tr("Smooth gradient noise.").toStdString()));
    types.push_back(ChoiceOption("simplex", tr("Simplex").toStdString(), tr("Smooth gradient noise with fewer directional artefacts.").toStdString()));
    types.push_back(ChoiceOption("value", tr("Value").toStdString(), tr("Interpolated random values on a grid.").toStdString()));
    types.push_back(ChoiceOption("cellular", tr("Cellular").toStdString(), tr("Distance to the nearest feature point of a jittered grid.").toStdString()));
    types.push_back(ChoiceOption("white", tr("White").toStdString(), tr("Uncorrelated random values.").toStdString()));
    _noiseType = geoOpsAddChoiceKnob(this, page, tr("Noise Type"), kGeoMountainParamNoiseType, tr("The basis noise."), types,
                                     NoiseCore::kNoiseTypePerlin);

    _height = geoOpsAddDoubleKnob(this, page, tr("Height"), kGeoMountainParamHeight,
                                  tr("How far the noise moves a point at its strongest."), 1, 1., -10., 10.);
    _elementSize = geoOpsAddDoubleKnob(this, page, tr("Element Size"), kGeoMountainParamElementSize,
                                       tr("The size of the largest features, in the units of the position."), 1, 1., 0.01, 10.);
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kGeoMountainParamOffset,
                                  tr("Moves the noise pattern, in noise cells."), 3, 0., -10., 10.);
    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kGeoMountainParamSeed,
                             tr("Selects a different noise pattern."), 0, -2147483647, 2147483647, 100);
    _animationSpeed = geoOpsAddDoubleKnob(this, page, tr("Animation Speed"), kGeoMountainParamAnimationSpeed,
                                          tr("How far the pattern evolves in its fourth dimension per frame. 0 holds it still."), 1, 0., 0., 1.);

    const KnobGroupPtr fractalDetailGroup = geoOpsAddGroup(this, page, tr("Fractal Detail"), "fractalDetail", false);
    std::vector<ChoiceOption> fractals;
    fractals.push_back(ChoiceOption("none", tr("None").toStdString(), tr("A single octave.").toStdString()));
    fractals.push_back(ChoiceOption("fbm", tr("fBm").toStdString(), tr("Octaves summed with falling amplitude.").toStdString()));
    fractals.push_back(ChoiceOption("billow", tr("Billow").toStdString(), tr("fBm of the absolute value, giving soft billows.").toStdString()));
    fractals.push_back(ChoiceOption("ridged", tr("Ridged").toStdString(), tr("Sharp ridges where the noise crosses zero.").toStdString()));
    fractals.push_back(ChoiceOption("hybrid", tr("Hybrid").toStdString(), tr("Detail only where the lower octaves are high.").toStdString()));
    _fractal = geoOpsAddChoiceKnob(this, fractalDetailGroup, tr("Fractal"), kGeoMountainParamFractal,
                                   tr("How octaves of the noise are combined."), fractals, NoiseCore::kNoiseFractalFBm);
    _octaves = geoOpsAddIntKnob(this, fractalDetailGroup, tr("Octaves"), kGeoMountainParamOctaves,
                                tr("The most octaves summed."), 4, 1, NoiseCore::kNoiseMaxOctaves, 8);
    _lacunarity = geoOpsAddDoubleKnob(this, fractalDetailGroup, tr("Lacunarity"), kGeoMountainParamLacunarity,
                                      tr("The frequency ratio between one octave and the next."), 1, 2., 1., 4.);
    _roughness = geoOpsAddDoubleKnob(this, fractalDetailGroup, tr("Roughness"), kGeoMountainParamRoughness,
                                     tr("The amplitude ratio between one octave and the next."), 1, 0.5, 0., 1.);

    const KnobGroupPtr displacementDirectionGroup = geoOpsAddGroup(this, page, tr("Displacement Direction"), "displacementDirection", false);
    std::vector<ChoiceOption> directions;
    directions.push_back(ChoiceOption("alongNormal", tr("Along Normal").toStdString(),
                                      tr("Move each point along its N, or along the normal of the polygons around it when there is no N. N is not added.").toStdString()));
    directions.push_back(ChoiceOption("fixed", tr("Fixed Vector").toStdString(), tr("Move every point along the Direction Vector.").toStdString()));
    _direction = geoOpsAddChoiceKnob(this, displacementDirectionGroup, tr("Direction"), kGeoMountainParamDirection,
                                     tr("The way points move."), directions, eGeoMountainAlongNormal);
    _directionVector = geoOpsAddDoubleKnob(this, displacementDirectionGroup, tr("Direction Vector"), kGeoMountainParamDirectionVector,
                                           tr("The direction every point moves in for a Fixed Vector. It need not be unit length."), 3, 0., -1., 1.);
    _directionVector.lock()->setDefaultValue(1., 1);

    _centerNoise = geoOpsAddBoolKnob(this, displacementDirectionGroup, tr("Center Noise"), kGeoMountainParamCenterNoise,
                                     tr("The noise runs from -1 to 1, so points move both ways. Off, it runs from 0 to 1 and points only move forward."),
                                     true);

    updateEnabled();
} // GeoMountain::initializeKnobs

void
GeoMountain::updateEnabled()
{
    if (const KnobChoicePtr fractal = _fractal.lock()) {
        const bool on = fractal->getValue() != NoiseCore::kNoiseFractalNone;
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
    if (const KnobChoicePtr direction = _direction.lock()) {
        if (const KnobDoublePtr vector = _directionVector.lock()) {
            vector->setAllDimensionsEnabled(direction->getValue() == (int)eGeoMountainFixed);
        }
    }
}

void
GeoMountain::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoMountain::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr fractal = _fractal.lock();
    const KnobChoicePtr direction = _direction.lock();
    if ((fractal && k == fractal.get()) || (direction && k == direction.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoMountainParams
GeoMountain::readParams(double time,
                        ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoMountainParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.noiseType = valueAt<KnobChoice, int>(_noiseType, p.noiseType, time, view);
    p.fractal = valueAt<KnobChoice, int>(_fractal, p.fractal, time, view);
    p.height = valueAt<KnobDouble, double>(_height, p.height, time, view);
    p.elementSize = valueAt<KnobDouble, double>(_elementSize, p.elementSize, time, view);
    for (int d = 0; d < 3; ++d) {
        p.offset[(std::size_t)d] = valueAt<KnobDouble, double>(_offset, 0., time, view, d);
        p.directionVector[(std::size_t)d] = valueAt<KnobDouble, double>(_directionVector, p.directionVector[(std::size_t)d], time, view, d);
    }
    p.octaves = valueAt<KnobInt, int>(_octaves, p.octaves, time, view);
    p.lacunarity = valueAt<KnobDouble, double>(_lacunarity, p.lacunarity, time, view);
    p.roughness = valueAt<KnobDouble, double>(_roughness, p.roughness, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    p.direction = (GeoMountainDirectionEnum)std::clamp(valueAt<KnobChoice, int>(_direction, 0, time, view), (int)eGeoMountainAlongNormal, (int)eGeoMountainFixed);
    p.centerNoise = valueAt<KnobBool, bool>(_centerNoise, p.centerNoise, time, view);
    p.animationSpeed = valueAt<KnobDouble, double>(_animationSpeed, p.animationSpeed, time, view);
    p.time = time;

    return p;
}

StatusEnum
GeoMountain::renderGeometry(const GeoRenderActionArgs& args,
                            GeoDetailConstPtr* outputDetail,
                            std::string* errorMessage)
{
    const GeoMountainParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoMountain(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
