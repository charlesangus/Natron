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

#include "GeoBend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <exception>
#include <string>
#include <vector>

#include <QString>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

constexpr double kPi = 3.14159265358979323846;
constexpr double kStraightAngle = 1e-12;

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

bool
normalize(Vec3& v)
{
    const double length = std::sqrt(dot(v, v));
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    for (double& c : v) {
        c /= length;
    }

    return true;
}

struct Deformer {
    Vec3 origin;
    Vec3 e1;
    Vec3 e2;
    Vec3 e3;
    double length = 1.;
    bool limit = true;
    double bend = 0.;
    double twist = 0.;
    double taper = 1.;
    double stretch = 1.;
    double crossScale = 1.;

    bool setup(const GeoBendParams& p,
               std::string* error)
    {
        if (!(p.captureLength > 0.) || !std::isfinite(p.captureLength)) {
            *error = "GeoBend needs a positive Capture Length.";

            return false;
        }
        if (!(p.squashStretch > 0.) || !std::isfinite(p.squashStretch)) {
            *error = "GeoBend needs a positive Squash Stretch.";

            return false;
        }
        e1 = p.captureDirection;
        if (!normalize(e1)) {
            *error = "GeoBend needs a Capture Direction that is not zero.";

            return false;
        }
        Vec3 up = p.upVector;
        bool haveUp = false;
        if (p.useUpVector) {
            const double upLength = std::sqrt(dot(up, up));
            const double along = dot(up, e1);
            for (int c = 0; c < 3; ++c) {
                up[(std::size_t)c] -= along * e1[(std::size_t)c];
            }
            haveUp = upLength > 0. && std::sqrt(dot(up, up)) > 1e-9 * upLength && normalize(up);
        }
        if (!haveUp) {
            // The world axis least aligned with the direction gives a stable perpendicular.
            std::size_t axis = 0;
            for (std::size_t c = 1; c < 3; ++c) {
                if (std::abs(e1[c]) < std::abs(e1[axis])) {
                    axis = c;
                }
            }
            Vec3 w = { 0., 0., 0. };
            w[axis] = 1.;
            up = cross(w, e1);
            normalize(up);
            up = cross(e1, up);
            normalize(up);
        }
        e2 = up;
        e3 = cross(e1, e2);
        origin = p.captureOrigin;
        length = p.captureLength;
        limit = p.limitToRegion;
        bend = p.bendDegrees * kPi / 180.;
        twist = p.twistDegrees * kPi / 180.;
        taper = p.taper;
        stretch = p.squashStretch;
        crossScale = std::pow(stretch, -0.5 * std::clamp(p.volumePreservation, 0., 1.));

        return true;
    }

    // The deformed position of p, and the angles of the frame there: twist about the axis, then bend about e3.
    Vec3 apply(const Vec3& p,
               double* bendAngle,
               double* twistAngle) const
    {
        const Vec3 d = { p[0] - origin[0], p[1] - origin[1], p[2] - origin[2] };
        const double a = dot(d, e1);
        double y = dot(d, e2);
        double z = dot(d, e3);
        const double u = a / length;
        const double uc = limit ? std::clamp(u, 0., 1.) : u;
        const double extra = a - uc * length;
        const double stretched = length * stretch;

        const double k = (1. + (taper - 1.) * uc) * crossScale;
        y *= k;
        z *= k;
        const double phi = twist * uc;
        const double cp = std::cos(phi);
        const double sp = std::sin(phi);
        const double ty = y * cp - z * sp;
        const double tz = y * sp + z * cp;

        const double theta = bend * uc;
        double x;
        double lateral;
        if (std::abs(bend) < kStraightAngle) {
            x = uc * stretched + extra;
            lateral = ty;
        } else {
            const double radius = stretched / bend;
            const double st = std::sin(theta);
            const double ct = std::cos(theta);
            x = radius * st - ty * st + extra * ct;
            lateral = radius * (1. - ct) + ty * ct + extra * st;
        }
        *bendAngle = theta;
        *twistAngle = phi;

        Vec3 out;
        for (std::size_t c = 0; c < 3; ++c) {
            out[c] = origin[c] + x * e1[c] + lateral * e2[c] + tz * e3[c];
        }

        return out;
    }

    Vec3 rotate(const Vec3& v,
                double bendAngle,
                double twistAngle) const
    {
        const double x = dot(v, e1);
        const double y = dot(v, e2);
        const double z = dot(v, e3);
        const double cp = std::cos(twistAngle);
        const double sp = std::sin(twistAngle);
        const double ty = y * cp - z * sp;
        const double tz = y * sp + z * cp;
        const double cb = std::cos(bendAngle);
        const double sb = std::sin(bendAngle);
        const double bx = x * cb - ty * sb;
        const double by = x * sb + ty * cb;
        Vec3 out;
        for (std::size_t c = 0; c < 3; ++c) {
            out[c] = bx * e1[c] + by * e2[c] + tz * e3[c];
        }

        return out;
    }
};
} // anonymous namespace

bool
geoBend(GeoDetailBuilder& builder,
        const GeoBendParams& params,
        std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        std::string error;
        Deformer deformer;
        if (!deformer.setup(params, &error)) {
            return fail(error);
        }
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &mask, &error)) {
            return fail(error);
        }
        const std::vector<Vec3> positions = geoPointPositions(builder.detail());

        std::vector<GeoAttributeDesc> vectors;
        if (params.modifyVectors) {
            const GeoDetail& d = builder.detail();
            for (std::size_t i = 0; i < d.attributeCount(eGeoAttribClassPoint); ++i) {
                const GeoAttribute& attribute = d.attribute(eGeoAttribClassPoint, i);
                const bool vectorLike = attribute.typeInfo() == eGeoTypeInfoVector || attribute.typeInfo() == eGeoTypeInfoNormal;
                if (vectorLike && !attribute.desc().isArray && attribute.tupleSize() == 3 && attribute.name() != GeoDetail::kPositionName
                    && (attribute.desc().storage == eGeoStorageFloat32 || attribute.desc().storage == eGeoStorageFloat64)) {
                    vectors.push_back(attribute.desc());
                }
            }
        }

        for (const GeoAttributeDesc& desc : vectors) {
            GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, &error);
            if (!attribute) {
                return fail(error);
            }
            GeoAttribOps::editSelected(*attribute, mask, [&](std::size_t offset, double* tuple) {
                double bendAngle;
                double twistAngle;
                (void)deformer.apply(positions[offset], &bendAngle, &twistAngle);
                const Vec3 rotated = deformer.rotate({ tuple[0], tuple[1], tuple[2] }, bendAngle, twistAngle);
                tuple[0] = rotated[0];
                tuple[1] = rotated[1];
                tuple[2] = rotated[2];
            });
        }

        for (std::size_t offset = 0; offset < mask.size(); ++offset) {
            if (!mask[offset]) {
                continue;
            }
            double bendAngle;
            double twistAngle;
            const Vec3 p = deformer.apply(positions[offset], &bendAngle, &twistAngle);
            builder.setPointPosition((GeoOffset)offset, p[0], p[1], p[2]);
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoBend

GeoBend::GeoBend(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoBend::~GeoBend()
{
}

const NodeSpec*
GeoBend::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoBend::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoBendParamGroup,
                                 tr("The points to deform: a group pattern read over the points (group names, globs, point numbers, "
                                    "@attr comparisons, ! and ^). Empty is every point."),
                                 std::string());

    geoOpsAddSeparator(this, page, "deformationSeparator");
    _bend = geoOpsAddDoubleKnob(this, page, tr("Bend"), kGeoBendParamBend,
                                tr("The angle in degrees the axis turns through over the capture length, as an arc of that length."),
                                1, 45., -180., 180.);
    _twist = geoOpsAddDoubleKnob(this, page, tr("Twist"), kGeoBendParamTwist,
                                 tr("The angle in degrees the cross-section turns about the axis over the capture length."),
                                 1, 0., -360., 360.);
    _taper = geoOpsAddDoubleKnob(this, page, tr("Taper"), kGeoBendParamTaper,
                                 tr("The scale across the axis at the end of the capture region. It is 1 at the start and changes linearly."),
                                 1, 1., 0., 2.);
    _squashStretch = geoOpsAddDoubleKnob(this, page, tr("Squash Stretch"), kGeoBendParamSquashStretch,
                                         tr("Scales the capture region along the axis."), 1, 1., 0.1, 4.);
    _volumePreservation = geoOpsAddDoubleKnob(this, page, tr("Volume Preservation"), kGeoBendParamVolumePreservation,
                                              tr("How much the scale across the axis compensates for Squash Stretch: 1 keeps the volume constant, 0 leaves "
                                                 "the cross-section alone."),
                                              1, 0., 0., 1.);

    geoOpsAddSeparator(this, page, "vectorsSeparator");
    _modifyVectors = geoOpsAddBoolKnob(this, page, tr("Modify Vectors"), kGeoBendParamModifyVectors,
                                       tr("Rotate the normals and other vector point attributes with the deformation so they keep facing the same way "
                                          "relative to the surface."),
                                       true);

    const KnobGroupPtr captureRegionGroup = geoOpsAddGroup(this, page, tr("Capture Region"), "captureRegion", true);
    _captureOrigin = geoOpsAddDoubleKnob(this, captureRegionGroup, tr("Capture Origin"), kGeoBendParamCaptureOrigin,
                                         tr("The start of the capture region, where the deformation begins."), 3, 0., -10., 10.);
    _captureDirection = geoOpsAddDoubleKnob(this, captureRegionGroup, tr("Capture Direction"), kGeoBendParamCaptureDirection,
                                            tr("The direction the capture region runs in, which becomes the axis that bends. It need not be unit length."),
                                            3, 0., -1., 1.);
    _captureDirection.lock()->setDefaultValue(1., 1);
    _captureLength = geoOpsAddDoubleKnob(this, captureRegionGroup, tr("Capture Length"), kGeoBendParamCaptureLength,
                                         tr("The length of the capture region along the direction. Bend, twist and taper grow along it."),
                                         1, 1., 0., 10.);
    _limitToRegion = geoOpsAddBoolKnob(this, captureRegionGroup, tr("Limit Deformation to Capture Region"), kGeoBendParamLimitToRegion,
                                       tr("Points beyond either end of the region follow the end frame rigidly. Off, the deformation continues "
                                          "past the ends."),
                                       true);

    const KnobGroupPtr bendPlaneGroup = geoOpsAddGroup(this, page, tr("Bend Plane"), "bendPlane", false);
    _useUpVector = geoOpsAddBoolKnob(this, bendPlaneGroup, tr("Use Up Vector"), kGeoBendParamUseUpVector,
                                     tr("Choose the direction the axis bends toward. Off, an arbitrary direction across the axis is used."),
                                     false);
    _upVector = geoOpsAddDoubleKnob(this, bendPlaneGroup, tr("Up Vector"), kGeoBendParamUpVector,
                                    tr("With the capture direction, the plane the bend happens in; the axis curves toward this vector."),
                                    3, 0., -1., 1.);
    _upVector.lock()->setDefaultValue(1., 2);

    updateEnabled();
}

void
GeoBend::updateEnabled()
{
    const KnobBoolPtr use = _useUpVector.lock();
    const KnobDoublePtr up = _upVector.lock();
    if (use && up) {
        up->setAllDimensionsEnabled(use->getValue());
    }
}

void
GeoBend::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoBend::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr use = _useUpVector.lock();
    if (use && k == use.get()) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoBendParams
GeoBend::readParams(double time,
                    ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoBendParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t i = (std::size_t)d;
        p.captureOrigin[i] = valueAt<KnobDouble, double>(_captureOrigin, p.captureOrigin[i], time, view, d);
        p.captureDirection[i] = valueAt<KnobDouble, double>(_captureDirection, p.captureDirection[i], time, view, d);
        p.upVector[i] = valueAt<KnobDouble, double>(_upVector, p.upVector[i], time, view, d);
    }
    p.captureLength = valueAt<KnobDouble, double>(_captureLength, p.captureLength, time, view);
    p.limitToRegion = valueAt<KnobBool, bool>(_limitToRegion, p.limitToRegion, time, view);
    p.bendDegrees = valueAt<KnobDouble, double>(_bend, p.bendDegrees, time, view);
    p.useUpVector = valueAt<KnobBool, bool>(_useUpVector, p.useUpVector, time, view);
    p.twistDegrees = valueAt<KnobDouble, double>(_twist, p.twistDegrees, time, view);
    p.taper = valueAt<KnobDouble, double>(_taper, p.taper, time, view);
    p.squashStretch = valueAt<KnobDouble, double>(_squashStretch, p.squashStretch, time, view);
    p.volumePreservation = valueAt<KnobDouble, double>(_volumePreservation, p.volumePreservation, time, view);
    p.modifyVectors = valueAt<KnobBool, bool>(_modifyVectors, p.modifyVectors, time, view);

    return p;
}

StatusEnum
GeoBend::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const GeoBendParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoBend(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
