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
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoUVEditOps.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {
// Two quads sharing the edge between points 1 and 4 (point = x + 3 * y, x in 0..2, y in 0..1), with
// the uv of each point chosen by the caller.
GeoDetail
strip(const std::array<std::array<float, 2>, 6>& uvOfPoint)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(first + i, i % 3, i / 3, 0.);
    }
    const std::vector<std::int32_t> counts(2, 4);
    const std::vector<GeoOffset> corners = { 0, 1, 4, 3, 1, 2, 5, 4 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false });
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const float st[2] = { uvOfPoint[(std::size_t)corners[i]][0], uvOfPoint[(std::size_t)corners[i]][1] };
        uv.setTuple<float>(i, std::span<const float>(st, 2));
    }

    return b.finish();
}

// The same two quads with a uv per vertex (0..3 the first quad's corners, 4..7 the second's), so
// that the shared edge can be a seam.
GeoDetail
stripWithCornerUVs(const std::array<std::array<float, 2>, 8>& uvOfVertex)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(first + i, i % 3, i / 3, 0.);
    }
    const std::vector<std::int32_t> counts(2, 4);
    const std::vector<GeoOffset> corners = { 0, 1, 4, 3, 1, 2, 5, 4 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false });
    for (std::size_t i = 0; i < corners.size(); ++i) {
        uv.setTuple<float>(i, std::span<const float>(uvOfVertex[i].data(), 2));
    }

    return b.finish();
}

// The second quad's uvs two units to the right of the first's, so the edge between points 1 and 4 is a seam.
GeoDetail
seamedStrip()
{
    return stripWithCornerUVs({ { { 0.5f, 0.f }, { 0.f, 0.f }, { 0.f, 1.f }, { 0.5f, 1.f }, { 2.f, 0.f }, { 2.5f, 0.f }, { 2.5f, 1.f }, { 2.f, 1.f } } });
}

std::vector<GeoUVCornerValue>
corners(std::initializer_list<std::array<double, 2>> uvs)
{
    std::vector<GeoUVCornerValue> out;
    GeoIndex vertex = 0;
    for (const auto& p : uvs) {
        out.push_back({ vertex++, p[0], p[1] });
    }

    return out;
}

const GeoUVCornerValue*
find(const std::vector<GeoUVCornerValue>& values,
     GeoIndex vertex)
{
    for (const GeoUVCornerValue& c : values) {
        if (c.vertex == vertex) {
            return &c;
        }
    }

    return nullptr;
}
} // anonymous namespace

TEST(GeoUVEditOps, AlignInUToMinMaxCentre)
{
    const std::vector<GeoUVCornerValue> in = corners({ { 0.2, 0.1 }, { 0.8, 0.5 }, { 0.5, 0.9 } });
    const std::vector<GeoUVCornerValue> lo = geoAlignUV(in, eGeoUVAxisU, eGeoUVAlignMin);
    const std::vector<GeoUVCornerValue> hi = geoAlignUV(in, eGeoUVAxisU, eGeoUVAlignMax);
    const std::vector<GeoUVCornerValue> mid = geoAlignUV(in, eGeoUVAxisU, eGeoUVAlignCentre);
    ASSERT_EQ(3u, lo.size());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(0.2, lo[i].u);
        EXPECT_DOUBLE_EQ(0.8, hi[i].u);
        EXPECT_DOUBLE_EQ(0.5, mid[i].u);
        EXPECT_DOUBLE_EQ(in[i].v, lo[i].v);
        EXPECT_EQ(in[i].vertex, mid[i].vertex);
    }
}

TEST(GeoUVEditOps, AlignInVToMinMaxCentre)
{
    const std::vector<GeoUVCornerValue> in = corners({ { 0.2, 0.1 }, { 0.8, 0.5 }, { 0.5, 0.9 } });
    for (const GeoUVCornerValue& c : geoAlignUV(in, eGeoUVAxisV, eGeoUVAlignMin)) {
        EXPECT_DOUBLE_EQ(0.1, c.v);
    }
    for (const GeoUVCornerValue& c : geoAlignUV(in, eGeoUVAxisV, eGeoUVAlignMax)) {
        EXPECT_DOUBLE_EQ(0.9, c.v);
    }
    const std::vector<GeoUVCornerValue> mid = geoAlignUV(in, eGeoUVAxisV, eGeoUVAlignCentre);
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(0.5, mid[i].v);
        EXPECT_DOUBLE_EQ(in[i].u, mid[i].u);
    }
    EXPECT_TRUE(geoAlignUV({}, eGeoUVAxisV, eGeoUVAlignMin).empty());
}

TEST(GeoUVEditOps, AlignGroupsMoveRigidlyToTheSelectionWideTarget)
{
    const std::vector<GeoUVCornerValue> in = corners({ { 0.1, 0.1 }, { 0.3, 0.4 }, { 0.6, 0.2 }, { 0.9, 0.7 } });
    const std::vector<int> groups = { 0, 0, 1, 1 };
    const std::vector<GeoUVCornerValue> lo = geoAlignUVGroups(in, groups, eGeoUVAxisU, eGeoUVAlignMin);
    ASSERT_EQ(4u, lo.size());
    EXPECT_NEAR(0.1, lo[0].u, 1e-12);
    EXPECT_NEAR(0.3, lo[1].u, 1e-12);
    EXPECT_NEAR(0.1, lo[2].u, 1e-12);
    EXPECT_NEAR(0.4, lo[3].u, 1e-12);
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_DOUBLE_EQ(in[i].v, lo[i].v);
    }
    const std::vector<GeoUVCornerValue> mid = geoAlignUVGroups(in, groups, eGeoUVAxisU, eGeoUVAlignCentre);
    EXPECT_NEAR(0.5, 0.5 * (mid[0].u + mid[1].u), 1e-12);
    EXPECT_NEAR(0.5, 0.5 * (mid[2].u + mid[3].u), 1e-12);
    EXPECT_NEAR(0.2, mid[1].u - mid[0].u, 1e-12);
    const std::vector<GeoUVCornerValue> top = geoAlignUVGroups(in, groups, eGeoUVAxisV, eGeoUVAlignMax);
    EXPECT_NEAR(0.7, std::max(top[0].v, top[1].v), 1e-12);
    EXPECT_NEAR(0.7, std::max(top[2].v, top[3].v), 1e-12);
    EXPECT_TRUE(geoAlignUVGroups({}, {}, eGeoUVAxisU, eGeoUVAlignMin).empty());
}

TEST(GeoUVEditOps, AlignMovesCoincidentCornersOfASelectedPointTogether)
{
    const GeoDetail detail = strip({ { { 0.f, 0.f }, { 0.5f, 0.f }, { 1.f, 0.f }, { 0.f, 1.f }, { 0.7f, 1.f }, { 1.f, 1.f } } });
    const GeoUVPicker picker(detail);
    const GeoUVSelection point = picker.pickPoint(0.5, 0., 0.01);
    ASSERT_FALSE(point.vertices.empty());
    EXPECT_EQ(2u, point.vertices.size());
    const GeoUVSelection other = picker.pickPoint(0.7, 1., 0.01);
    std::vector<GeoIndex> chosen = point.vertices;
    chosen.insert(chosen.end(), other.vertices.begin(), other.vertices.end());
    const std::vector<GeoUVCornerValue> aligned = geoAlignUV(geoUVCornerValues(picker, chosen), eGeoUVAxisU, eGeoUVAlignMax);
    ASSERT_EQ(4u, aligned.size());
    for (const GeoUVCornerValue& c : aligned) {
        EXPECT_DOUBLE_EQ(0.7f, (float)c.u);
    }
}

TEST(GeoUVEditOps, OrderEdgeChainWalksAnOpenChainFromItsLowerEnd)
{
    const std::vector<GeoEdge> edges = { GeoEdge(4, 2), GeoEdge(0, 3), GeoEdge(3, 4) };
    GeoUVEdgeChain chain;
    ASSERT_TRUE(geoOrderEdgeChain(edges, chain));
    EXPECT_FALSE(chain.closed);
    const std::vector<GeoIndex> expected = { 0, 3, 4, 2 };
    EXPECT_EQ(expected, chain.points);
}

TEST(GeoUVEditOps, OrderEdgeChainClosesALoop)
{
    const std::vector<GeoEdge> edges = { GeoEdge(0, 1), GeoEdge(1, 4), GeoEdge(4, 3), GeoEdge(3, 0) };
    GeoUVEdgeChain chain;
    ASSERT_TRUE(geoOrderEdgeChain(edges, chain));
    EXPECT_TRUE(chain.closed);
    EXPECT_EQ(4u, chain.points.size());
}

TEST(GeoUVEditOps, OrderEdgeChainRefusesBranchingAndDisconnectedSelections)
{
    GeoUVEdgeChain chain;
    const std::vector<GeoEdge> branching = { GeoEdge(1, 0), GeoEdge(1, 2), GeoEdge(1, 4) };
    EXPECT_FALSE(geoOrderEdgeChain(branching, chain));
    EXPECT_TRUE(chain.points.empty());
    const std::vector<GeoEdge> apart = { GeoEdge(0, 1), GeoEdge(3, 4) };
    EXPECT_FALSE(geoOrderEdgeChain(apart, chain));
    EXPECT_FALSE(geoOrderEdgeChain({}, chain));
}

TEST(GeoUVEditOps, StraightenKeepSpacingKeepsEdgeLengthsOnTheFittedLine)
{
    std::vector<std::vector<GeoUVCornerValue>> chain;
    const double ys[] = { 0.1, -0.1, 0.1, -0.1 };
    const double xs[] = { 0., 1., 3., 4. };
    for (int i = 0; i < 4; ++i) {
        chain.push_back({ { i, xs[i], ys[i] } });
    }
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(chain, false);
    ASSERT_EQ(4u, out.size());
    for (int i = 0; i < 4; ++i) {
        const GeoUVCornerValue* c = find(out, i);
        ASSERT_NE(nullptr, c);
        EXPECT_NEAR(xs[i], c->u, 0.05);
        EXPECT_NEAR(0., c->v, 0.06);
    }
    const double slope = (out[3].v - out[0].v) / (out[3].u - out[0].u);
    EXPECT_NEAR(slope, (out[2].v - out[1].v) / (out[2].u - out[1].u), 1e-9);
    EXPECT_NEAR(1., out[1].u - out[0].u, 0.05);
    EXPECT_NEAR(2., out[2].u - out[1].u, 0.05);
}

TEST(GeoUVEditOps, StraightenKeepSpacingUnrollsABentChainWithoutFolding)
{
    const double us[] = { 0., 1., 2., 2., 2. };
    const double vs[] = { 0., 0., 0., 1., 2. };
    std::vector<std::vector<GeoUVCornerValue>> chain;
    for (int i = 0; i < 5; ++i) {
        chain.push_back({ { i, us[i], vs[i] } });
    }
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(chain, false);
    ASSERT_EQ(5u, out.size());
    const double du = out[4].u - out[0].u;
    const double dv = out[4].v - out[0].v;
    const double length = std::hypot(du, dv);
    EXPECT_NEAR(4., length, 1e-9);
    for (std::size_t k = 1; k < 5; ++k) {
        const double su = out[k].u - out[k - 1].u;
        const double sv = out[k].v - out[k - 1].v;
        EXPECT_NEAR(1., std::hypot(su, sv), 1e-9);
        EXPECT_NEAR(1., (su * du + sv * dv) / length, 1e-9);
    }
}

TEST(GeoUVEditOps, StraightenDistributeEvenlySpacesPointsEqually)
{
    std::vector<std::vector<GeoUVCornerValue>> chain;
    const double xs[] = { 0., 1., 3., 4. };
    for (int i = 0; i < 4; ++i) {
        chain.push_back({ { i, xs[i], 0.5 } });
    }
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(chain, true);
    ASSERT_EQ(4u, out.size());
    for (int i = 0; i < 4; ++i) {
        EXPECT_NEAR(4. * i / 3., out[(std::size_t)i].u, 1e-9);
        EXPECT_NEAR(0.5, out[(std::size_t)i].v, 1e-9);
    }
}

TEST(GeoUVEditOps, StraightenAVerticalChainStaysVertical)
{
    std::vector<std::vector<GeoUVCornerValue>> chain;
    const double us[] = { 0.2, 0.25, 0.2 };
    for (int i = 0; i < 3; ++i) {
        chain.push_back({ { i, us[i], 0.25 * i } });
    }
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(chain, true);
    ASSERT_EQ(3u, out.size());
    EXPECT_NEAR(out[0].u, out[1].u, 1e-9);
    EXPECT_NEAR(out[0].u, out[2].u, 1e-9);
    EXPECT_NEAR(0., out[0].v, 0.05);
    EXPECT_NEAR(0.5, out[2].v, 0.05);
}

TEST(GeoUVEditOps, StraightenMovesEveryCornerOfAPointToOneSpot)
{
    std::vector<std::vector<GeoUVCornerValue>> chain;
    chain.push_back({ { 0, 0., 0. } });
    chain.push_back({ { 1, 1., 0.3 }, { 7, 1., 0.3 } });
    chain.push_back({ { 2, 2., 0. } });
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(chain, false);
    ASSERT_EQ(4u, out.size());
    const GeoUVCornerValue* a = find(out, 1);
    const GeoUVCornerValue* b = find(out, 7);
    ASSERT_NE(nullptr, a);
    ASSERT_NE(nullptr, b);
    EXPECT_DOUBLE_EQ(a->u, b->u);
    EXPECT_DOUBLE_EQ(a->v, b->v);
}

TEST(GeoUVEditOps, StraightenDoesNothingWithoutALine)
{
    std::vector<std::vector<GeoUVCornerValue>> same;
    same.push_back({ { 0, 0.5, 0.5 } });
    same.push_back({ { 1, 0.5, 0.5 } });
    EXPECT_TRUE(geoStraightenUV(same, false).empty());
    same.pop_back();
    EXPECT_TRUE(geoStraightenUV(same, true).empty());
}

TEST(GeoUVEditOps, ChainCornersTakeTheSelectedPointsAndTheirCoincidentCorners)
{
    const GeoDetail detail = strip({ { { 0.f, 0.f }, { 0.5f, 0.f }, { 1.f, 0.f }, { 0.f, 1.f }, { 0.5f, 1.f }, { 1.f, 1.f } } });
    const GeoUVPicker picker(detail);
    GeoUVEdgeChain chain;
    ASSERT_TRUE(geoOrderEdgeChain(std::vector<GeoEdge> { GeoEdge(0, 1), GeoEdge(1, 2) }, chain));
    const GeoUVSelection pick = picker.pickEdge(0.25, 0., 0.01);
    ASSERT_FALSE(pick.vertices.empty());
    const std::vector<std::vector<GeoUVCornerValue>> perPoint = geoUVChainCorners(picker, chain, pick.vertices);
    ASSERT_EQ(3u, perPoint.size());
    EXPECT_FALSE(perPoint[0].empty());
    EXPECT_EQ(2u, perPoint[1].size());
    EXPECT_TRUE(perPoint[2].empty());

    const std::vector<GeoIndex> along = geoUVChainEdgeVertices(picker, chain);
    const std::vector<std::vector<GeoUVCornerValue>> whole = geoUVChainCorners(picker, chain, along);
    ASSERT_EQ(3u, whole.size());
    EXPECT_EQ(1u, whole[0].size());
    EXPECT_EQ(2u, whole[1].size());
    EXPECT_EQ(1u, whole[2].size());
    EXPECT_FALSE(geoUVChainCornersSplit(whole));
}

TEST(GeoUVEditOps, StraightenThroughASeamPointLeavesTheOtherIslandWhole)
{
    const GeoDetail detail = seamedStrip();
    GeoUVPicker picker(detail);
    picker.readIslands(detail);
    GeoUVEdgeChain chain;
    ASSERT_TRUE(geoOrderEdgeChain(std::vector<GeoEdge> { GeoEdge(1, 0), GeoEdge(0, 3) }, chain));
    ASSERT_EQ(3u, chain.points.size());

    const std::vector<GeoIndex> along = geoUVChainEdgeVertices(picker, chain);
    EXPECT_EQ((std::vector<GeoIndex> { 0, 1, 3 }), along);
    const std::vector<std::vector<GeoUVCornerValue>> perPoint = geoUVChainCorners(picker, chain, along);
    EXPECT_FALSE(geoUVChainCornersSplit(perPoint));
    const std::vector<GeoUVCornerValue> out = geoStraightenUV(perPoint, false);
    ASSERT_EQ(3u, out.size());
    for (GeoIndex other = 4; other < 8; ++other) {
        EXPECT_EQ(nullptr, find(out, other));
    }
    ASSERT_NE(nullptr, find(out, 1));

    const std::vector<std::vector<GeoUVCornerValue>> unselected = geoUVChainCorners(picker, chain, std::vector<GeoIndex>());
    for (const std::vector<GeoUVCornerValue>& c : unselected) {
        EXPECT_TRUE(c.empty());
    }
}

TEST(GeoUVEditOps, ChainCornersAlongASeamAreSplit)
{
    const GeoDetail detail = seamedStrip();
    GeoUVPicker picker(detail);
    picker.readIslands(detail);
    GeoUVEdgeChain chain;
    ASSERT_TRUE(geoOrderEdgeChain(std::vector<GeoEdge> { GeoEdge(1, 4) }, chain));
    const std::vector<GeoIndex> along = geoUVChainEdgeVertices(picker, chain);
    EXPECT_EQ((std::vector<GeoIndex> { 1, 2, 4, 7 }), along);
    EXPECT_TRUE(geoUVChainCornersSplit(geoUVChainCorners(picker, chain, along)));

    const std::vector<GeoIndex> oneSide = { 1, 2 };
    EXPECT_FALSE(geoUVChainCornersSplit(geoUVChainCorners(picker, chain, oneSide)));
}

TEST(GeoUVEditOps, SnapLandsOnTheGrid)
{
    GeoUVSnapSettings settings;
    settings.grid = true;
    settings.gridSpacing = 0.25;
    const GeoUVSnapResult r = geoSnapUV({ 0.3, 0.6 }, settings);
    EXPECT_DOUBLE_EQ(0.25, r.uv[0]);
    EXPECT_DOUBLE_EQ(0.5, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapGrid, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapGrid, r.targets[1]);

    const GeoUVSnapResult negative = geoSnapUV({ -0.9, 1.4 }, settings);
    EXPECT_DOUBLE_EQ(-1., negative.uv[0]);
    EXPECT_DOUBLE_EQ(1.5, negative.uv[1]);
}

TEST(GeoUVEditOps, SnapKeepsTheAxisNotAskedFor)
{
    GeoUVSnapSettings settings;
    settings.grid = true;
    settings.gridSpacing = 0.25;
    const GeoUVSnapResult r = geoSnapUV({ 0.3, 0.6 }, settings, nullptr, true, false);
    EXPECT_DOUBLE_EQ(0.25, r.uv[0]);
    EXPECT_DOUBLE_EQ(0.6, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapNone, r.targets[1]);
}

TEST(GeoUVEditOps, SnapWithNothingOnLeavesTheUV)
{
    GeoUVSnapSettings settings;
    settings.gridSpacing = 0.25;
    const GeoUVSnapResult r = geoSnapUV({ 0.3, 0.6 }, settings);
    EXPECT_DOUBLE_EQ(0.3, r.uv[0]);
    EXPECT_DOUBLE_EQ(0.6, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapNone, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapNone, r.targets[1]);
}

TEST(GeoUVEditOps, SnapLandsOnTexturePixelCorners)
{
    GeoUVSnapSettings settings;
    settings.pixel = true;
    settings.pixelWidth = 4;
    settings.pixelHeight = 8;
    settings.gridSpacing = 0.5;
    const GeoUVSnapResult r = geoSnapUV({ 0.3, 1.3 }, settings);
    EXPECT_DOUBLE_EQ(0.25, r.uv[0]);
    EXPECT_DOUBLE_EQ(1.25, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapPixel, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapPixel, r.targets[1]);
}

TEST(GeoUVEditOps, PixelSnapWithoutAResolutionFallsBackToTheGrid)
{
    GeoUVSnapSettings settings;
    settings.pixel = true;
    settings.gridSpacing = 0.2;
    const GeoUVSnapResult r = geoSnapUV({ 0.33, 0.47 }, settings);
    EXPECT_NEAR(0.4, r.uv[0], 1e-12);
    EXPECT_NEAR(0.4, r.uv[1], 1e-12);
    EXPECT_EQ(eGeoUVSnapGrid, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapGrid, r.targets[1]);

    settings.pixelWidth = 16;
    const GeoUVSnapResult halfSet = geoSnapUV({ 0.33, 0.47 }, settings);
    EXPECT_EQ(eGeoUVSnapGrid, halfSet.targets[0]);
}

TEST(GeoUVEditOps, SnapLandsOnATileEdgeWithinTheTolerance)
{
    GeoUVSnapSettings settings;
    settings.tileEdge = true;
    settings.tolerance = 0.05;
    const GeoUVSnapResult r = geoSnapUV({ 1.03, 0.5 }, settings);
    EXPECT_DOUBLE_EQ(1., r.uv[0]);
    EXPECT_DOUBLE_EQ(0.5, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapTileEdge, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapNone, r.targets[1]);

    const GeoUVSnapResult corner = geoSnapUV({ 1.98, 3.04 }, settings);
    EXPECT_DOUBLE_EQ(2., corner.uv[0]);
    EXPECT_DOUBLE_EQ(3., corner.uv[1]);
}

TEST(GeoUVEditOps, SnapTakesTheNearestTarget)
{
    GeoUVSnapSettings settings;
    settings.grid = true;
    settings.gridSpacing = 0.3;
    settings.tileEdge = true;
    settings.tolerance = 0.1;
    // The grid line at 0.9 is nearer than the tile edge at 1.
    const GeoUVSnapResult r = geoSnapUV({ 0.92, 0.98 }, settings);
    EXPECT_NEAR(0.9, r.uv[0], 1e-12);
    EXPECT_EQ(eGeoUVSnapGrid, r.targets[0]);
    EXPECT_DOUBLE_EQ(1., r.uv[1]);
    EXPECT_EQ(eGeoUVSnapTileEdge, r.targets[1]);
}

TEST(GeoUVEditOps, SnapLandsOnTheNearestPointAndItWinsOverTheGrid)
{
    const GeoUVSnapPoints points({ { 0.31, 0.62 }, { 0.36, 0.6 }, { 5., 5. } }, 0.05);
    GeoUVSnapSettings settings;
    settings.point = true;
    settings.grid = true;
    settings.gridSpacing = 0.25;
    settings.tolerance = 0.05;
    const GeoUVSnapResult r = geoSnapUV({ 0.3, 0.6 }, settings, &points);
    EXPECT_DOUBLE_EQ(0.31, r.uv[0]);
    EXPECT_DOUBLE_EQ(0.62, r.uv[1]);
    EXPECT_EQ(eGeoUVSnapPoint, r.targets[0]);
    EXPECT_EQ(eGeoUVSnapPoint, r.targets[1]);

    const GeoUVSnapResult far = geoSnapUV({ 0.7, 0.1 }, settings, &points);
    EXPECT_DOUBLE_EQ(0.75, far.uv[0]);
    EXPECT_EQ(eGeoUVSnapGrid, far.targets[0]);

    const GeoUVSnapResult axis = geoSnapUV({ 0.3, 0.6 }, settings, &points, false, true);
    EXPECT_DOUBLE_EQ(0.3, axis.uv[0]);
    EXPECT_DOUBLE_EQ(0.62, axis.uv[1]);
}

TEST(GeoUVEditOps, SnapPointsFindTheNearestAcrossCells)
{
    std::vector<std::array<double, 2>> grid;
    for (int i = 0; i < 100; ++i) {
        for (int j = 0; j < 100; ++j) {
            grid.push_back({ i * 0.01, j * 0.01 });
        }
    }
    const GeoUVSnapPoints points(grid, 0.004);
    std::array<double, 2> found { 0., 0. };
    ASSERT_TRUE(points.nearest({ 0.5049, 0.2951 }, 0.008, &found));
    EXPECT_NEAR(0.5, found[0], 1e-12);
    EXPECT_NEAR(0.3, found[1], 1e-12);
    EXPECT_FALSE(points.nearest({ 2., 2. }, 0.008, &found));
    // A distance spanning more cells than there are points reads them all.
    ASSERT_TRUE(points.nearest({ -3., -3. }, 10., &found));
    EXPECT_DOUBLE_EQ(0., found[0]);
    EXPECT_DOUBLE_EQ(0., found[1]);

    const GeoUVSnapPoints none;
    EXPECT_FALSE(none.nearest({ 0., 0. }, 1., &found));
}
