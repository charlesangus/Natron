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
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoExtrudeFronts.h"
#include "Engine/Geo/GeoOpUtils.h"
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

/** @brief A single quad spanning width x depth, so its edges have unequal lengths. */
GeoDetail
rectangle(double width,
          double depth)
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridSize = { width, depth };
    p.gridRows = 1;
    p.gridColumns = 1;

    return shape(p);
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

typedef std::array<double, 3> Vec3;

/** @brief Polygons over @p points, each face a list of indices into them. */
GeoDetail
mesh(const std::vector<Vec3>& points,
     const std::vector<std::vector<GeoOffset>>& faces)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (const std::vector<GeoOffset>& face : faces) {
        counts.push_back(std::int32_t(face.size()));
        for (const GeoOffset i : face) {
            corners.push_back(first + i);
        }
    }
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return builder.finish();
}

Vec3
unitVector(const Vec3& v)
{
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

    return { v[0] / length, v[1] / length, v[2] / length };
}

/** @brief The edge pattern naming the first side of @p prim. */
std::string
firstEdgePattern(const GeoDetail& d,
                 GeoOffset prim)
{
    const GeoVertexRange range = d.primitiveVertices(prim);

    return "p" + std::to_string(d.vertexPoint(range.start)) + "-" + std::to_string(d.vertexPoint(range.start + 1));
}

/** @brief Every live point of @p after at or past offset @p first, with its position. */
std::vector<Vec3>
pointsFrom(const GeoDetail& after,
           GeoOffset first)
{
    std::vector<Vec3> positions;
    after.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        if (p >= first) {
            positions.push_back(after.pointPosition(p));
        }
    });

    return positions;
}

/** @brief For every vertex of @p prims, where its point was in @p before and is in @p after. */
std::vector<std::pair<Vec3, Vec3>>
movedCorners(const GeoDetail& before,
             const GeoDetail& after,
             const std::vector<GeoOffset>& prims)
{
    std::vector<std::pair<Vec3, Vec3>> moves;
    for (const GeoOffset prim : prims) {
        const GeoVertexRange range = before.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            moves.emplace_back(before.pointPosition(before.vertexPoint(v)), after.pointPosition(after.vertexPoint(v)));
        }
    }

    return moves;
}

/** @brief A square of side 1 centred on @p centre, wound so that it faces u x v. */
std::vector<Vec3>
square(const Vec3& centre,
       const Vec3& u,
       const Vec3& v)
{
    const Vec3 hu = { u[0] * 0.5, u[1] * 0.5, u[2] * 0.5 };
    const Vec3 hv = { v[0] * 0.5, v[1] * 0.5, v[2] * 0.5 };
    static const std::array<std::pair<double, double>, 4> kSigns = { { { -1., -1. }, { 1., -1. }, { 1., 1. }, { -1., 1. } } };
    std::vector<Vec3> corners;
    for (const auto& [su, sv] : kSigns) {
        corners.push_back({ centre[0] + su * hu[0] + sv * hv[0], centre[1] + su * hu[1] + sv * hv[1], centre[2] + su * hu[2] + sv * hv[2] });
    }

    return corners;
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
    p.generateSideUVs = false;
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

TEST(GeoPolyExtrudeTest, MissingGroupSelectsNothing)
{
    GeoPolyExtrudeParams p;
    p.group = "nowhere";
    bool ok = false;
    std::string error;
    const GeoDetail d = run(grid(1, 1), p, &ok, &error);
    EXPECT_TRUE(ok) << error;
    EXPECT_EQ(1, d.primitiveCount());
}

TEST(GeoPolyExtrudeTest, NonPolygonsInGroupAreSkippedWithAWarning)
{
    GeoDetailBuilder input(grid(1, 1));
    const std::int32_t counts[] = { 2 };
    const GeoOffset line[] = { 0, 1 };
    const GeoOffset polyline = input.appendPrimitives(eGeoPrimitivePolyline, counts, line);
    GeoElementGroup& picked = input.addGroup(eGeoAttribClassPrimitive, "picked");
    picked.add(0);
    picked.add(polyline);
    const GeoDetail withLine = input.finish();
    GeoPolyExtrudeParams p;
    p.group = "picked";
    GeoDetailBuilder builder(withLine);
    std::string error;
    std::vector<std::string> warnings;
    ASSERT_TRUE(GeoPolyExtrude::extrude(builder, nullptr, p, &error, &warnings)) << error;
    ASSERT_EQ(std::size_t(1), warnings.size());
    EXPECT_NE(std::string::npos, warnings[0].find("skipped: 1")) << warnings[0];

    GeoPolyExtrudeParams all;
    GeoDetailBuilder blank(withLine);
    warnings.clear();
    ASSERT_TRUE(GeoPolyExtrude::extrude(blank, nullptr, all, &error, &warnings)) << error;
    EXPECT_TRUE(warnings.empty());
}

TEST(GeoPolyExtrudeTest, BoundaryEdgeExtrudesInTheFacePlane)
{
    const GeoDetail g = grid(1, 1);
    ASSERT_EQ(1, g.primitiveCount());
    const GeoVertexRange range = g.primitiveVertices(0);
    const Vec3 a = g.pointPosition(g.vertexPoint(range.start));
    const Vec3 b = g.pointPosition(g.vertexPoint(range.start + 1));
    Vec3 centre = { 0., 0., 0. };
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        const Vec3 pos = g.pointPosition(g.vertexPoint(v));
        for (int c = 0; c < 3; ++c) {
            centre[c] += pos[c] / double(range.count);
        }
    }

    GeoPolyExtrudeParams p;
    p.group = firstEdgePattern(g, 0);
    p.distance = 1.;
    p.divisions = 2;
    const GeoDetail d = run(g, p);

    EXPECT_EQ(1 + 2, d.primitiveCount());
    const std::vector<Vec3> added = pointsFrom(d, GeoOffset(g.pointCount()));
    ASSERT_EQ(std::size_t(4), added.size());
    const Vec3 edge = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    for (const Vec3& q : added) {
        EXPECT_NEAR(a[1], q[1], 1e-9);
        const Vec3& source = (std::abs(q[0] - a[0]) + std::abs(q[2] - a[2]) < std::abs(q[0] - b[0]) + std::abs(q[2] - b[2])) ? a : b;
        const Vec3 step = { q[0] - source[0], q[1] - source[1], q[2] - source[2] };
        const double along = std::sqrt(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]);
        EXPECT_TRUE(std::abs(along - 0.5) < 1e-9 || std::abs(along - 1.) < 1e-9);
        EXPECT_NEAR(0., step[0] * edge[0] + step[1] * edge[1] + step[2] * edge[2], 1e-9);
        const Vec3 away = { source[0] - centre[0], source[1] - centre[1], source[2] - centre[2] };
        EXPECT_GT(step[0] * away[0] + step[1] * away[1] + step[2] * away[2], 0.);
    }
    for (GeoOffset side = 1; side <= 2; ++side) {
        EXPECT_GT(geoExtrudeNewellNormal(d, side)[1], 0.);
    }
}

TEST(GeoPolyExtrudeTest, InteriorEdgeExtrudesAlongTheAveragedNormal)
{
    const std::vector<std::vector<GeoOffset>> faces = { { 0, 1, 2, 3 }, { 1, 4, 5, 2 } };
    for (const double fold : { 0., 1. }) {
        const GeoDetail pair = mesh({ { -1., 0., fold }, { 0., 0., 0. }, { 0., 1., 0. }, { -1., 1., fold }, { 1., 0., 0. }, { 1., 1., 0. } }, faces);
        const Vec3 n0 = unitVector(geoExtrudeNewellNormal(pair, 0));
        const Vec3 n1 = unitVector(geoExtrudeNewellNormal(pair, 1));
        const Vec3 expected = unitVector({ n0[0] + n1[0], n0[1] + n1[1], n0[2] + n1[2] });
        if (fold == 0.) {
            EXPECT_NEAR(1., expected[2], 1e-12);
        }

        GeoPolyExtrudeParams p;
        p.group = "p1-2";
        p.distance = 1.;
        const GeoDetail d = run(pair, p);
        EXPECT_EQ(3, d.primitiveCount());
        const GeoVertexRange side = d.primitiveVertices(2);
        ASSERT_EQ(4, side.count);
        for (GeoOffset j = 0; j < 2; ++j) {
            const Vec3 base = d.pointPosition(d.vertexPoint(side.start + j));
            const Vec3 moved = d.pointPosition(d.vertexPoint(side.start + 3 - j));
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(expected[c], moved[c] - base[c], 1e-6);
            }
        }
    }
}

TEST(GeoPolyExtrudeTest, MissingNameBesideAnEdgePathExtrudesTheEdge)
{
    GeoPolyExtrudeParams p;
    p.group = "p0-1 nowhere";
    bool ok = false;
    std::string error;
    const GeoDetail d = run(grid(1, 1), p, &ok, &error);
    EXPECT_TRUE(ok) << error;
    EXPECT_EQ(2, d.primitiveCount());
}

TEST(GeoPolyExtrudeTest, PointNormalModeMovesSpherePointsRadially)
{
    GeoShapeParams sp;
    sp.shape = eGeoShapeSphere;
    sp.sphereRadius = 1.;
    sp.sphereRows = 24;
    sp.sphereColumns = 24;
    const GeoDetail sphere = shape(sp);
    ASSERT_TRUE(sphere.findAttribute(eGeoAttribClassPoint, "N") == nullptr);
    std::vector<GeoOffset> patch;
    for (GeoOffset prim = 200; prim < 220; ++prim) {
        patch.push_back(prim);
    }
    ASSERT_LT(GeoIndex(220), sphere.primitiveCount());

    GeoPolyExtrudeParams p;
    p.group = "200-219";
    p.distance = 0.5;
    p.extrusionMode = eGeoPolyExtrudeModePointNormal;
    const GeoDetail d = run(sphere, p);
    EXPECT_TRUE(d.findAttribute(eGeoAttribClassPoint, "N") == nullptr);
    double leastAlignment = 1.;
    for (const auto& [before, after] : movedCorners(sphere, d, patch)) {
        const Vec3 step = { after[0] - before[0], after[1] - before[1], after[2] - before[2] };
        EXPECT_NEAR(0.5, std::sqrt(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]), 1e-6);
        const Vec3 radial = unitVector(before);
        const Vec3 dir = unitVector(step);
        leastAlignment = std::min(leastAlignment, radial[0] * dir[0] + radial[1] * dir[1] + radial[2] * dir[2]);
    }
    EXPECT_GT(leastAlignment, 0.995);

    p.extrusionMode = eGeoPolyExtrudeModePrimitiveNormal;
    const GeoDetail straight = run(sphere, p);
    double straightAlignment = 1.;
    for (const auto& [before, after] : movedCorners(sphere, straight, patch)) {
        const Vec3 radial = unitVector(before);
        const Vec3 dir = unitVector({ after[0] - before[0], after[1] - before[1], after[2] - before[2] });
        straightAlignment = std::min(straightAlignment, radial[0] * dir[0] + radial[1] * dir[1] + radial[2] * dir[2]);
    }
    EXPECT_LT(straightAlignment, leastAlignment);
}

TEST(GeoPolyExtrudeTest, PointNormalModeReadsPointN)
{
    GeoDetail g;
    {
        GeoDetailBuilder builder(grid(1, 1));
        GeoAttributeDesc desc;
        desc.name = "N";
        desc.storage = eGeoStorageFloat32;
        desc.tupleSize = 3;
        desc.typeInfo = eGeoTypeInfoNormal;
        GeoAttribute& n = builder.addAttribute(eGeoAttribClassPoint, desc);
        const std::array<float, 3> x = { 2.f, 0.f, 0.f };
        for (std::size_t i = 0; i < n.size(); ++i) {
            n.setTuple<float>(i, std::span<const float>(x.data(), 3));
        }
        g = builder.finish();
    }

    GeoPolyExtrudeParams p;
    p.distance = 1.;
    p.extrusionMode = eGeoPolyExtrudeModePointNormal;
    const GeoDetail d = run(g, p);
    for (const auto& [before, after] : movedCorners(g, d, { 0 })) {
        EXPECT_NEAR(before[0] + 1., after[0], 1e-9);
        EXPECT_NEAR(before[1], after[1], 1e-9);
        EXPECT_NEAR(before[2], after[2], 1e-9);
    }
}

TEST(GeoPolyExtrudeTest, LocalTranslateZMatchesDistance)
{
    const GeoDetail cube = unitCube();
    GeoPolyExtrudeParams byDistance;
    byDistance.group = std::to_string(topFace(cube));
    byDistance.distance = 1.;
    const GeoDetail expected = run(cube, byDistance);

    GeoPolyExtrudeParams byTransform;
    byTransform.group = byDistance.group;
    byTransform.distance = 0.;
    byTransform.transformExtrudedFront = true;
    byTransform.transformSpace = eGeoPolyExtrudeTransformSpaceLocal;
    byTransform.translate = { 0., 0., 1. };
    const GeoDetail transformed = run(cube, byTransform);

    ASSERT_EQ(expected.pointCount(), transformed.pointCount());
    ASSERT_EQ(expected.primitiveCount(), transformed.primitiveCount());
    expected.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        const Vec3 a = expected.pointPosition(pt);
        const Vec3 b = transformed.pointPosition(pt);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(a[c], b[c], 1e-6);
        }
    });
}

TEST(GeoPolyExtrudeTest, GlobalAndLocalTransformSpacesDiffer)
{
    std::vector<Vec3> points = square({ 0., 0., 0. }, { 1., 0., 0. }, unitVector({ 0., 1., -1. }));
    const std::vector<Vec3> other = square({ 3., 0., 0. }, { 1., 0., 0. }, unitVector({ 0., 1., 1. }));
    points.insert(points.end(), other.begin(), other.end());
    const GeoDetail tilted = mesh(points, { { 0, 1, 2, 3 }, { 4, 5, 6, 7 } });
    const Vec3 normals[2] = { unitVector(geoExtrudeNewellNormal(tilted, 0)), unitVector(geoExtrudeNewellNormal(tilted, 1)) };
    ASSERT_NEAR(std::sqrt(0.5), normals[0][1], 1e-9);
    ASSERT_NEAR(-std::sqrt(0.5), normals[1][1], 1e-9);

    GeoPolyExtrudeParams p;
    p.divideInto = eGeoExtrudeDivideIndividualElements;
    p.transformExtrudedFront = true;
    p.translate = { 0., 0., 1. };

    p.transformSpace = eGeoPolyExtrudeTransformSpaceLocal;
    const GeoDetail local = run(tilted, p);
    p.transformSpace = eGeoPolyExtrudeTransformSpaceGlobal;
    const GeoDetail global = run(tilted, p);

    for (GeoOffset prim = 0; prim < 2; ++prim) {
        const Vec3& n = normals[prim];
        for (const auto& [before, after] : movedCorners(tilted, local, { prim })) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(before[c] + n[c], after[c], 1e-6);
            }
        }
        for (const auto& [before, after] : movedCorners(tilted, global, { prim })) {
            EXPECT_NEAR(before[0], after[0], 1e-6);
            EXPECT_NEAR(before[1], after[1], 1e-6);
            EXPECT_NEAR(before[2] + 1., after[2], 1e-6);
        }
    }
}

TEST(GeoPolyExtrudeTest, ComposeTransformWithShearAndOrders)
{
    const Vec3 t = { 1., 2., 3. };
    const Vec3 r = { 10., 20., 30. };
    const Vec3 s = { 2., 3., 4. };
    const Vec3 pivot = { 0.5, -1., 2. };
    const GeoMatrix4 plain = geoComposeTransform(t, r, s, pivot, eGeoRotateOrderYZX);
    const GeoMatrix4 full = geoComposeTransform(t, r, s, { 0., 0., 0. }, pivot, { 0., 0., 0. }, eGeoTransformOrderSRT, eGeoRotateOrderYZX);
    for (std::size_t i = 0; i < 16; ++i) {
        EXPECT_NEAR(plain[i], full[i], 1e-12);
    }

    const GeoMatrix4 shear = geoComposeTransform({ 0., 0., 0. }, { 0., 0., 0. }, { 1., 1., 1. }, { 1., 2., 3. }, { 0., 0., 0. }, { 0., 0., 0. },
                                                 eGeoTransformOrderSRT, eGeoRotateOrderXYZ);
    const Vec3 sheared = geoTransformPoint(shear, { 0., 1., 1. });
    EXPECT_NEAR(3., sheared[0], 1e-12);
    EXPECT_NEAR(4., sheared[1], 1e-12);
    EXPECT_NEAR(1., sheared[2], 1e-12);

    const GeoMatrix4 trs = geoComposeTransform({ 1., 0., 0. }, { 0., 0., 0. }, { 2., 2., 2. }, { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. },
                                               eGeoTransformOrderTRS, eGeoRotateOrderXYZ);
    EXPECT_NEAR(2., geoTransformPoint(trs, { 0., 0., 0. })[0], 1e-12);
    const GeoMatrix4 srt = geoComposeTransform({ 1., 0., 0. }, { 0., 0., 0. }, { 2., 2., 2. }, { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. },
                                               eGeoTransformOrderSRT, eGeoRotateOrderXYZ);
    EXPECT_NEAR(1., geoTransformPoint(srt, { 0., 0., 0. })[0], 1e-12);

    const GeoMatrix4 pivoted = geoComposeTransform({ 0., 0., 0. }, { 0., 0., 0. }, { 2., 1., 1. }, { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 90. },
                                                   eGeoTransformOrderSRT, eGeoRotateOrderXYZ);
    const Vec3 alongY = geoTransformPoint(pivoted, { 0., 1., 0. });
    EXPECT_NEAR(0., alongY[0], 1e-12);
    EXPECT_NEAR(2., alongY[1], 1e-12);
}

namespace {
GeoDetail
runWithSpine(const GeoDetail& input,
             const GeoDetail& spine,
             const GeoPolyExtrudeParams& params)
{
    GeoDetailBuilder builder(input);
    std::string why;
    std::vector<std::string> warnings;
    EXPECT_TRUE(GeoPolyExtrude::extrude(builder, &spine, params, &why, &warnings)) << why;

    return builder.finish();
}

/** @brief The average of @p count points of @p d starting at offset @p first. */
Vec3
centroid(const GeoDetail& d,
         GeoOffset first,
         int count)
{
    Vec3 sum = { 0., 0., 0. };
    for (int i = 0; i < count; ++i) {
        const Vec3 p = d.pointPosition(first + GeoOffset(i));
        for (int c = 0; c < 3; ++c) {
            sum[c] += p[c] / double(count);
        }
    }

    return sum;
}
} // anonymous namespace

TEST(GeoPolyExtrudeTest, CurvedSpinePassesTheHermiteMidpoint)
{
    const GeoDetail face = mesh(square({ 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. }), { { 0, 1, 2, 3 } });
    GeoPolyExtrudeParams p;
    p.spineShape = eGeoPolyExtrudeSpineCurved;
    p.divisions = 2;
    p.transformExtrudedFront = true;
    p.transformSpace = eGeoPolyExtrudeTransformSpaceGlobal;
    p.rotate = { 0., 90., 0. };
    const GeoMatrix4 turn = geoComposeTransform({ 0., 0., 0. }, p.rotate, { 1., 1., 1. }, { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. },
                                                p.transformOrder, p.rotateOrder);
    const Vec3 n1 = geoTransformPoint(turn, { 0., 0., 1. });
    ASSERT_NEAR(0., n1[2], 1e-9);
    p.translate = { n1[0], n1[1], 1. + n1[2] };
    const GeoDetail out = run(face, p);

    // Back and front normals are square to each other, so the curve is symmetric and its arc
    // length midpoint is its parameter midpoint.
    const double length = std::sqrt(2.);
    const Vec3 p1 = p.translate;
    const Vec3 t0 = { 0., 0., length };
    const Vec3 t1 = { n1[0] * length, n1[1] * length, n1[2] * length };
    const Vec3 middle = centroid(out, 8, 4);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(p1[c] / 2. + (t0[c] - t1[c]) / 8., middle[c], 1e-6);
    }
    const Vec3 front = centroid(out, 4, 4);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(p1[c], front[c], 1e-9);
    }
}

TEST(GeoPolyExtrudeTest, QuarterArcSpineBendsTheExtrusion)
{
    const GeoDetail face = mesh(square({ 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. }), { { 0, 1, 2, 3 } });
    const int samples = 129;
    GeoDetailBuilder arc;
    const GeoOffset first = arc.appendPoints(samples);
    std::vector<GeoOffset> line;
    for (int i = 0; i < samples; ++i) {
        const double angle = M_PI / 2. * double(i) / double(samples - 1);
        arc.setPointPosition(first + i, 2. - 2. * std::cos(angle), 0., 2. * std::sin(angle));
        line.push_back(first + i);
    }
    arc.appendPrimitive(eGeoPrimitivePolyline, line);
    const GeoDetail spine = arc.finish();

    GeoPolyExtrudeParams p;
    p.spineShape = eGeoPolyExtrudeSpineFromSecondInput;
    p.divisions = 8;
    p.frontBlend = 0.;
    p.backBlend = 0.;
    const GeoDetail out = runWithSpine(face, spine, p);

    const Vec3 end = centroid(out, 4, 4);
    EXPECT_NEAR(2., end[0], 1e-6);
    EXPECT_NEAR(0., end[1], 1e-6);
    EXPECT_NEAR(2., end[2], 1e-6);
    const Vec3 normal = unitVector(geoExtrudeNewellNormal(out, 0));
    EXPECT_NEAR(1., normal[0], 1e-3);
    EXPECT_NEAR(0., normal[1], 1e-3);
    EXPECT_NEAR(0., normal[2], 1e-3);
}

TEST(GeoPolyExtrudeTest, ThicknessRampAtAQuarterHalvesTheMiddle)
{
    const GeoDetail face = mesh(square({ 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. }), { { 0, 1, 2, 3 } });
    GeoPolyExtrudeParams p;
    p.distance = 1.;
    p.divisions = 2;
    p.thicknessRamp = [](double) {
        return 0.25;
    };
    const GeoDetail out = run(face, p);

    for (GeoOffset i = 0; i < 4; ++i) {
        const Vec3 middle = out.pointPosition(8 + i);
        EXPECT_NEAR(0.25, std::abs(middle[0]), 1e-6);
        EXPECT_NEAR(0.25, std::abs(middle[1]), 1e-6);
        EXPECT_NEAR(0.5, middle[2], 1e-6);
    }
}

TEST(GeoPolyExtrudeTest, DistanceScaleAttributeDoublesOneFace)
{
    std::vector<Vec3> points = square({ 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. });
    const std::vector<Vec3> other = square({ 3., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. });
    points.insert(points.end(), other.begin(), other.end());
    GeoDetailBuilder builder(mesh(points, { { 0, 1, 2, 3 }, { 4, 5, 6, 7 } }));
    GeoAttributeDesc desc;
    desc.name = "zscale";
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& zscale = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    zscale.set<float>(0, 2.f);
    zscale.set<float>(1, 1.f);
    const GeoDetail faces = builder.finish();

    GeoPolyExtrudeParams p;
    p.divideInto = eGeoExtrudeDivideIndividualElements;
    p.distance = 1.;
    p.useDistanceScale = true;
    const GeoDetail out = run(faces, p);

    const double expected[2] = { 2., 1. };
    for (GeoOffset prim = 0; prim < 2; ++prim) {
        for (const auto& [before, after] : movedCorners(faces, out, { prim })) {
            EXPECT_NEAR(before[0], after[0], 1e-6);
            EXPECT_NEAR(before[1], after[1], 1e-6);
            EXPECT_NEAR(before[2] + expected[prim], after[2], 1e-6);
        }
    }
}

TEST(GeoPolyExtrudeTest, CuspedSideNormalsStayFlat)
{
    const GeoDetail cube = unitCube();
    GeoPolyExtrudeParams p;
    p.group = "";
    p.distance = 0.5;
    p.addVertexNormals = true;
    p.cuspAngle = 60.;
    GeoDetail input;
    {
        GeoDetailBuilder builder(cube);
        builder.addGroup(eGeoAttribClassPrimitive, "top").add(topFace(cube));
        input = builder.finish();
    }
    p.group = "top";
    const GeoDetail d = run(input, p);

    const GeoAttribute* n = d.findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_TRUE(n != nullptr);
    int sides = 0;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (prim < 6) {
            return;
        }
        ++sides;
        const std::array<double, 3> face = unitVector(geoExtrudeNewellNormal(d, prim));
        const GeoVertexRange range = d.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(face[std::size_t(c)], n->get<float>(std::size_t(v), c), 1e-5);
            }
        }
    });
    EXPECT_EQ(4, sides);
}

TEST(GeoPolyExtrudeTest, UnitSquareSideUVsSpanZeroToOne)
{
    GeoPolyExtrudeParams p;
    p.distance = 3.;
    p.uvStyle = eGeoPolyExtrudeUVStyleUnitSquare;
    const GeoDetail d = run(rectangle(2., 1.), p);
    ASSERT_EQ(5, d.primitiveCount());

    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uv != nullptr);
    for (GeoOffset side = 1; side <= 4; ++side) {
        const GeoVertexRange range = d.primitiveVertices(side);
        double lo[2] = { 1e30, 1e30 };
        double hi[2] = { -1e30, -1e30 };
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            for (int c = 0; c < 2; ++c) {
                const double value = uv->get<float>(std::size_t(v), c);
                lo[c] = std::min(lo[c], value);
                hi[c] = std::max(hi[c], value);
            }
        }
        for (int c = 0; c < 2; ++c) {
            EXPECT_NEAR(0., lo[c], 1e-6);
            EXPECT_NEAR(1., hi[c], 1e-6);
        }
    }
}

TEST(GeoPolyExtrudeTest, Match3DSideUVLengthsEqualEdgeLengths)
{
    GeoPolyExtrudeParams p;
    p.distance = 3.;
    p.uvStyle = eGeoPolyExtrudeUVStyleRectangular;
    p.uvScaling = eGeoPolyExtrudeUVScalingMatch3D;
    const GeoDetail d = run(rectangle(2., 1.), p);
    ASSERT_EQ(5, d.primitiveCount());

    const GeoAttribute* uv = d.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uv != nullptr);
    const auto distance = [&](GeoOffset a, GeoOffset b) {
        const std::array<double, 3> pa = d.pointPosition(d.vertexPoint(a));
        const std::array<double, 3> pb = d.pointPosition(d.vertexPoint(b));

        return std::sqrt((pa[0] - pb[0]) * (pa[0] - pb[0]) + (pa[1] - pb[1]) * (pa[1] - pb[1]) + (pa[2] - pb[2]) * (pa[2] - pb[2]));
    };
    for (GeoOffset side = 1; side <= 4; ++side) {
        const GeoOffset first = d.primitiveVertices(side).start;
        const double du = uv->get<float>(std::size_t(first + 1), 0) - uv->get<float>(std::size_t(first), 0);
        const double dv = uv->get<float>(std::size_t(first + 3), 1) - uv->get<float>(std::size_t(first), 1);
        EXPECT_NEAR(distance(first, first + 1), std::abs(du), 1e-5);
        EXPECT_NEAR(distance(first, first + 3), std::abs(dv), 1e-5);
    }
}

TEST(GeoPolyExtrudeTest, NoInputUVMeansNoSideUVs)
{
    GeoDetail input;
    {
        GeoDetailBuilder builder(grid(1, 1));
        builder.removeAttribute(eGeoAttribClassVertex, "uv");
        input = builder.finish();
    }
    GeoPolyExtrudeParams p;
    p.distance = 1.;
    const GeoDetail d = run(input, p);
    ASSERT_EQ(5, d.primitiveCount());
    EXPECT_TRUE(d.findAttribute(eGeoAttribClassVertex, "uv") == nullptr);
}
