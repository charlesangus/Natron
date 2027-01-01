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

#include "GeoPointTransform.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Curve.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/Geo/GeoUniformNoise.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> PtVec;

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints }, eGeoSelectionClassPoints };

constexpr double kDegrees = 0.017453292519943295769236907684886;

// Every geometry node that reads a seed attribute gets its own salt and noise fields, so chaining
// them on the same Seed Attribute does not make one node's result follow from the other's.
constexpr std::uint64_t kRandomSalt = 0x5054524E53ull;
constexpr int kNoiseFieldBase = 0x20000000;
// Sizes at or below this, 0 included, give the finest noise rather than an arbitrary coarse one.
constexpr double kMinimumNoiseSize = 1e-4;

double
ptDot(const PtVec& a,
      const PtVec& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

PtVec
ptCross(const PtVec& a,
        const PtVec& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

PtVec
ptAdd(const PtVec& a,
      const PtVec& b,
      double s = 1.)
{
    return { a[0] + s * b[0], a[1] + s * b[1], a[2] + s * b[2] };
}

PtVec
ptScaled(const PtVec& a,
         double s)
{
    return { a[0] * s, a[1] * s, a[2] * s };
}

// False, leaving out alone, for a zero or non-finite vector.
bool
ptNormalize(const PtVec& in,
            PtVec* out)
{
    const double l = std::sqrt(ptDot(in, in));
    if (!(l > 1e-12) || !std::isfinite(l)) {
        return false;
    }
    *out = ptScaled(in, 1. / l);

    return true;
}

// v without its component along the unit axis, normalised; false when v is (nearly) parallel.
bool
ptPerpendicular(const PtVec& v,
                const PtVec& axis,
                PtVec* out)
{
    const PtVec p = ptAdd(v, axis, -ptDot(v, axis));
    if (ptDot(p, p) < 1e-10 * std::max(1e-300, ptDot(v, v))) {
        return false;
    }

    return ptNormalize(p, out);
}

// A forward axis perpendicular to the unit up: world +Z made perpendicular, else +X.
PtVec
ptDefaultForward(const PtVec& up)
{
    PtVec out = { 0., 0., 1. };
    if (!ptPerpendicular({ 0., 0., 1. }, up, &out)) {
        ptPerpendicular({ 1., 0., 0. }, up, &out);
    }

    return out;
}

// The Y and Z axes of a unit quaternion stored x, y, z, w.
void
ptQuaternionAxes(const double* q,
                 PtVec* yAxis,
                 PtVec* zAxis)
{
    double x = q[0], y = q[1], z = q[2], w = q[3];
    const double l = std::sqrt(x * x + y * y + z * z + w * w);
    if (!(l > 0.) || !std::isfinite(l)) {
        *yAxis = { 0., 1., 0. };
        *zAxis = { 0., 0., 1. };

        return;
    }
    x /= l;
    y /= l;
    z /= l;
    w /= l;
    *yAxis = { 2. * (x * y - z * w), 1. - 2. * (x * x + z * z), 2. * (y * z + x * w) };
    *zAxis = { 2. * (x * z + y * w), 2. * (y * z - x * w), 1. - 2. * (x * x + y * y) };
}

// Rotates a frame-local vector about X, then the turned Y, then the turned Z.
PtVec
ptRotateLocal(const PtVec& v,
              const PtVec& radians)
{
    const double cx = std::cos(radians[0]), sx = std::sin(radians[0]);
    const double cy = std::cos(radians[1]), sy = std::sin(radians[1]);
    const double cz = std::cos(radians[2]), sz = std::sin(radians[2]);
    const PtVec a = { cz * v[0] - sz * v[1], sz * v[0] + cz * v[1], v[2] };
    const PtVec b = { cy * a[0] + sy * a[2], a[1], -sy * a[0] + cy * a[2] };

    return { b[0], cx * b[1] - sx * b[2], sx * b[1] + cx * b[2] };
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

// The point attribute's values when it is numeric with at least minTuple components, else empty.
std::vector<double>
readVectors(const GeoDetail& detail,
            const std::string& name,
            int minTuple,
            int* tupleSize)
{
    std::vector<double> values;
    const GeoAttribute* attribute = name.empty() ? nullptr : detail.findAttribute(eGeoAttribClassPoint, name);
    if (attribute && attribute->tupleSize() >= minTuple && GeoAttribOps::requireNumeric(*attribute, nullptr)) {
        GeoAttribOps::readAll(*attribute, values);
        *tupleSize = attribute->tupleSize();
    }

    return values;
}

PtVec
vectorAt(const std::vector<double>& values,
         int tupleSize,
         std::size_t offset)
{
    const std::size_t i = offset * (std::size_t)tupleSize;

    return { values[i], values[i + 1], values[i + 2] };
}

double
mapped(const GeoPointTransformParams::Ramp& ramp,
       bool use,
       double r)
{
    return use && ramp ? ramp(r) : r;
}

struct PointResult {
    PtVec position;
    PtVec up;
    PtVec forward;
    double pscale = 1.;
    PtVec scale = { 1., 1., 1. };
    PtVec random;
};

GeoAttribute*
vectorAttribute(GeoDetailBuilder& builder,
                const char* name,
                int tupleSize,
                GeoTypeInfoEnum typeInfo,
                std::string* error)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = tupleSize;
    desc.typeInfo = typeInfo;

    return GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, error);
}

GeoElementMask
liveMask(const GeoDetail& detail)
{
    GeoElementMask mask;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (mask.size() <= std::size_t(offset)) {
            mask.resize(std::size_t(offset) + 1, 0);
        }
        mask[std::size_t(offset)] = 1;
    });

    return mask;
}
} // anonymous namespace

bool
geoPointTransform(GeoDetailBuilder& builder,
                  const GeoPointTransformParams& params,
                  std::string* errorMessage,
                  std::vector<std::string>* warnings)
{
    try {
        const GeoDetail& detail = builder.detail();
        std::string error;
        GeoElementMask selected;
        if (!GeoAttribOps::selectElements(detail, eGeoAttribClassPoint, params.group, &selected, &error)) {
            return fail(errorMessage, error);
        }

        const GeoAttribute* seedAttribute = params.seedAttribute.empty() ? nullptr : detail.findAttribute(eGeoAttribClassPoint, params.seedAttribute);
        if (!seedAttribute) {
            return fail(errorMessage, "GeoPointTransform: there is no point attribute \"" + params.seedAttribute + "\" to use as the seed.");
        }
        if (!GeoAttribOps::requireNumeric(*seedAttribute, &error)) {
            return fail(errorMessage, error);
        }
        std::vector<double> seeds;
        GeoAttribOps::readAll(*seedAttribute, seeds);
        const std::size_t seedTuple = (std::size_t)seedAttribute->tupleSize();

        int normalTuple = 3, upTuple = 3, refTuple = 3, orientTuple = 4;
        const std::vector<double> normals = readVectors(detail, "N", 3, &normalTuple);
        const std::vector<double> ups = readVectors(detail, "up", 3, &upTuple);
        const std::vector<double> refs = params.useUpAttribute ? readVectors(detail, params.upAttribute, 3, &refTuple) : std::vector<double>();
        if (params.useUpAttribute && refs.empty()) {
            return fail(errorMessage, "GeoPointTransform: there is no numeric point attribute \"" + params.upAttribute + "\" with 3 components to use as up.");
        }
        const std::vector<double> orients = readVectors(detail, "orient", 4, &orientTuple);

        PtVec worldUp = { 0., 1., 0. };
        ptNormalize(params.up, &worldUp);
        const double direction = std::clamp(std::isfinite(params.direction) ? params.direction : 0., -1., 1.);
        const bool normalNeeded = params.initializeDirection && std::abs(direction) < 1.;

        std::shared_ptr<const GeoPointTree> tree;
        if (params.snapToSurface) {
            tree = detail.pointTree();
        }
        const GeoIndexMap& pointMap = detail.pointMap();
        const GeoUniformNoise noise(0., 1);
        const double noiseSize = params.noiseSize > kMinimumNoiseSize ? params.noiseSize : kMinimumNoiseSize;

        std::vector<PointResult> results(selected.size());
        std::vector<GeoIndex> neighbours;
        std::size_t missingNormals = 0;
        const std::vector<GeoOffset> offsets = geoMaskedOffsets(selected);
        for (GeoOffset offset : offsets) {
            const std::size_t o = std::size_t(offset);
            PointResult& result = results[o];

            const std::span<const double> seed(seeds.data() + o * seedTuple, seedTuple);
            if (params.method == eGeoPointTransformMethodNoise) {
                const PtVec at = { seed.size() > 0 ? seed[0] / noiseSize : 0., seed.size() > 1 ? seed[1] / noiseSize : 0.,
                                   seed.size() > 2 ? seed[2] / noiseSize : 0. };
                for (int c = 0; c < 3; ++c) {
                    result.random[std::size_t(c)] = noise.sample(at, kNoiseFieldBase + c);
                }
            } else {
                result.random = geoUniformRandom3(seed, kRandomSalt);
            }

            PtVec reference = worldUp;
            if (!refs.empty()) {
                PtVec r = worldUp;
                if (ptNormalize(vectorAt(refs, refTuple, o), &r)) {
                    reference = r;
                }
            }

            PtVec inUp = reference;
            PtVec inForward = { 0., 0., 0. };
            bool hasForward = false;
            if (!orients.empty()) {
                PtVec y, z;
                ptQuaternionAxes(orients.data() + o * (std::size_t)orientTuple, &y, &z);
                inUp = y;
                inForward = z;
                hasForward = true;
            } else {
                if (!ups.empty()) {
                    ptNormalize(vectorAt(ups, upTuple, o), &inUp);
                }
                if (!normals.empty()) {
                    hasForward = ptNormalize(vectorAt(normals, normalTuple, o), &inForward);
                }
            }
            if (!hasForward && normalNeeded) {
                ++missingNormals;
            }

            PtVec up = reference;
            PtVec forward;
            if (params.initializeDirection) {
                const PtVec normal = hasForward ? inForward : reference;
                const PtVec target = direction >= 0. ? reference : ptScaled(reference, -1.);
                const double t = std::abs(direction);
                if (!ptNormalize(ptAdd(ptScaled(normal, 1. - t), target, t), &up)) {
                    up = t < 0.5 ? normal : target;
                }
                forward = ptDefaultForward(up);
            } else {
                up = inUp;
                if (!hasForward || !ptPerpendicular(inForward, up, &forward)) {
                    forward = ptDefaultForward(up);
                }
            }
            const PtVec side = ptCross(up, forward);
            const auto toWorld = [&](const PtVec& local) {
                return ptAdd(ptAdd(ptScaled(side, local[0]), up, local[1]), forward, local[2]);
            };

            PtVec move;
            for (std::size_t c = 0; c < 3; ++c) {
                const double r = mapped(params.translateRamp, params.translateUseRamp, result.random[c]);
                move[c] = params.translate[c] + (r - 0.5) * params.translateVariance[c];
            }
            const PtVec position = detail.pointPosition(offset);
            if (tree) {
                const PtVec probe = toWorld({ move[0], 0., move[2] });
                const PtVec moved = ptAdd(position, probe);
                tree->within(moved, std::max(0., params.maximumDistance), std::max<std::int64_t>(1, params.maximumPoints), neighbours);
                PtVec landed = position;
                if (!neighbours.empty()) {
                    PtVec sum = { 0., 0., 0. };
                    for (GeoIndex n : neighbours) {
                        sum = ptAdd(sum, detail.pointPosition(pointMap.offsetFromIndex(n)));
                    }
                    landed = ptScaled(sum, 1. / (double)neighbours.size());
                }
                result.position = ptAdd(landed, up, move[1]);
            } else {
                result.position = ptAdd(position, toWorld(move));
            }

            PtVec angles;
            for (std::size_t c = 0; c < 3; ++c) {
                const double r = mapped(params.rotationRamp, params.rotationUseRamp, result.random[c]);
                double a = params.rotation[c] + (r - 0.5) * params.rotationVariance[c];
                if (params.rotationStep[c] > 0.) {
                    a = std::floor(a / params.rotationStep[c]) * params.rotationStep[c];
                }
                angles[c] = a * kDegrees;
            }
            PtVec turnedUp = up;
            PtVec turnedForward = forward;
            ptNormalize(toWorld(ptRotateLocal({ 0., 1., 0. }, angles)), &turnedUp);
            ptNormalize(toWorld(ptRotateLocal({ 0., 0., 1. }, angles)), &turnedForward);
            result.up = turnedUp;
            result.forward = turnedForward;

            PtVec s;
            for (std::size_t c = 0; c < 3; ++c) {
                s[c] = mapped(params.scaleRamp, params.scaleUseRamp, result.random[c]);
            }
            result.pscale = params.scale;
            switch (params.lockRatio) {
            case eGeoPointTransformLockRatioXYZ:
                result.pscale *= 1. + s[0] * params.scaleVariance;
                break;
            case eGeoPointTransformLockRatioXZ:
                result.scale = { 1. + s[0] * params.scaleVarianceXZY[0], 1. + s[1] * params.scaleVarianceXZY[1],
                                 1. + s[0] * params.scaleVarianceXZY[0] };
                break;
            case eGeoPointTransformLockRatioNone:
                for (std::size_t c = 0; c < 3; ++c) {
                    result.scale[c] = 1. + s[c] * params.scaleVarianceXYZ[c];
                }
                break;
            }
        }

        const GeoElementMask live = liveMask(detail);
        const bool hadOrient = !orients.empty();
        const bool hadNormal = detail.findAttribute(eGeoAttribClassPoint, "N") != nullptr;
        const bool hadUp = detail.findAttribute(eGeoAttribClassPoint, "up") != nullptr;
        const bool hadPscale = detail.findAttribute(eGeoAttribClassPoint, "pscale") != nullptr;
        const bool hadScale = detail.findAttribute(eGeoAttribClassPoint, "scale") != nullptr;
        const bool writeScale = params.lockRatio != eGeoPointTransformLockRatioXYZ;
        const bool writePscale = hadPscale || params.scale != 1. || (params.lockRatio == eGeoPointTransformLockRatioXYZ && params.scaleVariance != 0.);
        const auto isSelected = [&selected](std::size_t o) {
            return o < selected.size() && selected[o];
        };

        for (GeoOffset offset : offsets) {
            const PtVec& p = results[std::size_t(offset)].position;
            builder.setPointPosition(offset, p[0], p[1], p[2]);
        }

        // Points outside the group keep the frame their orient gave them, as N and up.
        const auto writeFrame = [&](const char* name, bool isUp, bool existed, GeoTypeInfoEnum typeInfo) {
            GeoAttribute* attribute = vectorAttribute(builder, name, 3, typeInfo, &error);
            if (!attribute) {
                return false;
            }
            const int n = std::min(3, attribute->tupleSize());
            GeoAttribOps::editSelected(*attribute, live, [&](std::size_t o, double* tuple) {
                PtVec v;
                if (isSelected(o)) {
                    v = isUp ? results[o].up : results[o].forward;
                } else if (hadOrient) {
                    PtVec y, z;
                    ptQuaternionAxes(orients.data() + o * (std::size_t)orientTuple, &y, &z);
                    v = isUp ? y : z;
                } else if (!existed) {
                    v = isUp ? PtVec { 0., 1., 0. } : PtVec { 0., 0., 1. };
                } else {
                    return;
                }
                for (int c = 0; c < n; ++c) {
                    tuple[c] = v[std::size_t(c)];
                }
            });

            return true;
        };
        if (!writeFrame("N", false, hadNormal, eGeoTypeInfoNormal) || !writeFrame("up", true, hadUp, eGeoTypeInfoVector)) {
            return fail(errorMessage, error);
        }
        if (hadOrient) {
            builder.removeAttribute(eGeoAttribClassPoint, "orient");
        }

        if (writePscale) {
            GeoAttribute* pscale = vectorAttribute(builder, "pscale", 1, eGeoTypeInfoNone, &error);
            if (!pscale) {
                return fail(errorMessage, error);
            }
            GeoAttribOps::editSelected(*pscale, live, [&](std::size_t o, double* tuple) {
                const double base = hadPscale ? tuple[0] : 1.;
                tuple[0] = isSelected(o) ? base * results[o].pscale : base;
            });
        }
        if (writeScale) {
            GeoAttribute* scale = vectorAttribute(builder, "scale", 3, eGeoTypeInfoVector, &error);
            if (!scale) {
                return fail(errorMessage, error);
            }
            const int n = std::min(3, scale->tupleSize());
            GeoAttribOps::editSelected(*scale, live, [&](std::size_t o, double* tuple) {
                for (int c = 0; c < n; ++c) {
                    const double base = hadScale ? tuple[c] : 1.;
                    tuple[c] = isSelected(o) ? base * results[o].scale[std::size_t(c)] : base;
                }
            });
        }
        if (params.visualizeNoise) {
            GeoAttribute* cd = vectorAttribute(builder, "Cd", 3, eGeoTypeInfoColour, &error);
            if (!cd) {
                return fail(errorMessage, error);
            }
            const int n = std::min(3, cd->tupleSize());
            GeoAttribOps::editSelected(*cd, selected, [&](std::size_t o, double* tuple) {
                for (int c = 0; c < n; ++c) {
                    tuple[c] = results[o].random[std::size_t(c)];
                }
            });
        }

        if (missingNormals && warnings) {
            warnings->push_back("GeoPointTransform: " + std::to_string(missingNormals) + " points have no N; up is used as their surface normal.");
        }
    } catch (const std::exception& e) {
        return fail(errorMessage, e.what());
    }

    return true;
} // geoPointTransform

namespace {

GeoPointTransformParams::Ramp
rampOf(const KnobParametricWPtr& knob)
{
    const KnobParametricPtr locked = knob.lock();
    if (!locked) {
        return {};
    }
    const CurvePtr curve = locked->getParametricCurve(0);
    if (!curve) {
        return {};
    }
    std::shared_ptr<const Curve> copy = curve->makeLockedCopy();

    return [copy](double x) {
        return copy->getValueAt(x);
    };
}

template <typename K, typename T>
std::array<T, 3>
vectorValue(const std::weak_ptr<K>& knob,
            const std::array<T, 3>& fallback,
            double time,
            ViewSpec view)
{
    std::array<T, 3> out = fallback;
    if (const std::shared_ptr<K> locked = knob.lock()) {
        for (int c = 0; c < std::min(3, locked->getDimension()); ++c) {
            out[std::size_t(c)] = locked->getValueAtTime(time, c, view);
        }
    }

    return out;
}

} // anonymous namespace

GeoPointTransform::GeoPointTransform(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPointTransform::~GeoPointTransform()
{
}

const NodeSpec*
GeoPointTransform::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPointTransform::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    _group.declare(this, page, kGeoPointTransformParamGroup, nullptr, kGroupRules,
                   tr("The points to transform. Points outside it keep their position, rotation and scale."));

    const QString rampHint = tr("Maps each point's random number, on the horizontal axis, to the one used, on the vertical "
                                "axis. The default line leaves them as they are; a curve bending down makes small values "
                                "more likely.");
    const auto addRamp = [this, &rampHint](const KnobGroupPtr& group, const QString& label, const char* name) {
        KnobParametricPtr ramp = createKnob<KnobParametric>(label.toStdString(), 1);
        ramp->setName(name);
        ramp->setHintToolTip(rampHint.toStdString());
        ramp->setDimensionName(0, "probability");
        ramp->setParametricRange(0., 1.);
        ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
        {
            StatusEnum first = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., 0., eKeyframeTypeLinear);
            StatusEnum second = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., 1., eKeyframeTypeLinear);
            Q_UNUSED(first);
            Q_UNUSED(second);
        }
        ramp->setDefaultCurvesFromCurves();
        group->addKnob(ramp);

        return ramp;
    };

    const KnobGroupPtr direction = geoOpsAddGroup(this, page, tr("Direction"), "directionGroup", true);
    _initializeDirection = geoOpsAddBoolKnob(this, direction, tr("Initialize Direction"), kGeoPointTransformParamInitializeDirection,
                                             tr("Sets each point's growth axis from Direction. Off keeps the incoming N and up."), true);
    KnobDoublePtr up = geoOpsAddDoubleKnob(this, direction, tr("Up"), kGeoPointTransformParamUp,
                                           tr("The world up direction the growth axis blends towards."), 3, 0., -1., 1.);
    up->setDefaultValue(1., 1);
    _up = up;
    _useUpAttribute = geoOpsAddBoolKnob(this, direction, tr("Use Up Attribute"), kGeoPointTransformParamUseUpAttribute,
                                        tr("Takes each point's up direction from Up Attribute instead of Up."), false);
    _upAttribute = geoOpsAddStringKnob(this, direction, tr("Up Attribute"), kGeoPointTransformParamUpAttribute,
                                       tr("The point vector attribute holding each point's up direction."), "up");
    KnobDoublePtr blend = geoOpsAddDoubleKnob(this, direction, tr("Direction"), kGeoPointTransformParamDirection,
                                              tr("The growth axis: 0 follows the surface normal N, 1 points up and -1 points down, "
                                                 "with values between blending."),
                                              1, 0., -1., 1.);
    blend->setMinimum(-1.);
    blend->setMaximum(1.);
    _direction = blend;

    const KnobGroupPtr translation = geoOpsAddGroup(this, page, tr("Translation"), "translation", true);
    _translate = geoOpsAddDoubleKnob(this, translation, tr("Translate"), kGeoPointTransformParamTranslate,
                                     tr("The move along each point's side, up and forward axes."), 3, 0., -1., 1.);
    _translateVariance = geoOpsAddDoubleKnob(this, translation, tr("Translate Variance"), kGeoPointTransformParamTranslateVariance,
                                             tr("How far each point's move varies: a random amount up to half of it either side "
                                                "of Translate."),
                                             3, 0., 0., 1.);
    _translateUseRamp = geoOpsAddBoolKnob(this, translation, tr("Translate Use Ramp"), kGeoPointTransformParamTranslateUseRamp,
                                          tr("Maps the random numbers through Translate Probability."), false);
    _translateProbability = addRamp(translation, tr("Translate Probability"), kGeoPointTransformParamTranslateProbability);
    _snapToSurface = geoOpsAddBoolKnob(this, translation, tr("Snap To Surface"), kGeoPointTransformParamSnapToSurface,
                                       tr("After the sideways move, puts each point at the average of the nearest input points, "
                                          "so it stays on the scattered surface; the up move is added after. A point with no "
                                          "input point in range keeps its position."),
                                       false);
    KnobIntPtr maximumPoints = geoOpsAddIntKnob(this, translation, tr("Maximum Points"), kGeoPointTransformParamMaximumPoints,
                                                tr("How many of the nearest input points are averaged."), 10, 1, 1000000, 50);
    _maximumPoints = maximumPoints;
    KnobDoublePtr maximumDistance = geoOpsAddDoubleKnob(this, translation, tr("Maximum Distance"), kGeoPointTransformParamMaximumDistance,
                                                        tr("How far, in scene units, input points are looked for."), 1, 1., 0., 10.);
    maximumDistance->setMinimum(0.);
    _maximumDistance = maximumDistance;

    const KnobGroupPtr rotation = geoOpsAddGroup(this, page, tr("Rotation"), "rotationGroup", true);
    _rotation = geoOpsAddDoubleKnob(this, rotation, tr("Rotation"), kGeoPointTransformParamRotation,
                                    tr("The turn, in degrees, about each point's own side, up and forward axes, in that order."), 3, 0.,
                                    -180., 180.);
    KnobDoublePtr step = geoOpsAddDoubleKnob(this, rotation, tr("Step"), kGeoPointTransformParamRotationStep,
                                             tr("Rounds each angle down to a multiple of this many degrees; 0 leaves it as it is."), 3,
                                             0., 0., 90.);
    step->setMinimum(0.);
    _rotationStep = step;
    _rotationVariance = geoOpsAddDoubleKnob(this, rotation, tr("Variance"), kGeoPointTransformParamRotationVariance,
                                            tr("How much each point's angles vary, in degrees: a random amount up to half of it "
                                               "either side of Rotation. 360 turns points every way."),
                                            3, 0., 0., 360.);
    _rotationUseRamp = geoOpsAddBoolKnob(this, rotation, tr("Use Ramp"), kGeoPointTransformParamRotationUseRamp,
                                         tr("Maps the random numbers through Probability."), false);
    _rotationProbability = addRamp(rotation, tr("Probability"), kGeoPointTransformParamRotationProbability);

    const KnobGroupPtr scale = geoOpsAddGroup(this, page, tr("Scale"), "scaleGroup", true);
    _scale = geoOpsAddDoubleKnob(this, scale, tr("Scale"), kGeoPointTransformParamScale,
                                 tr("Multiplies each point's pscale."), 1, 1., 0., 2.);
    std::vector<ChoiceOption> ratios;
    ratios.push_back(ChoiceOption("xyz", tr("XYZ").toStdString(), tr("One random factor, multiplying pscale.").toStdString()));
    ratios.push_back(ChoiceOption("xz", tr("XZ").toStdString(),
                                  tr("One random factor for X and Z and another for Y, multiplying scale.").toStdString()));
    ratios.push_back(ChoiceOption("none", tr("None").toStdString(), tr("A random factor per axis, multiplying scale.").toStdString()));
    _lockRatio = geoOpsAddChoiceKnob(this, scale, tr("Lock Ratio"), kGeoPointTransformParamLockRatio,
                                     tr("Which axes share a random scale factor."), ratios, 0);
    const QString varianceHint = tr("How much bigger points may grow: each factor is 1 plus a random fraction of this.");
    _scaleVariance = geoOpsAddDoubleKnob(this, scale, tr("Variance"), kGeoPointTransformParamScaleVariance, varianceHint, 1, 0., 0., 2.);
    KnobDoublePtr varianceXZY = geoOpsAddDoubleKnob(this, scale, tr("Variance XZY"), kGeoPointTransformParamScaleVarianceXZY,
                                                    varianceHint, 2, 0., 0., 2.);
    varianceXZY->setDimensionName(0, "xz");
    varianceXZY->setDimensionName(1, "y");
    _scaleVarianceXZY = varianceXZY;
    _scaleVarianceXYZ = geoOpsAddDoubleKnob(this, scale, tr("Variance XYZ"), kGeoPointTransformParamScaleVarianceXYZ, varianceHint, 3,
                                            0., 0., 2.);
    _scaleUseRamp = geoOpsAddBoolKnob(this, scale, tr("Use Ramp"), kGeoPointTransformParamScaleUseRamp,
                                      tr("Maps the random numbers through Probability."), false);
    _scaleProbability = addRamp(scale, tr("Probability"), kGeoPointTransformParamScaleProbability);

    const KnobGroupPtr randomness = geoOpsAddGroup(this, page, tr("Randomness"), "randomness", true);
    std::vector<ChoiceOption> methods;
    methods.push_back(ChoiceOption("random", tr("Random").toStdString(),
                                   tr("Random numbers made from the bits of each point's Seed Attribute value.").toStdString()));
    methods.push_back(ChoiceOption("noise", tr("Noise").toStdString(),
                                   tr("Noise at the Seed Attribute value divided by Noise Size, so nearby points get similar "
                                      "numbers.")
                                       .toStdString()));
    _method = geoOpsAddChoiceKnob(this, randomness, tr("Method"), kGeoPointTransformParamMethod,
                                  tr("Where each point's three random numbers, from 0 to 1, come from."), methods, 0);
    _seedAttribute = geoOpsAddStringKnob(this, randomness, tr("Seed Attribute"), kGeoPointTransformParamSeedAttribute,
                                         tr("The point attribute the random numbers come from. Equal values give equal numbers."), "P");
    KnobDoublePtr noiseSize = geoOpsAddDoubleKnob(this, randomness, tr("Noise Size"), kGeoPointTransformParamNoiseSize,
                                                  tr("The size of the noise's features, in Seed Attribute units."), 1, 0.1, 0., 1.);
    noiseSize->setMinimum(0.);
    _noiseSize = noiseSize;
    _visualizeNoise = geoOpsAddBoolKnob(this, randomness, tr("Visualize Noise"), kGeoPointTransformParamVisualizeNoise,
                                        tr("Writes each point's three random numbers to Cd."), false);

    updateVisibility();
} // GeoPointTransform::initializeKnobs

void
GeoPointTransform::updateVisibility()
{
    const auto on = [](const KnobBoolWPtr& knob) {
        const KnobBoolPtr locked = knob.lock();

        return locked && locked->getValue();
    };
    const auto choice = [](const KnobChoiceWPtr& knob) {
        const KnobChoicePtr locked = knob.lock();

        return locked ? locked->getValue() : 0;
    };
    const auto show = [](const KnobIPtr& knob, bool visible) {
        if (knob) {
            knob->setSecret(!visible);
        }
    };
    const bool useUpAttribute = on(_useUpAttribute);
    show(_up.lock(), !useUpAttribute);
    show(_upAttribute.lock(), useUpAttribute);
    show(_direction.lock(), on(_initializeDirection));
    show(_translateProbability.lock(), on(_translateUseRamp));
    const bool snap = on(_snapToSurface);
    show(_maximumPoints.lock(), snap);
    show(_maximumDistance.lock(), snap);
    show(_rotationProbability.lock(), on(_rotationUseRamp));
    const int ratio = choice(_lockRatio);
    show(_scaleVariance.lock(), ratio == (int)eGeoPointTransformLockRatioXYZ);
    show(_scaleVarianceXZY.lock(), ratio == (int)eGeoPointTransformLockRatioXZ);
    show(_scaleVarianceXYZ.lock(), ratio == (int)eGeoPointTransformLockRatioNone);
    show(_scaleProbability.lock(), on(_scaleUseRamp));
    show(_noiseSize.lock(), choice(_method) == (int)eGeoPointTransformMethodNoise);
}

void
GeoPointTransform::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoPointTransform::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    const auto is = [k](const auto& knob) {
        const auto locked = knob.lock();

        return locked && k == locked.get();
    };
    if (is(_useUpAttribute) || is(_initializeDirection) || is(_translateUseRamp) || is(_snapToSurface) || is(_rotationUseRamp)
        || is(_lockRatio) || is(_scaleUseRamp) || is(_method)) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoPointTransform::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    using GeoAttribOps::valueAt;
    const double t = args.time;
    const ViewSpec v = args.view;
    GeoPointTransformParams p;
    p.group = _group.pattern(t, v);
    p.initializeDirection = valueAt<KnobBool, bool>(_initializeDirection, p.initializeDirection, t, v);
    p.up = vectorValue<KnobDouble, double>(_up, p.up, t, v);
    p.useUpAttribute = valueAt<KnobBool, bool>(_useUpAttribute, p.useUpAttribute, t, v);
    p.upAttribute = valueAt<KnobString, std::string>(_upAttribute, p.upAttribute, t, v);
    p.direction = valueAt<KnobDouble, double>(_direction, p.direction, t, v);
    p.translate = vectorValue<KnobDouble, double>(_translate, p.translate, t, v);
    p.translateVariance = vectorValue<KnobDouble, double>(_translateVariance, p.translateVariance, t, v);
    p.translateUseRamp = valueAt<KnobBool, bool>(_translateUseRamp, p.translateUseRamp, t, v);
    if (p.translateUseRamp) {
        p.translateRamp = rampOf(_translateProbability);
    }
    p.snapToSurface = valueAt<KnobBool, bool>(_snapToSurface, p.snapToSurface, t, v);
    p.maximumPoints = valueAt<KnobInt, int>(_maximumPoints, p.maximumPoints, t, v);
    p.maximumDistance = valueAt<KnobDouble, double>(_maximumDistance, p.maximumDistance, t, v);
    p.rotation = vectorValue<KnobDouble, double>(_rotation, p.rotation, t, v);
    p.rotationStep = vectorValue<KnobDouble, double>(_rotationStep, p.rotationStep, t, v);
    p.rotationVariance = vectorValue<KnobDouble, double>(_rotationVariance, p.rotationVariance, t, v);
    p.rotationUseRamp = valueAt<KnobBool, bool>(_rotationUseRamp, p.rotationUseRamp, t, v);
    if (p.rotationUseRamp) {
        p.rotationRamp = rampOf(_rotationProbability);
    }
    p.scale = valueAt<KnobDouble, double>(_scale, p.scale, t, v);
    p.lockRatio = (GeoPointTransformLockRatioEnum)std::clamp(valueAt<KnobChoice, int>(_lockRatio, 0, t, v), 0, 2);
    p.scaleVariance = valueAt<KnobDouble, double>(_scaleVariance, p.scaleVariance, t, v);
    p.scaleVarianceXZY = { valueAt<KnobDouble, double>(_scaleVarianceXZY, 0., t, v, 0), valueAt<KnobDouble, double>(_scaleVarianceXZY, 0., t, v, 1) };
    p.scaleVarianceXYZ = vectorValue<KnobDouble, double>(_scaleVarianceXYZ, p.scaleVarianceXYZ, t, v);
    p.scaleUseRamp = valueAt<KnobBool, bool>(_scaleUseRamp, p.scaleUseRamp, t, v);
    if (p.scaleUseRamp) {
        p.scaleRamp = rampOf(_scaleProbability);
    }
    p.method = valueAt<KnobChoice, int>(_method, 0, t, v) == (int)eGeoPointTransformMethodNoise ? eGeoPointTransformMethodNoise
                                                                                                : eGeoPointTransformMethodRandom;
    p.seedAttribute = valueAt<KnobString, std::string>(_seedAttribute, p.seedAttribute, t, v);
    p.noiseSize = valueAt<KnobDouble, double>(_noiseSize, p.noiseSize, t, v);
    p.visualizeNoise = valueAt<KnobBool, bool>(_visualizeNoise, p.visualizeNoise, t, v);

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) { return geoPointTransform(detail, p, error, &warnings) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status != eStatusOK || warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return status;
} // GeoPointTransform::renderGeometry

NATRON_NAMESPACE_EXIT
