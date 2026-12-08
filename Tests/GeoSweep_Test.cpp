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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoRevolve.h"
#include "Engine/Nodes/Geometry/GeoSweep.h"

NATRON_NAMESPACE_USING

static_assert(GeoSweep::kNodeSpec.outputKind == eDataKindGeometry, "GeoSweep produces geometry");
static_assert(GeoRevolve::kNodeSpec.outputKind == eDataKindGeometry, "GeoRevolve produces geometry");

namespace {
typedef std::array<double, 3> Vec;

const double kPi = 3.14159265358979323846;
const double kTolerance = 1e-5;

GeoDetail
makeCurve(GeoPrimitiveTypeEnum type,
          const std::vector<Vec>& points)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    std::vector<GeoOffset> ids;
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
        ids.push_back(first + GeoOffset(i));
    }
    builder.appendPrimitive(type, ids);

    return builder.finish();
}

std::vector<Vec>
circle(int count,
       double radius,
       bool clockwise)
{
    std::vector<Vec> points;
    for (int k = 0; k < count; ++k) {
        const double angle = (clockwise ? -2. : 2.) * kPi * double(k) / double(count);
        points.push_back(Vec { radius * std::cos(angle), radius * std::sin(angle), 0. });
    }

    return points;
}

/** Area of a regular polygon of @p count sides inscribed in a circle of @p radius. */
double
polygonArea(int count,
            double radius)
{
    return 0.5 * double(count) * radius * radius * std::sin(2. * kPi / double(count));
}

const std::vector<Vec> kLine = { { 0, 0, 0 }, { 5, 0, 0 }, { 10, 0, 0 } };

GeoDetail
swept(const GeoDetail& backbone,
      const GeoDetail* crossSections,
      const GeoSweepParams& params)
{
    GeoDetailBuilder builder(backbone);
    std::string error;
    EXPECT_TRUE(GeoSweep::sweep(builder, crossSections, params, &error)) << error;

    return builder.finish();
}

GeoDetail
revolved(const GeoDetail& profile,
         const GeoRevolveParams& params)
{
    GeoDetailBuilder builder(profile);
    std::string error;
    EXPECT_TRUE(GeoRevolve::revolve(builder, params, &error)) << error;

    return builder.finish();
}

std::vector<std::vector<Vec>>
primitivesOf(const GeoDetail& d,
             GeoPrimitiveTypeEnum type)
{
    std::vector<std::vector<Vec>> result;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (d.primitiveType(prim) != type) {
            return;
        }
        std::vector<Vec> corners;
        const GeoVertexRange range = d.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            corners.push_back(d.pointPosition(d.vertexPoint(v)));
        }
        result.push_back(corners);
    });

    return result;
}

std::vector<Vec>
pointsOf(const GeoDetail& d)
{
    std::vector<Vec> result;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        result.push_back(d.pointPosition(point));
    });

    return result;
}

Vec
cross(const Vec& a,
      const Vec& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
dot(const Vec& a,
    const Vec& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/** Twice the area vector of a polygon; its direction is the counter-clockwise normal. */
Vec
newell(const std::vector<Vec>& polygon)
{
    Vec n = { 0., 0., 0. };
    for (std::size_t j = 0; j < polygon.size(); ++j) {
        const Vec c = cross(polygon[j], polygon[(j + 1) % polygon.size()]);
        n = { n[0] + c[0], n[1] + c[1], n[2] + c[2] };
    }

    return n;
}

double
signedVolume(const GeoDetail& d)
{
    double volume = 0.;
    for (const std::vector<Vec>& polygon : primitivesOf(d, eGeoPrimitivePolygon)) {
        for (std::size_t j = 1; j + 1 < polygon.size(); ++j) {
            volume += dot(polygon[0], cross(polygon[j], polygon[j + 1])) / 6.;
        }
    }

    return volume;
}

double
distanceFromXAxis(const Vec& p)
{
    return std::sqrt(p[1] * p[1] + p[2] * p[2]);
}

double
distanceFromYAxis(const Vec& p)
{
    return std::sqrt(p[0] * p[0] + p[2] * p[2]);
}

struct Range {
    double min = std::numeric_limits<double>::max();
    double max = -std::numeric_limits<double>::max();
};

/** The range of each uv component over the vertices of every live polygon. */
std::array<Range, 2>
uvRanges(const GeoDetail& d)
{
    std::array<Range, 2> ranges;
    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    EXPECT_TRUE(uv != nullptr);
    if (!uv) {
        return ranges;
    }
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = d.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            for (int c = 0; c < 2; ++c) {
                const double value = uv->get<float>(std::size_t(v), c);
                ranges[std::size_t(c)].min = std::min(ranges[std::size_t(c)].min, value);
                ranges[std::size_t(c)].max = std::max(ranges[std::size_t(c)].max, value);
            }
        }
    });

    return ranges;
}

GeoSweepParams
tubeParams(double radius,
           int columns)
{
    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeRoundTube;
    p.radius = radius;
    p.columns = columns;

    return p;
}
/** A curve whose points carry the float attribute @p name, valued by the entries of @p values, and whose primitive has int attribute "tag" 42 and group "keep". */
GeoDetail
makeTaggedCurve(GeoPrimitiveTypeEnum type,
                const std::vector<Vec>& points,
                const std::string& name,
                const std::vector<float>& values)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    std::vector<GeoOffset> ids;
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 1;
    GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
        attribute.set<float>(std::size_t(first) + i, values[i], 0);
        ids.push_back(first + GeoOffset(i));
    }
    const GeoOffset prim = builder.appendPrimitive(type, ids);
    GeoAttributeDesc tagDesc;
    tagDesc.name = "tag";
    tagDesc.storage = eGeoStorageInt32;
    tagDesc.tupleSize = 1;
    builder.addAttribute(eGeoAttribClassPrimitive, tagDesc).set<std::int32_t>(std::size_t(prim), 42, 0);
    builder.addGroup(eGeoAttribClassPrimitive, "keep").add(prim);
    builder.addGroup(eGeoAttribClassPoint, "ends").add(first);

    return builder.finish();
}

/** Calls f(point offset) for each live point of @p d. */
template <typename F>
void
forEachPoint(const GeoDetail& d,
             F&& f)
{
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) { f(point); });
}

void
expectPrimitivesCarryTag(const GeoDetail& out)
{
    const GeoAttribute* tag = out.findAttribute(eGeoAttribClassPrimitive, "tag");
    const GeoElementGroup* keep = out.findGroup(eGeoAttribClassPrimitive, "keep");
    ASSERT_NE(nullptr, tag);
    ASSERT_NE(nullptr, keep);
    std::size_t count = 0;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        ++count;
        EXPECT_EQ(tag->get<std::int32_t>(std::size_t(prim), 0), 42);
        EXPECT_TRUE(keep->contains(prim));
    });
    EXPECT_GT(count, std::size_t(0));
}
} // anonymous namespace

TEST(GeoSweep, CircleAlongLineIsCylinder)
{
    for (const bool clockwise : { false, true }) {
        const GeoDetail section = makeCurve(eGeoPrimitivePolygon, circle(32, 1., clockwise));
        GeoSweepParams p;
        p.endCaps = eGeoSweepEndCapsUnified;
        const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), &section, p);

        EXPECT_TRUE(primitivesOf(out, eGeoPrimitivePolyline).empty());
        EXPECT_EQ(primitivesOf(out, eGeoPrimitivePolygon).size(), std::size_t(2 * 32 + 2));
        const std::vector<Vec> points = pointsOf(out);
        EXPECT_EQ(points.size(), std::size_t(3 * 32));
        double minX = 1e9, maxX = -1e9;
        for (const Vec& q : points) {
            EXPECT_NEAR(distanceFromXAxis(q), 1., kTolerance);
            minX = std::min(minX, q[0]);
            maxX = std::max(maxX, q[0]);
        }
        EXPECT_NEAR(minX, 0., kTolerance);
        EXPECT_NEAR(maxX, 10., kTolerance);
        const double volume = signedVolume(out);
        EXPECT_GT(volume, 0.);
        EXPECT_NEAR(volume, polygonArea(32, 1.) * 10., 1e-3);
    }
}

TEST(GeoSweep, RoundTubeNeedsNoSecondInput)
{
    GeoSweepParams p = tubeParams(0.5, 16);
    p.endCaps = eGeoSweepEndCapsUnified;
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);

    for (const Vec& q : pointsOf(out)) {
        EXPECT_NEAR(distanceFromXAxis(q), 0.5, kTolerance);
    }
    const double expected = polygonArea(16, 0.5) * 10.;
    EXPECT_NEAR(signedVolume(out), expected, 1e-4);

    p.endCaps = eGeoSweepEndCapsGrid;
    const GeoDetail grid = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    EXPECT_NEAR(signedVolume(grid), expected, 1e-4);
    for (const std::vector<Vec>& polygon : primitivesOf(grid, eGeoPrimitivePolygon)) {
        EXPECT_EQ(polygon.size(), std::size_t(4));
    }
}

TEST(GeoSweep, TrianglesSurfaceTriangulatesUnifiedCaps)
{
    // A concave L, so a fan from its first corner would leave the outline.
    const std::vector<Vec> l = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 } };
    const GeoDetail section = makeCurve(eGeoPrimitivePolygon, l);
    GeoSweepParams p;
    p.surfaceType = eGeoSweepSurfaceTypeTriangles;
    p.endCaps = eGeoSweepEndCapsUnified;
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), &section, p);

    const std::vector<std::vector<Vec>> polygons = primitivesOf(out, eGeoPrimitivePolygon);
    EXPECT_EQ(polygons.size(), std::size_t(2 * 2 * 6 + 2 * 4));
    for (const std::vector<Vec>& polygon : polygons) {
        EXPECT_EQ(polygon.size(), std::size_t(3));
    }
    const double volume = signedVolume(out);
    EXPECT_GT(volume, 0.);
    EXPECT_NEAR(volume, 3. * 10., 1e-3);
}

TEST(GeoSweep, ConstantScaleRampHalvesRadius)
{
    GeoSweepParams p = tubeParams(1., 12);
    p.applyScaleAlongCurve = true;
    p.scaleRamp = [](double /*u*/) {
        return 0.5;
    };
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);

    const std::vector<Vec> points = pointsOf(out);
    ASSERT_EQ(points.size(), std::size_t(3 * 12));
    for (const Vec& q : points) {
        EXPECT_NEAR(distanceFromXAxis(q), 0.5, kTolerance);
    }
}

TEST(GeoSweep, ClosedBackboneMakesClosedTube)
{
    const std::vector<Vec> square = { { 0, 0, 0 }, { 0, 0, 10 }, { 10, 0, 10 }, { 10, 0, 0 } };
    GeoSweepParams p = tubeParams(0.5, 8);
    p.endCaps = eGeoSweepEndCapsUnified;
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolygon, square), nullptr, p);

    const std::vector<std::vector<Vec>> polygons = primitivesOf(out, eGeoPrimitivePolygon);
    EXPECT_EQ(polygons.size(), std::size_t(4 * 8));
    EXPECT_GT(signedVolume(out), 0.);
}

TEST(GeoSweep, RowsAndColumns)
{
    GeoSweepParams p = tubeParams(1., 8);
    p.surfaceType = eGeoSweepSurfaceTypeRows;
    const GeoDetail rows = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    const std::vector<std::vector<Vec>> rowLines = primitivesOf(rows, eGeoPrimitivePolyline);
    ASSERT_EQ(rowLines.size(), std::size_t(3));
    for (const std::vector<Vec>& line : rowLines) {
        EXPECT_EQ(line.size(), std::size_t(9));
    }

    p.surfaceType = eGeoSweepSurfaceTypeColumns;
    const GeoDetail columns = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    const std::vector<std::vector<Vec>> columnLines = primitivesOf(columns, eGeoPrimitivePolyline);
    ASSERT_EQ(columnLines.size(), std::size_t(8));
    for (const std::vector<Vec>& line : columnLines) {
        EXPECT_EQ(line.size(), std::size_t(3));
    }

    p.surfaceType = eGeoSweepSurfaceTypeTriangles;
    p.endCaps = eGeoSweepEndCapsUnified;
    const GeoDetail triangles = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    EXPECT_EQ(primitivesOf(triangles, eGeoPrimitivePolygon).size(), std::size_t(2 * 2 * 8 + 2 * (8 - 2)));
    EXPECT_NEAR(signedVolume(triangles), polygonArea(8, 1.) * 10., 1e-4);
}

TEST(GeoSweep, RibbonFacesUpVector)
{
    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeRibbon;
    p.width = 2.;
    p.columns = 2;
    p.upVectorType = eGeoSweepUpVectorFixed;
    p.upVector = { 0., 1., 0. };
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);

    const std::vector<std::vector<Vec>> polygons = primitivesOf(out, eGeoPrimitivePolygon);
    ASSERT_EQ(polygons.size(), std::size_t(2 * 2));
    for (const std::vector<Vec>& polygon : polygons) {
        const Vec n = newell(polygon);
        EXPECT_GT(n[1], 0.);
        EXPECT_NEAR(n[0], 0., kTolerance);
        EXPECT_NEAR(n[2], 0., kTolerance);
    }
    for (const Vec& q : pointsOf(out)) {
        EXPECT_NEAR(q[1], 0., kTolerance);
        EXPECT_LE(std::abs(q[2]), 1. + kTolerance);
    }
}

TEST(GeoSweep, UpAttributeTurnsRibbon)
{
    GeoDetailBuilder builder(makeCurve(eGeoPrimitivePolyline, kLine));
    GeoAttributeDesc desc;
    desc.name = "up";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;
    GeoAttribute& up = builder.addAttribute(eGeoAttribClassPoint, desc);
    builder.detail().pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        up.set<float>(std::size_t(point), 1.f, 2);
    });
    const GeoDetail backbone = builder.finish();

    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeRibbon;
    p.width = 2.;
    p.columns = 1;
    p.upVectorType = eGeoSweepUpVectorAttribute;
    const GeoDetail out = swept(backbone, nullptr, p);

    for (const std::vector<Vec>& polygon : primitivesOf(out, eGeoPrimitivePolygon)) {
        EXPECT_GT(newell(polygon)[2], 0.);
    }
    for (const Vec& q : pointsOf(out)) {
        EXPECT_NEAR(q[2], 0., kTolerance);
    }
}

TEST(GeoSweep, PartialTwistTurnsTheEnd)
{
    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeRibbon;
    p.width = 2.;
    p.columns = 1;
    p.applyRollOrTwist = true;
    p.partialTwist = 90.;
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);

    for (const Vec& q : pointsOf(out)) {
        if (std::abs(q[0]) < kTolerance) {
            EXPECT_NEAR(q[1], 0., kTolerance);
            EXPECT_NEAR(std::abs(q[2]), 1., kTolerance);
        } else if (std::abs(q[0] - 10.) < kTolerance) {
            EXPECT_NEAR(std::abs(q[1]), 1., kTolerance);
            EXPECT_NEAR(q[2], 0., kTolerance);
        } else {
            EXPECT_NEAR(std::abs(q[1]), std::sqrt(0.5), kTolerance);
            EXPECT_NEAR(std::abs(q[2]), std::sqrt(0.5), kTolerance);
        }
    }
}

TEST(GeoSweep, ZeroLengthSegmentKeepsTheTube)
{
    const std::vector<Vec> repeated = { { 0, 0, 0 }, { 0, 0, 0 }, { 5, 0, 0 }, { 5, 0, 0 }, { 10, 0, 0 } };
    const GeoDetail out = swept(makeCurve(eGeoPrimitivePolyline, repeated), nullptr, tubeParams(1., 8));

    for (const Vec& q : pointsOf(out)) {
        EXPECT_NEAR(distanceFromXAxis(q), 1., kTolerance);
    }
}

TEST(GeoSweep, UVsSpanCurveAndCrossSection)
{
    GeoSweepParams p = tubeParams(1., 16);
    p.computeUVs = true;
    const GeoDetail unit = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    const std::array<Range, 2> unitRanges = uvRanges(unit);
    EXPECT_NEAR(unitRanges[0].min, 0., kTolerance);
    EXPECT_NEAR(unitRanges[0].max, 1., kTolerance);
    EXPECT_NEAR(unitRanges[1].min, 0., kTolerance);
    EXPECT_NEAR(unitRanges[1].max, 1., kTolerance);

    p.scaleUVsToLength = true;
    const GeoDetail scaled = swept(makeCurve(eGeoPrimitivePolyline, kLine), nullptr, p);
    const std::array<Range, 2> scaledRanges = uvRanges(scaled);
    EXPECT_NEAR(scaledRanges[0].min, 0., kTolerance);
    EXPECT_NEAR(scaledRanges[0].max, 10., kTolerance);
    EXPECT_NEAR(scaledRanges[1].min, 0., kTolerance);
    EXPECT_NEAR(scaledRanges[1].max, 16. * 2. * std::sin(kPi / 16.), kTolerance);
}

TEST(GeoRevolve, SegmentParallelToAxisIsCylinder)
{
    const std::vector<Vec> segment = { { 1, 0, 0 }, { 1, 2, 0 } };
    GeoRevolveParams p;
    p.divisions = 12;
    const GeoDetail out = revolved(makeCurve(eGeoPrimitivePolyline, segment), p);

    const std::vector<Vec> points = pointsOf(out);
    EXPECT_EQ(points.size(), std::size_t(2 * 12));
    for (const Vec& q : points) {
        EXPECT_NEAR(distanceFromYAxis(q), 1., kTolerance);
        EXPECT_TRUE(std::abs(q[1]) < kTolerance || std::abs(q[1] - 2.) < kTolerance);
    }
    const std::vector<std::vector<Vec>> polygons = primitivesOf(out, eGeoPrimitivePolygon);
    ASSERT_EQ(polygons.size(), std::size_t(12));
    for (const std::vector<Vec>& polygon : polygons) {
        EXPECT_EQ(polygon.size(), std::size_t(4));
        const Vec n = newell(polygon);
        const Vec& corner = polygon[0];
        EXPECT_GT(n[0] * corner[0] + n[2] * corner[2], 0.);
    }
    EXPECT_TRUE(primitivesOf(out, eGeoPrimitivePolyline).empty());
}

TEST(GeoRevolve, ProfileTouchingAxisMakesTriangles)
{
    const std::vector<Vec> profile = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
    GeoRevolveParams p;
    p.divisions = 8;
    const GeoDetail out = revolved(makeCurve(eGeoPrimitivePolyline, profile), p);

    EXPECT_EQ(pointsOf(out).size(), std::size_t(2 + 2 * 8));
    const std::vector<std::vector<Vec>> polygons = primitivesOf(out, eGeoPrimitivePolygon);
    ASSERT_EQ(polygons.size(), std::size_t(3 * 8));
    std::size_t triangles = 0;
    for (const std::vector<Vec>& polygon : polygons) {
        const Vec n = newell(polygon);
        EXPECT_GT(std::sqrt(dot(n, n)), 1e-3);
        triangles += polygon.size() == 3 ? 1 : 0;
    }
    EXPECT_EQ(triangles, std::size_t(2 * 8));
    EXPECT_NEAR(signedVolume(out), polygonArea(8, 1.), 1e-4);
}

TEST(GeoRevolve, OpenHalfTurnWithCapsIsClosed)
{
    const std::vector<Vec> square = { { 1, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 } };
    GeoRevolveParams p;
    p.divisions = 12;
    p.endAngle = 180.;
    p.endCaps = true;
    const GeoDetail out = revolved(makeCurve(eGeoPrimitivePolygon, square), p);

    EXPECT_EQ(primitivesOf(out, eGeoPrimitivePolygon).size(), std::size_t(4 * 12 + 2));
    EXPECT_NEAR(signedVolume(out), 12. * (4. - 1.) * std::sin(kPi / 12.) / 2., 1e-4);

    p.endAngle = 360.;
    p.revolveType = eGeoRevolveTypeOpen;
    const GeoDetail open = revolved(makeCurve(eGeoPrimitivePolygon, square), p);
    EXPECT_EQ(pointsOf(open).size(), std::size_t(4 * 13));
}

TEST(GeoRevolve, UVsSpanTurnAndProfile)
{
    const std::vector<Vec> segment = { { 1, 0, 0 }, { 1, 2, 0 }, { 2, 3, 0 } };
    GeoRevolveParams p;
    p.computeUVs = true;
    const GeoDetail out = revolved(makeCurve(eGeoPrimitivePolyline, segment), p);
    const std::array<Range, 2> ranges = uvRanges(out);
    EXPECT_NEAR(ranges[0].min, 0., kTolerance);
    EXPECT_NEAR(ranges[0].max, 1., kTolerance);
    EXPECT_NEAR(ranges[1].min, 0., kTolerance);
    EXPECT_NEAR(ranges[1].max, 1., kTolerance);
}

TEST(GeoRevolve, RejectsZeroAxis)
{
    GeoDetailBuilder builder(makeCurve(eGeoPrimitivePolyline, { { 1, 0, 0 }, { 1, 1, 0 } }));
    GeoRevolveParams p;
    p.direction = { 0., 0., 0. };
    std::string error;
    EXPECT_FALSE(GeoRevolve::revolve(builder, p, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoSweep, BackbonePointAttributesReachEachRow)
{
    const GeoDetail backbone = makeTaggedCurve(eGeoPrimitivePolyline, kLine, "Cd", { 1.f, 2.f, 3.f });
    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeRoundTube;
    p.columns = 6;
    const GeoDetail out = swept(backbone, nullptr, p);

    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(nullptr, cd);
    const GeoElementGroup* ends = out.findGroup(eGeoAttribClassPoint, "ends");
    ASSERT_NE(nullptr, ends);
    std::size_t count = 0;
    forEachPoint(out, [&](GeoOffset point) {
        ++count;
        const double x = out.pointPosition(point)[0];
        const float expected = x < 1. ? 1.f : (x < 6. ? 2.f : 3.f);
        EXPECT_FLOAT_EQ(cd->get<float>(std::size_t(point), 0), expected);
        EXPECT_EQ(ends->contains(point), x < 1.);
    });
    EXPECT_EQ(count, std::size_t(3 * 6));
}

TEST(GeoSweep, BackbonePrimitiveAttributesAndGroupsReachFaces)
{
    const GeoDetail backbone = makeTaggedCurve(eGeoPrimitivePolyline, kLine, "Cd", { 1.f, 2.f, 3.f });
    GeoSweepParams p;
    p.surfaceShape = eGeoSweepSurfaceShapeSquareTube;
    p.endCaps = eGeoSweepEndCapsUnified;
    expectPrimitivesCarryTag(swept(backbone, nullptr, p));
}

TEST(GeoSweep, CrossSectionPointAttributesYieldToTheBackbone)
{
    const GeoDetail backbone = makeTaggedCurve(eGeoPrimitivePolyline, kLine, "Cd", { 1.f, 2.f, 3.f });
    const std::vector<Vec> square = { { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 } };
    const GeoDetail section = makeTaggedCurve(eGeoPrimitivePolygon, square, "Cd", { 7.f, 7.f, 7.f, 7.f });
    GeoDetailBuilder withExtra(section);
    GeoAttributeDesc desc;
    desc.name = "w";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 1;
    GeoAttribute& w = withExtra.addAttribute(eGeoAttribClassPoint, desc);
    for (std::size_t i = 0; i < square.size(); ++i) {
        w.set<float>(i, float(10 + i), 0);
    }
    const GeoDetail crossSection = withExtra.finish();

    const GeoDetail out = swept(backbone, &crossSection, GeoSweepParams());

    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    const GeoAttribute* carried = out.findAttribute(eGeoAttribClassPoint, "w");
    ASSERT_NE(nullptr, cd);
    ASSERT_NE(nullptr, carried);
    forEachPoint(out, [&](GeoOffset point) {
        const double x = out.pointPosition(point)[0];
        EXPECT_FLOAT_EQ(cd->get<float>(std::size_t(point), 0), x < 1. ? 1.f : (x < 6. ? 2.f : 3.f));
        EXPECT_GE(carried->get<float>(std::size_t(point), 0), 10.f);
        EXPECT_LE(carried->get<float>(std::size_t(point), 0), 13.f);
    });
}

TEST(GeoRevolve, ProfilePointAttributesReachEachCopy)
{
    const std::vector<Vec> segment = { { 1, 0, 0 }, { 1, 2, 0 } };
    const GeoDetail profile = makeTaggedCurve(eGeoPrimitivePolyline, segment, "h", { 7.f, 9.f });
    GeoRevolveParams p;
    p.divisions = 12;
    const GeoDetail out = revolved(profile, p);

    const GeoAttribute* h = out.findAttribute(eGeoAttribClassPoint, "h");
    const GeoElementGroup* ends = out.findGroup(eGeoAttribClassPoint, "ends");
    ASSERT_NE(nullptr, h);
    ASSERT_NE(nullptr, ends);
    std::size_t count = 0;
    forEachPoint(out, [&](GeoOffset point) {
        ++count;
        const bool bottom = out.pointPosition(point)[1] < 1.;
        EXPECT_FLOAT_EQ(h->get<float>(std::size_t(point), 0), bottom ? 7.f : 9.f);
        EXPECT_EQ(ends->contains(point), bottom);
    });
    EXPECT_EQ(count, std::size_t(2 * 12));
}

TEST(GeoRevolve, ProfilePrimitiveAttributesAndGroupsReachFaces)
{
    const std::vector<Vec> segment = { { 1, 0, 0 }, { 1, 2, 0 } };
    GeoRevolveParams p;
    p.divisions = 12;
    expectPrimitivesCarryTag(revolved(makeTaggedCurve(eGeoPrimitivePolyline, segment, "h", { 7.f, 9.f }), p));
}
