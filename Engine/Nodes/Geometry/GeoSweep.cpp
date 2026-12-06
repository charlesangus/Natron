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

#include "GeoSweep.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Curve.h"
#include "Engine/Geo/GeoCurveArc.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

constexpr double kPi = 3.14159265358979323846;

Vec3
operator+(const Vec3& a,
          const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
operator-(const Vec3& a,
          const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
operator*(double s,
          const Vec3& a)
{
    return { s * a[0], s * a[1], s * a[2] };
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

double
norm(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

/** False, leaving @p out alone, for a vector too short to have a direction. */
bool
normalizeInto(const Vec3& v,
              Vec3* out)
{
    const double n = norm(v);
    if (!(n > 1e-12) || !std::isfinite(n)) {
        return false;
    }
    *out = (1. / n) * v;

    return true;
}

/** @p r rotated by @p angle radians about the unit axis @p t, for @p r perpendicular to @p t. */
Vec3
rotateAbout(const Vec3& r,
            const Vec3& t,
            double angle)
{
    return std::cos(angle) * r + std::sin(angle) * cross(t, r);
}

/** A unit vector perpendicular to @p t, from the world axis that is furthest from parallel to it. */
Vec3
defaultUp(const Vec3& t)
{
    const Vec3 candidate = std::abs(t[1]) < 0.999 ? Vec3 { 0., 1., 0. } : Vec3 { 0., 0., 1. };
    Vec3 up = { 0., 1., 0. };
    normalizeInto(candidate - dot(candidate, t) * t, &up);

    return up;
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

std::function<double(double)>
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
    std::shared_ptr<const Curve> copy = std::make_shared<const Curve>(*curve);

    return [copy](double x) {
        return copy->getValueAt(x);
    };
}

/** The distinct points of a curve primitive in order; a closed curve does not repeat its first point. */
struct CurvePoints {
    std::vector<Vec3> positions;
    std::vector<GeoCurveSample> samples;
    bool closed = false;
};

bool
readCurve(const GeoDetail& detail,
          GeoOffset prim,
          CurvePoints* out)
{
    const GeoCurveArc arc(detail, prim, true);
    if (!arc.valid()) {
        return false;
    }
    out->samples = arc.vertexSamples(&out->closed);
    out->positions.clear();
    for (const GeoCurveSample& sample : out->samples) {
        out->positions.push_back(sample.position);
    }

    return !out->positions.empty();
}

/** Arc length from the first point to each point, with the closing segment's end appended for a closed curve. */
std::vector<double>
cumulativeLengths(const std::vector<Vec3>& points,
                  bool closed)
{
    std::vector<double> lengths(1, 0.);
    const std::size_t n = points.size();
    const std::size_t segments = closed ? n : (n > 0 ? n - 1 : 0);
    for (std::size_t j = 0; j < segments; ++j) {
        lengths.push_back(lengths.back() + norm(points[(j + 1) % n] - points[j]));
    }

    return lengths;
}

struct CrossSection {
    std::vector<Vec3> points;
    bool closed = false;
    std::vector<double> lengths;
    // The cross-section detail's points and vertices behind each of points; empty for generated shapes.
    std::vector<GeoElementMix> pointMix;
    std::vector<GeoElementMix> vertexMix;
};

void
finishCrossSection(CrossSection* section)
{
    if (section->closed) {
        double area = 0.;
        const std::size_t n = section->points.size();
        for (std::size_t k = 0; k < n; ++k) {
            const Vec3& a = section->points[k];
            const Vec3& b = section->points[(k + 1) % n];
            area += a[0] * b[1] - b[0] * a[1];
        }
        if (area < 0.) {
            std::reverse(section->points.begin() + 1, section->points.end());
            if (section->pointMix.size() == section->points.size()) {
                std::reverse(section->pointMix.begin() + 1, section->pointMix.end());
                std::reverse(section->vertexMix.begin() + 1, section->vertexMix.end());
            }
        }
    }
    section->lengths = cumulativeLengths(section->points, section->closed);
}

/** A backbone sampled at its points, with the frame of the cross section at each one. */
struct Backbone {
    GeoOffset prim = 0;
    GeoIndex index = 0;
    CurvePoints curve;
    std::vector<double> lengths;
    std::vector<Vec3> tangents;
    std::vector<Vec3> ups;
    std::vector<Vec3> sides;
    std::vector<double> scales;
    // The backbone's points behind each row.
    std::vector<GeoElementMix> pointMix;
};

/**
 * Unit direction of each segment; a segment of no length takes the direction of the segment
 * before it, or after it at the start of an open curve.
 **/
std::vector<Vec3>
segmentDirections(const std::vector<Vec3>& points,
                  bool closed,
                  double tolerance)
{
    const std::size_t n = points.size();
    const std::size_t segments = closed ? n : n - 1;
    std::vector<Vec3> directions(segments, Vec3 { 0., 0., 0. });
    std::vector<char> valid(segments, 0);
    std::size_t lastValid = segments;
    for (std::size_t j = 0; j < segments; ++j) {
        const Vec3 d = points[(j + 1) % n] - points[j];
        if (norm(d) > tolerance && normalizeInto(d, &directions[j])) {
            valid[j] = 1;
            lastValid = j;
        }
    }
    if (lastValid == segments) {
        return {};
    }
    std::size_t carried = closed ? lastValid : segments;
    for (std::size_t j = 0; j < segments; ++j) {
        if (valid[j]) {
            carried = j;
        } else if (carried != segments) {
            directions[j] = directions[carried];
        }
    }
    const std::size_t firstValid = std::size_t(std::find(valid.begin(), valid.end(), 1) - valid.begin());
    for (std::size_t j = 0; j < firstValid; ++j) {
        directions[j] = directions[firstValid];
    }

    return directions;
}

Vec3
transportFrame(const Vec3& r0,
               const Vec3& t0,
               const Vec3& x0,
               const Vec3& x1,
               const Vec3& t1)
{
    // Double reflection: the first reflection maps x0 to x1, the second aligns the reflected tangent with t1.
    Vec3 rL = r0;
    Vec3 tL = t0;
    const Vec3 v1 = x1 - x0;
    const double c1 = dot(v1, v1);
    if (c1 > 0.) {
        rL = r0 - (2. / c1) * dot(v1, r0) * v1;
        tL = t0 - (2. / c1) * dot(v1, t0) * v1;
    }
    const Vec3 v2 = t1 - tL;
    const double c2 = dot(v2, v2);
    Vec3 r1 = c2 > 0. ? rL - (2. / c2) * dot(v2, rL) * v2 : rL;
    Vec3 out = defaultUp(t1);
    normalizeInto(r1 - dot(r1, t1) * t1, &out);

    return out;
}

bool
readUpAttribute(const GeoDetail& detail,
                const GeoAttribute& attribute,
                GeoOffset prim,
                const GeoCurveSample& sample,
                Vec3* out)
{
    const GeoVertexRange range = detail.primitiveVertices(prim);
    const auto at = [&](GeoOffset vertex) {
        const std::size_t point = std::size_t(detail.vertexPoint(range.start + vertex));
        Vec3 v = { 0., 0., 0. };
        for (int c = 0; c < 3; ++c) {
            v[std::size_t(c)] = attribute.storage() == eGeoStorageFloat64 ? attribute.get<double>(point, c) : double(attribute.get<float>(point, c));
        }

        return v;
    };
    const Vec3 a = at(sample.a);
    const Vec3 b = at(sample.b);
    *out = (1. - sample.t) * a + sample.t * b;

    return true;
}

bool
buildFrames(const GeoDetail& detail,
            const GeoSweepParams& params,
            const GeoAttribute* upAttribute,
            Backbone* bb)
{
    const std::vector<Vec3>& p = bb->curve.positions;
    const bool closed = bb->curve.closed;
    const std::size_t m = p.size();
    bb->lengths = cumulativeLengths(p, closed);
    const double total = bb->lengths.back();
    if (m < 2 || !(total > 0.)) {
        return false;
    }
    const std::vector<Vec3> directions = segmentDirections(p, closed, 1e-12 * total);
    if (directions.empty()) {
        return false;
    }
    const std::size_t segments = directions.size();
    bb->tangents.assign(m, Vec3 { 0., 0., 1. });
    for (std::size_t i = 0; i < m; ++i) {
        const bool hasBefore = closed || i > 0;
        const bool hasAfter = closed || i + 1 < m;
        const Vec3 before = hasBefore ? directions[(i + segments - 1) % segments] : directions[0];
        const Vec3 after = hasAfter ? directions[i % segments] : directions[segments - 1];
        if (!normalizeInto(before + after, &bb->tangents[i])) {
            bb->tangents[i] = after;
        }
    }

    bb->ups.assign(m, Vec3 { 0., 1., 0. });
    std::vector<char> valid(m, 0);
    if (params.upVectorType == eGeoSweepUpVectorRotationMinimizing) {
        bb->ups[0] = defaultUp(bb->tangents[0]);
        for (std::size_t i = 1; i < m; ++i) {
            bb->ups[i] = transportFrame(bb->ups[i - 1], bb->tangents[i - 1], p[i - 1], p[i], bb->tangents[i]);
        }
        if (closed) {
            // Spread the twist a closed curve accumulates over one turn evenly along it, so the
            // frame returns to where it started.
            const Vec3 back = transportFrame(bb->ups[m - 1], bb->tangents[m - 1], p[m - 1], p[0], bb->tangents[0]);
            const double mismatch = std::atan2(dot(cross(bb->ups[0], back), bb->tangents[0]), dot(bb->ups[0], back));
            for (std::size_t i = 1; i < m; ++i) {
                bb->ups[i] = rotateAbout(bb->ups[i], bb->tangents[i], -mismatch * bb->lengths[i] / total);
            }
        }
        std::fill(valid.begin(), valid.end(), 1);
    } else {
        for (std::size_t i = 0; i < m; ++i) {
            Vec3 wanted = params.upVector;
            if (params.upVectorType == eGeoSweepUpVectorAttribute) {
                readUpAttribute(detail, *upAttribute, bb->prim, bb->curve.samples[i], &wanted);
            }
            const Vec3& t = bb->tangents[i];
            if (normalizeInto(wanted - dot(wanted, t) * t, &bb->ups[i])) {
                valid[i] = 1;
            }
        }
        const std::size_t firstValid = std::size_t(std::find(valid.begin(), valid.end(), 1) - valid.begin());
        if (firstValid == m) {
            bb->ups[0] = defaultUp(bb->tangents[0]);
        } else {
            for (std::size_t i = firstValid; i-- > 0;) {
                bb->ups[i] = transportFrame(bb->ups[i + 1], bb->tangents[i + 1], p[i + 1], p[i], bb->tangents[i]);
            }
        }
        for (std::size_t i = firstValid == m ? 1 : firstValid + 1; i < m; ++i) {
            if (!valid[i]) {
                bb->ups[i] = transportFrame(bb->ups[i - 1], bb->tangents[i - 1], p[i - 1], p[i], bb->tangents[i]);
            }
        }
    }

    bb->scales.assign(m, 1.);
    bb->sides.resize(m);
    const double twist = 360. * double(params.fullTwists) + params.partialTwist;
    for (std::size_t i = 0; i < m; ++i) {
        const double u = bb->lengths[i] / total;
        if (params.applyRollOrTwist) {
            const double fraction = params.twistRamp ? params.twistRamp(u) : u;
            const double degrees = params.roll + twist * fraction;
            bb->ups[i] = rotateAbout(bb->ups[i], bb->tangents[i], degrees * kPi / 180.);
        }
        if (params.applyScaleAlongCurve) {
            bb->scales[i] = params.scaleRamp ? params.scaleRamp(u) : 1.;
        }
        bb->sides[i] = cross(bb->ups[i], bb->tangents[i]);
    }

    return true;
}

struct Corner {
    GeoOffset point;
    double u;
    double v;
    // The cross section and the index of its point the corner lies on, for the vertex attributes.
    const CrossSection* section = nullptr;
    std::size_t sectionPoint = 0;
};

struct PrimitiveBuffer {
    std::vector<std::int32_t> counts;
    std::vector<Corner> corners;
    // The backbone primitive each primitive comes from.
    std::vector<GeoOffset> origins;
    GeoOffset origin = 0;

    void add(std::initializer_list<Corner> polygon)
    {
        origins.push_back(origin);
        counts.push_back(std::int32_t(polygon.size()));
        corners.insert(corners.end(), polygon.begin(), polygon.end());
    }

    void add(const std::vector<Corner>& polygon)
    {
        origins.push_back(origin);
        counts.push_back(std::int32_t(polygon.size()));
        corners.insert(corners.end(), polygon.begin(), polygon.end());
    }
};

struct Output {
    PrimitiveBuffer polygons;
    PrimitiveBuffer polylines;
};

struct PointCarry {
    GeoAttributePairs backbone;
    GeoAttributePairs cross;
};

PointCarry
pointCarry(GeoDetailBuilder& builder,
           const GeoDetail& source,
           const GeoDetail* crossSections)
{
    PointCarry carry;
    carry.backbone = geoCarriedAttributes(source, builder, eGeoAttribClassPoint, false);
    if (crossSections) {
        carry.cross = geoCarriedAttributes(*crossSections, builder, eGeoAttribClassPoint, true, &source);
    }

    return carry;
}

/** The backbone row's attributes, then the cross-section point's for names the backbone lacks. */
void
carryPoint(const PointCarry& carry,
           const Backbone& bb,
           std::size_t row,
           GeoOffset point,
           const CrossSection* section,
           std::size_t sectionPoint)
{
    geoCarryMix(carry.backbone, std::size_t(point), bb.pointMix[row]);
    if (section && sectionPoint < section->pointMix.size()) {
        geoCarryMix(carry.cross, std::size_t(point), section->pointMix[sectionPoint]);
    }
}

void
carryPointGroups(GeoDetailBuilder& builder,
                 const GeoDetail& source,
                 const Backbone& bb,
                 std::size_t row,
                 GeoOffset first,
                 GeoOffset count)
{
    const GeoElementMix& mix = bb.pointMix[row];
    geoCarryGroups(source, builder, eGeoAttribClassPoint, mix.t < 0.5 ? mix.a : mix.b, first, count);
}

void
addCaps(GeoDetailBuilder& builder,
        const GeoDetail& source,
        const PointCarry& carry,
        const Backbone& bb,
        const CrossSection& section,
        const GeoSweepParams& params,
        GeoOffset firstPoint,
        Output* out)
{
    const std::size_t m = bb.curve.positions.size();
    const std::size_t n = section.points.size();
    double minX = section.points[0][0], maxX = minX, minY = section.points[0][1], maxY = minY;
    Vec3 centre = { 0., 0., 0. };
    for (const Vec3& q : section.points) {
        minX = std::min(minX, q[0]);
        maxX = std::max(maxX, q[0]);
        minY = std::min(minY, q[1]);
        maxY = std::max(maxY, q[1]);
        centre = centre + q;
    }
    centre = (1. / double(n)) * centre;
    const double extent = std::max(maxX - minX, maxY - minY) > 0. ? std::max(maxX - minX, maxY - minY) : 1.;
    const auto planar = [&](const Vec3& q, GeoOffset point, std::size_t sectionPoint = 0, const CrossSection* owner = nullptr) {
        return Corner { point, (q[0] - minX) / extent, (q[1] - minY) / extent, owner, sectionPoint };
    };
    const bool grid = params.endCaps == eGeoSweepEndCapsGrid && n > 4;
    const bool triangles = params.surfaceType == eGeoSweepSurfaceTypeTriangles;
    std::vector<std::array<std::size_t, 3>> capTriangles;
    if (!grid && triangles) {
        std::vector<std::array<double, 2>> flat;
        for (const Vec3& q : section.points) {
            flat.push_back({ q[0], q[1] });
        }
        capTriangles = geoEarClip(flat);
    }

    for (int end = 0; end < 2; ++end) {
        const std::size_t ring = end == 0 ? 0 : m - 1;
        const auto ringCorner = [&](std::size_t k) {
            return planar(section.points[k], firstPoint + GeoOffset(ring * n + k), k, &section);
        };
        // The end cap faces along the tangent, the start cap against it.
        const bool reverse = end == 0;
        if (!grid && triangles) {
            for (const std::array<std::size_t, 3>& tri : capTriangles) {
                if (reverse) {
                    out->polygons.add({ ringCorner(tri[0]), ringCorner(tri[2]), ringCorner(tri[1]) });
                } else {
                    out->polygons.add({ ringCorner(tri[0]), ringCorner(tri[1]), ringCorner(tri[2]) });
                }
            }
            continue;
        }
        if (!grid) {
            std::vector<Corner> polygon;
            for (std::size_t k = 0; k < n; ++k) {
                polygon.push_back(ringCorner(k));
            }
            if (reverse) {
                std::reverse(polygon.begin(), polygon.end());
            }
            out->polygons.add(polygon);
            continue;
        }
        const GeoOffset centrePoint = builder.appendPoints(1);
        const Vec3 position = bb.curve.positions[ring]
            + bb.scales[ring] * (centre[0] * bb.sides[ring] + centre[1] * bb.ups[ring] + centre[2] * bb.tangents[ring]);
        builder.setPointPosition(centrePoint, position[0], position[1], position[2]);
        carryPoint(carry, bb, ring, centrePoint, nullptr, 0);
        carryPointGroups(builder, source, bb, ring, centrePoint, 1);
        const Corner c = planar(centre, centrePoint);
        for (std::size_t k = 0; k < n; k += 2) {
            std::vector<Corner> fan = { c, ringCorner(k), ringCorner((k + 1) % n) };
            if (k + 1 < n) {
                fan.push_back(ringCorner((k + 2) % n));
            }
            if (reverse) {
                std::reverse(fan.begin() + 1, fan.end());
            }
            if (triangles && fan.size() == 4) {
                out->polygons.add({ fan[0], fan[1], fan[2] });
                out->polygons.add({ fan[0], fan[2], fan[3] });
            } else {
                out->polygons.add(fan);
            }
        }
    }
}

void
sweepOne(GeoDetailBuilder& builder,
         const GeoDetail& source,
         const PointCarry& carry,
         const Backbone& bb,
         const CrossSection& section,
         const GeoSweepParams& params,
         Output* out)
{
    const std::size_t m = bb.curve.positions.size();
    const std::size_t n = section.points.size();
    const bool wrapAlong = bb.curve.closed;
    const bool wrapAcross = section.closed;
    const GeoOffset first = builder.appendPoints(GeoIndex(m * n));
    std::vector<Vec3> placed(m * n);
    for (std::size_t i = 0; i < m; ++i) {
        carryPointGroups(builder, source, bb, i, first + GeoOffset(i * n), GeoOffset(n));
        for (std::size_t k = 0; k < n; ++k) {
            const Vec3& q = section.points[k];
            placed[i * n + k] = bb.curve.positions[i] + bb.scales[i] * (q[0] * bb.sides[i] + q[1] * bb.ups[i] + q[2] * bb.tangents[i]);
            const Vec3& w = placed[i * n + k];
            builder.setPointPosition(first + GeoOffset(i * n + k), w[0], w[1], w[2]);
            carryPoint(carry, bb, i, first + GeoOffset(i * n + k), &section, k);
        }
    }

    const double total = bb.lengths.back();
    const double crossTotal = section.lengths.back();
    std::vector<double> uAlong(bb.lengths.size());
    for (std::size_t i = 0; i < uAlong.size(); ++i) {
        uAlong[i] = params.scaleUVsToLength ? bb.lengths[i] : bb.lengths[i] / total;
    }
    std::vector<std::vector<double>> vAcross(m);
    for (std::size_t i = 0; i < m; ++i) {
        if (params.scaleUVsToLength) {
            const std::vector<Vec3> ring(placed.begin() + std::ptrdiff_t(i * n), placed.begin() + std::ptrdiff_t((i + 1) * n));
            vAcross[i] = cumulativeLengths(ring, wrapAcross);
        } else {
            vAcross[i] = section.lengths;
            for (double& v : vAcross[i]) {
                v = crossTotal > 0. ? v / crossTotal : 0.;
            }
        }
    }
    // The seam: index n of a closed cross section and index m of a closed backbone reuse point 0
    // but take the UV of the far end.
    const auto corner = [&](std::size_t i, std::size_t k) {
        const std::size_t ring = i % m;
        return Corner { first + GeoOffset(ring * n + k % n), uAlong[i], vAcross[ring][k], &section, k % n };
    };

    const std::size_t along = wrapAlong ? m : m - 1;
    const std::size_t across = wrapAcross ? n : n - 1;
    if (n == 1) {
        std::vector<Corner> line;
        for (std::size_t i = 0; i < m + (wrapAlong ? 1 : 0); ++i) {
            line.push_back(corner(i, 0));
        }
        out->polylines.add(line);

        return;
    }

    switch (params.surfaceType) {
    case eGeoSweepSurfaceTypeRows:
        for (std::size_t i = 0; i < m; ++i) {
            std::vector<Corner> line;
            for (std::size_t k = 0; k < n + (wrapAcross ? 1 : 0); ++k) {
                line.push_back(corner(i, k));
            }
            out->polylines.add(line);
        }
        break;
    case eGeoSweepSurfaceTypeColumns:
        for (std::size_t k = 0; k < n; ++k) {
            std::vector<Corner> line;
            for (std::size_t i = 0; i < m + (wrapAlong ? 1 : 0); ++i) {
                line.push_back(corner(i, k));
            }
            out->polylines.add(line);
        }
        break;
    case eGeoSweepSurfaceTypeQuads:
    case eGeoSweepSurfaceTypeTriangles:
        for (std::size_t i = 0; i < along; ++i) {
            for (std::size_t k = 0; k < across; ++k) {
                // Counter-clockwise seen from outside for a cross section that turns counter-clockwise in its XY plane.
                const Corner a = corner(i, k);
                const Corner b = corner(i, k + 1);
                const Corner c = corner(i + 1, k + 1);
                const Corner d = corner(i + 1, k);
                if (params.surfaceType == eGeoSweepSurfaceTypeQuads) {
                    out->polygons.add({ a, b, c, d });
                } else {
                    out->polygons.add({ a, b, c });
                    out->polygons.add({ a, c, d });
                }
            }
        }
        if (params.endCaps != eGeoSweepEndCapsNone && wrapAcross && !wrapAlong) {
            addCaps(builder, source, carry, bb, section, params, first, out);
        }
        break;
    }
}

struct WrittenBuffer {
    GeoOffset firstVertex;
    GeoOffset firstPrimitive;
    const PrimitiveBuffer* buffer;
};

void
appendBuffer(GeoDetailBuilder& builder,
             GeoPrimitiveTypeEnum type,
             const PrimitiveBuffer& buffer,
             std::vector<WrittenBuffer>* written)
{
    if (buffer.counts.empty()) {
        return;
    }
    std::vector<GeoOffset> points;
    points.reserve(buffer.corners.size());
    for (const Corner& c : buffer.corners) {
        points.push_back(c.point);
    }
    const GeoOffset firstVertex = builder.detail().vertexMap().offsetSize();
    const GeoOffset firstPrimitive = builder.detail().primitiveMap().offsetSize();
    builder.appendPrimitives(type, buffer.counts, points);
    written->push_back(WrittenBuffer { firstVertex, firstPrimitive, &buffer });
}

/** Backbone primitive attributes and groups for each new primitive, cross-section vertex attributes for each new vertex. */
void
carryPrimitiveAndVertexAttributes(GeoDetailBuilder& builder,
                                  const GeoDetail& source,
                                  const GeoDetail* crossSections,
                                  const std::vector<WrittenBuffer>& written)
{
    const GeoAttributePairs primitivePairs = geoCarriedAttributes(source, builder, eGeoAttribClassPrimitive, false);
    GeoAttributePairs vertexPairs;
    if (crossSections) {
        vertexPairs = geoCarriedAttributes(*crossSections, builder, eGeoAttribClassVertex, true);
    }
    for (const WrittenBuffer& w : written) {
        for (std::size_t p = 0; p < w.buffer->origins.size(); ++p) {
            const GeoOffset origin = w.buffer->origins[p];
            GeoElementMix mix;
            mix.a = mix.b = origin;
            geoCarryMix(primitivePairs, std::size_t(w.firstPrimitive) + p, mix);
            geoCarryGroups(source, builder, eGeoAttribClassPrimitive, origin, w.firstPrimitive + GeoOffset(p), 1);
        }
        for (std::size_t j = 0; j < w.buffer->corners.size(); ++j) {
            const Corner& corner = w.buffer->corners[j];
            if (corner.section && corner.sectionPoint < corner.section->vertexMix.size()) {
                geoCarryMix(vertexPairs, std::size_t(w.firstVertex) + j, corner.section->vertexMix[corner.sectionPoint]);
            }
        }
    }
}

void
writeUVs(GeoDetailBuilder& builder,
         const std::vector<WrittenBuffer>& written)
{
    GeoAttribute& uv = geoVertexUVAttribute(builder);
    for (const WrittenBuffer& w : written) {
        const PrimitiveBuffer* buffer = w.buffer;
        for (std::size_t j = 0; j < buffer->corners.size(); ++j) {
            const std::size_t vertex = std::size_t(w.firstVertex) + j;
            if (uv.storage() == eGeoStorageFloat64) {
                uv.set<double>(vertex, buffer->corners[j].u, 0);
                uv.set<double>(vertex, buffer->corners[j].v, 1);
            } else {
                uv.set<float>(vertex, float(buffer->corners[j].u), 0);
                uv.set<float>(vertex, float(buffer->corners[j].v), 1);
            }
        }
    }
}

bool
isSelected(const GeoElementMask& mask,
           GeoOffset prim)
{
    return std::size_t(prim) < mask.size() && mask[std::size_t(prim)];
}

} // anonymous namespace

bool
GeoSweep::sweep(GeoDetailBuilder& builder,
                const GeoDetail* crossSections,
                const GeoSweepParams& params,
                std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error) {
            *error = message;
        }

        return false;
    };
    if (params.surfaceShape == eGeoSweepSurfaceShapeRoundTube && params.columns < 3) {
        return fail("A round tube needs at least 3 columns");
    }
    if (params.surfaceShape == eGeoSweepSurfaceShapeRibbon && params.columns < 1) {
        return fail("A ribbon needs at least 1 column");
    }
    if (params.upVectorType == eGeoSweepUpVectorFixed && !(norm(params.upVector) > 0.)) {
        return fail("The up vector must not be zero");
    }

    const GeoDetail source = builder.detail();
    const GeoAttribute* upAttribute = nullptr;
    if (params.upVectorType == eGeoSweepUpVectorAttribute) {
        upAttribute = source.findAttribute(eGeoAttribClassPoint, params.upVectorAttribute);
        if (!upAttribute || upAttribute->isArray() || upAttribute->tupleSize() < 3
            || (upAttribute->storage() != eGeoStorageFloat32 && upAttribute->storage() != eGeoStorageFloat64)) {
            return fail("The up vector attribute must be a float point attribute with three components");
        }
    }

    GeoElementMask mask(source.elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(source, eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }

    std::vector<CrossSection> sections;
    switch (params.surfaceShape) {
    case eGeoSweepSurfaceShapeSecondInput:
        if (crossSections) {
            crossSections->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                CurvePoints curve;
                if (!readCurve(*crossSections, prim, &curve)) {
                    return;
                }
                CrossSection section;
                section.points = std::move(curve.positions);
                section.closed = curve.closed;
                for (const GeoCurveSample& sample : curve.samples) {
                    section.pointMix.push_back(geoSamplePointMix(*crossSections, prim, sample));
                    section.vertexMix.push_back(geoSampleVertexMix(*crossSections, prim, sample));
                }
                finishCrossSection(&section);
                sections.push_back(std::move(section));
            });
        }
        if (sections.empty()) {
            CrossSection point;
            point.points.push_back(Vec3 { 0., 0., 0. });
            finishCrossSection(&point);
            sections.push_back(std::move(point));
        }
        break;
    case eGeoSweepSurfaceShapeRoundTube: {
        CrossSection tube;
        tube.closed = true;
        for (int k = 0; k < params.columns; ++k) {
            const double angle = 2. * kPi * double(k) / double(params.columns);
            tube.points.push_back(Vec3 { params.radius * std::cos(angle), params.radius * std::sin(angle), 0. });
        }
        finishCrossSection(&tube);
        sections.push_back(std::move(tube));
        break;
    }
    case eGeoSweepSurfaceShapeSquareTube: {
        const double h = 0.5 * params.width;
        CrossSection square;
        square.closed = true;
        square.points = { Vec3 { h, -h, 0. }, Vec3 { h, h, 0. }, Vec3 { -h, h, 0. }, Vec3 { -h, -h, 0. } };
        finishCrossSection(&square);
        sections.push_back(std::move(square));
        break;
    }
    case eGeoSweepSurfaceShapeRibbon: {
        // From +X to -X, so the faces look up the up vector.
        CrossSection ribbon;
        for (int k = 0; k <= params.columns; ++k) {
            ribbon.points.push_back(Vec3 { params.width * (0.5 - double(k) / double(params.columns)), 0., 0. });
        }
        finishCrossSection(&ribbon);
        sections.push_back(std::move(ribbon));
        break;
    }
    }

    std::vector<Backbone> backbones;
    source.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset prim) {
        if (!isSelected(mask, prim)) {
            return;
        }
        Backbone bb;
        bb.prim = prim;
        bb.index = index;
        if (!readCurve(source, prim, &bb.curve) || !buildFrames(source, params, upAttribute, &bb)) {
            return;
        }
        for (const GeoCurveSample& sample : bb.curve.samples) {
            bb.pointMix.push_back(geoSamplePointMix(source, prim, sample));
        }
        backbones.push_back(std::move(bb));
    });

    Output out;
    std::vector<GeoOffset> removed;
    const GeoDetail* sectionDetail = params.surfaceShape == eGeoSweepSurfaceShapeSecondInput ? crossSections : nullptr;
    PointCarry carry;
    if (!backbones.empty()) {
        carry = pointCarry(builder, source, sectionDetail);
    }
    for (const Backbone& bb : backbones) {
        out.polygons.origin = out.polylines.origin = bb.prim;
        if (params.crossSectionOrder == eGeoSweepCrossSectionOrderCycle) {
            sweepOne(builder, source, carry, bb, sections[std::size_t(bb.index) % sections.size()], params, &out);
        } else {
            for (const CrossSection& section : sections) {
                sweepOne(builder, source, carry, bb, section, params, &out);
            }
        }
        removed.push_back(bb.prim);
    }

    std::vector<WrittenBuffer> written;
    appendBuffer(builder, eGeoPrimitivePolygon, out.polygons, &written);
    appendBuffer(builder, eGeoPrimitivePolyline, out.polylines, &written);
    carryPrimitiveAndVertexAttributes(builder, source, sectionDetail, written);
    if (params.computeUVs && !written.empty()) {
        writeUVs(builder, written);
    }
    builder.deletePrimitives(removed, true);

    return true;
}

GeoSweep::GeoSweep(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoSweep::~GeoSweep()
{
}

const NodeSpec*
GeoSweep::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoSweep::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoSweepParamGroup);
    group->setHintToolTip(tr("The backbone curves to sweep along: element numbers and ranges (0-10, 0-20:2), group names "
                             "or globs, * for everything, @attribute comparisons, and the prefixes ! (everything the term "
                             "does not select) and ^ (remove the term's elements). Blank means every primitive. Primitives "
                             "that are not curves pass through.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    const KnobGroupPtr surfaceGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Surface"), "surface", true);
    KnobChoicePtr shape = createKnob<KnobChoice>(tr("Surface Shape").toStdString());
    shape->setName(kGeoSweepParamSurfaceShape);
    shape->setHintToolTip(tr("The cross section swept along each curve.").toStdString());
    std::vector<ChoiceOption> shapeOptions;
    shapeOptions.push_back(ChoiceOption("secondInput", tr("Second Input Cross Sections").toStdString(),
                                        tr("The curves of the second input, drawn in their XY plane around the origin. With "
                                           "nothing there, the curve is traced as a polyline.")
                                            .toStdString()));
    shapeOptions.push_back(ChoiceOption("roundTube", tr("Round Tube").toStdString(),
                                        tr("A circle of Columns points at the given radius.").toStdString()));
    shapeOptions.push_back(ChoiceOption("squareTube", tr("Square Tube").toStdString(),
                                        tr("A square whose sides are Width long.").toStdString()));
    shapeOptions.push_back(ChoiceOption("ribbon", tr("Ribbon").toStdString(),
                                        tr("A flat strip Width wide across the curve, facing the up vector, cut into Columns.").toStdString()));
    shape->populateChoices(shapeOptions);
    shape->setDefaultValue((int)eGeoSweepSurfaceShapeSecondInput);
    shape->setAnimationEnabled(false);
    surfaceGroup->addKnob(shape);
    _surfaceShape = shape;

    KnobIntPtr columns = createKnob<KnobInt>(tr("Columns").toStdString());
    columns->setName(kGeoSweepParamColumns);
    columns->setHintToolTip(tr("The points around a round tube, or the strips across a ribbon.").toStdString());
    columns->setDefaultValue(8);
    columns->setMinimum(1);
    columns->setDisplayMinimum(3);
    columns->setDisplayMaximum(64);
    columns->setAnimationEnabled(false);
    surfaceGroup->addKnob(columns);
    _columns = columns;

    KnobDoublePtr radius = createKnob<KnobDouble>(tr("Radius").toStdString());
    radius->setName(kGeoSweepParamRadius);
    radius->setHintToolTip(tr("The radius of a round tube.").toStdString());
    radius->setDefaultValue(0.1);
    radius->setDisplayMinimum(0.);
    radius->setDisplayMaximum(10.);
    surfaceGroup->addKnob(radius);
    _radius = radius;

    KnobDoublePtr width = createKnob<KnobDouble>(tr("Width").toStdString());
    width->setName(kGeoSweepParamWidth);
    width->setHintToolTip(tr("The side of a square tube, or the width of a ribbon.").toStdString());
    width->setDefaultValue(0.2);
    width->setDisplayMinimum(0.);
    width->setDisplayMaximum(10.);
    surfaceGroup->addKnob(width);
    _width = width;

    KnobChoicePtr order = createKnob<KnobChoice>(tr("Cross Section Order").toStdString());
    order->setName(kGeoSweepParamCrossSectionOrder);
    order->setHintToolTip(tr("Which of the second input's cross sections each curve gets.").toStdString());
    std::vector<ChoiceOption> orderOptions;
    orderOptions.push_back(ChoiceOption("all", tr("All").toStdString(),
                                        tr("Every cross section is swept along every curve.").toStdString()));
    orderOptions.push_back(ChoiceOption("cycle", tr("Cycle By Primitive").toStdString(),
                                        tr("Curve number i gets cross section i, wrapping around when there are fewer cross sections.").toStdString()));
    order->populateChoices(orderOptions);
    order->setDefaultValue((int)eGeoSweepCrossSectionOrderAll);
    order->setAnimationEnabled(false);
    surfaceGroup->addKnob(order);
    _crossSectionOrder = order;
    GeoAttribOps::geoOpsAddSeparator(this, surfaceGroup, "surfaceTypeSeparator");
    KnobChoicePtr surfaceType = createKnob<KnobChoice>(tr("Surface Type").toStdString());
    surfaceType->setName(kGeoSweepParamSurfaceType);
    surfaceType->setHintToolTip(tr("The primitives the sweep is built from.").toStdString());
    std::vector<ChoiceOption> typeOptions;
    typeOptions.push_back(ChoiceOption("rows", tr("Rows").toStdString(),
                                       tr("A polyline for each copy of the cross section.").toStdString()));
    typeOptions.push_back(ChoiceOption("columns", tr("Columns").toStdString(),
                                       tr("A polyline along the curve for each point of the cross section.").toStdString()));
    typeOptions.push_back(ChoiceOption("quads", tr("Quads").toStdString(),
                                       tr("A quad between each pair of neighbouring rows and columns.").toStdString()));
    typeOptions.push_back(ChoiceOption("triangles", tr("Triangles").toStdString(),
                                       tr("Each quad cut into two triangles.").toStdString()));
    surfaceType->populateChoices(typeOptions);
    surfaceType->setDefaultValue((int)eGeoSweepSurfaceTypeQuads);
    surfaceType->setAnimationEnabled(false);
    surfaceGroup->addKnob(surfaceType);
    _surfaceType = surfaceType;

    KnobChoicePtr caps = createKnob<KnobChoice>(tr("End Caps").toStdString());
    caps->setName(kGeoSweepParamEndCaps);
    caps->setHintToolTip(tr("Closes the ends of an open curve swept with a closed cross section, for quads and triangles.").toStdString());
    std::vector<ChoiceOption> capOptions;
    capOptions.push_back(ChoiceOption("none", tr("None").toStdString(), tr("The ends stay open.").toStdString()));
    capOptions.push_back(ChoiceOption("unified", tr("Unified").toStdString(),
                                      tr("One polygon through the cross section's points at each end.").toStdString()));
    capOptions.push_back(ChoiceOption("grid", tr("Grid").toStdString(),
                                      tr("Quads meeting at a point in the middle of the cross section, with a triangle where "
                                         "the point count is odd. Cross sections of four points or fewer get one polygon.")
                                          .toStdString()));
    caps->populateChoices(capOptions);
    caps->setDefaultValue((int)eGeoSweepEndCapsNone);
    caps->setAnimationEnabled(false);
    surfaceGroup->addKnob(caps);
    _endCaps = caps;

    const KnobGroupPtr scaleAlongCurveGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Scale Along Curve"), "scaleAlongCurve", false);
    KnobBoolPtr applyScale = createKnob<KnobBool>(tr("Apply Scale Along Curve").toStdString());
    applyScale->setName(kGeoSweepParamApplyScaleAlongCurve);
    applyScale->setHintToolTip(tr("Scales the cross section by the Scale Ramp along the curve.").toStdString());
    applyScale->setDefaultValue(false);
    applyScale->setAnimationEnabled(false);
    scaleAlongCurveGroup->addKnob(applyScale);
    _applyScaleAlongCurve = applyScale;

    KnobParametricPtr scaleRamp = createKnob<KnobParametric>(tr("Scale Ramp").toStdString(), 1);
    scaleRamp->setName(kGeoSweepParamScaleRamp);
    scaleRamp->setHintToolTip(tr("The cross section's scale against curveu, the distance along the curve as a fraction of "
                                 "its length: 0 at the start, 1 at the end.")
                                  .toStdString());
    scaleRamp->setDimensionName(0, "scale");
    scaleRamp->setParametricRange(0., 1.);
    scaleRamp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 2.));
    {
        StatusEnum first = scaleRamp->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., 1., eKeyframeTypeLinear);
        StatusEnum second = scaleRamp->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., 1., eKeyframeTypeLinear);
        Q_UNUSED(first);
        Q_UNUSED(second);
    }
    scaleRamp->setDefaultCurvesFromCurves();
    scaleAlongCurveGroup->addKnob(scaleRamp);
    _scaleRamp = scaleRamp;

    const KnobGroupPtr rollAndTwistGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Roll And Twist"), "rollAndTwist", false);
    KnobBoolPtr applyRoll = createKnob<KnobBool>(tr("Apply Roll Or Twist").toStdString());
    applyRoll->setName(kGeoSweepParamApplyRollOrTwist);
    applyRoll->setHintToolTip(tr("Turns the cross section about the curve by Roll, plus the twist given by Full Twists and "
                                 "Partial Twist, reached along the curve as the Twist Ramp says.")
                                  .toStdString());
    applyRoll->setDefaultValue(false);
    applyRoll->setAnimationEnabled(false);
    rollAndTwistGroup->addKnob(applyRoll);
    _applyRollOrTwist = applyRoll;

    KnobDoublePtr roll = createKnob<KnobDouble>(tr("Roll").toStdString());
    roll->setName(kGeoSweepParamRoll);
    roll->setHintToolTip(tr("A turn about the curve, in degrees, applied everywhere along it.").toStdString());
    roll->setDefaultValue(0.);
    roll->setDisplayMinimum(-180.);
    roll->setDisplayMaximum(180.);
    rollAndTwistGroup->addKnob(roll);
    _roll = roll;

    KnobIntPtr fullTwists = createKnob<KnobInt>(tr("Full Twists").toStdString());
    fullTwists->setName(kGeoSweepParamFullTwists);
    fullTwists->setHintToolTip(tr("Whole turns the cross section makes about the curve from start to end.").toStdString());
    fullTwists->setDefaultValue(0);
    fullTwists->setDisplayMinimum(-10);
    fullTwists->setDisplayMaximum(10);
    rollAndTwistGroup->addKnob(fullTwists);
    _fullTwists = fullTwists;

    KnobDoublePtr partialTwist = createKnob<KnobDouble>(tr("Partial Twist").toStdString());
    partialTwist->setName(kGeoSweepParamPartialTwist);
    partialTwist->setHintToolTip(tr("Degrees of twist added to the full twists.").toStdString());
    partialTwist->setDefaultValue(0.);
    partialTwist->setDisplayMinimum(-360.);
    partialTwist->setDisplayMaximum(360.);
    rollAndTwistGroup->addKnob(partialTwist);
    _partialTwist = partialTwist;

    KnobParametricPtr twistRamp = createKnob<KnobParametric>(tr("Twist Ramp").toStdString(), 1);
    twistRamp->setName(kGeoSweepParamTwistRamp);
    twistRamp->setHintToolTip(tr("The fraction of the twist reached against curveu. The default straight line twists evenly "
                                 "along the curve's length.")
                                  .toStdString());
    twistRamp->setDimensionName(0, "twist");
    twistRamp->setParametricRange(0., 1.);
    twistRamp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    {
        StatusEnum first = twistRamp->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., 0., eKeyframeTypeLinear);
        StatusEnum second = twistRamp->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., 1., eKeyframeTypeLinear);
        Q_UNUSED(first);
        Q_UNUSED(second);
    }
    twistRamp->setDefaultCurvesFromCurves();
    rollAndTwistGroup->addKnob(twistRamp);
    _twistRamp = twistRamp;

    const KnobGroupPtr orientationGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Orientation"), "orientation", false);
    KnobChoicePtr upType = createKnob<KnobChoice>(tr("Up Vector Type").toStdString());
    upType->setName(kGeoSweepParamUpVectorType);
    upType->setHintToolTip(tr("Where the cross section's up direction comes from.").toStdString());
    std::vector<ChoiceOption> upOptions;
    upOptions.push_back(ChoiceOption("rotationMinimizing", tr("Rotation Minimizing Frames").toStdString(),
                                     tr("Carries the frame along the curve with as little turning about it as possible. On "
                                        "a closed curve the twist left over after one turn is spread evenly along it.")
                                         .toStdString()));
    upOptions.push_back(ChoiceOption("attribute", tr("Attribute").toStdString(),
                                     tr("A vector point attribute on the curves, named by Up Vector Attribute.").toStdString()));
    upOptions.push_back(ChoiceOption("fixed", tr("Fixed Vector").toStdString(),
                                     tr("The Up Vector everywhere.").toStdString()));
    upType->populateChoices(upOptions);
    upType->setDefaultValue((int)eGeoSweepUpVectorRotationMinimizing);
    upType->setAnimationEnabled(false);
    orientationGroup->addKnob(upType);
    _upVectorType = upType;

    KnobStringPtr upAttribute = createKnob<KnobString>(tr("Up Vector Attribute").toStdString());
    upAttribute->setName(kGeoSweepParamUpVectorAttribute);
    upAttribute->setHintToolTip(tr("The vector point attribute holding the up direction. Where it is parallel to the curve, "
                                   "the frame of the point before carries on.")
                                    .toStdString());
    upAttribute->setDefaultValue("up");
    upAttribute->setAnimationEnabled(false);
    orientationGroup->addKnob(upAttribute);
    _upVectorAttribute = upAttribute;

    KnobDoublePtr upVector = createKnob<KnobDouble>(tr("Up Vector").toStdString(), 3);
    upVector->setName(kGeoSweepParamUpVector);
    upVector->setHintToolTip(tr("The up direction everywhere along the curves. Where it is parallel to the curve, the frame of "
                                "the point before carries on.")
                                 .toStdString());
    const double upDefaults[3] = { 0., 1., 0. };
    for (int i = 0; i < 3; ++i) {
        upVector->setDefaultValue(upDefaults[i], i);
        upVector->setDisplayMinimum(-1., i);
        upVector->setDisplayMaximum(1., i);
    }
    orientationGroup->addKnob(upVector);
    _upVector = upVector;

    const KnobGroupPtr uvsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("UVs"), "uvs", false);
    KnobBoolPtr computeUVs = createKnob<KnobBool>(tr("Compute UVs").toStdString());
    computeUVs->setName(kGeoSweepParamComputeUVs);
    computeUVs->setHintToolTip(tr("Writes the uv vertex attribute: U along the curve and V along the cross section, both by "
                                  "length. Caps are mapped flat from the cross section.")
                                   .toStdString());
    computeUVs->setDefaultValue(false);
    computeUVs->setAnimationEnabled(false);
    uvsGroup->addKnob(computeUVs);
    _computeUVs = computeUVs;

    KnobBoolPtr scaleUVs = createKnob<KnobBool>(tr("Scale UVs To Length").toStdString());
    scaleUVs->setName(kGeoSweepParamScaleUVsToLength);
    scaleUVs->setHintToolTip(tr("U and V are lengths in the unit of P, so a texture keeps its proportions. Off, each runs "
                                "from 0 to 1.")
                                 .toStdString());
    scaleUVs->setDefaultValue(false);
    scaleUVs->setAnimationEnabled(false);
    uvsGroup->addKnob(scaleUVs);
    _scaleUVsToLength = scaleUVs;

    updateEnabled();
}

void
GeoSweep::updateEnabled()
{
    const auto enable = [](const KnobIWPtr& target, bool on) {
        if (const KnobIPtr k = target.lock()) {
            k->setAllDimensionsEnabled(on);
        }
    };
    const auto boolOf = [](const KnobBoolWPtr& knob) {
        const KnobBoolPtr locked = knob.lock();

        return locked && locked->getValue();
    };
    const auto choiceOf = [](const KnobChoiceWPtr& knob, int fallback) {
        const KnobChoicePtr locked = knob.lock();

        return locked ? locked->getValue() : fallback;
    };
    const int shape = choiceOf(_surfaceShape, (int)eGeoSweepSurfaceShapeSecondInput);
    enable(_columns, shape == eGeoSweepSurfaceShapeRoundTube || shape == eGeoSweepSurfaceShapeRibbon);
    enable(_radius, shape == eGeoSweepSurfaceShapeRoundTube);
    enable(_width, shape == eGeoSweepSurfaceShapeSquareTube || shape == eGeoSweepSurfaceShapeRibbon);
    enable(_crossSectionOrder, shape == eGeoSweepSurfaceShapeSecondInput);
    const bool scale = boolOf(_applyScaleAlongCurve);
    enable(_scaleRamp, scale);
    const bool roll = boolOf(_applyRollOrTwist);
    enable(_roll, roll);
    enable(_fullTwists, roll);
    enable(_partialTwist, roll);
    enable(_twistRamp, roll);
    const int up = choiceOf(_upVectorType, (int)eGeoSweepUpVectorRotationMinimizing);
    enable(_upVectorAttribute, up == eGeoSweepUpVectorAttribute);
    enable(_upVector, up == eGeoSweepUpVectorFixed);
    const int type = choiceOf(_surfaceType, (int)eGeoSweepSurfaceTypeQuads);
    enable(_endCaps, type == eGeoSweepSurfaceTypeQuads || type == eGeoSweepSurfaceTypeTriangles);
    enable(_scaleUVsToLength, boolOf(_computeUVs));
}

void
GeoSweep::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoSweep::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobIWPtr toggles[] = { _surfaceShape, _applyScaleAlongCurve, _applyRollOrTwist, _upVectorType, _surfaceType, _computeUVs };
    for (const KnobIWPtr& toggle : toggles) {
        const KnobIPtr locked = toggle.lock();
        if (locked && k == locked.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoSweep::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    GeoSweepParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    const int shape = valueAt<int>(_surfaceShape, (int)p.surfaceShape, args.time, args.view);
    if (shape >= eGeoSweepSurfaceShapeSecondInput && shape <= eGeoSweepSurfaceShapeRibbon) {
        p.surfaceShape = (GeoSweepSurfaceShapeEnum)shape;
    }
    p.columns = valueAt<int>(_columns, p.columns, args.time, args.view);
    p.radius = valueAt<double>(_radius, p.radius, args.time, args.view);
    p.width = valueAt<double>(_width, p.width, args.time, args.view);
    const int order = valueAt<int>(_crossSectionOrder, (int)p.crossSectionOrder, args.time, args.view);
    if (order >= eGeoSweepCrossSectionOrderAll && order <= eGeoSweepCrossSectionOrderCycle) {
        p.crossSectionOrder = (GeoSweepCrossSectionOrderEnum)order;
    }
    p.applyScaleAlongCurve = valueAt<bool>(_applyScaleAlongCurve, p.applyScaleAlongCurve, args.time, args.view);
    if (p.applyScaleAlongCurve) {
        p.scaleRamp = rampOf(_scaleRamp);
    }
    p.applyRollOrTwist = valueAt<bool>(_applyRollOrTwist, p.applyRollOrTwist, args.time, args.view);
    p.roll = valueAt<double>(_roll, p.roll, args.time, args.view);
    p.fullTwists = valueAt<int>(_fullTwists, p.fullTwists, args.time, args.view);
    p.partialTwist = valueAt<double>(_partialTwist, p.partialTwist, args.time, args.view);
    if (p.applyRollOrTwist) {
        p.twistRamp = rampOf(_twistRamp);
    }
    const int up = valueAt<int>(_upVectorType, (int)p.upVectorType, args.time, args.view);
    if (up >= eGeoSweepUpVectorRotationMinimizing && up <= eGeoSweepUpVectorFixed) {
        p.upVectorType = (GeoSweepUpVectorTypeEnum)up;
    }
    p.upVectorAttribute = valueAt<std::string>(_upVectorAttribute, p.upVectorAttribute, args.time, args.view);
    for (int i = 0; i < 3; ++i) {
        p.upVector[std::size_t(i)] = valueAt<double>(_upVector, p.upVector[std::size_t(i)], args.time, args.view, i);
    }
    const int type = valueAt<int>(_surfaceType, (int)p.surfaceType, args.time, args.view);
    if (type >= eGeoSweepSurfaceTypeRows && type <= eGeoSweepSurfaceTypeTriangles) {
        p.surfaceType = (GeoSweepSurfaceTypeEnum)type;
    }
    const int caps = valueAt<int>(_endCaps, (int)p.endCaps, args.time, args.view);
    if (caps >= eGeoSweepEndCapsNone && caps <= eGeoSweepEndCapsGrid) {
        p.endCaps = (GeoSweepEndCapsEnum)caps;
    }
    p.computeUVs = valueAt<bool>(_computeUVs, p.computeUVs, args.time, args.view);
    p.scaleUVsToLength = valueAt<bool>(_scaleUVsToLength, p.scaleUVsToLength, args.time, args.view);

    const GeoDetailConstPtr crossSections = p.surfaceShape == eGeoSweepSurfaceShapeSecondInput ? args.getInputDetail(1) : GeoDetailConstPtr();

    return renderGeometryFromInput(args, 0, [&p, &crossSections](GeoDetailBuilder& detail, std::string* error) {
        try {
            return sweep(detail, crossSections.get(), p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
