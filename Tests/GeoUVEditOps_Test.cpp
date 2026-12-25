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

TEST(GeoUVEditOps, StraightenKeepSpacingProjectsOntoTheFittedLine)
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
    for (const std::vector<GeoUVCornerValue>& c : perPoint) {
        EXPECT_FALSE(c.empty());
    }
    EXPECT_EQ(2u, perPoint[1].size());
}
