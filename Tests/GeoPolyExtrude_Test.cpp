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
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoExtrudeFronts.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPolyExtrude.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoPolyExtrude::kNodeSpec.outputKind == eDataKindGeometry, "GeoPolyExtrude produces geometry");

namespace {
GeoDetail
shape(const GeoShapeParams& p)
{
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

GeoDetail
unitCube()
{
    GeoShapeParams p;
    p.shape = eGeoShapeCube;
    p.cubeSize = { 1., 1., 1. };
    p.cubeSubdivisions = { 1, 1, 1 };

    return shape(p);
}

GeoDetail
grid(int rows,
     int columns)
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { double(columns), double(rows) };
    p.gridRows = rows;
    p.gridColumns = columns;

    return shape(p);
}

GeoDetail
run(const GeoDetail& input,
    const GeoPolyExtrudeParams& params,
    bool* ok = nullptr,
    std::string* error = nullptr)
{
    GeoDetailBuilder builder(input);
    std::string why;
    std::vector<std::string> warnings;
    const bool succeeded = GeoPolyExtrude::extrude(builder, nullptr, params, &why, &warnings);
    if (ok) {
        *ok = succeeded;
    }
    if (error) {
        *error = why;
    }

    return builder.finish();
}

/** @brief The cube face whose normal points up. */
GeoOffset
topFace(const GeoDetail& d)
{
    GeoOffset top = GeoIndexMap::kInvalidOffset;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (geoExtrudeNewellNormal(d, prim)[1] > 0.5) {
            top = prim;
        }
    });

    return top;
}

std::pair<std::array<double, 3>, std::array<double, 3>>
bounds(const GeoDetail& d)
{
    std::array<double, 3> lo;
    std::array<double, 3> hi;
    lo.fill(std::numeric_limits<double>::infinity());
    hi.fill(-std::numeric_limits<double>::infinity());
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::array<double, 3> pos = d.pointPosition(p);
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], pos[c]);
            hi[c] = std::max(hi[c], pos[c]);
        }
    });

    return { lo, hi };
}

std::vector<GeoOffset>
groupMembers(const GeoDetail& d,
             const std::string& name)
{
    std::vector<GeoOffset> members;
    const GeoElementGroup* group = d.findGroup(eGeoAttribClassPrimitive, name);
    if (group == nullptr) {
        return members;
    }
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (group->contains(prim)) {
            members.push_back(prim);
        }
    });

    return members;
}
} // anonymous namespace

TEST(GeoPolyExtrudeTest, CubeFaceExtrudesByDistance)
{
    const GeoDetail cube = unitCube();
    const GeoOffset top = topFace(cube);
    ASSERT_NE(GeoIndexMap::kInvalidOffset, top);

    GeoPolyExtrudeParams p;
    p.group = std::to_string(top);
    p.distance = 1.;
    const GeoDetail d = run(cube, p);

    EXPECT_EQ(10, d.primitiveCount());
    EXPECT_EQ(12, d.pointCount());
    const auto box = bounds(d);
    EXPECT_NEAR(-0.5, box.first[0], 1e-9);
    EXPECT_NEAR(-0.5, box.first[1], 1e-9);
    EXPECT_NEAR(-0.5, box.first[2], 1e-9);
    EXPECT_NEAR(0.5, box.second[0], 1e-9);
    EXPECT_NEAR(1.5, box.second[1], 1e-9);
    EXPECT_NEAR(0.5, box.second[2], 1e-9);

    const GeoVertexRange range = d.primitiveVertices(top);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        EXPECT_NEAR(1.5, d.pointPosition(d.vertexPoint(v))[1], 1e-9);
    }
}

TEST(GeoPolyExtrudeTest, OutputBackClosesTheExtrusion)
{
    const GeoDetail cube = unitCube();
    GeoPolyExtrudeParams p;
    p.group = std::to_string(topFace(cube));
    p.distance = 1.;
    p.outputBack = true;
    EXPECT_EQ(11, run(cube, p).primitiveCount());
}

TEST(GeoPolyExtrudeTest, ConnectedAndIndividualFrontsDiffer)
{
    const GeoDetail g = grid(2, 2);
    ASSERT_EQ(4, g.primitiveCount());

    GeoPolyExtrudeParams p;
    p.distance = 1.;
    p.divideInto = eGeoExtrudeDivideConnectedComponents;
    EXPECT_EQ(4 + 8, run(g, p).primitiveCount());

    p.divideInto = eGeoExtrudeDivideIndividualElements;
    EXPECT_EQ(4 + 16, run(g, p).primitiveCount());
}

TEST(GeoPolyExtrudeTest, DivisionsAddSideRows)
{
    const GeoDetail g = grid(1, 1);
    GeoPolyExtrudeParams p;
    p.distance = 1.;
    p.divisions = 3;
    const GeoDetail d = run(g, p);
    EXPECT_EQ(1 + 4 * 3, d.primitiveCount());
    EXPECT_EQ(4 * 4, d.pointCount());
}

TEST(GeoPolyExtrudeTest, InsetLimitStopsAtAPoint)
{
    const GeoDetail g = grid(1, 1);
    ASSERT_EQ(1, g.primitiveCount());
    std::array<double, 3> centre = { 0., 0., 0. };
    g.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        const std::array<double, 3> pos = g.pointPosition(pt);
        for (int c = 0; c < 3; ++c) {
            centre[c] += pos[c] / double(g.pointCount());
        }
    });

    GeoPolyExtrudeParams p;
    p.inset = 10.;
    p.limitInsetting = true;
    const GeoDetail d = run(g, p);
    const GeoVertexRange range = d.primitiveVertices(0);
    ASSERT_EQ(4, range.count);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        const std::array<double, 3> pos = d.pointPosition(d.vertexPoint(v));
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(centre[c], pos[c], 1e-9);
        }
    }

    p.limitInsetting = false;
    const GeoDetail unlimited = run(g, p);
    const std::array<double, 3> far = unlimited.pointPosition(unlimited.vertexPoint(unlimited.primitiveVertices(0).start));
    EXPECT_GT(std::abs(far[0] - centre[0]), 1.);
}

TEST(GeoPolyExtrudeTest, OutputGroupsHoldTheRightPrimitives)
{
    const GeoDetail cube = unitCube();
    const GeoOffset top = topFace(cube);
    GeoPolyExtrudeParams p;
    p.group = std::to_string(top);
    p.distance = 1.;
    p.outputBack = true;
    p.useFrontGroup = true;
    p.frontGroup = "front";
    p.useBackGroup = true;
    p.backGroup = "back";
    p.useSideGroup = true;
    p.sideGroup = "sides";
    const GeoDetail d = run(cube, p);

    EXPECT_EQ(std::vector<GeoOffset>({ top }), groupMembers(d, "front"));
    EXPECT_EQ(std::vector<GeoOffset>({ 6 }), groupMembers(d, "back"));
    EXPECT_EQ(std::vector<GeoOffset>({ 7, 8, 9, 10 }), groupMembers(d, "sides"));
    for (const GeoOffset side : groupMembers(d, "sides")) {
        EXPECT_EQ(4, d.primitiveVertices(side).count);
    }
}

TEST(GeoPolyExtrudeTest, TextureCoordinatesAndPrimitiveGroupsCarryOver)
{
    GeoDetail g;
    {
        GeoDetailBuilder builder(grid(1, 1));
        builder.addGroup(eGeoAttribClassPrimitive, "tagged").add(GeoOffset(0));
        g = builder.finish();
    }

    GeoPolyExtrudeParams p;
    p.distance = 1.;
    p.copyPrimitiveGroups = true;
    const GeoDetail d = run(g, p);
    ASSERT_EQ(5, d.primitiveCount());
    EXPECT_EQ(std::vector<GeoOffset>({ 0, 1, 2, 3, 4 }), groupMembers(d, "tagged"));

    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uv != nullptr);
    const auto uvAt = [&](GeoOffset v) {
        return std::array<float, 2> { uv->get<float>(std::size_t(v), 0), uv->get<float>(std::size_t(v), 1) };
    };
    std::vector<std::array<float, 2>> frontUVs;
    const GeoVertexRange front = d.primitiveVertices(0);
    for (GeoOffset v = front.start; v < front.start + front.count; ++v) {
        frontUVs.push_back(uvAt(v));
    }
    for (GeoOffset side = 1; side <= 4; ++side) {
        const GeoVertexRange range = d.primitiveVertices(side);
        ASSERT_EQ(4, range.count);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            EXPECT_NE(frontUVs.end(), std::find(frontUVs.begin(), frontUVs.end(), uvAt(v)));
        }
        EXPECT_EQ(uvAt(range.start), uvAt(range.start + 3));
        EXPECT_EQ(uvAt(range.start + 1), uvAt(range.start + 2));
    }
}

TEST(GeoPolyExtrudeTest, MissingGroupIsAnErrorNamingIt)
{
    GeoPolyExtrudeParams p;
    p.group = "nowhere";
    bool ok = true;
    std::string error;
    run(grid(1, 1), p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(std::string::npos, error.find("nowhere"));
}
