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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

#include "GeoAttribPaintTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

using namespace GeoAttribPaintTest;

TEST(GeoPaintMeshTest, RayOnGridHitsFirstPrimitiveWithUv)
{
    const GeoDetail grid = makeGrid(2, 2);
    const GeoPaintMesh mesh = buildMesh(grid);

    ASSERT_TRUE(bool(mesh.index));
    ASSERT_EQ(mesh.mesh.worldPoints.size(), 9u);
    ASSERT_EQ(mesh.mesh.triangles.size(), 8u);
    ASSERT_EQ(mesh.mesh.faceIndices.size(), 8u);
    EXPECT_EQ(mesh.primitiveFirstTriangle[0], 0);
    EXPECT_EQ(mesh.primitiveFirstTriangle[3], 6);

    // (0.75, 0.25) lies in the first fan triangle (0, 1, 4) of the first quad.
    PaintMeshIndex::Hit hit;
    ASSERT_TRUE(mesh.index->raycast(GfVec3f(0.75f, 0.25f, 10.f), GfVec3f(0.f, 0.f, -1.f), 0.f, 100.f, &hit));
    ASSERT_GE(hit.triangle, 0);
    EXPECT_EQ(mesh.trianglePrimitive[(std::size_t)hit.triangle], 0);
    EXPECT_EQ(mesh.triangleInPrimitive[(std::size_t)hit.triangle], 0);
    EXPECT_EQ(mesh.mesh.faceIndices[(std::size_t)hit.triangle], 0);
    EXPECT_NEAR(hit.barycentrics[0] + hit.barycentrics[1] + hit.barycentrics[2], 1., 1e-6);
    const std::array<GeoIndex, 3> corners = mesh.cornerPoints[(std::size_t)hit.triangle];
    EXPECT_EQ(corners[0], 0);
    EXPECT_EQ(corners[1], 1);
    EXPECT_EQ(corners[2], 4);
    const std::array<GeoIndex, 3> vertices = mesh.cornerVertices[(std::size_t)hit.triangle];
    EXPECT_EQ(vertices[0], 0);
    EXPECT_EQ(vertices[1], 1);
    EXPECT_EQ(vertices[2], 2);
    EXPECT_NEAR(hit.normal[2], 1., 1e-6);

    // Point uv is (x / 2, y / 2).
    ASSERT_TRUE(hit.hasSt);
    EXPECT_NEAR(hit.st[0], 0.375, 1e-6);
    EXPECT_NEAR(hit.st[1], 0.125, 1e-6);

    // The second fan triangle of the first quad.
    ASSERT_TRUE(mesh.index->raycast(GfVec3f(0.25f, 0.75f, 10.f), GfVec3f(0.f, 0.f, -1.f), 0.f, 100.f, &hit));
    EXPECT_EQ(mesh.trianglePrimitive[(std::size_t)hit.triangle], 0);
    EXPECT_EQ(mesh.triangleInPrimitive[(std::size_t)hit.triangle], 1);
    EXPECT_EQ(mesh.cornerPoints[(std::size_t)hit.triangle][1], 4);
    EXPECT_EQ(mesh.cornerPoints[(std::size_t)hit.triangle][2], 3);

    // The centre point's edge neighbours.
    const std::vector<GeoIndex> expected = { 1, 3, 5, 7 };
    EXPECT_EQ(mesh.pointNeighbours[4], expected);

    // Normals averaged from the triangles face +Z.
    EXPECT_NEAR(mesh.pointNormals[4][2], 1., 1e-6);
    EXPECT_EQ(mesh.pieces.count, 1);
}

TEST(GeoPaintMeshTest, FindsTriangleByUv)
{
    const GeoDetail grid = makeGrid(2, 2);
    const GeoPaintMesh mesh = buildMesh(grid);

    std::int64_t triangle = -1;
    std::array<double, 3> weights;
    ASSERT_TRUE(geoPaintMeshFindUv(mesh, 0.375, 0.125, &triangle, &weights));
    EXPECT_EQ(mesh.trianglePrimitive[(std::size_t)triangle], 0);
    EXPECT_NEAR(weights[0] + weights[1] + weights[2], 1., 1e-9);
    const GfVec3f& a = mesh.mesh.worldPoints[(std::size_t)mesh.mesh.triangles[(std::size_t)triangle][0]];
    const GfVec3f& b = mesh.mesh.worldPoints[(std::size_t)mesh.mesh.triangles[(std::size_t)triangle][1]];
    const GfVec3f& c = mesh.mesh.worldPoints[(std::size_t)mesh.mesh.triangles[(std::size_t)triangle][2]];
    const GfVec3d p = GfVec3d(a) * weights[0] + GfVec3d(b) * weights[1] + GfVec3d(c) * weights[2];
    EXPECT_NEAR(p[0], 0.75, 1e-6);
    EXPECT_NEAR(p[1], 0.25, 1e-6);
    EXPECT_FALSE(geoPaintMeshFindUv(mesh, 1.5, 0.5, &triangle, &weights));
}

TEST(GeoPaintMeshTest, GridAndBoxAreTwoPieces)
{
    GeoDetailBuilder b;
    appendGrid(b, 2, 2, 1., { 0., 0., 0. }, false, false);
    appendBox(b, 10.);
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);

    ASSERT_TRUE(bool(mesh.index));
    EXPECT_EQ(mesh.pieces.count, 2);
    EXPECT_NE(mesh.pieceOf(0), mesh.pieceOf(9));
    EXPECT_EQ(mesh.pieceOf(9), mesh.pieceOf(16));
    EXPECT_EQ(mesh.mesh.triangles.size(), 8u + 12u);
    EXPECT_TRUE(mesh.mesh.st.empty());
    EXPECT_TRUE(mesh.mesh.hasSt.empty());
}

TEST(GeoPaintMeshTest, PointsOnlyGiveEmptyMeshAndPointTree)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(5);
    for (int i = 0; i < 5; ++i) {
        b.setPointPosition(first + i, double(i), 0., 0.);
    }
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);

    ASSERT_TRUE(bool(mesh.index));
    EXPECT_TRUE(mesh.mesh.triangles.empty());
    EXPECT_EQ(mesh.mesh.worldPoints.size(), 5u);
    ASSERT_TRUE(bool(mesh.points));
    EXPECT_EQ(mesh.points->size(), 5u);
    EXPECT_EQ(mesh.points->nearest({ 2.9, 0., 0. }), 3);
    EXPECT_EQ(mesh.pieces.count, 5);
    PaintMeshIndex::Hit hit;
    EXPECT_FALSE(mesh.index->raycast(GfVec3f(0.f, 0.f, 10.f), GfVec3f(0.f, 0.f, -1.f), 0.f, 100.f, &hit));
}

TEST(GeoPaintMeshTest, AbortMidBuildReturnsFalse)
{
    const GeoDetail grid = makeGrid(4, 4);
    int calls = 0;
    const std::function<bool()> aborted = [&calls]() {
        return ++calls >= 3;
    };
    GeoPaintMesh mesh;
    std::string error;

    EXPECT_FALSE(buildGeoPaintMesh(grid, aborted, &mesh, &error));
    EXPECT_TRUE(error.empty());
    EXPECT_GE(calls, 3);
}
