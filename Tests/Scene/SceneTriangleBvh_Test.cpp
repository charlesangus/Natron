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

#include <chrono>
#include <cmath>
#include <iostream>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneTriangleBvh.h"

NATRON_NAMESPACE_USING

namespace {
// The cube from -0.5 to 0.5, its quads wound counter-clockwise seen from outside.
SceneTriangleBvh::Mesh
makeCube(const PXR_NS::GfVec3f& offset)
{
    SceneTriangleBvh::Mesh mesh;

    mesh.path = PXR_NS::SdfPath("/Cube");
    for (int i = 0; i < 8; ++i) {
        const float x = ((i == 1) || (i == 2) || (i == 5) || (i == 6)) ? 0.5f : -0.5f;
        const float y = ((i == 2) || (i == 3) || (i == 6) || (i == 7)) ? 0.5f : -0.5f;
        const float z = (i >= 4) ? 0.5f : -0.5f;
        mesh.points.push_back(PXR_NS::GfVec3f(x, y, z) + offset);
    }
    const int quads[6][4] = {
        { 0, 3, 2, 1 }, // -z
        { 4, 5, 6, 7 }, // +z
        { 0, 1, 5, 4 }, // -y
        { 3, 7, 6, 2 }, // +y
        { 0, 4, 7, 3 }, // -x
        { 1, 2, 6, 5 }, // +x
    };
    for (const int* quad : quads) {
        mesh.faceVertexCounts.push_back(4);
        for (int k = 0; k < 4; ++k) {
            mesh.faceVertexIndices.push_back(quad[k]);
        }
    }

    return mesh;
}

// A plane of 2x2 quads over x, y in [-2, 2] at z = 1, with st from 0 to 1 across it.
void
makePlane(PXR_NS::VtVec3fArray* points,
          PXR_NS::VtIntArray* counts,
          PXR_NS::VtIntArray* indices,
          PXR_NS::VtVec2fArray* vertexUvs)
{
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
            points->push_back(PXR_NS::GfVec3f(2.f * i - 2.f, 2.f * j - 2.f, 1.f));
            vertexUvs->push_back(PXR_NS::GfVec2f(0.5f * i, 0.5f * j));
        }
    }
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            counts->push_back(4);
            const int corner = 3 * j + i;
            for (int index : { corner, corner + 1, corner + 4, corner + 3 }) {
                indices->push_back(index);
            }
        }
    }
}
} // anonymous namespace

TEST(SceneTriangleBvh, RayHitsOnAUnitCubeAreExact)
{
    const SceneTriangleBvhConstPtr bvh = SceneTriangleBvh::build(std::vector<SceneTriangleBvh::Mesh>(1, makeCube(PXR_NS::GfVec3f(0.f))));
    ASSERT_TRUE(bool(bvh));
    EXPECT_EQ((std::size_t)12, bvh->getTriangleCount());
    ASSERT_EQ((std::size_t)1, bvh->getPrims().size());

    const std::vector<SceneTriangleBvh::Hit> hits = bvh->intersect(PXR_NS::GfVec3d(0.2, 0.1, 5.), PXR_NS::GfVec3d(0., 0., -1.), 100., SceneTriangleBvh::eCullNone);
    ASSERT_EQ((std::size_t)2, hits.size());
    EXPECT_EQ(4.5, hits[0].t);
    EXPECT_EQ(PXR_NS::GfVec3d(0.2, 0.1, 0.5), hits[0].position);
    EXPECT_TRUE(hits[0].frontFacing);
    EXPECT_EQ(1, hits[0].face);
    EXPECT_EQ(0, hits[0].prim);
    EXPECT_EQ(5.5, hits[1].t);
    EXPECT_EQ(PXR_NS::GfVec3d(0.2, 0.1, -0.5), hits[1].position);
    EXPECT_FALSE(hits[1].frontFacing);
    EXPECT_EQ(0, hits[1].face);
    EXPECT_NEAR(0., (bvh->getPosition(hits[0].triangle, hits[0].barycentrics) - hits[0].position).GetLength(), 1e-12);

    const std::vector<SceneTriangleBvh::Hit> front = bvh->intersect(PXR_NS::GfVec3d(-3., 0.1, 0.2), PXR_NS::GfVec3d(1., 0., 0.), 100., SceneTriangleBvh::eCullBack);
    ASSERT_EQ((std::size_t)1, front.size());
    EXPECT_EQ(2.5, front[0].t);
    EXPECT_EQ(4, front[0].face);
    const std::vector<SceneTriangleBvh::Hit> back = bvh->intersect(PXR_NS::GfVec3d(-3., 0.1, 0.2), PXR_NS::GfVec3d(1., 0., 0.), 100., SceneTriangleBvh::eCullFront);
    ASSERT_EQ((std::size_t)1, back.size());
    EXPECT_EQ(3.5, back[0].t);
    EXPECT_EQ(5, back[0].face);

    EXPECT_TRUE(bvh->intersect(PXR_NS::GfVec3d(0.2, 0.1, 5.), PXR_NS::GfVec3d(0., 0., -1.), 4., SceneTriangleBvh::eCullNone).empty());
    EXPECT_TRUE(bvh->intersect(PXR_NS::GfVec3d(2., 0.1, 5.), PXR_NS::GfVec3d(0., 0., -1.), 100., SceneTriangleBvh::eCullNone).empty());

    EXPECT_TRUE(bvh->occluded(PXR_NS::GfVec3d(0.2, 0.1, 3.), PXR_NS::GfVec3d(0.2, 0.1, -3.)));
    EXPECT_FALSE(bvh->occluded(PXR_NS::GfVec3d(2., 0., 0.), PXR_NS::GfVec3d(2., 1., 0.)));
    // A point on the cube is not hidden by the face it lies on.
    EXPECT_FALSE(bvh->occluded(PXR_NS::GfVec3d(0.2, 0.1, 3.), PXR_NS::GfVec3d(0.2, 0.1, 0.5)));
}

TEST(SceneTriangleBvh, TheStageMeshIsPlacedByItsWorldTransform)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomXformable(PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World"))).AddTranslateOp().Set(PXR_NS::GfVec3d(10., 0., 0.));
    const SceneTriangleBvh::Mesh cube = makeCube(PXR_NS::GfVec3f(0.f));
    const PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/World/Cube"));
    ASSERT_TRUE(bool(mesh));
    ASSERT_TRUE(mesh.GetPointsAttr().Set(cube.points));
    ASSERT_TRUE(mesh.GetFaceVertexCountsAttr().Set(cube.faceVertexCounts));
    ASSERT_TRUE(mesh.GetFaceVertexIndicesAttr().Set(cube.faceVertexIndices));

    const std::vector<PXR_NS::SdfPath> prims = { PXR_NS::SdfPath("/World"), PXR_NS::SdfPath("/World/Cube") };
    const SceneTriangleBvhConstPtr bvh = SceneTriangleBvh::buildFromStage(stage, prims, PXR_NS::UsdTimeCode::Default(), std::string());
    ASSERT_TRUE(bool(bvh));
    EXPECT_EQ(prims, bvh->getPrims());
    EXPECT_FALSE(bvh->hasUvs());
    const std::vector<SceneTriangleBvh::Hit> hits = bvh->intersect(PXR_NS::GfVec3d(10.2, 0.1, 5.), PXR_NS::GfVec3d(0., 0., -1.), 100., SceneTriangleBvh::eCullBack);
    ASSERT_EQ((std::size_t)1, hits.size());
    EXPECT_EQ(1, hits[0].prim);
    EXPECT_EQ(4.5, hits[0].t);
    EXPECT_EQ(PXR_NS::GfVec3d(10.2, 0.1, 0.5), hits[0].position);
}

TEST(SceneTriangleBvh, AUvLookupOnAPlaneReturnsTheWorldPoint)
{
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtIntArray counts;
    PXR_NS::VtIntArray indices;
    PXR_NS::VtVec2fArray vertexUvs;
    makePlane(&points, &counts, &indices, &vertexUvs);

    // Face-varying st, read off a stage.
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    const PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/Plane"));
    ASSERT_TRUE(bool(mesh));
    ASSERT_TRUE(mesh.GetPointsAttr().Set(points));
    ASSERT_TRUE(mesh.GetFaceVertexCountsAttr().Set(counts));
    ASSERT_TRUE(mesh.GetFaceVertexIndicesAttr().Set(indices));
    PXR_NS::VtVec2fArray faceVaryingUvs;
    for (int index : indices) {
        faceVaryingUvs.push_back(vertexUvs[index]);
    }
    const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(mesh).CreatePrimvar(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->faceVarying);
    ASSERT_TRUE(st.Set(faceVaryingUvs));
    const SceneTriangleBvhConstPtr fromStage = SceneTriangleBvh::buildFromStage(stage, std::vector<PXR_NS::SdfPath>(1, PXR_NS::SdfPath("/Plane")), PXR_NS::UsdTimeCode::Default(), "st");

    // Vertex st, given directly.
    SceneTriangleBvh::Mesh plane;
    plane.path = PXR_NS::SdfPath("/Plane");
    plane.points = points;
    plane.faceVertexCounts = counts;
    plane.faceVertexIndices = indices;
    plane.uvs = vertexUvs;
    plane.uvInterpolation = SceneTriangleBvh::eUvInterpolationVertex;
    const SceneTriangleBvhConstPtr fromMesh = SceneTriangleBvh::build(std::vector<SceneTriangleBvh::Mesh>(1, plane));

    for (const SceneTriangleBvhConstPtr& bvh : { fromStage, fromMesh }) {
        ASSERT_TRUE(bool(bvh));
        ASSERT_TRUE(bvh->hasUvs());
        EXPECT_EQ((std::size_t)8, bvh->getTriangleCount());
        const std::vector<SceneTriangleBvh::UvHit> hits = bvh->pointInUv(PXR_NS::GfVec2d(0.3, 0.7));
        ASSERT_EQ((std::size_t)1, hits.size());
        EXPECT_EQ(0, hits[0].prim);
        EXPECT_EQ(2, hits[0].face);
        EXPECT_NEAR(-0.8, hits[0].position[0], 1e-6);
        EXPECT_NEAR(0.8, hits[0].position[1], 1e-6);
        EXPECT_NEAR(1., hits[0].position[2], 1e-6);
        const PXR_NS::GfVec2d uv = bvh->getUv(hits[0].triangle, hits[0].barycentrics);
        EXPECT_NEAR(0.3, uv[0], 1e-6);
        EXPECT_NEAR(0.7, uv[1], 1e-6);

        EXPECT_TRUE(bvh->pointInUv(PXR_NS::GfVec2d(1.5, 0.5)).empty());
        // The plane's centre is a corner of all four quads.
        EXPECT_LE((std::size_t)4, bvh->pointInUv(PXR_NS::GfVec2d(0.5, 0.5)).size());
    }
}

TEST(SceneTriangleBvh, AHundredThousandTrianglesBuild)
{
    // A 224 x 224 grid of quads on a wavy surface: 100352 triangles.
    const int n = 224;
    SceneTriangleBvh::Mesh mesh;
    mesh.path = PXR_NS::SdfPath("/Grid");
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            mesh.points.push_back(PXR_NS::GfVec3f((float)i, (float)j, std::sin(0.1f * i) * std::cos(0.13f * j)));
        }
    }
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const int corner = (n + 1) * j + i;
            mesh.faceVertexCounts.push_back(4);
            for (int index : { corner, corner + 1, corner + n + 2, corner + n + 1 }) {
                mesh.faceVertexIndices.push_back(index);
            }
        }
    }

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const SceneTriangleBvhConstPtr bvh = SceneTriangleBvh::build(std::vector<SceneTriangleBvh::Mesh>(1, mesh));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "SceneTriangleBvh: built " << (bvh ? bvh->getTriangleCount() : 0) << " triangles in " << seconds << " s" << std::endl;
    ASSERT_TRUE(bool(bvh));
    EXPECT_EQ((std::size_t)(2 * n * n), bvh->getTriangleCount());

    const std::vector<SceneTriangleBvh::Hit> hits = bvh->intersect(PXR_NS::GfVec3d(100.3, 50.6, 10.), PXR_NS::GfVec3d(0., 0., -1.), 100., SceneTriangleBvh::eCullNone);
    ASSERT_EQ((std::size_t)1, hits.size());
    EXPECT_NEAR(100.3, hits[0].position[0], 1e-9);
}

TEST(SceneTriangleBvh, TheDigestFollowsTheMeshesAlone)
{
    const std::vector<SceneTriangleBvh::Mesh> cube(1, makeCube(PXR_NS::GfVec3f(0.f)));
    EXPECT_EQ(SceneTriangleBvh::digest(cube), SceneTriangleBvh::digest(std::vector<SceneTriangleBvh::Mesh>(1, makeCube(PXR_NS::GfVec3f(0.f)))));
    EXPECT_NE(SceneTriangleBvh::digest(cube), SceneTriangleBvh::digest(std::vector<SceneTriangleBvh::Mesh>(1, makeCube(PXR_NS::GfVec3f(0.f, 0.f, 1.f)))));

    std::vector<SceneTriangleBvh::Mesh> flipped = cube;
    flipped[0].flipped = true;
    EXPECT_NE(SceneTriangleBvh::digest(cube), SceneTriangleBvh::digest(flipped));
}
