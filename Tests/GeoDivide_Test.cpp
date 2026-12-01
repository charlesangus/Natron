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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoDivide.h"

NATRON_NAMESPACE_USING

static_assert(GeoDivide::kNodeSpec.outputKind == eDataKindGeometry, "GeoDivide produces geometry");

namespace {
typedef std::vector<GeoOffset> Poly;
typedef std::array<double, 3> Vec3;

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
    GeoAttributeDesc desc;
    desc.name = "uv";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 2;
    GeoAttribute& uv = builder.addAttribute(eGeoAttribClassVertex, desc);
    builder.detail().vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const Vec3 p = points[std::size_t(builder.detail().vertexPoint(v))];
        uv.set<float>(std::size_t(v), float(p[0]), 0);
        uv.set<float>(std::size_t(v), float(p[1]), 1);
    });
    GeoAttributeDesc tag;
    tag.name = "tag";
    tag.storage = eGeoStorageInt32;
    GeoAttribute& tags = builder.addAttribute(eGeoAttribClassPrimitive, tag);
    builder.detail().primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        tags.set<std::int32_t>(std::size_t(prim), 7 + std::int32_t(prim));
    });

    return builder.finish();
}

GeoDetail
divided(const GeoDetail& input,
        const GeoDivideParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoDivide::divide(builder, params, &error)) << error;

    return builder.finish();
}

GeoDivideParams
noneParams()
{
    GeoDivideParams p;
    p.convexPolygons = false;
    p.triangulate = false;
    p.bricker = false;

    return p;
}

// Corners of an L: counter-clockwise, concave at (1, 1), area 3.
const std::vector<Vec3> kL = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 1, 0 }, { 1, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 } };
const std::vector<Vec3> kSquare = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };

std::vector<std::vector<Vec3>>
piecesOf(const GeoDetail& d)
{
    std::vector<std::vector<Vec3>> result;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = d.primitiveVertices(prim);
        std::vector<Vec3> corners;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            corners.push_back(d.pointPosition(d.vertexPoint(v)));
        }
        result.push_back(corners);
    });

    return result;
}

double
areaOf(const std::vector<Vec3>& poly)
{
    double n[3] = { 0., 0., 0. };
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec3& a = poly[i];
        const Vec3& b = poly[(i + 1) % poly.size()];
        n[0] += a[1] * b[2] - a[2] * b[1];
        n[1] += a[2] * b[0] - a[0] * b[2];
        n[2] += a[0] * b[1] - a[1] * b[0];
    }

    return 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

double
totalArea(const GeoDetail& d)
{
    double sum = 0.;
    for (const std::vector<Vec3>& poly : piecesOf(d)) {
        sum += areaOf(poly);
    }

    return sum;
}

// Signed area of the polygon seen from +Z.
double
signedAreaZ(const std::vector<Vec3>& poly)
{
    double sum = 0.;
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec3& a = poly[i];
        const Vec3& b = poly[(i + 1) % poly.size()];
        sum += a[0] * b[1] - a[1] * b[0];
    }

    return 0.5 * sum;
}

bool
isConvexZ(const std::vector<Vec3>& poly)
{
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec3& a = poly[i];
        const Vec3& b = poly[(i + 1) % poly.size()];
        const Vec3& c = poly[(i + 2) % poly.size()];
        if ((b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]) < -1e-9) {
            return false;
        }
    }

    return true;
}

void
expectUVFollowsPosition(const GeoDetail& d)
{
    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(nullptr, uv);
    d.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const Vec3 p = d.pointPosition(d.vertexPoint(v));
        EXPECT_NEAR(p[0], uv->get<float>(std::size_t(v), 0), 1e-6);
        EXPECT_NEAR(p[1], uv->get<float>(std::size_t(v), 1), 1e-6);
    });
}
} // namespace

TEST(GeoDivideTest, TriangulatingAConcaveLMakesNMinusTwoTrianglesWithTheSameArea)
{
    const GeoDetail input = makeDetail(kL, { { 0, 1, 2, 3, 4, 5 } });
    GeoDivideParams p = noneParams();
    p.triangulate = true;

    const GeoDetail out = divided(input, p);
    EXPECT_EQ(4, out.primitiveCount());
    for (const std::vector<Vec3>& tri : piecesOf(out)) {
        EXPECT_EQ(3u, tri.size());
        EXPECT_GT(signedAreaZ(tri), 0.);
    }
    EXPECT_NEAR(3., totalArea(out), 1e-6);
    EXPECT_EQ(6, out.pointCount());
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, TriangulatingAQuadMakesTwoTrianglesAndLeavesTrianglesAlone)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    const GeoDetail out = divided(input, p);
    EXPECT_EQ(2, out.primitiveCount());
    EXPECT_NEAR(1., totalArea(out), 1e-6);

    const GeoDetail again = divided(out, p);
    EXPECT_EQ(2, again.primitiveCount());
    EXPECT_EQ(out.contentHash(), again.contentHash());
}

TEST(GeoDivideTest, TriangulatesANonPlanarPolygonByItsBestFitPlane)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 2, 0, 0.1 }, { 2, 1, 0 }, { 1, 1, 0.1 }, { 1, 2, 0 }, { 0, 2, 0.1 } },
                                       { { 0, 1, 2, 3, 4, 5 } });
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    const GeoDetail out = divided(input, p);
    EXPECT_EQ(4, out.primitiveCount());
    EXPECT_EQ(6, out.pointCount());
}

TEST(GeoDivideTest, TriangulatingKeepsPrimitiveAttributesOnEveryPiece)
{
    const GeoDetail input = makeDetail(kL, { { 0, 1, 2, 3, 4, 5 } });
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    const GeoDetail out = divided(input, p);
    const GeoAttribute* tag = out.findAttribute(eGeoAttribClassPrimitive, "tag");
    ASSERT_NE(nullptr, tag);
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(7, tag->get<std::int32_t>(std::size_t(prim)));
    });
}

TEST(GeoDivideTest, ConvexSplitOfTheLMakesConvexPiecesCoveringTheSameArea)
{
    const GeoDetail input = makeDetail(kL, { { 0, 1, 2, 3, 4, 5 } });
    GeoDivideParams p = noneParams();
    p.convexPolygons = true;

    const GeoDetail out = divided(input, p);
    EXPECT_GE(out.primitiveCount(), 2);
    EXPECT_LE(out.primitiveCount(), 3);
    for (const std::vector<Vec3>& piece : piecesOf(out)) {
        EXPECT_TRUE(isConvexZ(piece));
        EXPECT_GT(signedAreaZ(piece), 0.);
    }
    EXPECT_NEAR(3., totalArea(out), 1e-6);
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, ConvexSplitLeavesAConvexPolygonWhereItIs)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.convexPolygons = true;
    EXPECT_EQ(input.contentHash(), divided(input, p).contentHash());
}

TEST(GeoDivideTest, MaxEdgesLimitsThePieceSize)
{
    const GeoDetail input = makeDetail(kL, { { 0, 1, 2, 3, 4, 5 } });
    GeoDivideParams p = noneParams();
    p.convexPolygons = true;
    p.maxEdges = 3;
    const GeoDetail out = divided(input, p);
    EXPECT_EQ(4, out.primitiveCount());

    const GeoDetail square = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    EXPECT_EQ(2, divided(square, p).primitiveCount());
}

TEST(GeoDivideTest, BrickerCutsAUnitQuadIntoFourPieces)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.5, 0.5, 0. };

    const GeoDetail out = divided(input, p);
    EXPECT_EQ(4, out.primitiveCount());
    EXPECT_EQ(9, out.pointCount());
    for (const std::vector<Vec3>& piece : piecesOf(out)) {
        EXPECT_EQ(4u, piece.size());
        EXPECT_NEAR(0.25, areaOf(piece), 1e-6);
    }
    EXPECT_NEAR(1., totalArea(out), 1e-6);
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, BrickerOffsetShiftsThePlanes)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.5, 0., 0. };
    p.brickOffset = { 0.25, 0., 0. };

    const GeoDetail out = divided(input, p);
    EXPECT_EQ(3, out.primitiveCount());
    EXPECT_NEAR(1., totalArea(out), 1e-6);
}

TEST(GeoDivideTest, BrickerWeldsTheCutPointOfAnEdgeTwoPolygonsShare)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0, 2, 0 }, { 1, 2, 0 } },
                                       { { 0, 1, 2, 3 }, { 3, 2, 5, 4 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.5, 0., 0. };

    const GeoDetail out = divided(input, p);
    EXPECT_EQ(4, out.primitiveCount());
    EXPECT_EQ(9, out.pointCount());
}

namespace {
// Every pair of distinct points lies apart, so neighbouring pieces share their cut points.
void
expectWelded(const GeoDetail& d)
{
    std::vector<Vec3> positions;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        positions.push_back(d.pointPosition(point));
    });
    for (std::size_t i = 0; i < positions.size(); ++i) {
        for (std::size_t j = i + 1; j < positions.size(); ++j) {
            const double dx = positions[i][0] - positions[j][0];
            const double dy = positions[i][1] - positions[j][1];
            const double dz = positions[i][2] - positions[j][2];
            EXPECT_GT(dx * dx + dy * dy + dz * dz, 1e-10) << "points " << i << " and " << j;
        }
    }
}
} // namespace

TEST(GeoDivideTest, BrickerWeldsCutsOfASharedDiagonalAcrossTwoAxes)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2 }, { 0, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.4, 0.3, 0. };

    const GeoDetail out = divided(input, p);
    // 4 corners, 10 cuts on the outline, 5 on the diagonal and 6 plane crossings inside the triangles.
    EXPECT_EQ(25, out.pointCount());
    expectWelded(out);
    EXPECT_NEAR(1., totalArea(out), 1e-6);
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, BrickerWeldsCutsOfASharedDiagonalAcrossThreeAxes)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 2, 0, 1 }, { 2, 2, 2 }, { 0, 2, 1 } }, { { 0, 1, 2 }, { 0, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.7, 0.9, 0.55 };

    const GeoDetail out = divided(input, p);
    expectWelded(out);
    EXPECT_NEAR(areaOf({ { 0, 0, 0 }, { 2, 0, 1 }, { 2, 2, 2 }, { 0, 2, 1 } }), totalArea(out), 1e-5);
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, TombstonedInputDividesInPrimitiveOrder)
{
    std::vector<Vec3> points;
    std::vector<Poly> polygons;
    for (int q = 0; q < 8; ++q) {
        const GeoOffset base = GeoOffset(points.size());
        for (const Vec3& corner : kL) {
            points.push_back({ corner[0] + 3. * double(q), corner[1], corner[2] });
        }
        polygons.push_back({ base, base + 1, base + 2, base + 3, base + 4, base + 5 });
    }
    GeoDetailBuilder builder(makeDetail(points, polygons));
    const std::vector<GeoOffset> dropped = { 1, 2, 5, 6 };
    builder.deletePrimitives(dropped, true);
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    const GeoDetail out = divided(builder.finish(), p);

    EXPECT_EQ(4 * 4, out.primitiveCount());
    EXPECT_EQ(4 * 6, out.pointCount());
    EXPECT_NEAR(4. * 3., totalArea(out), 1e-6);
    const GeoAttribute* tag = out.findAttribute(eGeoAttribClassPrimitive, "tag");
    ASSERT_NE(nullptr, tag);
    std::vector<std::int32_t> order;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        order.push_back(tag->get<std::int32_t>(std::size_t(prim)));
    });
    EXPECT_TRUE(std::is_sorted(order.begin(), order.end()));
    EXPECT_EQ(7, order.front());
    EXPECT_EQ(7 + 7, order.back());
    expectUVFollowsPosition(out);
}

TEST(GeoDivideTest, BrickerInterpolatesVertexAttributesAtTheCuts)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.bricker = true;
    p.brickSize = { 0.5, 0., 0. };
    expectUVFollowsPosition(divided(input, p));
}

TEST(GeoDivideTest, GroupRestrictsTheDividedPolygons)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 0, 1, 2, 3 } });
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    p.group = "0";
    const GeoDetail out = divided(input, p);
    EXPECT_EQ(3, out.primitiveCount());
}

TEST(GeoDivideTest, PolylinesPassThrough)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    for (GeoOffset i = 0; i < 4; ++i) {
        builder.setPointPosition(first + i, double(i), 0, 0);
    }
    const GeoOffset line[] = { 0, 1, 2, 3 };
    builder.appendPrimitive(eGeoPrimitivePolyline, line);
    const GeoDetail input = builder.finish();
    GeoDivideParams p = noneParams();
    p.triangulate = true;
    p.convexPolygons = true;
    EXPECT_EQ(input.contentHash(), divided(input, p).contentHash());
}
