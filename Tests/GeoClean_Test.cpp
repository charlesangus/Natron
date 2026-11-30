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
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoClean.h"

NATRON_NAMESPACE_USING

static_assert(GeoClean::kNodeSpec.outputKind == eDataKindGeometry, "GeoClean produces geometry");

namespace {
typedef std::vector<GeoOffset> Poly;

GeoDetail
makeDetail(const std::vector<std::array<double, 3>>& points,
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
        const std::array<double, 3> p = points[std::size_t(builder.detail().vertexPoint(v))];
        uv.set<float>(std::size_t(v), float(p[0]), 0);
        uv.set<float>(std::size_t(v), float(p[1]), 1);
    });

    return builder.finish();
}

GeoDetail
cleaned(const GeoDetail& input,
        const GeoCleanParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoClean::clean(builder, params, &error)) << error;

    return builder.finish();
}

GeoCleanParams
noneParams()
{
    GeoCleanParams p;
    p.removeDegenerate = false;
    p.removeUnusedPoints = false;
    p.removeDuplicates = false;
    p.fixWinding = false;
    p.makeManifold = false;

    return p;
}

std::vector<Poly>
polygonsOf(const GeoDetail& d)
{
    std::vector<Poly> result;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = d.primitiveVertices(prim);
        Poly poly;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            poly.push_back(d.vertexPoint(v));
        }
        result.push_back(poly);
    });

    return result;
}

void
expectUVFollowsPosition(const GeoDetail& d)
{
    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(nullptr, uv);
    d.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const std::array<double, 3> p = d.pointPosition(d.vertexPoint(v));
        EXPECT_NEAR(p[0], uv->get<float>(std::size_t(v), 0), 1e-6);
        EXPECT_NEAR(p[1], uv->get<float>(std::size_t(v), 1), 1e-6);
    });
}

const std::vector<std::array<double, 3>> kSquare = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
} // namespace

TEST(GeoCleanTest, RemovesADegenerateTriangleAndKeepsTheQuad)
{
    std::vector<std::array<double, 3>> points = kSquare;
    points.push_back({ 2, 0, 0 });
    points.push_back({ 3, 0, 0 });
    points.push_back({ 4, 0, 0 });
    const GeoDetail input = makeDetail(points, { { 0, 1, 2, 3 }, { 4, 5, 6 } });
    GeoCleanParams p = noneParams();
    p.removeDegenerate = true;

    const GeoDetail out = cleaned(input, p);
    EXPECT_EQ(1, out.primitiveCount());
    EXPECT_EQ(7, out.pointCount());
}

TEST(GeoCleanTest, DropsRepeatedConsecutiveVerticesAndKeepsTheRest)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 1, 2, 3, 0 } });
    GeoCleanParams p = noneParams();
    p.removeDegenerate = true;

    const GeoDetail out = cleaned(input, p);
    ASSERT_EQ(1, out.primitiveCount());
    const std::vector<Poly> polys = polygonsOf(out);
    EXPECT_EQ((Poly { 0, 1, 2, 3 }), polys[0]);
    expectUVFollowsPosition(out);
}

TEST(GeoCleanTest, DegenerateToleranceRemovesSmallPolygons)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 0.1, 0, 0 }, { 0, 0.1, 0 } }, { { 0, 1, 2 } });
    GeoCleanParams p = noneParams();
    p.removeDegenerate = true;
    EXPECT_EQ(1, cleaned(input, p).primitiveCount());
    p.degenerateTolerance = 0.01;
    EXPECT_EQ(0, cleaned(input, p).primitiveCount());
}

TEST(GeoCleanTest, RemovesUnusedPoints)
{
    std::vector<std::array<double, 3>> points = kSquare;
    points.push_back({ 5, 5, 5 });
    const GeoDetail input = makeDetail(points, { { 0, 1, 2, 3 } });
    GeoCleanParams p = noneParams();
    EXPECT_EQ(5, cleaned(input, p).pointCount());
    p.removeUnusedPoints = true;
    const GeoDetail out = cleaned(input, p);
    EXPECT_EQ(4, out.pointCount());
    EXPECT_EQ(1, out.primitiveCount());
}

TEST(GeoCleanTest, RemovesADuplicateQuadWhateverItsStartAndDirection)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 2, 1, 0, 3 }, { 0, 2, 1, 3 } });
    GeoCleanParams p = noneParams();
    p.removeDuplicates = true;
    const GeoDetail out = cleaned(input, p);
    ASSERT_EQ(2, out.primitiveCount());

    const GeoDetail reversed = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 3, 2, 1, 0 } });
    EXPECT_EQ(1, cleaned(reversed, p).primitiveCount());
}

TEST(GeoCleanTest, KeepsDistinctPolygonsOnTheSamePoints)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 0, 2, 1, 3 } });
    GeoCleanParams p = noneParams();
    p.removeDuplicates = true;
    EXPECT_EQ(2, cleaned(input, p).primitiveCount());
}

TEST(GeoCleanTest, FixWindingFlipsAFaceToAgreeWithItsNeighbours)
{
    std::vector<std::array<double, 3>> points;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) {
            points.push_back({ double(x), double(y), 0 });
        }
    }
    std::vector<Poly> polys;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const GeoOffset a = y * 3 + x;
            polys.push_back({ a, a + 1, a + 4, a + 3 });
        }
    }
    std::swap(polys[3][1], polys[3][3]);
    const GeoDetail input = makeDetail(points, polys);
    GeoCleanParams p = noneParams();
    p.fixWinding = true;

    const GeoDetail out = cleaned(input, p);
    const std::vector<Poly> result = polygonsOf(out);
    ASSERT_EQ(4u, result.size());
    EXPECT_EQ(polys[0], result[0]);
    std::set<std::pair<GeoOffset, GeoOffset>> directed;
    for (const Poly& poly : result) {
        for (std::size_t i = 0; i < poly.size(); ++i) {
            EXPECT_TRUE(directed.insert({ poly[i], poly[(i + 1) % poly.size()] }).second);
        }
    }
    expectUVFollowsPosition(out);
}

TEST(GeoCleanTest, FixWindingLeavesEachConnectedSurfaceItsFirstDirection)
{
    std::vector<std::array<double, 3>> points = kSquare;
    points.push_back({ 2, 0, 0 });
    points.push_back({ 2, 1, 0 });
    const GeoDetail input = makeDetail(points, { { 0, 1, 2, 3 }, { 4, 1, 2, 5 } });
    GeoCleanParams p = noneParams();
    p.fixWinding = true;

    const std::vector<Poly> result = polygonsOf(cleaned(input, p));
    ASSERT_EQ(2u, result.size());
    EXPECT_EQ((Poly { 0, 1, 2, 3 }), result[0]);
    auto hasEdge = [](const Poly& poly, GeoOffset from, GeoOffset to) {
        for (std::size_t i = 0; i < poly.size(); ++i) {
            if (poly[i] == from && poly[(i + 1) % poly.size()] == to) {
                return true;
            }
        }

        return false;
    };
    EXPECT_TRUE(hasEdge(result[0], 1, 2));
    EXPECT_TRUE(hasEdge(result[1], 2, 1));
}

namespace {
std::size_t
maxPrimitivesPerEdge(const GeoDetail& d)
{
    std::map<std::pair<GeoOffset, GeoOffset>, std::size_t> uses;
    for (const Poly& poly : polygonsOf(d)) {
        for (std::size_t i = 0; i < poly.size(); ++i) {
            const GeoOffset a = poly[i];
            const GeoOffset b = poly[(i + 1) % poly.size()];
            ++uses[{ std::min(a, b), std::max(a, b) }];
        }
    }
    std::size_t most = 0;
    for (const auto& entry : uses) {
        most = std::max(most, entry.second);
    }

    return most;
}
} // namespace

TEST(GeoCleanTest, MakeManifoldSplitsAnEdgeThreePolygonsShare)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 } },
                                       { { 0, 1, 2 }, { 1, 0, 3 }, { 0, 1, 4 } });
    ASSERT_EQ(3u, maxPrimitivesPerEdge(input));
    GeoCleanParams p = noneParams();
    p.makeManifold = true;

    const GeoDetail out = cleaned(input, p);
    EXPECT_EQ(3, out.primitiveCount());
    EXPECT_EQ(1u, maxPrimitivesPerEdge(out));
    EXPECT_EQ(9, out.pointCount());
    expectUVFollowsPosition(out);
}

TEST(GeoCleanTest, MakeManifoldSplitsABowtiePoint)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 } },
                                       { { 0, 1, 2 }, { 0, 3, 4 } });
    GeoCleanParams p = noneParams();
    p.makeManifold = true;

    const GeoDetail out = cleaned(input, p);
    EXPECT_EQ(2, out.primitiveCount());
    EXPECT_EQ(6, out.pointCount());
    const std::vector<Poly> result = polygonsOf(out);
    EXPECT_NE(result[0][0], result[1][0]);
}

TEST(GeoCleanTest, MakeManifoldKeepsAClosedSurfaceIntact)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } },
                                       { { 0, 2, 1 }, { 0, 1, 3 }, { 1, 2, 3 }, { 0, 3, 2 } });
    GeoCleanParams p = noneParams();
    p.makeManifold = true;
    EXPECT_EQ(4, cleaned(input, p).pointCount());
}

TEST(GeoCleanTest, AllOptionsOffChangeNothing)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 3, 2, 1, 0 } });
    const GeoDetail out = cleaned(input, noneParams());
    EXPECT_EQ(2, out.primitiveCount());
    EXPECT_EQ(4, out.pointCount());
}

TEST(GeoCleanTest, GroupRestrictsThePrimitivesRepaired)
{
    const GeoDetail input = makeDetail(kSquare, { { 0, 1, 2, 3 }, { 3, 2, 1, 0 }, { 0, 1, 2, 3 } });
    GeoCleanParams p = noneParams();
    p.removeDuplicates = true;
    p.group = "1-2";
    EXPECT_EQ(2, cleaned(input, p).primitiveCount());
}
