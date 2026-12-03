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

#include "GeoPolyExtrude.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoExtrudeSpine.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

Vec3
add(const Vec3& a,
    const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
mul(const Vec3& a,
    double s)
{
    return { a[0] * s, a[1] * s, a[2] * s };
}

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

Vec3
normalized(const Vec3& a)
{
    const double length = std::sqrt(dot(a, a));

    return length > 1e-12 ? mul(a, 1. / length) : Vec3 { 0., 0., 0. };
}

/** @brief @p v turned by @p radians about the unit (or zero) @p axis. */
Vec3
rotateAbout(const Vec3& v,
            const Vec3& axis,
            double radians)
{
    const double c = std::cos(radians);
    const double s = std::sin(radians);

    return add(add(mul(v, c), mul(cross(axis, v), s)), mul(axis, dot(axis, v) * (1. - c)));
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

bool
isPointPath(std::string_view term)
{
    return term.size() > 1 && term.front() == 'p' && std::isdigit((unsigned char)term[1]);
}

/** @brief Unit point normals by point offset from a numeric point N, or false when there is none. */
bool
readPointNormals(const GeoDetail& detail,
                 std::vector<Vec3>* normals)
{
    const GeoAttribute* n = detail.findAttribute(eGeoAttribClassPoint, "N");
    if (!n || n->isArray() || n->tupleSize() < 3) {
        return false;
    }
    const GeoStorageEnum storage = n->storage();
    if (storage != eGeoStorageFloat32 && storage != eGeoStorageFloat64 && storage != eGeoStorageInt32 && storage != eGeoStorageInt64) {
        return false;
    }
    normals->assign(detail.elementOffsetSize(eGeoAttribClassPoint), Vec3 { 0., 0., 0. });
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        Vec3 v;
        for (int c = 0; c < 3; ++c) {
            const std::size_t offset = std::size_t(p);
            switch (storage) {
            case eGeoStorageFloat32:
                v[c] = n->get<float>(offset, c);
                break;
            case eGeoStorageFloat64:
                v[c] = n->get<double>(offset, c);
                break;
            case eGeoStorageInt32:
                v[c] = n->get<std::int32_t>(offset, c);
                break;
            case eGeoStorageInt64:
                v[c] = double(n->get<std::int64_t>(offset, c));
                break;
            case eGeoStorageString:
            case eGeoStorageDict:
                v[c] = 0.;
                break;
            }
        }
        (*normals)[std::size_t(p)] = normalized(v);
    });

    return true;
}

/**
 * @brief Local to world for a front: Z along @p normal, X along @p xAxis, or when that is zero
 * or along Z the first boundary edge, laid into the plane square to Z, origin at @p centre. The
 * world axes at the centre when the normal is zero.
 **/
GeoMatrix4
frontFrame(const GeoDetail& detail,
           const GeoExtrudeFront& front,
           const Vec3& xAxis)
{
    Vec3 z = front.normal;
    Vec3 x = { 0., 0., 0. };
    if (dot(z, z) == 0.) {
        z = { 0., 0., 1. };
        x = { 1., 0., 0. };
    } else {
        x = normalized(sub(xAxis, mul(z, dot(xAxis, z))));
        if (dot(x, x) == 0. && !front.boundary.empty()) {
            const Vec3 e = sub(detail.pointPosition(front.boundary.front().to), detail.pointPosition(front.boundary.front().from));
            x = normalized(sub(e, mul(z, dot(e, z))));
        }
        if (dot(x, x) == 0.) {
            const std::size_t least = (std::abs(z[0]) <= std::abs(z[1]) && std::abs(z[0]) <= std::abs(z[2])) ? 0 : (std::abs(z[1]) <= std::abs(z[2]) ? 1 : 2);
            Vec3 axis = { 0., 0., 0. };
            axis[least] = 1.;
            x = normalized(sub(axis, mul(z, dot(axis, z))));
        }
    }
    const Vec3 y = cross(z, x);
    GeoMatrix4 m = geoMatrixIdentity();
    for (int r = 0; r < 3; ++r) {
        m[r * 4 + 0] = x[r];
        m[r * 4 + 1] = y[r];
        m[r * 4 + 2] = z[r];
        m[r * 4 + 3] = front.centre[r];
    }

    return m;
}

/** @brief The X, Y and Z columns of a frame frontFrame() made. */
GeoExtrudeAxes
frameAxes(const GeoMatrix4& frame)
{
    GeoExtrudeAxes axes;
    for (int k = 0; k < 3; ++k) {
        axes[std::size_t(k)] = { frame[std::size_t(k)], frame[std::size_t(4 + k)], frame[std::size_t(8 + k)] };
    }

    return axes;
}

/**
 * @brief @p axes carried through the linear part of @p m and made orthonormal again, Z first;
 * @p axes unchanged when @p m flattens them.
 **/
GeoExtrudeAxes
transformedAxes(const GeoMatrix4& m,
                const GeoExtrudeAxes& axes)
{
    const auto linear = [&m](const Vec3& v) {
        return Vec3 { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[4] * v[0] + m[5] * v[1] + m[6] * v[2], m[8] * v[0] + m[9] * v[1] + m[10] * v[2] };
    };
    const Vec3 z = normalized(linear(axes[2]));
    const Vec3 mappedX = linear(axes[0]);
    const Vec3 x = normalized(sub(mappedX, mul(z, dot(mappedX, z))));
    if (dot(z, z) == 0. || dot(x, x) == 0.) {
        return axes;
    }

    return { x, cross(z, x), z };
}

/**
 * @brief The average over @p front of the first @p components components of the numeric
 * attribute @p name: over its primitives when they have it, otherwise over its points. False
 * when neither has it with that many components.
 **/
bool
frontAttributeAverage(const GeoDetail& detail,
                      const GeoExtrudeFront& front,
                      const std::string& name,
                      int components,
                      Vec3* value)
{
    const auto average = [&](const GeoAttribute* attribute, const std::vector<GeoOffset>& elements) {
        if (!attribute || elements.empty()) {
            return false;
        }
        Vec3 sum = { 0., 0., 0. };
        for (const GeoOffset e : elements) {
            for (int c = 0; c < components; ++c) {
                double v = 0.;
                if (!geoExtrudeNumericValue(*attribute, std::size_t(e), c, &v)) {
                    return false;
                }
                sum[std::size_t(c)] += v;
            }
        }
        *value = mul(sum, 1. / double(elements.size()));

        return true;
    };
    if (!front.primitives.empty() && average(detail.findAttribute(eGeoAttribClassPrimitive, name), front.primitives)) {
        return true;
    }

    return average(detail.findAttribute(eGeoAttribClassPoint, name), front.points);
}

/** @brief The inverse of a frame frontFrame() made: its rotation transposed, then moved back. */
GeoMatrix4
inverseFrame(const GeoMatrix4& frame)
{
    GeoMatrix4 m = geoMatrixIdentity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r * 4 + c] = frame[c * 4 + r];
        }
    }
    for (int r = 0; r < 3; ++r) {
        m[r * 4 + 3] = -(m[r * 4] * frame[3] + m[r * 4 + 1] * frame[7] + m[r * 4 + 2] * frame[11]);
    }

    return m;
}

/** @brief The front transform @p t of the way from none to the full Transform page. */
GeoMatrix4
frontTransform(const GeoPolyExtrudeParams& params,
               double t)
{
    const auto part = [t](const std::array<double, 3>& v) {
        return Vec3 { v[0] * t, v[1] * t, v[2] * t };
    };
    const auto scaled = [t](const std::array<double, 3>& v) {
        return Vec3 { 1. + (v[0] - 1.) * t, 1. + (v[1] - 1.) * t, 1. + (v[2] - 1.) * t };
    };
    const GeoMatrix4 pre = geoComposeTransform(part(params.preTranslate), part(params.preRotate), scaled(params.preScale), part(params.preShear),
                                               { 0., 0., 0. }, { 0., 0., 0. }, params.preTransformOrder, params.preRotateOrder);
    const GeoMatrix4 transform = geoComposeTransform(part(params.translate), part(params.rotate), scaled(params.scale), part(params.shear),
                                                     params.pivotTranslate, params.pivotRotation, params.transformOrder, params.rotateOrder);

    return geoMatrixMultiply(transform, pre);
}

// A miter whose two edges fold back on each other would be unbounded; this caps it at ten
// times the inset.
constexpr double kMinMiterDenominator = 0.1;

/** @brief How one front moves, and where its new points are. */
struct FrontPlan {
    std::map<GeoOffset, std::size_t> slot;
    std::vector<Vec3> miter;
    std::vector<char> onBoundary;
    double insetLimit = std::numeric_limits<double>::infinity();
    // Inset, Distance, Twist (degrees) and Divisions with the front's local scales applied.
    double requestedInset = 0.;
    double inset = 0.;
    double distance = 0.;
    double twistDegrees = 0.;
    int divisions = 1;
    // Zero when the front has no local X axis attribute.
    Vec3 xAxis = { 0., 0., 0. };
    // Unit length, per point.
    std::vector<Vec3> direction;
    // Indexed by row, 0 to divisions; each value runs 0 to 1 along the spine.
    std::vector<double> fraction;
    std::vector<double> thickness;
    // Radians, per row.
    std::vector<double> twist;
    std::vector<GeoMatrix4> rowTransform;
    // Per row, for a curved spine only: where the straight extrusion would put the front's centre
    // and axes, and where the spine puts them instead.
    std::vector<Vec3> straightCentre;
    std::vector<GeoExtrudeAxes> straightAxes;
    std::vector<Vec3> spineOrigin;
    std::vector<GeoExtrudeAxes> spineAxes;
    std::vector<GeoOffset> frontPoint;
    std::vector<GeoOffset> firstRowPoint;
};

/** @brief Where a new element's attribute values come from. */
struct VertexSource {
    GeoOffset from = GeoIndexMap::kInvalidOffset;
    GeoOffset to = GeoIndexMap::kInvalidOffset;
    double t = 0.;
    bool hasUV = false;
    double u = 0.;
    double v = 0.;
};

enum NewPrimKindEnum {
    eNewPrimBack = 0,
    eNewPrimSide,
};

struct NewPrim {
    NewPrimKindEnum kind = eNewPrimBack;
    GeoOffset source = GeoIndexMap::kInvalidOffset;
};

/** @brief A vertex of @p prim that uses @p point, or kInvalidOffset. */
GeoOffset
vertexOfPoint(const GeoDetail& detail,
              GeoOffset prim,
              GeoOffset point)
{
    const GeoVertexRange range = detail.primitiveVertices(prim);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        if (detail.vertexPoint(v) == point) {
            return v;
        }
    }

    return GeoIndexMap::kInvalidOffset;
}

/** @brief Where a boundary edge sits along its loop, and the loop's lengths. */
struct EdgeLoopLengths {
    std::vector<double> start;
    std::vector<double> end;
    std::vector<std::size_t> loop;
    std::vector<double> loopLength;
    // Length of the loop in the incident polygons' texture space, zero when unknown.
    std::vector<double> loopIncidentUV;
};

/**
 * @brief Chains the boundary edges that meet end to start into loops and measures each edge's
 * start and end along its loop on the original geometry. Edges are visited in the order given,
 * with open runs starting at their first edge.
 **/
EdgeLoopLengths
measureBoundaryLoops(const GeoDetail& input,
                     const std::vector<GeoExtrudeBoundaryEdge>& boundary,
                     const GeoAttribute* uv)
{
    const std::size_t count = boundary.size();
    EdgeLoopLengths out;
    out.start.assign(count, 0.);
    out.end.assign(count, 0.);
    out.loop.assign(count, 0);

    std::map<GeoOffset, std::size_t> startingAt;
    std::set<GeoOffset> endingAt;
    for (std::size_t b = 0; b < count; ++b) {
        startingAt.emplace(boundary[b].from, b);
        endingAt.insert(boundary[b].to);
    }
    const auto uvDistance = [&](const GeoExtrudeBoundaryEdge& e) {
        if (!uv || e.fromVertex == GeoIndexMap::kInvalidOffset || e.toVertex == GeoIndexMap::kInvalidOffset) {
            return 0.;
        }
        std::vector<double> a(std::size_t(uv->desc().tupleSize));
        std::vector<double> b(a.size());
        geoReadNumeric(*uv, std::size_t(e.fromVertex), a);
        geoReadNumeric(*uv, std::size_t(e.toVertex), b);

        return std::hypot(b[0] - a[0], b[1] - a[1]);
    };

    std::vector<char> visited(count, 0);
    const auto walk = [&](std::size_t first) {
        const std::size_t id = out.loopLength.size();
        double length = 0.;
        double incident = 0.;
        std::size_t b = first;
        while (!visited[b]) {
            visited[b] = 1;
            const GeoExtrudeBoundaryEdge& e = boundary[b];
            out.loop[b] = id;
            out.start[b] = length;
            length += std::sqrt(dot(sub(input.pointPosition(e.to), input.pointPosition(e.from)), sub(input.pointPosition(e.to), input.pointPosition(e.from))));
            out.end[b] = length;
            incident += uvDistance(e);
            const auto next = startingAt.find(e.to);
            if (next == startingAt.end()) {
                break;
            }
            b = next->second;
        }
        out.loopLength.push_back(length);
        out.loopIncidentUV.push_back(incident);
    };
    for (std::size_t b = 0; b < count; ++b) {
        if (!visited[b] && !endingAt.count(boundary[b].from)) {
            walk(b);
        }
    }
    for (std::size_t b = 0; b < count; ++b) {
        if (!visited[b]) {
            walk(b);
        }
    }

    return out;
}

// Rows can sit far apart along a tight bend; carrying the axes through smaller steps keeps
// them from picking up a spurious twist.
constexpr int kTransportSubsteps = 16;

/**
 * @brief Fills each plan's rows: where along the spine they sit, their thickness, twist and front
 * transform, and for a curved spine the centres and axes that carry them along it.
 **/
void
planSpines(const GeoDetail& input,
           const GeoDetail* spine,
           const GeoPolyExtrudeParams& params,
           const std::vector<GeoExtrudeFront>& fronts,
           std::vector<FrontPlan>& plans,
           const std::function<void(const std::string&)>& warn)
{
    bool external = params.spineShape == eGeoPolyExtrudeSpineFromSecondInput;
    const bool curved = params.spineShape == eGeoPolyExtrudeSpineCurved;
    const bool curvatureSensitive = params.spacing == eGeoPolyExtrudeSpacingCurvatureSensitive;
    std::vector<Vec3> curvePoints;
    std::vector<std::vector<double>> curveChannels;
    std::vector<bool> curveFound;
    Vec3 curveStartTangent = { 0., 0., 0. };
    if (external) {
        const std::vector<std::string> names = { params.useThicknessAttribute ? params.thicknessAttribute : std::string(),
                                                 params.useTwistAttribute ? params.twistAttribute : std::string() };
        if (!spine || !geoExtrudeSpineFromCurve(*spine, params.reverseDirection, names, &curvePoints, &curveChannels, &curveFound)) {
            warn("The Spine input has no polyline or polygon to follow, so the extrusion is straight.");
            external = false;
        } else {
            curveStartTangent = GeoExtrudeSpine::polyline(curvePoints).tangent(0.);
        }
    }
    const bool thicknessFromCurve = external && curveFound[0];
    const bool twistFromCurve = external && curveFound[1];
    const double axialRadians = params.axialRotation * M_PI / 180.;
    const auto ramp = [](bool use, const std::function<double(double)>& curve, double t) {
        return use && curve ? curve(t) : 0.5;
    };
    const bool local = params.transformSpace == eGeoPolyExtrudeTransformSpaceLocal;

    for (std::size_t f = 0; f < fronts.size(); ++f) {
        const GeoExtrudeFront& front = fronts[f];
        FrontPlan& plan = plans[f];
        const int divisions = plan.divisions;
        const GeoMatrix4 frame = frontFrame(input, front, plan.xAxis);
        const GeoMatrix4 frameInverse = inverseFrame(frame);
        const GeoExtrudeAxes baseAxes = frameAxes(frame);
        const auto transformAt = [&](double t) {
            const GeoMatrix4 m = frontTransform(params, t);

            return local ? geoMatrixMultiply(frame, geoMatrixMultiply(m, frameInverse)) : m;
        };
        const auto straightCentreAt = [&](double t, const GeoMatrix4* m) {
            const Vec3 c = add(front.centre, mul(front.normal, plan.distance * t));

            return m ? geoTransformPoint(*m, c) : c;
        };
        const auto straightAxesAt = [&](const GeoMatrix4* m) {
            return m ? transformedAxes(*m, baseAxes) : baseAxes;
        };
        const GeoMatrix4 endTransform = params.transformExtrudedFront ? transformAt(1.) : geoMatrixIdentity();
        const GeoMatrix4* end = params.transformExtrudedFront ? &endTransform : nullptr;
        const Vec3 endCentre = straightCentreAt(1., end);
        const GeoExtrudeAxes endAxes = straightAxesAt(end);
        const bool hasNormal = dot(front.normal, front.normal) > 0.;

        GeoExtrudeSpine path;
        bool bent = false;
        bool rollToEnd = false;
        Vec3 startDirection = front.normal;
        std::function<Vec3(double)> direction;
        if (curved && hasNormal) {
            const Vec3 chord = sub(endCentre, front.centre);
            const double length = std::sqrt(dot(chord, chord));
            // The tangents follow the side the front moves to, so that a negative distance bends
            // back through the face instead of looping out in front of it.
            const double side = dot(chord, front.normal) < 0. ? -1. : 1.;
            const Vec3 d0 = mul(front.normal, side);
            const Vec3 d1 = mul(endAxes[2], side);
            const double backStiffness = std::clamp(params.backStiffness, 0., 1.);
            const double frontStiffness = std::clamp(params.frontStiffness, 0., 1.);
            const Vec3 t0 = add(mul(d0, length * params.backMagnitude * (1. - backStiffness)), mul(chord, backStiffness));
            const Vec3 t1 = add(mul(d1, length * params.frontMagnitude * (1. - frontStiffness)), mul(chord, frontStiffness));
            if (length > 1e-12) {
                path = GeoExtrudeSpine::hermite(front.centre, t0, endCentre, t1);
                bent = !path.isDegenerate();
                rollToEnd = true;
                startDirection = d0;
                direction = [&path](double t) {
                    return path.tangent(t);
                };
            }
        } else if (external && hasNormal) {
            std::vector<Vec3> placed;
            placed.reserve(curvePoints.size());
            for (const Vec3& q : curvePoints) {
                placed.push_back(add(front.centre, rotateAbout(sub(q, curvePoints.front()), curveStartTangent, axialRadians)));
            }
            path = GeoExtrudeSpine::polyline(placed, curveChannels);
            bent = !path.isDegenerate();
            const double backBlend = params.backBlend;
            const double frontBlend = params.frontBlend;
            const Vec3 backDirection = front.normal;
            const Vec3 frontDirection = endAxes[2];
            direction = [&path, backBlend, frontBlend, backDirection, frontDirection](double t) {
                const Vec3 along = path.tangent(t);
                const double back = backBlend > 0. ? std::clamp(1. - t / backBlend, 0., 1.) : 0.;
                const double toFront = frontBlend > 0. ? std::clamp(1. - (1. - t) / frontBlend, 0., 1.) : 0.;
                Vec3 blended = normalized(add(mul(along, 1. - back), mul(backDirection, back)));
                if (dot(blended, blended) == 0.) {
                    blended = along;
                }
                const Vec3 ending = normalized(add(mul(blended, 1. - toFront), mul(frontDirection, toFront)));

                return dot(ending, ending) > 0. ? ending : blended;
            };
        }

        plan.fraction = bent ? path.rowFractions(divisions, curvatureSensitive) : GeoExtrudeSpine().rowFractions(divisions, false);
        for (int row = 0; row <= divisions; ++row) {
            const double t = plan.fraction[std::size_t(row)];
            if (params.transformExtrudedFront) {
                plan.rowTransform.push_back(transformAt(t));
            }
            double thickness = params.thicknessScale * 2. * ramp(params.useThicknessRamp, params.thicknessRamp, t);
            if (thicknessFromCurve && bent) {
                thickness *= path.channel(0, t);
            }
            double degrees = plan.twistDegrees * t + params.rangeHalfWidth * (2. * ramp(params.useLocalTwistRamp, params.localTwistRamp, t) - 1.);
            if (twistFromCurve && bent) {
                degrees += params.rangeHalfWidth * path.channel(1, t);
            }
            plan.thickness.push_back(thickness);
            plan.twist.push_back(degrees * M_PI / 180.);
            if (bent) {
                const GeoMatrix4* m = plan.rowTransform.empty() ? nullptr : &plan.rowTransform.back();
                plan.straightCentre.push_back(straightCentreAt(t, m));
                plan.straightAxes.push_back(straightAxesAt(m));
                plan.spineOrigin.push_back(path.position(t));
            }
        }
        if (!bent) {
            continue;
        }

        std::vector<GeoExtrudeAxes> axes = geoExtrudeTransportAxes(direction, baseAxes, startDirection, plan.fraction, kTransportSubsteps);
        if (rollToEnd) {
            // Carrying the axes along the curve does not roll them, so whatever turn about the
            // spine the front transform asks for is spread evenly over the rows instead.
            const GeoExtrudeAxes& last = axes.back();
            const Vec3& z = last[2];
            const Vec3 target = normalized(sub(endAxes[0], mul(z, dot(endAxes[0], z))));
            if (dot(target, target) > 0.) {
                const double roll = std::atan2(dot(cross(last[0], target), z), dot(last[0], target));
                for (std::size_t r = 0; r < axes.size(); ++r) {
                    for (std::size_t k = 0; k < 2; ++k) {
                        axes[r][k] = rotateAbout(axes[r][k], axes[r][2], roll * plan.fraction[r]);
                    }
                }
            }
        }
        plan.spineAxes = std::move(axes);
    }
}
} // anonymous namespace

bool
GeoPolyExtrude::extrude(GeoDetailBuilder& builder,
                        const GeoDetail* spine,
                        const GeoPolyExtrudeParams& params,
                        std::string* error,
                        std::vector<std::string>* warnings)
{
    const auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }

        return false;
    };

    const GeoDetail input = builder.detail();

    GeoGroupTypeEnum groupType = eGeoGroupTypePrimitives;
    if (!isBlank(params.group)) {
        const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePrimitives, eGeoGroupTypeEdges };
        if (!geoGuessGroupType(input, params.group, allowed, eGeoGroupTypePrimitives, &groupType, error)) {
            return false;
        }
    }
    const bool edgeMode = groupType == eGeoGroupTypeEdges;

    for (std::string_view term : geoSplitPattern(params.group)) {
        while (!term.empty() && (term.front() == '!' || term.front() == '^')) {
            term.remove_prefix(1);
        }
        if (term.empty() || !geoIsValidAttribName(term)) {
            continue;
        }
        if (edgeMode) {
            if (!isPointPath(term) && !input.findEdgeGroup(term)) {
                return fail("The geometry has no edge group named '" + std::string(term) + "'.");
            }
        } else if (!input.findGroup(eGeoAttribClassPrimitive, term)) {
            return fail("The geometry has no primitive group named '" + std::string(term) + "'.");
        }
    }
    const bool splitting = params.useSplitGroup && params.divideInto == eGeoExtrudeDivideConnectedComponents && !isBlank(params.splitGroup);
    GeoElementMask mask;
    std::vector<GeoExtrudeFront> fronts;
    if (edgeMode) {
        std::set<GeoEdge> edges;
        if (!geoSelectEdges(input, params.group, &edges, error)) {
            return false;
        }
        GeoElementMask splitPoints;
        if (splitting && !geoSelectElements(input, eGeoAttribClassPoint, params.splitGroup, &splitPoints, error)) {
            return false;
        }
        fronts = geoExtrudeEdgeFronts(input, edges, splitPoints, params.divideInto);
    } else {
        if (!geoSelectElements(input, eGeoAttribClassPrimitive, params.group, &mask, error)) {
            return false;
        }
        std::set<GeoEdge> splitEdges;
        if (splitting && !geoSelectEdges(input, params.splitGroup, &splitEdges, error)) {
            return false;
        }
        fronts = geoExtrudeFronts(input, mask, splitEdges, params.divideInto);
    }
    const auto warn = [&](const std::string& why) {
        if (warnings && std::find(warnings->begin(), warnings->end(), why) == warnings->end()) {
            warnings->push_back(why);
        }
    };
    if (!edgeMode && !isBlank(params.group)) {
        GeoElementMask skipped(mask.size(), 0);
        bool anySkipped = false;
        input.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const std::size_t off = std::size_t(prim);
            if (off < mask.size() && mask[off]
                && (input.primitiveType(prim) != eGeoPrimitivePolygon || input.primitiveVertices(prim).count < 3)) {
                skipped[off] = 1;
                anySkipped = true;
            }
        });
        if (anySkipped) {
            warn("Only polygons with three or more points extrude; these primitives in Group were skipped: "
                 + geoEncodePattern(input, eGeoAttribClassPrimitive, skipped));
        }
    }

    std::vector<FrontPlan> plans(fronts.size());
    for (std::size_t f = 0; f < fronts.size(); ++f) {
        GeoExtrudeFront& front = fronts[f];
        FrontPlan& plan = plans[f];
        plan.requestedInset = params.inset;
        plan.distance = params.distance;
        plan.twistDegrees = params.twist;
        plan.divisions = std::max(1, params.divisions);
        const auto local = [&](bool use, const std::string& name, int components, Vec3* value) {
            if (!use || isBlank(name)) {
                return false;
            }
            if (frontAttributeAverage(input, front, name, components, value)) {
                return true;
            }
            warn("'" + name + "' is not a numeric primitive or point attribute with " + std::to_string(components) + (components == 1 ? " component" : " components") + "; it has no effect.");

            return false;
        };
        Vec3 value;
        if (local(params.useDistanceScale, params.distanceScale, 1, &value)) {
            plan.distance *= value[0];
        }
        if (local(params.useInsetScale, params.insetScale, 1, &value)) {
            plan.requestedInset *= value[0];
        }
        if (local(params.useTwistScale, params.twistScale, 1, &value)) {
            plan.twistDegrees *= value[0];
        }
        if (local(params.useDivisionsScale, params.divisionsScale, 1, &value)) {
            const double scaled = std::round(double(plan.divisions) * value[0]);
            // Clamped only so that the conversion to int is defined.
            plan.divisions = scaled >= 1. ? int(std::min(scaled, double(std::numeric_limits<int>::max() / 2))) : 1;
        }
        if (local(params.useZDirection, params.zDirection, 3, &value)) {
            const Vec3 z = normalized(value);
            if (dot(z, z) > 0.) {
                front.normal = z;
                if (edgeMode) {
                    front.directions.assign(front.points.size(), z);
                }
            }
        }
        if (local(params.useXDirection, params.xDirection, 3, &value)) {
            plan.xAxis = value;
        }
        if (local(params.useCenter, params.center, 3, &value)) {
            front.centre = value;
        }
    }

    std::vector<Vec3> pointNormals;
    const bool pointNormalMode = params.extrusionMode == eGeoPolyExtrudeModePointNormal;
    if (pointNormalMode && !readPointNormals(input, &pointNormals)) {
        // On a copy, so the output keeps the N attributes it had.
        GeoDetailBuilder scratch(input);
        GeoNormalsParams normalParams;
        normalParams.target = eGeoNormalsTargetPoints;
        if (!GeoNormals::computeNormals(scratch, normalParams, error)) {
            return false;
        }
        if (!readPointNormals(scratch.detail(), &pointNormals)) {
            pointNormals.assign(input.elementOffsetSize(eGeoAttribClassPoint), Vec3 { 0., 0., 0. });
        }
    }

    const std::pair<bool, const std::string*> outputGroups[] = {
        { params.useFrontGroup, &params.frontGroup },
        { params.useBackGroup, &params.backGroup },
        { params.useSideGroup, &params.sideGroup },
        { params.useFrontBoundaryGroup, &params.frontBoundaryGroup },
        { params.useBackBoundaryGroup, &params.backBoundaryGroup },
    };
    for (const auto& [use, name] : outputGroups) {
        if (use && !geoIsValidAttribName(*name)) {
            return fail("'" + *name + "' is not a valid group name.");
        }
    }

    const bool buildFront = edgeMode ? params.outputSide : (params.outputFront || params.outputSide);
    const auto rowsBetween = [&](std::size_t f) {
        return params.outputSide ? GeoIndex(plans[f].divisions - 1) : GeoIndex(0);
    };

    for (std::size_t f = 0; f < fronts.size(); ++f) {
        const GeoExtrudeFront& front = fronts[f];
        FrontPlan& plan = plans[f];
        for (std::size_t i = 0; i < front.points.size(); ++i) {
            plan.slot.emplace(front.points[i], i);
        }
        plan.miter.assign(front.points.size(), Vec3 { 0., 0., 0. });
        plan.onBoundary.assign(front.points.size(), 0);
        plan.direction.assign(front.points.size(), front.normal);
        for (std::size_t i = 0; i < front.points.size(); ++i) {
            if (pointNormalMode) {
                const std::size_t p = std::size_t(front.points[i]);
                plan.direction[i] = p < pointNormals.size() ? pointNormals[p] : Vec3 { 0., 0., 0. };
            } else if (edgeMode) {
                plan.direction[i] = front.directions[i];
            }
        }
        if (edgeMode) {
            plan.onBoundary.assign(front.points.size(), 1);
            continue;
        }

        std::vector<Vec3> inward(front.points.size(), Vec3 { 0., 0., 0. });
        std::vector<Vec3> outward(front.points.size(), Vec3 { 0., 0., 0. });
        std::vector<Vec3> planarEdges;
        planarEdges.reserve(front.boundary.size());
        for (const GeoExtrudeBoundaryEdge& be : front.boundary) {
            const Vec3 e = sub(input.pointPosition(be.to), input.pointPosition(be.from));
            const Vec3 planar = sub(e, mul(front.normal, dot(e, front.normal)));
            planarEdges.push_back(planar);
            const Vec3 m = normalized(cross(front.normal, planar));
            const std::size_t a = plan.slot.at(be.from);
            const std::size_t b = plan.slot.at(be.to);
            outward[a] = add(outward[a], m);
            inward[b] = add(inward[b], m);
            plan.onBoundary[a] = 1;
            plan.onBoundary[b] = 1;
        }
        for (std::size_t i = 0; i < front.points.size(); ++i) {
            if (!plan.onBoundary[i]) {
                continue;
            }
            Vec3 m1 = normalized(inward[i]);
            Vec3 m2 = normalized(outward[i]);
            if (dot(m1, m1) == 0.) {
                m1 = m2;
            }
            if (dot(m2, m2) == 0.) {
                m2 = m1;
            }
            plan.miter[i] = mul(add(m1, m2), 1. / std::max(1. + dot(m1, m2), kMinMiterDenominator));
        }
        for (std::size_t k = 0; k < front.boundary.size(); ++k) {
            const GeoExtrudeBoundaryEdge& be = front.boundary[k];
            const Vec3& e = planarEdges[k];
            const double lengthSquared = dot(e, e);
            const double shrink = dot(sub(plan.miter[plan.slot.at(be.to)], plan.miter[plan.slot.at(be.from)]), e);
            if (lengthSquared <= 0. || std::abs(shrink) < 1e-12) {
                continue;
            }
            const double collapse = -lengthSquared / shrink;
            if (collapse * plan.requestedInset > 0. && std::abs(collapse) < std::abs(plan.insetLimit)) {
                plan.insetLimit = collapse;
            }
        }
    }

    double commonLimit = std::numeric_limits<double>::infinity();
    for (const FrontPlan& plan : plans) {
        commonLimit = std::min(commonLimit, std::abs(plan.insetLimit));
    }
    for (FrontPlan& plan : plans) {
        double magnitude = std::abs(plan.requestedInset);
        if (params.limitInsetting) {
            magnitude = std::min(magnitude, params.useCommonLimit ? commonLimit : std::abs(plan.insetLimit));
        }
        plan.inset = edgeMode ? 0. : (plan.requestedInset < 0. ? -magnitude : magnitude);
    }

    planSpines(input, spine, params, fronts, plans, warn);

    const auto rowPosition = [&](std::size_t f, std::size_t i, int row) {
        const GeoExtrudeFront& front = fronts[f];
        const FrontPlan& plan = plans[f];
        const std::size_t r = std::size_t(row);
        const double t = plan.fraction[r];
        const Vec3 inset = add(input.pointPosition(front.points[i]), mul(plan.miter[i], t * plan.inset));
        const Vec3 scaled = plan.thickness[r] == 1. ? inset : add(front.centre, mul(sub(inset, front.centre), plan.thickness[r]));
        const Vec3 turned = add(front.centre, rotateAbout(sub(scaled, front.centre), front.normal, plan.twist[r]));
        const Vec3 moved = add(turned, mul(plan.direction[i], plan.distance * t));
        const Vec3 straight = plan.rowTransform.empty() ? moved : geoTransformPoint(plan.rowTransform[r], moved);
        if (plan.spineAxes.empty()) {
            return straight;
        }
        // The point keeps its place relative to the straight extrusion's centre and axes, carried
        // over to the spine's.
        const Vec3 offset = sub(straight, plan.straightCentre[r]);
        Vec3 placed = plan.spineOrigin[r];
        for (std::size_t k = 0; k < 3; ++k) {
            placed = add(placed, mul(plan.spineAxes[r][k], dot(plan.straightAxes[r][k], offset)));
        }

        return placed;
    };

    std::vector<GeoOffset> newPointSource;
    std::vector<Vec3> newPointPosition;
    GeoIndex newPointCount = 0;
    if (buildFront) {
        for (std::size_t f = 0; f < fronts.size(); ++f) {
            newPointCount += GeoIndex(fronts[f].points.size());
            for (const char boundary : plans[f].onBoundary) {
                newPointCount += boundary ? rowsBetween(f) : 0;
            }
        }
    }
    const GeoOffset firstNewPoint = builder.appendPoints(newPointCount);
    if (buildFront) {
        GeoOffset next = firstNewPoint;
        for (std::size_t f = 0; f < fronts.size(); ++f) {
            const GeoExtrudeFront& front = fronts[f];
            FrontPlan& plan = plans[f];
            plan.frontPoint.assign(front.points.size(), GeoIndexMap::kInvalidOffset);
            plan.firstRowPoint.assign(front.points.size(), GeoIndexMap::kInvalidOffset);
            for (std::size_t i = 0; i < front.points.size(); ++i) {
                plan.frontPoint[i] = next++;
                newPointSource.push_back(front.points[i]);
                newPointPosition.push_back(rowPosition(f, i, plan.divisions));
            }
            if (rowsBetween(f) == 0) {
                continue;
            }
            for (std::size_t i = 0; i < front.points.size(); ++i) {
                if (!plan.onBoundary[i]) {
                    continue;
                }
                plan.firstRowPoint[i] = next;
                for (int row = 1; row < plan.divisions; ++row) {
                    ++next;
                    newPointSource.push_back(front.points[i]);
                    newPointPosition.push_back(rowPosition(f, i, row));
                }
            }
        }
    }
    {
        std::vector<GeoAttribute*> pointAttributes;
        for (std::size_t a = 0; a < input.attributeCount(eGeoAttribClassPoint); ++a) {
            const std::string& name = input.attribute(eGeoAttribClassPoint, a).name();
            if (name != GeoDetail::kPositionName) {
                pointAttributes.push_back(builder.attributeForWriting(eGeoAttribClassPoint, name));
            }
        }
        for (std::size_t k = 0; k < newPointSource.size(); ++k) {
            const GeoOffset q = firstNewPoint + GeoOffset(k);
            for (GeoAttribute* attribute : pointAttributes) {
                attribute->copyElement(std::size_t(q), std::size_t(newPointSource[k]));
            }
            builder.setPointPosition(q, newPointPosition[k][0], newPointPosition[k][1], newPointPosition[k][2]);
        }
    }

    const auto rowPoint = [&](std::size_t f, GeoOffset point, int row) {
        const FrontPlan& plan = plans[f];
        const std::size_t i = plan.slot.at(point);
        if (row == 0) {
            return point;
        }
        if (row == plan.divisions) {
            return plan.frontPoint[i];
        }

        return plan.firstRowPoint[i] + GeoOffset(row - 1);
    };

    const auto pointPositionOf = [&](GeoOffset point) {
        return point >= firstNewPoint ? newPointPosition[std::size_t(point - firstNewPoint)] : input.pointPosition(point);
    };
    const GeoAttribute* sideUVAttribute = nullptr;
    if (params.outputSide && params.generateSideUVs) {
        const GeoAttribute* uv = input.findAttribute(eGeoAttribClassVertex, "uv");
        if (uv && geoIsNumeric(*uv) && uv->desc().tupleSize >= 2) {
            sideUVAttribute = uv;
        }
    }

    std::map<GeoEdge, std::vector<GeoOffset>> edgeFaces;
    if (params.outputSide && input.attributeCount(eGeoAttribClassVertex) > 0) {
        geoForEachEdge(input, [&](const GeoEdge& edge, GeoOffset prim) {
            edgeFaces[edge].push_back(prim);
        });
    }
    const auto baseVertex = [&](GeoOffset face, GeoOffset from, GeoOffset to, GeoOffset point, GeoOffset fallback) {
        const auto it = edgeFaces.find(GeoEdge(from, to));
        if (it == edgeFaces.end()) {
            return fallback;
        }
        GeoOffset chosen = GeoIndexMap::kInvalidOffset;
        for (const GeoOffset other : it->second) {
            if (other == face) {
                continue;
            }
            const bool unselected = std::size_t(other) >= mask.size() || !mask[std::size_t(other)];
            if (chosen == GeoIndexMap::kInvalidOffset || unselected) {
                chosen = other;
            }
            if (unselected) {
                break;
            }
        }
        if (chosen == GeoIndexMap::kInvalidOffset) {
            return fallback;
        }
        const GeoOffset v = vertexOfPoint(input, chosen, point);

        return v == GeoIndexMap::kInvalidOffset ? fallback : v;
    };

    std::vector<NewPrim> newPrims;
    std::vector<std::int32_t> vertexCounts;
    std::vector<GeoOffset> newPrimPoints;
    std::vector<VertexSource> newVertexSources;
    std::vector<GeoEdge> frontBoundaryEdges;
    std::vector<GeoEdge> backBoundaryEdges;
    for (std::size_t f = 0; f < fronts.size(); ++f) {
        const GeoExtrudeFront& front = fronts[f];
        const int divisions = plans[f].divisions;
        if (params.outputBack) {
            for (const GeoOffset prim : front.primitives) {
                const GeoVertexRange range = input.primitiveVertices(prim);
                newPrims.push_back({ eNewPrimBack, prim });
                vertexCounts.push_back(std::int32_t(range.count));
                for (GeoOffset j = range.count - 1; j >= 0; --j) {
                    const GeoOffset v = range.start + j;
                    newPrimPoints.push_back(input.vertexPoint(v));
                    newVertexSources.push_back({ v, v, 0. });
                }
            }
        }
        EdgeLoopLengths loops;
        std::vector<std::vector<double>> rowDistance;
        std::vector<double> loopExtrusion;
        if (sideUVAttribute && params.outputSide) {
            loops = measureBoundaryLoops(input, front.boundary, sideUVAttribute);
            loopExtrusion.assign(loops.loopLength.size(), 0.);
            rowDistance.resize(front.boundary.size());
            for (std::size_t b = 0; b < front.boundary.size(); ++b) {
                const GeoExtrudeBoundaryEdge& be = front.boundary[b];
                std::vector<double>& cumulative = rowDistance[b];
                cumulative.assign(std::size_t(divisions) + 1, 0.);
                Vec3 previousFrom = pointPositionOf(rowPoint(f, be.from, 0));
                Vec3 previousTo = pointPositionOf(rowPoint(f, be.to, 0));
                for (int row = 1; row <= divisions; ++row) {
                    const Vec3 currentFrom = pointPositionOf(rowPoint(f, be.from, row));
                    const Vec3 currentTo = pointPositionOf(rowPoint(f, be.to, row));
                    const Vec3 stepFrom = sub(currentFrom, previousFrom);
                    const Vec3 stepTo = sub(currentTo, previousTo);
                    cumulative[std::size_t(row)] = cumulative[std::size_t(row - 1)] + 0.5 * (std::sqrt(dot(stepFrom, stepFrom)) + std::sqrt(dot(stepTo, stepTo)));
                    previousFrom = currentFrom;
                    previousTo = currentTo;
                }
                loopExtrusion[loops.loop[b]] = std::max(loopExtrusion[loops.loop[b]], cumulative.back());
            }
        }
        std::size_t boundaryIndex = 0;
        for (const GeoExtrudeBoundaryEdge& be : front.boundary) {
            const std::size_t b = boundaryIndex++;
            if (buildFront) {
                frontBoundaryEdges.emplace_back(rowPoint(f, be.from, divisions), rowPoint(f, be.to, divisions));
            }
            if ((params.outputBack && !edgeMode) || params.outputSide) {
                backBoundaryEdges.emplace_back(be.from, be.to);
            }
            if (!params.outputSide) {
                continue;
            }
            const GeoOffset baseFrom = baseVertex(be.primitive, be.from, be.to, be.from, be.fromVertex);
            const GeoOffset baseTo = baseVertex(be.primitive, be.from, be.to, be.to, be.toVertex);
            for (int row = 0; row < divisions; ++row) {
                const double t0 = plans[f].fraction[std::size_t(row)];
                const double t1 = plans[f].fraction[std::size_t(row + 1)];
                newPrims.push_back({ eNewPrimSide, be.primitive });
                vertexCounts.push_back(4);
                newPrimPoints.push_back(rowPoint(f, be.from, row));
                newPrimPoints.push_back(rowPoint(f, be.to, row));
                newPrimPoints.push_back(rowPoint(f, be.to, row + 1));
                newPrimPoints.push_back(rowPoint(f, be.from, row + 1));
                newVertexSources.push_back({ baseFrom, be.fromVertex, t0 });
                newVertexSources.push_back({ baseTo, be.toVertex, t0 });
                newVertexSources.push_back({ baseTo, be.toVertex, t1 });
                newVertexSources.push_back({ baseFrom, be.fromVertex, t1 });
                if (sideUVAttribute) {
                    const std::size_t loop = loops.loop[b];
                    const double v0 = rowDistance[b][std::size_t(row)];
                    const double v1 = rowDistance[b][std::size_t(row + 1)];
                    double u0 = loops.start[b];
                    double u1 = loops.end[b];
                    double w0 = v0;
                    double w1 = v1;
                    const double loopLength = loops.loopLength[loop];
                    const double extrusionLength = loopExtrusion[loop];
                    if (params.uvStyle == eGeoPolyExtrudeUVStyleUnitSquare) {
                        u0 = 0.;
                        u1 = 1.;
                        w0 = 0.;
                        w1 = 1.;
                    } else {
                        double scaleU = 1.;
                        double scaleV = 1.;
                        if (params.uvScaling == eGeoPolyExtrudeUVScalingFitUnitSquare) {
                            scaleU = loopLength > 0. ? 1. / loopLength : 1.;
                            scaleV = extrusionLength > 0. ? 1. / extrusionLength : 1.;
                            if (params.uvStyle == eGeoPolyExtrudeUVStyleProportional) {
                                scaleU = scaleV = 1. / std::max({ loopLength, extrusionLength, std::numeric_limits<double>::min() });
                            }
                        } else if (params.uvScaling == eGeoPolyExtrudeUVScalingMatchIncident && loopLength > 0. && loops.loopIncidentUV[loop] > 0.) {
                            scaleU = scaleV = loops.loopIncidentUV[loop] / loopLength;
                        }
                        u0 *= scaleU;
                        u1 *= scaleU;
                        w0 *= scaleV;
                        w1 *= scaleV;
                    }
                    const double us[4] = { u0, u1, u1, u0 };
                    const double vs[4] = { w0, w0, w1, w1 };
                    for (std::size_t k = 0; k < 4; ++k) {
                        VertexSource& vs4 = newVertexSources[newVertexSources.size() - 4 + k];
                        vs4.hasUV = true;
                        vs4.u = us[k];
                        vs4.v = vs[k];
                    }
                }
            }
        }
    }

    GeoOffset firstNewPrim = GeoIndexMap::kInvalidOffset;
    if (!newPrims.empty()) {
        firstNewPrim = builder.appendPrimitives(eGeoPrimitivePolygon, vertexCounts, newPrimPoints);
        std::vector<GeoAttribute*> primAttributes;
        for (std::size_t a = 0; a < input.attributeCount(eGeoAttribClassPrimitive); ++a) {
            primAttributes.push_back(builder.attributeForWriting(eGeoAttribClassPrimitive, input.attribute(eGeoAttribClassPrimitive, a).name()));
        }
        std::vector<std::pair<const GeoAttribute*, GeoAttribute*>> vertexAttributes;
        for (std::size_t a = 0; a < input.attributeCount(eGeoAttribClassVertex); ++a) {
            const GeoAttribute& source = input.attribute(eGeoAttribClassVertex, a);
            vertexAttributes.emplace_back(&source, builder.attributeForWriting(eGeoAttribClassVertex, source.name()));
        }
        GeoAttribute* uvDestination = sideUVAttribute ? builder.attributeForWriting(eGeoAttribClassVertex, "uv") : nullptr;
        std::size_t vertexIndex = 0;
        for (std::size_t k = 0; k < newPrims.size(); ++k) {
            const GeoOffset prim = firstNewPrim + GeoOffset(k);
            for (GeoAttribute* attribute : primAttributes) {
                attribute->copyElement(std::size_t(prim), std::size_t(newPrims[k].source));
            }
            const GeoVertexRange range = builder.detail().primitiveVertices(prim);
            for (GeoOffset j = 0; j < range.count; ++j, ++vertexIndex) {
                const VertexSource& vs = newVertexSources[vertexIndex];
                const std::size_t v = std::size_t(range.start + j);
                for (const auto& [source, destination] : vertexAttributes) {
                    if (vs.from == vs.to || vs.t <= 0.) {
                        geoCopyElement(*destination, v, *source, std::size_t(vs.from));
                    } else if (vs.t >= 1.) {
                        geoCopyElement(*destination, v, *source, std::size_t(vs.to));
                    } else {
                        const GeoOffset offsets[2] = { vs.from, vs.to };
                        const double weights[2] = { 1. - vs.t, vs.t };
                        geoBlendElement(*destination, v, *source, offsets, weights);
                    }
                }
                if (vs.hasUV) {
                    std::vector<double> value(std::size_t(uvDestination->desc().tupleSize));
                    geoReadNumeric(*uvDestination, v, value);
                    value[0] = vs.u;
                    value[1] = vs.v;
                    geoWriteNumeric(*uvDestination, v, value);
                }
            }
        }
    }

    if (params.outputFront) {
        for (std::size_t f = 0; f < fronts.size(); ++f) {
            for (const GeoOffset prim : fronts[f].primitives) {
                const GeoVertexRange range = input.primitiveVertices(prim);
                for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                    builder.setVertexPoint(v, rowPoint(f, input.vertexPoint(v), plans[f].divisions));
                }
            }
        }
    }

    if (params.copyPrimitiveGroups && !newPrims.empty()) {
        for (const std::string& name : input.groupNames(eGeoAttribClassPrimitive)) {
            const GeoElementGroup* group = input.findGroup(eGeoAttribClassPrimitive, name);
            GeoElementGroup* destination = builder.groupForWriting(eGeoAttribClassPrimitive, name);
            for (std::size_t k = 0; k < newPrims.size(); ++k) {
                if (group->contains(newPrims[k].source)) {
                    destination->add(firstNewPrim + GeoOffset(k));
                }
            }
        }
    }
    if (params.copyPointGroups && !newPointSource.empty()) {
        for (const std::string& name : input.groupNames(eGeoAttribClassPoint)) {
            const GeoElementGroup* group = input.findGroup(eGeoAttribClassPoint, name);
            GeoElementGroup* destination = builder.groupForWriting(eGeoAttribClassPoint, name);
            for (std::size_t k = 0; k < newPointSource.size(); ++k) {
                if (group->contains(newPointSource[k])) {
                    destination->add(firstNewPoint + GeoOffset(k));
                }
            }
        }
    }
    if (params.copyEdgeGroups && buildFront) {
        for (const std::string& name : input.edgeGroupNames()) {
            const GeoEdgeGroup* group = input.findEdgeGroup(name);
            std::vector<GeoEdge> added;
            for (std::size_t f = 0; f < fronts.size(); ++f) {
                const int divisions = plans[f].divisions;
                if (params.outputFront) {
                    for (const GeoOffset prim : fronts[f].primitives) {
                        geoForEachPrimitiveEdge(input, prim, [&](const GeoEdge& edge) {
                            if (group->contains(edge.p0, edge.p1)) {
                                added.emplace_back(rowPoint(f, edge.p0, divisions), rowPoint(f, edge.p1, divisions));
                            }
                        });
                    }
                }
                if (params.outputSide) {
                    for (const GeoExtrudeBoundaryEdge& be : fronts[f].boundary) {
                        if (group->contains(be.from, be.to)) {
                            for (int row = 1; row <= divisions; ++row) {
                                added.emplace_back(rowPoint(f, be.from, row), rowPoint(f, be.to, row));
                            }
                        }
                    }
                }
            }
            if (!added.empty()) {
                std::sort(added.begin(), added.end());
                added.erase(std::unique(added.begin(), added.end()), added.end());
                builder.edgeGroupForWriting(name)->add(added);
            }
        }
    }

    const auto elementGroup = [&](bool use, const std::string& name, GeoAttribClassEnum cls) -> GeoElementGroup* {
        if (!use) {
            return nullptr;
        }
        GeoElementGroup& group = builder.addGroup(cls, name);
        if (!params.preserveGroups) {
            group.clear();
        }

        return &group;
    };
    const auto edgeGroup = [&](bool use, const std::string& name, std::vector<GeoEdge>& edges) {
        if (!use) {
            return;
        }
        GeoEdgeGroup& group = builder.addEdgeGroup(name);
        if (!params.preserveGroups) {
            group.clear();
        }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        group.add(edges);
    };
    if (GeoElementGroup* group = elementGroup(params.useFrontGroup, params.frontGroup, eGeoAttribClassPrimitive)) {
        if (params.outputFront) {
            for (const GeoExtrudeFront& front : fronts) {
                group->add(front.primitives);
            }
        }
    }
    GeoElementGroup* backGroup = elementGroup(params.useBackGroup, params.backGroup, eGeoAttribClassPrimitive);
    GeoElementGroup* sideGroup = elementGroup(params.useSideGroup, params.sideGroup, eGeoAttribClassPrimitive);
    for (std::size_t k = 0; k < newPrims.size(); ++k) {
        GeoElementGroup* group = newPrims[k].kind == eNewPrimBack ? backGroup : sideGroup;
        if (group) {
            group->add(firstNewPrim + GeoOffset(k));
        }
    }
    edgeGroup(params.useFrontBoundaryGroup, params.frontBoundaryGroup, frontBoundaryEdges);
    edgeGroup(params.useBackBoundaryGroup, params.backBoundaryGroup, backBoundaryEdges);

    std::vector<GeoOffset> unusedCandidates;
    for (const GeoExtrudeFront& front : fronts) {
        unusedCandidates.insert(unusedCandidates.end(), front.points.begin(), front.points.end());
    }
    for (GeoIndex k = 0; k < newPointCount; ++k) {
        unusedCandidates.push_back(firstNewPoint + GeoOffset(k));
    }
    if (!params.outputFront) {
        std::vector<GeoOffset> frontPrims;
        for (const GeoExtrudeFront& front : fronts) {
            frontPrims.insert(frontPrims.end(), front.primitives.begin(), front.primitives.end());
        }
        builder.deletePrimitives(frontPrims);
    }
    builder.deletePoints(unusedCandidates, eGeoPointDeleteKeepReferenced);

    if (params.addVertexNormals) {
        std::set<GeoEdge> hardEdges;
        if (params.cuspAllFrontBoundaryEdges) {
            hardEdges.insert(frontBoundaryEdges.begin(), frontBoundaryEdges.end());
        }
        if (params.cuspAllBackBoundaryEdges) {
            hardEdges.insert(backBoundaryEdges.begin(), backBoundaryEdges.end());
        }
        GeoNormalsParams normals;
        normals.target = eGeoNormalsTargetVertices;
        normals.weighting = eGeoNormalsWeightingArea;
        normals.cuspAngleDegrees = params.cuspAngle;
        normals.hardEdges = &hardEdges;

        return GeoNormals::computeNormals(builder, normals, error);
    }

    return true;
}

GeoPolyExtrude::GeoPolyExtrude(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPolyExtrude::~GeoPolyExtrude()
{
}

const NodeSpec*
GeoPolyExtrude::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint = QString())
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

std::vector<ChoiceOption>
transformOrderOptions()
{
    return {
        ChoiceOption("srt", "Scale Rot Trans", ""),
        ChoiceOption("str", "Scale Trans Rot", ""),
        ChoiceOption("rst", "Rot Scale Trans", ""),
        ChoiceOption("rts", "Rot Trans Scale", ""),
        ChoiceOption("tsr", "Trans Scale Rot", ""),
        ChoiceOption("trs", "Trans Rot Scale", ""),
    };
}

std::vector<ChoiceOption>
rotateOrderOptions()
{
    return {
        ChoiceOption("xyz", "Rx Ry Rz", ""),
        ChoiceOption("xzy", "Rx Rz Ry", ""),
        ChoiceOption("yxz", "Ry Rx Rz", ""),
        ChoiceOption("yzx", "Ry Rz Rx", ""),
        ChoiceOption("zxy", "Rz Rx Ry", ""),
        ChoiceOption("zyx", "Rz Ry Rx", ""),
    };
}

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

std::array<double, 3>
vectorAt(const KnobDoubleWPtr& knob,
         const std::array<double, 3>& fallback,
         double time,
         ViewSpec view)
{
    std::array<double, 3> v = fallback;
    if (const KnobDoublePtr locked = knob.lock()) {
        for (int d = 0; d < 3; ++d) {
            v[d] = locked->getValueAtTime(time, d, view);
        }
    }

    return v;
}

template <typename E>
E
choiceAt(const KnobChoiceWPtr& knob,
         E fallback,
         E last,
         double time,
         ViewSpec view)
{
    return (E)std::clamp(valueAt<int>(knob, (int)fallback, time, view), 0, (int)last);
}
} // anonymous namespace

void
GeoPolyExtrude::initializeKnobs()
{
    KnobPagePtr page;
    GeoAttribOps::GeoOpsKnobParent parent = page;

    const auto addString = [&](const QString& label, const char* name, const QString& hint, const char* def) {
        KnobStringPtr k = createKnob<KnobString>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        if (def && *def) {
            k->setDefaultValue(def);
        }
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addBool = [&](const QString& label, const char* name, const QString& hint, bool def) {
        KnobBoolPtr k = createKnob<KnobBool>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->setDefaultValue(def);
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addChoice = [&](const QString& label, const char* name, const QString& hint, const std::vector<ChoiceOption>& options) {
        KnobChoicePtr k = createKnob<KnobChoice>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->populateChoices(options);
        k->setDefaultValue(0);
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addDouble = [&](const QString& label, const char* name, const QString& hint, int dimension, double def) {
        KnobDoublePtr k = createKnob<KnobDouble>(label.toStdString(), dimension);
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        for (int d = 0; d < dimension; ++d) {
            k->setDefaultValue(def, d);
        }
        parent.addKnob(k);

        return k;
    };
    const auto addRamp = [&](const QString& label, const char* name, const QString& hint) {
        KnobParametricPtr k = createKnob<KnobParametric>(label.toStdString(), 1);
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->setParametricRange(0., 1.);
        k->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
        for (const double key : { 0., 1. }) {
            StatusEnum stat = k->addControlPoint(eValueChangedReasonPluginEdited, 0, key, 0.5, eKeyframeTypeLinear);
            Q_UNUSED(stat);
        }
        k->setDefaultCurvesFromCurves();
        parent.addKnob(k);

        return k;
    };

    page = createKnob<KnobPage>(tr("Extrusion").toStdString());
    parent = page;
    _group = addString(tr("Group"), kGeoPolyExtrudeParamGroup,
                       tr("The polygons or edges to extrude. Polygons are picked with a primitive group pattern: numbers and "
                          "ranges (0-10, 0-20:2), group names, @attribute comparisons, ^ to remove from the selection and ! to "
                          "invert a term. Edges are picked with point paths (p3-4-5) and edge group names, and extrude into "
                          "sheets of side polygons. Empty for every polygon. A group name that does not exist is an error."),
                       "");
    _divideInto = addChoice(tr("Divide Into"), kGeoPolyExtrudeParamDivideInto, tr("How the selected polygons gather into fronts that extrude together."),
                            { option("connectedComponents", tr("Connected Components"), tr("Polygons sharing an edge extrude as one front.")),
                              option("individualElements", tr("Individual Elements"), tr("Every polygon extrudes on its own.")) });
    _useSplitGroup = addBool(tr("Use Split Group"), kGeoPolyExtrudeParamUseSplitGroup,
                             tr("Splits connected polygons or edges into separate fronts at Split Group."), false);
    _splitGroup = addString(tr("Split Group"), kGeoPolyExtrudeParamSplitGroup,
                            tr("Where fronts are split. Extruding polygons, the edges they are split along, as an edge group pattern: "
                               "point paths (p3-4-5), edge group names and @attribute comparisons. Extruding edges, the points they "
                               "are split at, as a point group pattern. Empty splits nothing."),
                            "");

    GeoAttribOps::geoOpsAddSeparator(this, page, "extrusionSeparator");
    _extrusionMode = addChoice(tr("Extrusion Mode"), kGeoPolyExtrudeParamExtrusionMode, tr("Which normals the polygons move along."),
                               { option("primitiveNormal", tr("Primitive/Edge Normal"),
                                        tr("Each polygon front moves along the average of its polygons' normals. An edge moves along the "
                                           "average normal of its polygons, or, on the boundary, outward in its polygon's plane.")),
                                 option("pointNormal", tr("Point Normal"),
                                        tr("Each point moves along its own N, computed from the polygons when the points have none.")) });
    KnobDoublePtr distance = addDouble(tr("Distance"), kGeoPolyExtrudeParamDistance,
                                       tr("How far the front moves along its normal; negative moves it the other way."), 1, 0.);
    distance->setDisplayMinimum(-1.);
    distance->setDisplayMaximum(1.);
    _distance = distance;
    KnobDoublePtr inset = addDouble(tr("Inset"), kGeoPolyExtrudeParamInset,
                                    tr("How far the boundary of the front moves inward, keeping each boundary edge parallel to the original; "
                                       "negative moves it outward. No effect on edges."),
                                    1, 0.);
    inset->setDisplayMinimum(-1.);
    inset->setDisplayMaximum(1.);
    _inset = inset;
    KnobDoublePtr twist = addDouble(tr("Twist"), kGeoPolyExtrudeParamTwist,
                                    tr("Turns the front about its average normal through its centre, in degrees. In Point Normal mode the axis "
                                       "stays the average normal while each point moves along its own normal."),
                                    1, 0.);
    twist->setDisplayMinimum(-180.);
    twist->setDisplayMaximum(180.);
    _twist = twist;
    KnobIntPtr divisions = createKnob<KnobInt>(tr("Divisions").toStdString());
    divisions->setName(kGeoPolyExtrudeParamDivisions);
    divisions->setHintToolTip(tr("The number of rows of side polygons between the back and the front.").toStdString());
    divisions->setDefaultValue(1);
    divisions->setMinimum(1);
    divisions->setDisplayMinimum(1);
    divisions->setDisplayMaximum(20);
    page->addKnob(divisions);
    _divisions = divisions;

    GeoAttribOps::geoOpsAddSeparator(this, page, "spineSeparator");
    _spineShape = addChoice(tr("Spine Shape"), kGeoPolyExtrudeParamSpineShape, tr("The path from the back to the front."),
                            { option("straight", tr("Straight"), tr("A straight line along the normal.")),
                              option("curved", tr("Curved"), tr("A curve leaving the back and arriving at the front along their normals.")),
                              option("curveFromSecondInput", tr("Curve From Second Input"),
                                     tr("The first polyline or polygon of the Spine input, moved to start at each front's centre.")) });

    page = createKnob<KnobPage>(tr("Transform").toStdString());
    parent = page;
    _transformExtrudedFront = addBool(tr("Transform Extruded Front"), kGeoPolyExtrudeParamTransformExtrudedFront,
                                      tr("Moves, turns and scales the front on top of Distance and Twist."), false);
    _transformSpace = addChoice(tr("Transform Space"), kGeoPolyExtrudeParamTransformSpace, tr("The frame the front transform is in."),
                                { option("local", tr("Local"), tr("Each front's own frame: Z along its normal, centred on the front.")),
                                  option("global", tr("Global"), tr("The world axes.")) });
    _transformOrder = addChoice(tr("Transform Order"), kGeoPolyExtrudeParamTransformOrder, tr("The order scale, rotate and translate apply in."),
                                transformOrderOptions());
    _rotateOrder = addChoice(tr("Rotate Order"), kGeoPolyExtrudeParamRotateOrder, tr("The order the three rotations apply in."), rotateOrderOptions());
    _translate = addDouble(tr("Translate"), kGeoPolyExtrudeParamTranslate, tr("The move along X, Y and Z."), 3, 0.);
    _rotate = addDouble(tr("Rotate"), kGeoPolyExtrudeParamRotate, tr("Rotations about X, Y and Z, in degrees."), 3, 0.);
    _scale = addDouble(tr("Scale"), kGeoPolyExtrudeParamScale, tr("Scale along X, Y and Z."), 3, 1.);
    _shear = addDouble(tr("Shear"), kGeoPolyExtrudeParamShear, tr("Shear of X by Y, X by Z and Y by Z, applied after the scale."), 3, 0.);
    _pivotTranslate = addDouble(tr("Pivot Translate"), kGeoPolyExtrudeParamPivotTranslate, tr("The point the rotation and scale are about, in the front's own frame in Local space."), 3, 0.);
    _pivotRotation = addDouble(tr("Pivot Rotation"), kGeoPolyExtrudeParamPivotRotation, tr("Turns the axes the scale, rotation and move are along, in degrees, in Rotate Order."), 3, 0.);

    const KnobGroupPtr preTransformGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Pre-Transform"), "preTransform", false);
    parent = preTransformGroup;
    _preTransformOrder = addChoice(tr("Pre-Transform Order"), kGeoPolyExtrudeParamPreTransformOrder,
                                   tr("The order the pre-transform's scale, rotate and translate apply in. The pre-transform applies before the transform."),
                                   transformOrderOptions());
    _preRotateOrder = addChoice(tr("Pre-Rotate Order"), kGeoPolyExtrudeParamPreRotateOrder, tr("The order the pre-transform's rotations apply in."),
                                rotateOrderOptions());
    _preTranslate = addDouble(tr("Pre-Translate"), kGeoPolyExtrudeParamPreTranslate, tr("The pre-transform's move along X, Y and Z."), 3, 0.);
    _preRotate = addDouble(tr("Pre-Rotate"), kGeoPolyExtrudeParamPreRotate, tr("The pre-transform's rotations about X, Y and Z, in degrees."), 3, 0.);
    _preScale = addDouble(tr("Pre-Scale"), kGeoPolyExtrudeParamPreScale, tr("The pre-transform's scale along X, Y and Z."), 3, 1.);
    _preShear = addDouble(tr("Pre-Shear"), kGeoPolyExtrudeParamPreShear, tr("The pre-transform's shear of X by Y, X by Z and Y by Z."), 3, 0.);

    page = createKnob<KnobPage>(tr("Output").toStdString());
    parent = page;
    _outputFront = addBool(tr("Output Front"), kGeoPolyExtrudeParamOutputFront, tr("Keeps the moved polygons. No effect on edges."), true);
    _useFrontGroup = addBool(tr("Use Front Group"), kGeoPolyExtrudeParamUseFrontGroup, tr("Puts the front polygons in a primitive group."), false);
    _frontGroup = addString(tr("Front Group"), kGeoPolyExtrudeParamFrontGroup, tr("The front polygons' group."), "extrudeFront");
    _outputBack = addBool(tr("Output Back"), kGeoPolyExtrudeParamOutputBack,
                          tr("Keeps a reversed copy of the original polygons where they were, closing the extrusion. No effect on edges."), false);
    _useBackGroup = addBool(tr("Use Back Group"), kGeoPolyExtrudeParamUseBackGroup, tr("Puts the back polygons in a primitive group."), false);
    _backGroup = addString(tr("Back Group"), kGeoPolyExtrudeParamBackGroup, tr("The back polygons' group."), "extrudeBack");
    _outputSide = addBool(tr("Output Side"), kGeoPolyExtrudeParamOutputSide, tr("Joins the boundary of each front to where it came from with side polygons."), true);
    _useSideGroup = addBool(tr("Use Side Group"), kGeoPolyExtrudeParamUseSideGroup, tr("Puts the side polygons in a primitive group."), false);
    _sideGroup = addString(tr("Side Group"), kGeoPolyExtrudeParamSideGroup, tr("The side polygons' group."), "extrudeSide");

    GeoAttribOps::geoOpsAddSeparator(this, page, "boundaryGroupsSeparator");
    _useFrontBoundaryGroup = addBool(tr("Use Front Boundary Group"), kGeoPolyExtrudeParamUseFrontBoundaryGroup,
                                     tr("Puts the edges between the front and the sides in an edge group. Empty when neither the front nor the sides are output."),
                                     false);
    _frontBoundaryGroup = addString(tr("Front Boundary Group"), kGeoPolyExtrudeParamFrontBoundaryGroup, tr("The front boundary edges' group."), "extrudeFrontSeam");
    _useBackBoundaryGroup = addBool(tr("Use Back Boundary Group"), kGeoPolyExtrudeParamUseBackBoundaryGroup,
                                    tr("Puts the edges where the sides meet the original geometry in an edge group."), false);
    _backBoundaryGroup = addString(tr("Back Boundary Group"), kGeoPolyExtrudeParamBackBoundaryGroup, tr("The back boundary edges' group."), "extrudeBackSeam");

    const KnobGroupPtr groupCopyingGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Group Copying"), "groupCopying", false);
    parent = groupCopyingGroup;
    _preserveGroups = addBool(tr("Preserve Groups"), kGeoPolyExtrudeParamPreserveGroups,
                              tr("Adds to output groups that already exist instead of emptying them first."), true);
    _copyEdgeGroups = addBool(tr("Copy Edge Groups"), kGeoPolyExtrudeParamCopyEdgeGroups,
                              tr("Adds the new edges of the front and the side rows to the edge groups of the edges they are copies of."), false);
    _copyPointGroups = addBool(tr("Copy Point Groups"), kGeoPolyExtrudeParamCopyPointGroups,
                               tr("Adds the new points to the point groups of the points they are copies of."), false);
    _copyPrimitiveGroups = addBool(tr("Copy Primitive Groups"), kGeoPolyExtrudeParamCopyPrimitiveGroups,
                                   tr("Adds the new back and side polygons to the primitive groups of the polygon they come from. "
                                      "The front polygons are the original polygons and keep their groups."),
                                   false);

    const KnobGroupPtr insetLimitGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Inset Limit"), "insetLimit", false);
    parent = insetLimitGroup;
    _limitInsetting = addBool(tr("Limit Insetting"), kGeoPolyExtrudeParamLimitInsetting,
                              tr("Stops Inset where a boundary edge of the front would shrink to nothing, so the front never turns inside out."), true);
    _useCommonLimit = addBool(tr("Use Common Limit"), kGeoPolyExtrudeParamUseCommonLimit,
                              tr("Stops every front at the smallest front's limit, so all fronts inset by the same amount."), true);

    const KnobGroupPtr normalsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Normals"), "normals", false);
    parent = normalsGroup;
    _addVertexNormals = addBool(tr("Add Vertex Normals"), kGeoPolyExtrudeParamAddVertexNormals,
                                tr("Gives the extruded polygons vertex normals, cusped at sharp edges."), false);
    KnobDoublePtr cuspAngle = addDouble(tr("Cusp Angle"), kGeoPolyExtrudeParamCuspAngle,
                                        tr("Edges whose polygons meet at more than this angle, in degrees, get separate normals on each side."), 1, 60.);
    cuspAngle->setMinimum(0.);
    cuspAngle->setMaximum(180.);
    _cuspAngle = cuspAngle;
    _cuspFrontBoundary = addBool(tr("Cusp All Front Boundary Edges"), kGeoPolyExtrudeParamCuspFrontBoundary,
                                 tr("Always gives the edges between the front and the sides separate normals."), true);
    _cuspBackBoundary = addBool(tr("Cusp All Back Boundary Edges"), kGeoPolyExtrudeParamCuspBackBoundary,
                                tr("Always gives the edges between the back and the sides separate normals."), true);

    const KnobGroupPtr uvsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("UVs"), "uvs", false);
    parent = uvsGroup;
    _generateSideUVs = addBool(tr("Generate Unwrapped Texture Coordinates for Sides"), kGeoPolyExtrudeParamGenerateSideUVs,
                               tr("Gives the side polygons texture coordinates laid out flat."), true);
    _uvStyle = addChoice(tr("Style"), kGeoPolyExtrudeParamUVStyle, tr("How the side texture coordinates are laid out."),
                         { option("rectangular", tr("Rectangular"), tr("Each side column is a rectangle as wide as its edge.")),
                           option("unitSquare", tr("Unit Square"), tr("Every side polygon spans the unit square.")),
                           option("proportional", tr("Proportional"), tr("Widths follow the lengths of the edges along the whole extrusion.")) });
    _uvScaling = addChoice(tr("Scaling"), kGeoPolyExtrudeParamUVScaling, tr("How the side texture coordinates are scaled."),
                           { option("match3DScale", tr("Match 3D Scale"), tr("One unit of texture space per unit of length.")),
                             option("fitUnitSquare", tr("Fit Unit Square"), tr("The sides of each front fill the unit square.")),
                             option("matchIncidentUVScale", tr("Match Incident UV Scale"), tr("The scale of the texture coordinates of the polygons around them.")) });

    page = createKnob<KnobPage>(tr("Spine").toStdString());
    parent = page;
    const KnobGroupPtr spineCurveGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Spine Curve"), "spineCurve", true);
    parent = spineCurveGroup;
    _spineCurveGroup = spineCurveGroup;
    _frontMagnitude = addDouble(tr("Front Magnitude"), kGeoPolyExtrudeParamFrontMagnitude, tr("How far the curved spine follows the front's normal, as a fraction of the distance from the back to the front."), 1, 1.);
    _backMagnitude = addDouble(tr("Back Magnitude"), kGeoPolyExtrudeParamBackMagnitude, tr("How far the curved spine follows the back's normal, as a fraction of the distance from the back to the front."), 1, 1.);
    _frontStiffness = addDouble(tr("Front Stiffness"), kGeoPolyExtrudeParamFrontStiffness, tr("Pulls the curved spine's direction at the front from the front's normal towards the straight line from the back; 1 arrives along that line."), 1, 0.);
    _backStiffness = addDouble(tr("Back Stiffness"), kGeoPolyExtrudeParamBackStiffness, tr("Pulls the curved spine's direction at the back from the back's normal towards the straight line to the front; 1 leaves along that line."), 1, 0.);
    _spacing = addChoice(tr("Spacing"), kGeoPolyExtrudeParamSpacing, tr("How the divisions are spread along the spine."),
                         { option("uniform", tr("Uniform"), tr("Equal steps of length along the spine.")),
                           option("curvatureSensitive", tr("Curvature Sensitive"), tr("Closer steps where the spine bends more.")) });

    const KnobGroupPtr spineInputGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Spine Input"), "spineInput", true);
    _spineInputGroup = spineInputGroup;
    parent = spineInputGroup;
    _reverseDirection = addBool(tr("Reverse Direction"), kGeoPolyExtrudeParamReverseDirection, tr("Runs the spine curve from its end to its start."), false);
    _axialRotation = addDouble(tr("Axial Rotation"), kGeoPolyExtrudeParamAxialRotation, tr("Turns the spine curve about its starting direction, in degrees."), 1, 0.);
    _frontBlend = addDouble(tr("Front Blend"), kGeoPolyExtrudeParamFrontBlend, tr("The fraction of the spine curve, at its end, over which the extrusion turns from the curve's direction to the front's own normal, turned by the front transform. 0 follows the curve to the end."), 1, 0.1);
    _backBlend = addDouble(tr("Back Blend"), kGeoPolyExtrudeParamBackBlend, tr("The fraction of the spine curve, at its start, over which the extrusion turns from the original polygons' normal to the curve's direction. 0 follows the curve from the start."), 1, 0.1);

    page = createKnob<KnobPage>(tr("Local Control").toStdString());
    parent = page;
    GeoAttribOps::geoOpsAddSeparator(this, page, "thicknessSeparator", tr("Thickness"));
    _thicknessScale = addDouble(tr("Thickness Scale"), kGeoPolyExtrudeParamThicknessScale, tr("Multiplies the thickness of the extrusion along the spine."), 1, 1.);
    _useThicknessAttribute = addBool(tr("Use Thickness Attribute"), kGeoPolyExtrudeParamUseThicknessAttribute,
                                     tr("With Curve From Second Input, multiplies the thickness by a point attribute of the spine curve, where it has one."), true);
    _thicknessAttribute = addString(tr("Thickness Attribute"), kGeoPolyExtrudeParamThicknessAttribute, tr("The spine's thickness attribute."), "thickness");
    _useThicknessRamp = addBool(tr("Thickness Ramp"), kGeoPolyExtrudeParamUseThicknessRamp, tr("Shapes the thickness along the extrusion with Thickness Ramp Curve."), true);
    _thicknessRamp = addRamp(tr("Thickness Ramp Curve"), kGeoPolyExtrudeParamThicknessRampCurve,
                             tr("The thickness from the back (left) to the front (right), scaled by twice the curve's value: 0.5 keeps it unchanged and 0.25 halves it."));

    GeoAttribOps::geoOpsAddSeparator(this, page, "twistSeparator", tr("Twist"));
    _rangeHalfWidth = addDouble(tr("Range Half-Width"), kGeoPolyExtrudeParamRangeHalfWidth,
                                tr("The twist, in degrees, that the twist ramp's top and the twist attribute's 1 stand for."), 1, 180.);
    _useTwistAttribute = addBool(tr("Use Twist Attribute"), kGeoPolyExtrudeParamUseTwistAttribute, tr("With Curve From Second Input, adds a point attribute of the spine curve, times Range Half-Width, to the twist, where it has one."), true);
    _twistAttribute = addString(tr("Twist Attribute"), kGeoPolyExtrudeParamTwistAttribute, tr("The spine's twist attribute."), "twist");
    _useLocalTwistRamp = addBool(tr("Local Twist Ramp"), kGeoPolyExtrudeParamUseLocalTwistRamp, tr("Shapes the twist along the extrusion with Local Twist Ramp Curve."), true);
    _localTwistRamp = addRamp(tr("Local Twist Ramp Curve"), kGeoPolyExtrudeParamLocalTwistRampCurve,
                              tr("The twist from the back (left) to the front (right); 0.5 is none, below twists one way and above the other."));

    GeoAttribOps::geoOpsAddSeparator(this, page, "scalesSeparator", tr("Scales"));
    _useDistanceScale = addBool(tr("Use Distance Scale"), kGeoPolyExtrudeParamUseDistanceScale, tr("Multiplies Distance by a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _distanceScale = addString(tr("Distance Scale"), kGeoPolyExtrudeParamDistanceScale, tr("The distance scale attribute."), "zscale");
    _useInsetScale = addBool(tr("Use Inset Scale"), kGeoPolyExtrudeParamUseInsetScale, tr("Multiplies Inset by a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _insetScale = addString(tr("Inset Scale"), kGeoPolyExtrudeParamInsetScale, tr("The inset scale attribute."), "insetscale");
    _useTwistScale = addBool(tr("Use Twist Scale"), kGeoPolyExtrudeParamUseTwistScale, tr("Multiplies Twist by a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _twistScale = addString(tr("Twist Scale"), kGeoPolyExtrudeParamTwistScale, tr("The twist scale attribute."), "twistscale");
    _useDivisionsScale = addBool(tr("Use Divisions Scale"), kGeoPolyExtrudeParamUseDivisionsScale, tr("Multiplies Divisions by a primitive attribute, averaged over each front, or a point attribute when the primitives have none; rounded, at least 1."), false);
    _divisionsScale = addString(tr("Divisions Scale"), kGeoPolyExtrudeParamDivisionsScale, tr("The divisions scale attribute."), "divsscale");

    GeoAttribOps::geoOpsAddSeparator(this, page, "frameSeparator", tr("Frame"));
    _useXDirection = addBool(tr("Use X Direction"), kGeoPolyExtrudeParamUseXDirection, tr("Reads each front's local X axis from a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _xDirection = addString(tr("X Direction"), kGeoPolyExtrudeParamXDirection, tr("The local X axis attribute."), "localx");
    _useZDirection = addBool(tr("Use Z Direction"), kGeoPolyExtrudeParamUseZDirection, tr("Reads each front's local Z axis, the extrusion direction, from a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _zDirection = addString(tr("Z Direction"), kGeoPolyExtrudeParamZDirection, tr("The local Z axis attribute."), "localz");
    _useCenter = addBool(tr("Use Center"), kGeoPolyExtrudeParamUseCenter, tr("Reads each front's centre from a primitive attribute, averaged over each front, or a point attribute when the primitives have none."), false);
    _center = addString(tr("Center"), kGeoPolyExtrudeParamCenter, tr("The centre attribute."), "localctr");

    updateVisibility();
}

void
GeoPolyExtrude::updateVisibility()
{
    const auto enable = [](const KnobIPtr& knob, bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    const auto isOn = [](const KnobBoolWPtr& knob) {
        const KnobBoolPtr locked = knob.lock();

        return locked && locked->getValue();
    };
    const auto choice = [](const KnobChoiceWPtr& knob) {
        const KnobChoicePtr locked = knob.lock();

        return locked ? locked->getValue() : 0;
    };

    const bool connected = choice(_divideInto) == (int)eGeoExtrudeDivideConnectedComponents;
    enable(_useSplitGroup.lock(), connected);
    enable(_splitGroup.lock(), connected && isOn(_useSplitGroup));

    const bool transform = isOn(_transformExtrudedFront);
    const KnobIPtr transformKnobs[] = {
        _transformSpace.lock(),
        _transformOrder.lock(),
        _rotateOrder.lock(),
        _translate.lock(),
        _rotate.lock(),
        _scale.lock(),
        _shear.lock(),
        _pivotTranslate.lock(),
        _pivotRotation.lock(),
        _preTransformOrder.lock(),
        _preRotateOrder.lock(),
        _preTranslate.lock(),
        _preRotate.lock(),
        _preScale.lock(),
        _preShear.lock(),
    };
    for (const KnobIPtr& k : transformKnobs) {
        enable(k, transform);
    }

    const std::pair<KnobBoolWPtr, KnobStringWPtr> named[] = {
        { _useFrontGroup, _frontGroup },
        { _useBackGroup, _backGroup },
        { _useSideGroup, _sideGroup },
        { _useFrontBoundaryGroup, _frontBoundaryGroup },
        { _useBackBoundaryGroup, _backBoundaryGroup },
        { _useThicknessAttribute, _thicknessAttribute },
        { _useTwistAttribute, _twistAttribute },
        { _useDistanceScale, _distanceScale },
        { _useInsetScale, _insetScale },
        { _useTwistScale, _twistScale },
        { _useDivisionsScale, _divisionsScale },
        { _useXDirection, _xDirection },
        { _useZDirection, _zDirection },
        { _useCenter, _center },
    };
    for (const auto& [toggle, name] : named) {
        enable(name.lock(), isOn(toggle));
    }
    enable(_thicknessRamp.lock(), isOn(_useThicknessRamp));
    enable(_localTwistRamp.lock(), isOn(_useLocalTwistRamp));

    enable(_useCommonLimit.lock(), isOn(_limitInsetting));
    const bool normals = isOn(_addVertexNormals);
    enable(_cuspAngle.lock(), normals);
    enable(_cuspFrontBoundary.lock(), normals);
    enable(_cuspBackBoundary.lock(), normals);
    const bool uvs = isOn(_generateSideUVs);
    enable(_uvStyle.lock(), uvs);
    enable(_uvScaling.lock(), uvs);

    const int spine = choice(_spineShape);
    if (const KnobGroupPtr spineCurve = _spineCurveGroup.lock()) {
        spineCurve->setSecret(spine == (int)eGeoPolyExtrudeSpineStraight);
    }
    if (const KnobGroupPtr spineInput = _spineInputGroup.lock()) {
        spineInput->setSecret(spine != (int)eGeoPolyExtrudeSpineFromSecondInput);
    }
}

void
GeoPolyExtrude::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoPolyExtrude::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobI* watched[] = {
        _divideInto.lock().get(),
        _useSplitGroup.lock().get(),
        _spineShape.lock().get(),
        _transformExtrudedFront.lock().get(),
        _useFrontGroup.lock().get(),
        _useBackGroup.lock().get(),
        _useSideGroup.lock().get(),
        _useFrontBoundaryGroup.lock().get(),
        _useBackBoundaryGroup.lock().get(),
        _limitInsetting.lock().get(),
        _addVertexNormals.lock().get(),
        _generateSideUVs.lock().get(),
        _useThicknessAttribute.lock().get(),
        _useThicknessRamp.lock().get(),
        _useTwistAttribute.lock().get(),
        _useLocalTwistRamp.lock().get(),
        _useDistanceScale.lock().get(),
        _useInsetScale.lock().get(),
        _useTwistScale.lock().get(),
        _useDivisionsScale.lock().get(),
        _useXDirection.lock().get(),
        _useZDirection.lock().get(),
        _useCenter.lock().get(),
    };
    for (const KnobI* w : watched) {
        if (w && k == w) {
            updateVisibility();

            return true;
        }
    }

    return false;
}

GeoPolyExtrudeParams
GeoPolyExtrude::readParams(double time,
                           ViewSpec view) const
{
    GeoPolyExtrudeParams p;
    p.group = valueAt<std::string>(_group, p.group, time, view);
    p.divideInto = choiceAt(_divideInto, p.divideInto, eGeoExtrudeDivideIndividualElements, time, view);
    p.useSplitGroup = valueAt<bool>(_useSplitGroup, p.useSplitGroup, time, view);
    p.splitGroup = valueAt<std::string>(_splitGroup, p.splitGroup, time, view);
    p.extrusionMode = choiceAt(_extrusionMode, p.extrusionMode, eGeoPolyExtrudeModePointNormal, time, view);
    p.distance = valueAt<double>(_distance, p.distance, time, view);
    p.inset = valueAt<double>(_inset, p.inset, time, view);
    p.twist = valueAt<double>(_twist, p.twist, time, view);
    p.divisions = valueAt<int>(_divisions, p.divisions, time, view);
    p.spineShape = choiceAt(_spineShape, p.spineShape, eGeoPolyExtrudeSpineFromSecondInput, time, view);

    p.transformExtrudedFront = valueAt<bool>(_transformExtrudedFront, p.transformExtrudedFront, time, view);
    p.transformSpace = choiceAt(_transformSpace, p.transformSpace, eGeoPolyExtrudeTransformSpaceGlobal, time, view);
    p.transformOrder = choiceAt(_transformOrder, p.transformOrder, eGeoTransformOrderTRS, time, view);
    p.rotateOrder = choiceAt(_rotateOrder, p.rotateOrder, eGeoRotateOrderZYX, time, view);
    p.translate = vectorAt(_translate, p.translate, time, view);
    p.rotate = vectorAt(_rotate, p.rotate, time, view);
    p.scale = vectorAt(_scale, p.scale, time, view);
    p.shear = vectorAt(_shear, p.shear, time, view);
    p.pivotTranslate = vectorAt(_pivotTranslate, p.pivotTranslate, time, view);
    p.pivotRotation = vectorAt(_pivotRotation, p.pivotRotation, time, view);
    p.preTransformOrder = choiceAt(_preTransformOrder, p.preTransformOrder, eGeoTransformOrderTRS, time, view);
    p.preRotateOrder = choiceAt(_preRotateOrder, p.preRotateOrder, eGeoRotateOrderZYX, time, view);
    p.preTranslate = vectorAt(_preTranslate, p.preTranslate, time, view);
    p.preRotate = vectorAt(_preRotate, p.preRotate, time, view);
    p.preScale = vectorAt(_preScale, p.preScale, time, view);
    p.preShear = vectorAt(_preShear, p.preShear, time, view);

    p.outputFront = valueAt<bool>(_outputFront, p.outputFront, time, view);
    p.useFrontGroup = valueAt<bool>(_useFrontGroup, p.useFrontGroup, time, view);
    p.frontGroup = valueAt<std::string>(_frontGroup, p.frontGroup, time, view);
    p.outputBack = valueAt<bool>(_outputBack, p.outputBack, time, view);
    p.useBackGroup = valueAt<bool>(_useBackGroup, p.useBackGroup, time, view);
    p.backGroup = valueAt<std::string>(_backGroup, p.backGroup, time, view);
    p.outputSide = valueAt<bool>(_outputSide, p.outputSide, time, view);
    p.useSideGroup = valueAt<bool>(_useSideGroup, p.useSideGroup, time, view);
    p.sideGroup = valueAt<std::string>(_sideGroup, p.sideGroup, time, view);
    p.useFrontBoundaryGroup = valueAt<bool>(_useFrontBoundaryGroup, p.useFrontBoundaryGroup, time, view);
    p.frontBoundaryGroup = valueAt<std::string>(_frontBoundaryGroup, p.frontBoundaryGroup, time, view);
    p.useBackBoundaryGroup = valueAt<bool>(_useBackBoundaryGroup, p.useBackBoundaryGroup, time, view);
    p.backBoundaryGroup = valueAt<std::string>(_backBoundaryGroup, p.backBoundaryGroup, time, view);
    p.preserveGroups = valueAt<bool>(_preserveGroups, p.preserveGroups, time, view);
    p.copyEdgeGroups = valueAt<bool>(_copyEdgeGroups, p.copyEdgeGroups, time, view);
    p.copyPointGroups = valueAt<bool>(_copyPointGroups, p.copyPointGroups, time, view);
    p.copyPrimitiveGroups = valueAt<bool>(_copyPrimitiveGroups, p.copyPrimitiveGroups, time, view);

    p.limitInsetting = valueAt<bool>(_limitInsetting, p.limitInsetting, time, view);
    p.useCommonLimit = valueAt<bool>(_useCommonLimit, p.useCommonLimit, time, view);
    p.addVertexNormals = valueAt<bool>(_addVertexNormals, p.addVertexNormals, time, view);
    p.cuspAngle = valueAt<double>(_cuspAngle, p.cuspAngle, time, view);
    p.cuspAllFrontBoundaryEdges = valueAt<bool>(_cuspFrontBoundary, p.cuspAllFrontBoundaryEdges, time, view);
    p.cuspAllBackBoundaryEdges = valueAt<bool>(_cuspBackBoundary, p.cuspAllBackBoundaryEdges, time, view);
    p.generateSideUVs = valueAt<bool>(_generateSideUVs, p.generateSideUVs, time, view);
    p.uvStyle = choiceAt(_uvStyle, p.uvStyle, eGeoPolyExtrudeUVStyleProportional, time, view);
    p.uvScaling = choiceAt(_uvScaling, p.uvScaling, eGeoPolyExtrudeUVScalingMatchIncident, time, view);

    p.frontMagnitude = valueAt<double>(_frontMagnitude, p.frontMagnitude, time, view);
    p.backMagnitude = valueAt<double>(_backMagnitude, p.backMagnitude, time, view);
    p.frontStiffness = valueAt<double>(_frontStiffness, p.frontStiffness, time, view);
    p.backStiffness = valueAt<double>(_backStiffness, p.backStiffness, time, view);
    p.spacing = choiceAt(_spacing, p.spacing, eGeoPolyExtrudeSpacingCurvatureSensitive, time, view);
    p.reverseDirection = valueAt<bool>(_reverseDirection, p.reverseDirection, time, view);
    p.axialRotation = valueAt<double>(_axialRotation, p.axialRotation, time, view);
    p.frontBlend = valueAt<double>(_frontBlend, p.frontBlend, time, view);
    p.backBlend = valueAt<double>(_backBlend, p.backBlend, time, view);

    p.thicknessScale = valueAt<double>(_thicknessScale, p.thicknessScale, time, view);
    p.useThicknessAttribute = valueAt<bool>(_useThicknessAttribute, p.useThicknessAttribute, time, view);
    p.thicknessAttribute = valueAt<std::string>(_thicknessAttribute, p.thicknessAttribute, time, view);
    p.useThicknessRamp = valueAt<bool>(_useThicknessRamp, p.useThicknessRamp, time, view);
    if (const KnobParametricPtr ramp = _thicknessRamp.lock()) {
        const std::shared_ptr<const CurveSnapshot> curve = std::make_shared<const CurveSnapshot>(ramp->getParametricCurve(0));
        p.thicknessRamp = [curve](double t) {
            return curve->valueAt(t);
        };
    }
    p.rangeHalfWidth = valueAt<double>(_rangeHalfWidth, p.rangeHalfWidth, time, view);
    p.useTwistAttribute = valueAt<bool>(_useTwistAttribute, p.useTwistAttribute, time, view);
    p.twistAttribute = valueAt<std::string>(_twistAttribute, p.twistAttribute, time, view);
    p.useLocalTwistRamp = valueAt<bool>(_useLocalTwistRamp, p.useLocalTwistRamp, time, view);
    if (const KnobParametricPtr ramp = _localTwistRamp.lock()) {
        const std::shared_ptr<const CurveSnapshot> curve = std::make_shared<const CurveSnapshot>(ramp->getParametricCurve(0));
        p.localTwistRamp = [curve](double t) {
            return curve->valueAt(t);
        };
    }

    p.useDistanceScale = valueAt<bool>(_useDistanceScale, p.useDistanceScale, time, view);
    p.distanceScale = valueAt<std::string>(_distanceScale, p.distanceScale, time, view);
    p.useInsetScale = valueAt<bool>(_useInsetScale, p.useInsetScale, time, view);
    p.insetScale = valueAt<std::string>(_insetScale, p.insetScale, time, view);
    p.useTwistScale = valueAt<bool>(_useTwistScale, p.useTwistScale, time, view);
    p.twistScale = valueAt<std::string>(_twistScale, p.twistScale, time, view);
    p.useDivisionsScale = valueAt<bool>(_useDivisionsScale, p.useDivisionsScale, time, view);
    p.divisionsScale = valueAt<std::string>(_divisionsScale, p.divisionsScale, time, view);
    p.useXDirection = valueAt<bool>(_useXDirection, p.useXDirection, time, view);
    p.xDirection = valueAt<std::string>(_xDirection, p.xDirection, time, view);
    p.useZDirection = valueAt<bool>(_useZDirection, p.useZDirection, time, view);
    p.zDirection = valueAt<std::string>(_zDirection, p.zDirection, time, view);
    p.useCenter = valueAt<bool>(_useCenter, p.useCenter, time, view);
    p.center = valueAt<std::string>(_center, p.center, time, view);

    return p;
}

StatusEnum
GeoPolyExtrude::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoPolyExtrudeParams p = readParams(args.time, args.view);
    GeoDetailConstPtr spine = args.getInputDetail(1);
    geoEnsurePolylines(&spine, nullptr);

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&p, &spine, &warnings](GeoDetailBuilder& detail, std::string* error) {
        try {
            return extrude(detail, spine.get(), p, error, &warnings) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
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
}

NATRON_NAMESPACE_EXIT
