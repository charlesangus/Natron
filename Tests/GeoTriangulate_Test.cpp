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
#include <random>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoTriangulate.h"

NATRON_NAMESPACE_USING

static_assert(GeoTriangulate::kNodeSpec.outputKind == eDataKindGeometry, "GeoTriangulate produces geometry");

namespace {
typedef std::array<double, 3> Vec3;
typedef std::vector<GeoOffset> Poly;

GeoDetail
makeDetail(const std::vector<Vec3>& points,
           const std::vector<Poly>& polygons)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
    }
    for (const Poly& poly : polygons) {
        builder.appendPrimitive(eGeoPrimitivePolygon, poly);
    }

    return builder.finish();
}

GeoDetail
triangulated(const GeoDetail& input,
             const GeoTriangulateParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoTriangulate::triangulate(builder, params, &error)) << error;

    return builder.finish();
}

struct Triangle {
    std::array<GeoOffset, 3> points;
    std::array<Vec3, 3> corners;
};

std::vector<Triangle>
trianglesOf(const GeoDetail& d)
{
    std::vector<Triangle> result;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = d.primitiveVertices(prim);
        EXPECT_EQ(3, range.count);
        Triangle t;
        for (GeoOffset k = 0; k < 3; ++k) {
            t.points[std::size_t(k)] = d.vertexPoint(range.start + k);
            t.corners[std::size_t(k)] = d.pointPosition(t.points[std::size_t(k)]);
        }
        result.push_back(t);
    });

    return result;
}

// Signed area in the XY plane; positive when the triangle turns counter-clockwise seen from +Z.
double
signedAreaXY(const Triangle& t)
{
    return 0.5 * ((t.corners[1][0] - t.corners[0][0]) * (t.corners[2][1] - t.corners[0][1]) - (t.corners[2][0] - t.corners[0][0]) * (t.corners[1][1] - t.corners[0][1]));
}

Vec3
centroidOf(const Triangle& t)
{
    return { (t.corners[0][0] + t.corners[1][0] + t.corners[2][0]) / 3., (t.corners[0][1] + t.corners[1][1] + t.corners[2][1]) / 3., (t.corners[0][2] + t.corners[1][2] + t.corners[2][2]) / 3. };
}

std::vector<Vec3>
square(double lo,
       double hi,
       double z = 0.)
{
    return { { lo, lo, z }, { hi, lo, z }, { hi, hi, z }, { lo, hi, z } };
}

std::vector<Vec3>
joined(std::vector<Vec3> a,
       const std::vector<Vec3>& b)
{
    a.insert(a.end(), b.begin(), b.end());

    return a;
}

// Whether q is strictly inside the circle through the corners, which are counter-clockwise.
bool
insideCircumcircle(const Triangle& t,
                   const Vec3& q)
{
    const double ax = t.corners[0][0] - q[0];
    const double ay = t.corners[0][1] - q[1];
    const double bx = t.corners[1][0] - q[0];
    const double by = t.corners[1][1] - q[1];
    const double cx = t.corners[2][0] - q[0];
    const double cy = t.corners[2][1] - q[1];
    const double det = (ax * ax + ay * ay) * (bx * cy - cx * by) - (bx * bx + by * by) * (ax * cy - cx * ay) + (cx * cx + cy * cy) * (ax * by - bx * ay);
    const double scale = (ax * ax + ay * ay) + (bx * bx + by * by) + (cx * cx + cy * cy);

    return det > 1e-9 * scale * scale;
}

std::vector<Vec3>
jitteredPoints(int side,
               double z)
{
    std::mt19937 random(11);
    std::uniform_real_distribution<double> jitter(-0.3, 0.3);
    std::vector<Vec3> points;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            points.push_back({ double(x) + jitter(random), double(y) + jitter(random), z });
        }
    }

    return points;
}

void
expectDelaunay(const GeoDetail& d)
{
    const std::vector<Triangle> triangles = trianglesOf(d);
    ASSERT_FALSE(triangles.empty());
    for (const Triangle& t : triangles) {
        EXPECT_GT(signedAreaXY(t), 0.);
        d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            if (point != t.points[0] && point != t.points[1] && point != t.points[2]) {
                EXPECT_FALSE(insideCircumcircle(t, d.pointPosition(point))) << "point " << point;
            }
        });
    }
}
} // namespace

TEST(GeoTriangulateTest, SquareWithASquareHoleLeavesTheHoleOpen)
{
    const GeoDetail input = makeDetail(joined(square(0, 4), square(1, 3)), { { 0, 1, 2, 3 }, { 4, 7, 6, 5 } });
    const GeoDetail out = triangulated(input, GeoTriangulateParams());
    const std::vector<Triangle> triangles = trianglesOf(out);
    ASSERT_FALSE(triangles.empty());
    double area = 0.;
    for (const Triangle& t : triangles) {
        area += signedAreaXY(t);
        const Vec3 c = centroidOf(t);
        const bool inHole = c[0] > 1. && c[0] < 3. && c[1] > 1. && c[1] < 3.;
        EXPECT_FALSE(inHole);
        EXPECT_GT(signedAreaXY(t), 0.);
    }
    EXPECT_NEAR(12., area, 1e-6);
    EXPECT_EQ(int(triangles.size()), int(out.primitiveCount()));
}

TEST(GeoTriangulateTest, HoleGroupNamesTheHolesInsteadOfNesting)
{
    const GeoDetail input = makeDetail(joined(square(0, 4), square(1, 3)), { { 0, 1, 2, 3 }, { 4, 5, 6, 7 } });
    GeoTriangulateParams p;
    p.group = "0";
    p.holeGroup = "1";
    const GeoDetail out = triangulated(input, p);
    double area = 0.;
    for (const Triangle& t : trianglesOf(out)) {
        area += signedAreaXY(t);
    }
    EXPECT_NEAR(12., area, 1e-6);
}

TEST(GeoTriangulateTest, AnIslandInsideAHoleIsFilledAgain)
{
    const GeoDetail input = makeDetail(joined(joined(square(0, 8), square(1, 7)), square(3, 5)), { { 0, 1, 2, 3 }, { 4, 5, 6, 7 }, { 8, 9, 10, 11 } });
    double area = 0.;
    for (const Triangle& t : trianglesOf(triangulated(input, GeoTriangulateParams()))) {
        area += signedAreaXY(t);
    }
    EXPECT_NEAR(64. - 36. + 4., area, 1e-6);
}

TEST(GeoTriangulateTest, DisjointPolygonsAreTriangulatedSeparately)
{
    const GeoDetail input = makeDetail(joined(square(0, 1), square(5, 6)), { { 0, 1, 2, 3 }, { 4, 5, 6, 7 } });
    const std::vector<Triangle> triangles = trianglesOf(triangulated(input, GeoTriangulateParams()));
    EXPECT_EQ(4u, triangles.size());
}

TEST(GeoTriangulateTest, ConstrainedEdgesKeepAConcavePolygonConcave)
{
    const std::vector<Vec3> l = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 } };
    const GeoDetail out = triangulated(makeDetail(l, { { 0, 1, 2, 3, 4, 5 } }), GeoTriangulateParams());
    double area = 0.;
    for (const Triangle& t : trianglesOf(out)) {
        area += signedAreaXY(t);
        const Vec3 c = centroidOf(t);
        EXPECT_FALSE(c[0] > 1. && c[1] > 1.);
    }
    EXPECT_NEAR(3., area, 1e-6);
}

TEST(GeoTriangulateTest, WithoutRemovingOutsideTheTrianglesFillTheHull)
{
    const std::vector<Vec3> l = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 } };
    GeoTriangulateParams p;
    p.removeOutside = false;
    double area = 0.;
    for (const Triangle& t : trianglesOf(triangulated(makeDetail(l, { { 0, 1, 2, 3, 4, 5 } }), p))) {
        area += signedAreaXY(t);
    }
    EXPECT_NEAR(3.5, area, 1e-6);
}

TEST(GeoTriangulateTest, KeepInputLeavesThePolygonBesideItsTriangles)
{
    GeoTriangulateParams p;
    p.keepInput = true;
    const GeoDetail input = makeDetail(square(0, 1), { { 0, 1, 2, 3 } });
    EXPECT_EQ(3, triangulated(input, p).primitiveCount());
    EXPECT_EQ(2, triangulated(input, GeoTriangulateParams()).primitiveCount());
}

TEST(GeoTriangulateTest, TrianglesKeepThePrimitiveAttributeOfTheirPolygon)
{
    GeoDetailBuilder builder(makeDetail(joined(square(0, 4), square(1, 3)), { { 0, 1, 2, 3 }, { 4, 7, 6, 5 } }));
    GeoAttributeDesc desc;
    desc.name = "id";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& id = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    id.set<std::int32_t>(0, 7, 0);
    id.set<std::int32_t>(1, 9, 0);
    const GeoDetail out = triangulated(builder.finish(), GeoTriangulateParams());
    const GeoAttribute* outId = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(nullptr, outId);
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(7, outId->get<std::int32_t>(std::size_t(prim), 0));
    });
}

TEST(GeoTriangulateTest, ATriangleWithNoHolesIsLeftInPlace)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 2, 0, 0 }, { 3, 0, 0 }, { 3, 1, 0 }, { 2, 1, 0 } },
                                       { { 0, 1, 2 }, { 3, 4, 5, 6 } });
    const GeoDetail out = triangulated(input, GeoTriangulateParams());
    EXPECT_EQ(3, out.primitiveCount());
    std::vector<GeoOffset> order;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        order.push_back(prim);
    });
    ASSERT_EQ(std::size_t(3), order.size());
    EXPECT_EQ(GeoOffset(0), order[0]);
    const GeoVertexRange range = out.primitiveVertices(0);
    ASSERT_EQ(3, range.count);
    for (GeoOffset k = 0; k < 3; ++k) {
        EXPECT_EQ(k, out.vertexPoint(range.start + k));
    }
}

TEST(GeoTriangulateTest, ANonPlanarPolygonIsCoveredInItsBestFitPlane)
{
    const std::vector<Vec3> points = { { 0, 0, 0 }, { 2, 0, 0.3 }, { 2, 2, 0 }, { 1, 3, 0.2 }, { 0, 2, -0.1 } };
    const GeoDetail out = triangulated(makeDetail(points, { { 0, 1, 2, 3, 4 } }), GeoTriangulateParams());
    Vec3 polygonArea = { 0., 0., 0. };
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[(i + 1) % points.size()];
        polygonArea[0] += 0.5 * (a[1] * b[2] - a[2] * b[1]);
        polygonArea[1] += 0.5 * (a[2] * b[0] - a[0] * b[2]);
        polygonArea[2] += 0.5 * (a[0] * b[1] - a[1] * b[0]);
    }
    const std::vector<Triangle> triangles = trianglesOf(out);
    ASSERT_EQ(std::size_t(3), triangles.size());
    Vec3 sum = { 0., 0., 0. };
    for (const Triangle& t : triangles) {
        const Vec3 u = { t.corners[1][0] - t.corners[0][0], t.corners[1][1] - t.corners[0][1], t.corners[1][2] - t.corners[0][2] };
        const Vec3 v = { t.corners[2][0] - t.corners[0][0], t.corners[2][1] - t.corners[0][1], t.corners[2][2] - t.corners[0][2] };
        const Vec3 area = { 0.5 * (u[1] * v[2] - u[2] * v[1]), 0.5 * (u[2] * v[0] - u[0] * v[2]), 0.5 * (u[0] * v[1] - u[1] * v[0]) };
        EXPECT_GT(area[0] * polygonArea[0] + area[1] * polygonArea[1] + area[2] * polygonArea[2], 0.);
        for (std::size_t k = 0; k < 3; ++k) {
            sum[k] += area[k];
        }
    }
    for (std::size_t k = 0; k < 3; ++k) {
        EXPECT_NEAR(polygonArea[k], sum[k], 1e-5);
    }
}

TEST(GeoTriangulateTest, TombstonedInputKeepsItsHolesAndPrimitiveOrder)
{
    std::vector<Vec3> points;
    std::vector<Poly> polygons;
    for (int q = 0; q < 8; ++q) {
        const GeoOffset base = GeoOffset(points.size());
        const double x = 3. * double(q);
        points.push_back({ x, 0, 0 });
        points.push_back({ x + 2, 0, 0 });
        points.push_back({ x + 2, 2, 0 });
        points.push_back({ x, 2, 0 });
        polygons.push_back({ base, base + 1, base + 2, base + 3 });
        if (q % 2 == 0) {
            const GeoOffset inner = GeoOffset(points.size());
            points.push_back({ x + 0.5, 0.5, 0 });
            points.push_back({ x + 0.5, 1.5, 0 });
            points.push_back({ x + 1.5, 1.5, 0 });
            points.push_back({ x + 1.5, 0.5, 0 });
            polygons.push_back({ inner, inner + 1, inner + 2, inner + 3 });
        }
    }
    GeoDetailBuilder builder(makeDetail(points, polygons));
    GeoAttributeDesc desc;
    desc.name = "id";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& id = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    for (std::size_t prim = 0; prim < polygons.size(); ++prim) {
        id.set<std::int32_t>(prim, std::int32_t(polygons[prim][0]), 0);
    }
    // Drops quads 1, 2 (with its hole) and 5 and their points, leaving dead offsets in every class.
    const std::vector<GeoOffset> dropped = { 2, 3, 4, 8 };
    builder.deletePrimitives(dropped, true);
    const GeoDetail out = triangulated(builder.finish(), GeoTriangulateParams());

    const GeoAttribute* outId = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(nullptr, outId);
    std::vector<std::int32_t> order;
    double area = 0.;
    for (const Triangle& t : trianglesOf(out)) {
        area += signedAreaXY(t);
    }
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        order.push_back(outId->get<std::int32_t>(std::size_t(prim), 0));
    });
    EXPECT_TRUE(std::is_sorted(order.begin(), order.end()));
    EXPECT_NEAR(3. * 3. + 2. * 4., area, 1e-6);
}

TEST(GeoTriangulateTest, PolygonsMustNotCrossWhenConstrained)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 4, 0, 0 }, { 4, 3, 0 }, { 2, -1, 0 }, { 0, 3, 0 } }, { { 0, 1, 2, 3, 4 } });
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_FALSE(GeoTriangulate::triangulate(builder, GeoTriangulateParams(), &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoTriangulateTest, APlanarPointSetIsADelaunayTriangulationInXY)
{
    GeoTriangulateParams p;
    p.mode = eGeoTriangulateModePointSet;
    p.plane = eGeoTriangulatePlaneXY;
    const GeoDetail out = triangulated(makeDetail(jitteredPoints(7, 0.), {}), p);
    expectDelaunay(out);
    std::set<GeoOffset> used;
    for (const Triangle& t : trianglesOf(out)) {
        used.insert(t.points.begin(), t.points.end());
    }
    EXPECT_EQ(49u, used.size());
}

TEST(GeoTriangulateTest, BestFitPlaneFindsTheSupportingPlaneOfThePoints)
{
    GeoTriangulateParams p;
    p.mode = eGeoTriangulateModePointSet;
    p.plane = eGeoTriangulatePlaneBestFit;
    expectDelaunay(triangulated(makeDetail(jitteredPoints(6, 2.), {}), p));
}

TEST(GeoTriangulateTest, PointSetGroupSelectsThePointsToTriangulate)
{
    GeoTriangulateParams p;
    p.mode = eGeoTriangulateModePointSet;
    p.plane = eGeoTriangulatePlaneXY;
    p.group = "0-3";
    const std::vector<Triangle> triangles = trianglesOf(triangulated(makeDetail(joined(square(0, 1), square(5, 6)), {}), p));
    EXPECT_EQ(2u, triangles.size());
}

TEST(GeoTriangulateTest, PointSetWithAClosedPolygonDropsTheTrianglesOutsideIt)
{
    std::vector<Vec3> points = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 } };
    points.push_back({ 0.25, 0.25, 0 });
    GeoTriangulateParams p;
    p.mode = eGeoTriangulateModePointSet;
    p.plane = eGeoTriangulatePlaneXY;
    const GeoDetail out = triangulated(makeDetail(points, { { 0, 1, 2, 3, 4, 5 } }), p);
    double area = 0.;
    for (const Triangle& t : trianglesOf(out)) {
        area += signedAreaXY(t);
    }
    EXPECT_NEAR(3., area, 1e-6);
}
