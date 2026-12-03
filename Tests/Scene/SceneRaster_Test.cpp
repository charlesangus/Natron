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

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneRaster.h"

NATRON_NAMESPACE_USING

namespace {
// A camera at (0, 0, 10) looking down -Z whose square aperture spans 10 units either side of the
// axis at 20 units away: at distance d it sees [-d / 2, d / 2] in x and y.
const char* const kCamera = R"(
def Camera "cam"
{
    float focalLength = 20
    float horizontalAperture = 20
    float verticalAperture = 20
    float2 clippingRange = (1, 1000)
    double3 xformOp:translate = (0, 0, 10)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
)";

PXR_NS::UsdStageRefPtr
openStage(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString("#usda 1.0\n" + body)) {
        return PXR_NS::UsdStageRefPtr();
    }

    return PXR_NS::UsdStage::Open(layer);
}

// A quad facing +Z with its corners at (x0, y0), (x1, y0), (x1, y1), (x0, y1), z per corner.
std::string
quad(const std::string& name,
     double x0,
     double y0,
     double x1,
     double y1,
     const double z[4],
     const std::string& extra = std::string())
{
    char points[256];

    std::snprintf(points, sizeof(points), "(%g, %g, %g), (%g, %g, %g), (%g, %g, %g), (%g, %g, %g)",
                  x0, y0, z[0], x1, y0, z[1], x1, y1, z[2], x0, y1, z[3]);

    return "def Mesh \"" + name + "\"\n{\n"
                                  "    int[] faceVertexCounts = [4]\n"
                                  "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                  "    point3f[] points = ["
        + points + "]\n" + extra + "}\n";
}

const double kFlat[4] = { 0., 0., 0., 0. };

SceneRaster::CameraArgs
cameraArgs(int size)
{
    SceneRaster::CameraArgs args;

    args.cameraPath = PXR_NS::SdfPath("/cam");
    args.width = size;
    args.height = size;

    return args;
}

SceneRaster::BakeArgs
bakeArgs(const std::string& prim,
         int size)
{
    SceneRaster::BakeArgs args;

    args.primPath = PXR_NS::SdfPath(prim);
    args.width = size;
    args.height = size;

    return args;
}

const char* const kVertexSt = "    texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                              "        interpolation = \"vertex\"\n"
                              "    )\n";

// A unit sphere about the origin, columns by u = longitude / 2 pi and rows by v from the south pole
// (0) to the north (1), with a seam and poles of their own points, and its positions as its vertex
// normals.
std::string
uvSphere(const std::string& name,
         int columns,
         int rows)
{
    std::ostringstream points;
    std::ostringstream st;
    std::ostringstream counts;
    std::ostringstream indices;

    for (int j = 0; j <= rows; ++j) {
        const double v = (double)j / rows;
        const double z = -std::cos(M_PI * v);
        const double r = std::sin(M_PI * v);
        for (int i = 0; i <= columns; ++i) {
            const double u = (double)i / columns;
            const double phi = 2. * M_PI * u;
            points << ((i || j) ? ", " : "") << "(" << r * std::cos(phi) << ", " << r * std::sin(phi) << ", " << z << ")";
            st << ((i || j) ? ", " : "") << "(" << u << ", " << v << ")";
        }
    }
    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < columns; ++i) {
            const int a = j * (columns + 1) + i;
            const int b = (j + 1) * (columns + 1) + i;
            counts << ((i || j) ? ", " : "") << 4;
            indices << ((i || j) ? ", " : "") << a << ", " << a + 1 << ", " << b + 1 << ", " << b;
        }
    }

    const std::string vertex = " (\n        interpolation = \"vertex\"\n    )\n";
    std::ostringstream mesh;
    mesh << "def Mesh \"" << name << "\"\n{\n";
    mesh << "    int[] faceVertexCounts = [" << counts.str() << "]\n";
    mesh << "    int[] faceVertexIndices = [" << indices.str() << "]\n";
    mesh << "    point3f[] points = [" << points.str() << "]\n";
    mesh << "    normal3f[] normals = [" << points.str() << "]" << vertex;
    mesh << "    texCoord2f[] primvars:st = [" << st.str() << "]" << vertex;
    mesh << "}\n";

    return mesh.str();
}
} // anonymous namespace

TEST(SceneRaster, ACameraFacingQuadFillsItsPixelRect)
{
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera) + quad("card", -2., -2., 2., 2., kFlat));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, cameraArgs(100), &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)1, buffers.meshPaths.size());
    EXPECT_EQ(PXR_NS::SdfPath("/card"), buffers.meshPaths[0]);

    // At 10 units the camera sees [-5, 5], so the quad covers NDC [-0.4, 0.4]: pixels 30 to 69.
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 100; ++x) {
            const std::size_t i = x + y * 100;
            const bool inside = (x >= 30) && (x < 70) && (y >= 30) && (y < 70);
            ASSERT_EQ(inside ? 0 : -1, buffers.primIndex[i]) << x << ", " << y;
            if (inside) {
                EXPECT_NEAR(10., buffers.depth[i], 1e-4);
                EXPECT_NEAR(0., buffers.worldPosition[i][2], 1e-5);
                EXPECT_NEAR((x + 0.5 - 50.) / 10., buffers.worldPosition[i][0], 1e-4);
                EXPECT_NEAR((y + 0.5 - 50.) / 10., buffers.worldPosition[i][1], 1e-4);
            } else {
                EXPECT_TRUE(std::isinf(buffers.depth[i]));
            }
        }
    }
}

TEST(SceneRaster, ATiltedQuadHasMonotonicDepth)
{
    // The left edge is a unit nearer the camera than the centre, the right edge a unit further.
    const double tilt[4] = { 1., -1., -1., 1. };
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera) + quad("card", -2., -2., 2., 2., tilt));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, cameraArgs(100), &buffers, &error)) << error;

    const int row = 50;
    float previous = -1.f;
    int covered = 0;
    for (int x = 0; x < 100; ++x) {
        const std::size_t i = x + row * 100;
        if (buffers.primIndex[i] < 0) {
            continue;
        }
        ++covered;
        EXPECT_GT(buffers.depth[i], previous) << x;
        previous = buffers.depth[i];
        // The camera looks down -Z from z = 10.
        EXPECT_NEAR(10. - buffers.worldPosition[i][2], buffers.depth[i], 1e-4);
        EXPECT_GE(buffers.depth[i], 9.f - 1e-4f);
        EXPECT_LE(buffers.depth[i], 11.f + 1e-4f);
    }
    EXPECT_GT(covered, 30);
}

TEST(SceneRaster, TheNearestSurfaceWins)
{
    // A card 5 units from the camera covers [0, 1] x [-1, 1], NDC [0, 0.4] x [-0.4, 0.4].
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera) + quad("back", -2., -2., 2., 2., kFlat) + quad("front", 0., -1., 1., 1., std::vector<double>(4, 5.).data()));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, cameraArgs(100), &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)2, buffers.meshPaths.size());
    ASSERT_EQ(PXR_NS::SdfPath("/front"), buffers.meshPaths[1]);

    for (int y = 30; y < 70; ++y) {
        for (int x = 30; x < 70; ++x) {
            const std::size_t i = x + y * 100;
            const bool front = x >= 50;
            ASSERT_EQ(front ? 1 : 0, buffers.primIndex[i]) << x << ", " << y;
            EXPECT_NEAR(front ? 5. : 10., buffers.depth[i], 1e-4);
        }
    }

    // Restricted to the back card, the front one is not drawn.
    SceneRaster::CameraArgs args = cameraArgs(100);
    args.prims.push_back(PXR_NS::SdfPath("/back"));
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)1, buffers.meshPaths.size());
    EXPECT_EQ(0, buffers.primIndex[60 + 50 * 100]);
    EXPECT_NEAR(10., buffers.depth[60 + 50 * 100], 1e-4);
}

TEST(SceneRaster, AFloorThroughTheCameraIsClippedAtTheNearPlane)
{
    // A floor a unit below the camera's axis, running from far ahead to far behind it.
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera) + "def Mesh \"floor\"\n{\n"
                                                                    "    int[] faceVertexCounts = [4]\n"
                                                                    "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                                    "    point3f[] points = [(-50, -1, -500), (50, -1, -500), (50, -1, 500), (-50, -1, 500)]\n"
                                                                    "}\n");
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, cameraArgs(64), &buffers, &error)) << error;

    int covered = 0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const std::size_t i = x + y * 64;
            if (buffers.primIndex[i] < 0) {
                continue;
            }
            ++covered;
            // Below the horizon only, and never nearer than the near plane.
            EXPECT_LT(y, 32);
            EXPECT_GE(buffers.depth[i], 1.f - 1e-4f);
            EXPECT_NEAR(-1., buffers.worldPosition[i][1], 1e-3);
        }
    }
    EXPECT_GT(covered, 0);
}

TEST(SceneRaster, AMissingCameraFailsNamingItsPath)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -2., -2., 2., 2., kFlat));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers buffers;
    std::string error;
    EXPECT_FALSE(SceneRaster::renderCamera(stage, cameraArgs(16), &buffers, &error));
    EXPECT_NE(std::string::npos, error.find("/cam"));
}

TEST(SceneRaster, AUVMappedQuadBakesFullCoverageWithItsCornerPositions)
{
    PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"geo\"\n{\n"
                                             "    double3 xformOp:translate = (1, 2, 3)\n"
                                             "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                             + quad("card", -2., -2., 2., 2., kFlat, kVertexSt) + "}\n");
    ASSERT_TRUE(bool(stage));

    const int size = 16;
    SceneRaster::BakeBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, bakeArgs("/geo/card", size), &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)(size * size), buffers.coverage.size());

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const std::size_t i = x + y * size;
            ASSERT_EQ(1, buffers.coverage[i]) << x << ", " << y;
            // The texel centre (u, v) lies at (-2 + 4u, -2 + 4v, 0) on the card, moved by (1, 2, 3).
            const double u = (x + 0.5) / size;
            const double v = (y + 0.5) / size;
            EXPECT_NEAR(-1. + 4. * u, buffers.worldPosition[i][0], 1e-4);
            EXPECT_NEAR(4. * v, buffers.worldPosition[i][1], 1e-4);
            EXPECT_NEAR(3., buffers.worldPosition[i][2], 1e-5);
            EXPECT_NEAR(1., buffers.worldNormal[i][2], 1e-5);
        }
    }
    // The corner texels carry the card's corners, within half a texel (4 / 16 / 2 units).
    EXPECT_NEAR(-1., buffers.worldPosition[0][0], 0.125 + 1e-4);
    EXPECT_NEAR(0., buffers.worldPosition[0][1], 0.125 + 1e-4);
    EXPECT_NEAR(3., buffers.worldPosition[size * size - 1][0], 0.125 + 1e-4);
    EXPECT_NEAR(4., buffers.worldPosition[size * size - 1][1], 0.125 + 1e-4);
}

TEST(SceneRaster, NormalsFollowTheOrientationThroughAMirror)
{
    PXR_NS::UsdStageRefPtr stage = openStage("def Xform \"mirror\"\n{\n"
                                             "    double3 xformOp:scale = (-1, 1, 1)\n"
                                             "    uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                                             + quad("card", -2., -2., 2., 2., kFlat, kVertexSt) + "}\n" + quad("flipped", -2., -2., 2., 2., kFlat, std::string(kVertexSt) + "    uniform token orientation = \"leftHanded\"\n"));
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeBuffers buffers;
    std::string error;
    // Mirroring the card does not turn its front away from +Z.
    ASSERT_TRUE(SceneRaster::bakeUV(stage, bakeArgs("/mirror/card", 8), &buffers, &error)) << error;
    EXPECT_NEAR(1., buffers.worldNormal[3 + 3 * 8][2], 1e-5);
    // A leftHanded card with the same points faces -Z.
    ASSERT_TRUE(SceneRaster::bakeUV(stage, bakeArgs("/flipped", 8), &buffers, &error)) << error;
    EXPECT_EQ(1, buffers.coverage[3 + 3 * 8]);
    EXPECT_NEAR(-1., buffers.worldNormal[3 + 3 * 8][2], 1e-5);
}

TEST(SceneRaster, IndexedFaceVaryingStBakesAsVertexSt)
{
    // Two quads sharing an edge, so the faceVarying values are indexed through shared entries.
    const std::string topology = "    int[] faceVertexCounts = [4, 4]\n"
                                 "    int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                                 "    point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 1, 0), (1, 1, 0), (2, 1, 0)]\n";
    PXR_NS::UsdStageRefPtr stage = openStage("def Mesh \"vertex\"\n{\n" + topology + "    texCoord2f[] primvars:st = [(0, 0), (0.5, 0), (1, 0), (0, 1), (0.5, 1), (1, 1)] (\n"
                                                                                     "        interpolation = \"vertex\"\n"
                                                                                     "    )\n"
                                                                                     "}\n"
                                                                                     "def Mesh \"faceVarying\"\n{\n"
                                             + topology + "    texCoord2f[] primvars:st = [(0, 0), (0.5, 0), (1, 0), (0, 1), (0.5, 1), (1, 1)] (\n"
                                                          "        interpolation = \"faceVarying\"\n"
                                                          "    )\n"
                                                          "    int[] primvars:st:indices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                                                          "}\n");
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeBuffers vertex;
    SceneRaster::BakeBuffers faceVarying;
    std::string error;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, bakeArgs("/vertex", 32), &vertex, &error)) << error;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, bakeArgs("/faceVarying", 32), &faceVarying, &error)) << error;

    int covered = 0;
    for (std::size_t i = 0; i < vertex.coverage.size(); ++i) {
        ASSERT_EQ(vertex.coverage[i], faceVarying.coverage[i]) << i;
        covered += vertex.coverage[i];
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(vertex.worldPosition[i][c], faceVarying.worldPosition[i][c], 1e-6);
            EXPECT_NEAR(vertex.worldNormal[i][c], faceVarying.worldNormal[i][c], 1e-6);
        }
    }
    EXPECT_EQ(32 * 32, covered);
}

TEST(SceneRaster, AUDIMTileSelectsTheUVsInIt)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -2., -2., 2., 2., kFlat,
                                                  "    texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (\n"
                                                  "        interpolation = \"vertex\"\n"
                                                  "    )\n"));
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeBuffers buffers;
    std::string error;
    SceneRaster::BakeArgs args = bakeArgs("/card", 16);
    ASSERT_TRUE(SceneRaster::bakeUV(stage, args, &buffers, &error)) << error;
    for (std::uint8_t c : buffers.coverage) {
        ASSERT_EQ(0, c);
    }
    args.udimTile = 1002;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, args, &buffers, &error)) << error;
    for (std::uint8_t c : buffers.coverage) {
        ASSERT_EQ(1, c);
    }
    // The tile's bottom-left texel lies at the card's (u, v) = (1, 0) corner.
    EXPECT_NEAR(-2., buffers.worldPosition[0][0], 0.125 + 1e-4);
    EXPECT_NEAR(-2., buffers.worldPosition[0][1], 0.125 + 1e-4);
    args.udimTile = 1000;
    EXPECT_FALSE(SceneRaster::bakeUV(stage, args, &buffers, &error));
}

TEST(SceneRaster, AMissingStFailsNamingThePrim)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -2., -2., 2., 2., kFlat) + "def Xform \"group\"\n{\n}\n");
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeBuffers buffers;
    std::string error;
    EXPECT_FALSE(SceneRaster::bakeUV(stage, bakeArgs("/card", 8), &buffers, &error));
    EXPECT_NE(std::string::npos, error.find("/card")) << error;
    EXPECT_NE(std::string::npos, error.find("st")) << error;

    SceneRaster::BakeArgs args = bakeArgs("/card", 8);
    args.stName = PXR_NS::TfToken("uv");
    EXPECT_FALSE(SceneRaster::bakeUV(stage, args, &buffers, &error));
    EXPECT_NE(std::string::npos, error.find("uv")) << error;

    EXPECT_FALSE(SceneRaster::bakeUV(stage, bakeArgs("/group", 8), &buffers, &error));
    EXPECT_NE(std::string::npos, error.find("/group")) << error;
}

namespace {
// kCamera as an explicit camera: it sees 1 unit of height at distance 1.
SceneRaster::ExplicitCamera
explicitCameraLikeKCamera()
{
    SceneRaster::ExplicitCamera cam;

    cam.cameraToWorld[14] = 10.;
    cam.viewHeight = 1.;
    cam.aspect = 1.;
    cam.nearClip = 1.;
    cam.farClip = 1000.;

    return cam;
}
} // anonymous namespace

TEST(SceneRaster, AnExplicitCameraMatchesTheSameCameraGivenByPath)
{
    const double z[4] = { 0., 0., 3., 3. };
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera) + quad("card", -2., -2., 2., 2., z) + quad("far", -1., -1., 1., 1., kFlat));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraBuffers byPath;
    SceneRaster::CameraBuffers byMatrix;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, cameraArgs(64), &byPath, &error)) << error;
    SceneRaster::CameraArgs args = cameraArgs(64);
    args.cameraPath = PXR_NS::SdfPath("/doesNotExist");
    args.explicitCamera = explicitCameraLikeKCamera();
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &byMatrix, &error)) << error;

    ASSERT_EQ(byPath.primIndex.size(), byMatrix.primIndex.size());
    int drawn = 0;
    for (std::size_t i = 0; i < byPath.primIndex.size(); ++i) {
        ASSERT_EQ(byPath.primIndex[i], byMatrix.primIndex[i]) << i;
        if (byPath.primIndex[i] >= 0) {
            ++drawn;
            EXPECT_NEAR(byPath.depth[i], byMatrix.depth[i], 1e-3) << i;
        }
    }
    EXPECT_GT(drawn, 0);
    EXPECT_TRUE(byMatrix.st.empty());
}

TEST(SceneRaster, TheUVBufferAtAQuadsCornersMatchesItsSt)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -2., -2., 2., 2., kFlat, kVertexSt));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraArgs args = cameraArgs(100);
    args.explicitCamera = explicitCameraLikeKCamera();
    args.stName = PXR_NS::TfToken("st");
    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)10000, buffers.st.size());
    ASSERT_EQ((std::size_t)10000, buffers.udimTile.size());

    // The quad covers pixels 30 to 69, a texel of 0.025 in st.
    const int corners[4][2] = { { 30, 30 }, { 69, 30 }, { 69, 69 }, { 30, 69 } };
    const float expected[4][2] = { { 0.f, 0.f }, { 1.f, 0.f }, { 1.f, 1.f }, { 0.f, 1.f } };
    for (int c = 0; c < 4; ++c) {
        const std::size_t i = corners[c][0] + corners[c][1] * 100;
        EXPECT_NEAR(expected[c][0], buffers.st[i][0], 0.0126) << c;
        EXPECT_NEAR(expected[c][1], buffers.st[i][1], 0.0126) << c;
        EXPECT_EQ(1001, buffers.udimTile[i]) << c;
    }
    EXPECT_EQ(0, buffers.udimTile[0]);
}

TEST(SceneRaster, TheUVBufferNamesTheUDIMTileOfAQuadInTile1002)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -2., -2., 2., 2., kFlat,
                                                  "    texCoord2f[] primvars:st = [(1, 0), (2, 0), (2, 1), (1, 1)] (\n"
                                                  "        interpolation = \"vertex\"\n"
                                                  "    )\n"));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraArgs args = cameraArgs(100);
    args.explicitCamera = explicitCameraLikeKCamera();
    args.stName = PXR_NS::TfToken("st");
    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &buffers, &error)) << error;
    const std::size_t centre = 50 + 50 * 100;
    EXPECT_EQ(1002, buffers.udimTile[centre]);
    EXPECT_NEAR(1.5, buffers.st[centre][0], 0.02);
    EXPECT_NEAR(0.5, buffers.st[centre][1], 0.02);
}

namespace {
const int kCubeFaces[6][4] = {
    { 0, 3, 2, 1 }, // z = 0
    { 4, 5, 6, 7 }, // z = 1
    { 0, 1, 5, 4 }, // y = 0
    { 2, 3, 7, 6 }, // y = 1
    { 0, 4, 7, 3 }, // x = 0
    { 1, 2, 6, 5 }, // x = 1
};
const double kCubePoints[8][3] = {
    { 0, 0, 0 },
    { 1, 0, 0 },
    { 1, 1, 0 },
    { 0, 1, 0 },
    { 0, 0, 1 },
    { 1, 0, 1 },
    { 1, 1, 1 },
    { 0, 1, 1 },
};
// Two islands: the first three faces map to the square at the origin, the last three to the one at (0.6, 0.6).
const float kCubeStValues[8][2] = {
    { 0.f, 0.f },
    { 0.4f, 0.f },
    { 0.4f, 0.4f },
    { 0.f, 0.4f },
    { 0.6f, 0.6f },
    { 1.f, 0.6f },
    { 1.f, 1.f },
    { 0.6f, 1.f },
};

// The unit cube translated by (10, 0, 0), its faces wound outward, with indexed faceVarying st.
std::string
twoIslandCube()
{
    std::string indices;
    std::string stIndices;
    for (int f = 0; f < 6; ++f) {
        for (int k = 0; k < 4; ++k) {
            indices += (indices.empty() ? "" : ", ") + std::to_string(kCubeFaces[f][k]);
            stIndices += (stIndices.empty() ? "" : ", ") + std::to_string(f < 3 ? k : 4 + k);
        }
    }

    return "def Mesh \"cube\"\n{\n"
           "    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
           "    int[] faceVertexIndices = ["
        + indices + "]\n"
                    "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)]\n"
                    "    texCoord2f[] primvars:st = [(0, 0), (0.4, 0), (0.4, 0.4), (0, 0.4), (0.6, 0.6), (1, 0.6), (1, 1), (0.6, 1)] (\n"
                    "        interpolation = \"faceVarying\"\n"
                    "    )\n"
                    "    int[] primvars:st:indices = ["
        + stIndices + "]\n"
                      "    double3 xformOp:translate = (10, 0, 0)\n"
                      "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                      "}\n";
}
} // anonymous namespace

TEST(SceneRaster, AUnitQuadTriangulatesWithItsVertexSt)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -1., -1., 1., 1., kFlat, kVertexSt));
    ASSERT_TRUE(bool(stage));

    SceneRaster::TriangulatedMesh mesh;
    std::string error;
    ASSERT_TRUE(SceneRaster::triangulateMesh(stage, PXR_NS::SdfPath("/card"), PXR_NS::TfToken("st"), PXR_NS::UsdTimeCode::Default(), &mesh, &error)) << error;

    EXPECT_EQ(PXR_NS::SdfPath("/card"), mesh.path);
    const PXR_NS::GfVec3f corners[4] = { PXR_NS::GfVec3f(-1.f, -1.f, 0.f), PXR_NS::GfVec3f(1.f, -1.f, 0.f), PXR_NS::GfVec3f(1.f, 1.f, 0.f), PXR_NS::GfVec3f(-1.f, 1.f, 0.f) };
    const PXR_NS::GfVec2f vertexSt[4] = { PXR_NS::GfVec2f(0.f, 0.f), PXR_NS::GfVec2f(1.f, 0.f), PXR_NS::GfVec2f(1.f, 1.f), PXR_NS::GfVec2f(0.f, 1.f) };
    ASSERT_EQ((std::size_t)4, mesh.worldPoints.size());
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(corners[i], mesh.worldPoints[i]) << i;
    }
    ASSERT_EQ((std::size_t)2, mesh.triangles.size());
    ASSERT_EQ((std::size_t)2, mesh.faceIndices.size());
    ASSERT_EQ((std::size_t)2, mesh.normals.size());
    ASSERT_EQ((std::size_t)6, mesh.st.size());
    ASSERT_EQ((std::size_t)2, mesh.hasSt.size());
    std::set<int> used;
    for (std::size_t t = 0; t < 2; ++t) {
        EXPECT_EQ(0, mesh.faceIndices[t]);
        EXPECT_EQ(1, mesh.hasSt[t]);
        EXPECT_NEAR(1., mesh.normals[t][2], 1e-6);
        for (int k = 0; k < 3; ++k) {
            const int p = mesh.triangles[t][k];
            ASSERT_TRUE((p >= 0) && (p < 4)) << p;
            used.insert(p);
            EXPECT_EQ(vertexSt[p], mesh.st[t * 3 + k]) << t << ", " << k;
        }
    }
    EXPECT_EQ((std::size_t)4, used.size());

    ASSERT_TRUE(SceneRaster::triangulateMesh(stage, PXR_NS::SdfPath("/card"), PXR_NS::TfToken(), PXR_NS::UsdTimeCode::Default(), &mesh, &error)) << error;
    EXPECT_EQ((std::size_t)2, mesh.triangles.size());
    EXPECT_TRUE(mesh.st.empty());
    EXPECT_TRUE(mesh.hasSt.empty());
}

TEST(SceneRaster, ATwoIslandCubeTriangulatesWithItsFaceVaryingSt)
{
    PXR_NS::UsdStageRefPtr stage = openStage(twoIslandCube());
    ASSERT_TRUE(bool(stage));

    std::vector<SceneRaster::TriangulatedMesh> meshes;
    std::string error;
    const std::vector<PXR_NS::SdfPath> paths(1, PXR_NS::SdfPath("/cube"));
    ASSERT_TRUE(SceneRaster::triangulateMeshes(stage, paths, PXR_NS::TfToken("st"), PXR_NS::UsdTimeCode::Default(), &meshes, &error)) << error;
    ASSERT_EQ((std::size_t)1, meshes.size());
    const SceneRaster::TriangulatedMesh& mesh = meshes[0];

    ASSERT_EQ((std::size_t)8, mesh.worldPoints.size());
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(PXR_NS::GfVec3f((float)kCubePoints[i][0] + 10.f, (float)kCubePoints[i][1], (float)kCubePoints[i][2]), mesh.worldPoints[i]) << i;
    }
    ASSERT_EQ((std::size_t)12, mesh.triangles.size());
    ASSERT_EQ((std::size_t)36, mesh.st.size());
    int perFace[6] = { 0, 0, 0, 0, 0, 0 };
    const PXR_NS::GfVec3f centre(10.5f, 0.5f, 0.5f);
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const int f = mesh.faceIndices[t];
        ASSERT_TRUE((f >= 0) && (f < 6)) << f;
        ++perFace[f];
        EXPECT_EQ(1, mesh.hasSt[t]);
        PXR_NS::GfVec3f centroid(0.f);
        for (int k = 0; k < 3; ++k) {
            const int p = mesh.triangles[t][k];
            int position = -1;
            for (int j = 0; j < 4; ++j) {
                if (kCubeFaces[f][j] == p) {
                    position = j;
                }
            }
            ASSERT_NE(-1, position) << "point " << p << " is not on face " << f;
            const int stIndex = f < 3 ? position : 4 + position;
            EXPECT_EQ(PXR_NS::GfVec2f(kCubeStValues[stIndex][0], kCubeStValues[stIndex][1]), mesh.st[t * 3 + k]) << t << ", " << k;
            centroid += mesh.worldPoints[p] / 3.f;
        }
        EXPECT_NEAR(1., mesh.normals[t].GetLength(), 1e-6);
        EXPECT_GT(PXR_NS::GfDot(mesh.normals[t], centroid - centre), 0.f) << "triangle " << t << " faces into the cube";
    }
    for (int f = 0; f < 6; ++f) {
        EXPECT_EQ(2, perFace[f]) << f;
    }
}

TEST(SceneRaster, TriangulatingFailsNamingAMeshWithoutSt)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -1., -1., 1., 1., kFlat, kVertexSt) + quad("bare", -1., -1., 1., 1., kFlat));
    ASSERT_TRUE(bool(stage));

    std::vector<SceneRaster::TriangulatedMesh> meshes;
    std::string error;
    std::vector<PXR_NS::SdfPath> paths;
    paths.push_back(PXR_NS::SdfPath("/card"));
    paths.push_back(PXR_NS::SdfPath("/bare"));
    EXPECT_FALSE(SceneRaster::triangulateMeshes(stage, paths, PXR_NS::TfToken("st"), PXR_NS::UsdTimeCode::Default(), &meshes, &error));
    EXPECT_NE(std::string::npos, error.find("/bare")) << error;
    EXPECT_TRUE(meshes.empty());

    ASSERT_TRUE(SceneRaster::triangulateMeshes(stage, paths, PXR_NS::TfToken(), PXR_NS::UsdTimeCode::Default(), &meshes, &error)) << error;
    EXPECT_EQ((std::size_t)2, meshes.size());
}

TEST(SceneRaster, DrawnMeshesLeaveOutInvisibleMeshes)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", -1., -1., 1., 1., kFlat) + quad("hidden", -1., -1., 1., 1., kFlat, "    token visibility = \"invisible\"\n"));
    ASSERT_TRUE(bool(stage));

    const std::vector<PXR_NS::SdfPath> meshes = SceneRaster::drawnMeshes(stage, std::vector<PXR_NS::SdfPath>(), PXR_NS::UsdTimeCode::Default());
    ASSERT_EQ((std::size_t)1, meshes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/card"), meshes[0]);
}

TEST(SceneRaster, AUVSphereBakesItsInterpolatedNormalsAndAlongUTangents)
{
    PXR_NS::UsdStageRefPtr stage = openStage(uvSphere("ball", 64, 32));
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeArgs args = bakeArgs("/ball", 128);
    args.shadingFrame = true;
    SceneRaster::BakeBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, args, &buffers, &error)) << error;
    const std::size_t count = (std::size_t)128 * 128;
    ASSERT_EQ(count, buffers.worldShadingNormal.size());
    ASSERT_EQ(count, buffers.worldTangent.size());
    ASSERT_EQ(count, buffers.worldDpDu.size());
    ASSERT_EQ(count, buffers.worldDpDv.size());

    int checked = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!buffers.coverage[i]) {
            continue;
        }
        const PXR_NS::GfVec3f p = buffers.worldPosition[i];
        // Near the poles the rows narrow to points and dP/du vanishes.
        if (std::abs(p[2]) > 0.8f) {
            continue;
        }
        const PXR_NS::GfVec3f n = buffers.worldShadingNormal[i];
        const PXR_NS::GfVec3f expected = p.GetNormalized();
        ASSERT_NEAR(expected[0], n[0], 1e-3) << i;
        ASSERT_NEAR(expected[1], n[1], 1e-3) << i;
        ASSERT_NEAR(expected[2], n[2], 1e-3) << i;

        const PXR_NS::GfVec4f t4 = buffers.worldTangent[i];
        const PXR_NS::GfVec3f t(t4[0], t4[1], t4[2]);
        const PXR_NS::GfVec3f alongU = PXR_NS::GfVec3f(-p[1], p[0], 0.f).GetNormalized();
        ASSERT_NEAR(1.f, t.GetLength(), 1e-4) << i;
        ASSERT_GT(PXR_NS::GfDot(t, alongU), 0.995f) << i;
        ASSERT_GT(PXR_NS::GfDot(t, buffers.worldDpDu[i].GetNormalized()), 0.995f) << i;
        // v runs north, as cross(normal, tangent) does.
        ASSERT_EQ(1.f, t4[3]) << i;
        ++checked;
    }
    EXPECT_GT(checked, 1000);
}

TEST(SceneRaster, AQuadWithoutNormalsBakesItsFaceNormalAndAPlusXTangent)
{
    PXR_NS::UsdStageRefPtr stage = openStage(quad("card", 0., 0., 2., 2., kFlat, kVertexSt));
    ASSERT_TRUE(bool(stage));

    SceneRaster::BakeArgs args = bakeArgs("/card", 16);
    args.shadingFrame = true;
    SceneRaster::BakeBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, args, &buffers, &error)) << error;

    int covered = 0;
    for (std::size_t i = 0; i < buffers.coverage.size(); ++i) {
        if (!buffers.coverage[i]) {
            EXPECT_EQ(PXR_NS::GfVec4f(0.f), buffers.worldTangent[i]);
            continue;
        }
        ++covered;
        EXPECT_NEAR(0.f, (buffers.worldShadingNormal[i] - PXR_NS::GfVec3f(0.f, 0.f, 1.f)).GetLength(), 1e-5) << i;
        EXPECT_NEAR(0.f, (buffers.worldTangent[i] - PXR_NS::GfVec4f(1.f, 0.f, 0.f, 1.f)).GetLength(), 1e-5) << i;
        EXPECT_NEAR(0.f, (buffers.worldDpDu[i] - PXR_NS::GfVec3f(2.f, 0.f, 0.f)).GetLength(), 1e-5) << i;
        EXPECT_NEAR(0.f, (buffers.worldDpDv[i] - PXR_NS::GfVec3f(0.f, 2.f, 0.f)).GetLength(), 1e-5) << i;
    }
    EXPECT_EQ(16 * 16, covered);

    args.shadingFrame = false;
    ASSERT_TRUE(SceneRaster::bakeUV(stage, args, &buffers, &error)) << error;
    EXPECT_TRUE(buffers.worldShadingNormal.empty());
    EXPECT_TRUE(buffers.worldTangent.empty());
    EXPECT_TRUE(buffers.worldDpDu.empty());
    EXPECT_TRUE(buffers.worldDpDv.empty());
}

namespace {
template <typename T>
bool
sameBits(const std::vector<T>& a,
         const std::vector<T>& b)
{
    return (a.size() == b.size()) && (a.empty() || (std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0));
}

void
expectSameCameraBuffers(const SceneRaster::CameraBuffers& stage,
                        const SceneRaster::CameraBuffers& meshes)
{
    EXPECT_EQ(stage.width, meshes.width);
    EXPECT_EQ(stage.height, meshes.height);
    EXPECT_TRUE(sameBits(stage.depth, meshes.depth));
    EXPECT_TRUE(sameBits(stage.primIndex, meshes.primIndex));
    EXPECT_TRUE(sameBits(stage.worldPosition, meshes.worldPosition));
    EXPECT_TRUE(sameBits(stage.st, meshes.st));
    EXPECT_TRUE(sameBits(stage.udimTile, meshes.udimTile));
    EXPECT_TRUE(stage.meshPaths == meshes.meshPaths);
}

void
expectSameBakeBuffers(const SceneRaster::BakeBuffers& stage,
                      const SceneRaster::BakeBuffers& mesh)
{
    EXPECT_EQ(stage.width, mesh.width);
    EXPECT_EQ(stage.height, mesh.height);
    EXPECT_TRUE(sameBits(stage.coverage, mesh.coverage));
    EXPECT_TRUE(sameBits(stage.worldPosition, mesh.worldPosition));
    EXPECT_TRUE(sameBits(stage.worldNormal, mesh.worldNormal));
}

int
countDrawn(const SceneRaster::CameraBuffers& buffers)
{
    int drawn = 0;

    for (std::int32_t index : buffers.primIndex) {
        drawn += (index >= 0) ? 1 : 0;
    }

    return drawn;
}

// The overloads' results on stage, with the camera args draws through, against the stage versions';
// uvMesh is laid out in tile and its band of rows from firstRow compared.
void
expectMeshOverloadsMatchStage(const PXR_NS::UsdStageRefPtr& stage,
                              const SceneRaster::CameraArgs& args,
                              const PXR_NS::SdfPath& uvMesh,
                              int tile,
                              int firstRow,
                              int rowCount)
{
    std::string error;
    SceneRaster::CameraBuffers fromStage;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &fromStage, &error)) << error;
    EXPECT_GT(countDrawn(fromStage), 0);

    std::vector<SceneRaster::TriangulatedMesh> meshes;
    SceneRaster::readDrawnMeshes(stage, args.prims, args.stName, args.time, &meshes);
    SceneRaster::CameraArgs meshArgs = args;
    PXR_NS::GfFrustum frustum;
    ASSERT_TRUE(SceneRaster::cameraFrustum(stage, args, &frustum, &error)) << error;
    meshArgs.frustum = frustum;
    meshArgs.cameraPath = PXR_NS::SdfPath();
    meshArgs.explicitCamera.reset();
    SceneRaster::CameraBuffers fromMeshes;
    ASSERT_TRUE(SceneRaster::renderCamera(meshes, meshArgs, &fromMeshes, &error)) << error;
    expectSameCameraBuffers(fromStage, fromMeshes);

    SceneRaster::BakeArgs bake = bakeArgs(uvMesh.GetString(), 64);
    bake.udimTile = tile;
    SceneRaster::UVLayout stageLayout;
    ASSERT_TRUE(stageLayout.prepare(stage, bake, &error)) << error;
    SceneRaster::TriangulatedMesh mesh;
    ASSERT_TRUE(SceneRaster::triangulateMesh(stage, uvMesh, bake.stName, bake.time, &mesh, &error)) << error;
    SceneRaster::UVLayout meshLayout;
    ASSERT_TRUE(meshLayout.prepare(mesh, bake, &error)) << error;
    SceneRaster::BakeBuffers stageBand;
    SceneRaster::BakeBuffers meshBand;
    ASSERT_TRUE(stageLayout.bakeRows(firstRow, rowCount, &stageBand, &error)) << error;
    ASSERT_TRUE(meshLayout.bakeRows(firstRow, rowCount, &meshBand, &error)) << error;
    expectSameBakeBuffers(stageBand, meshBand);
    int covered = 0;
    for (std::uint8_t c : meshBand.coverage) {
        covered += c;
    }
    EXPECT_GT(covered, 0);

    std::set<int> stageTiles;
    std::set<int> meshTiles;
    ASSERT_TRUE(SceneRaster::udimTiles(stage, uvMesh, bake.stName, bake.time, &stageTiles, &error)) << error;
    SceneRaster::udimTiles(mesh, &meshTiles);
    EXPECT_FALSE(meshTiles.empty());
    EXPECT_TRUE(stageTiles == meshTiles);
}
} // anonymous namespace

TEST(SceneRasterTest, MeshOverloadMatchesStageOnTheTexturePaintQuad)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad.usda");
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraArgs args = cameraArgs(96);
    args.explicitCamera = explicitCameraLikeKCamera();
    args.stName = PXR_NS::TfToken("st");
    expectMeshOverloadsMatchStage(stage, args, PXR_NS::SdfPath("/World/Quad"), 1001, 16, 24);
}

TEST(SceneRasterTest, MeshOverloadMatchesStageOnTwoOverlappingMeshes)
{
    // The near card has no st and hides part of the far one, whose st spans tiles 1001 and 1002.
    const double nearZ[4] = { 2., 2., 2., 2. };
    PXR_NS::UsdStageRefPtr stage = openStage(std::string(kCamera)
                                             + quad("far", -3., -3., 3., 3., kFlat,
                                                    "    texCoord2f[] primvars:st = [(0.25, 0), (1.75, 0), (1.75, 1), (0.25, 1)] (\n"
                                                    "        interpolation = \"vertex\"\n"
                                                    "    )\n")
                                             + quad("near", -1., -2., 2., 1., nearZ));
    ASSERT_TRUE(bool(stage));

    SceneRaster::CameraArgs args = cameraArgs(80);
    args.stName = PXR_NS::TfToken("primvars:st");
    expectMeshOverloadsMatchStage(stage, args, PXR_NS::SdfPath("/far"), 1002, 0, 64);

    SceneRaster::CameraBuffers buffers;
    std::string error;
    ASSERT_TRUE(SceneRaster::renderCamera(stage, args, &buffers, &error)) << error;
    ASSERT_EQ((std::size_t)2, buffers.meshPaths.size());

    std::vector<SceneRaster::TriangulatedMesh> meshes;
    SceneRaster::readDrawnMeshes(stage, std::vector<PXR_NS::SdfPath>(), args.stName, args.time, &meshes);
    ASSERT_EQ((std::size_t)2, meshes.size());
    EXPECT_FALSE(meshes[0].hasSt.empty());
    EXPECT_TRUE(meshes[1].st.empty());
    EXPECT_TRUE(meshes[1].hasSt.empty());
}

TEST(SceneRasterTest, MeshOverloadNeedsACameraOrAFrustum)
{
    std::vector<SceneRaster::TriangulatedMesh> meshes;
    SceneRaster::CameraBuffers buffers;
    std::string error;
    EXPECT_FALSE(SceneRaster::renderCamera(meshes, cameraArgs(16), &buffers, &error));
    EXPECT_FALSE(error.empty());

    SceneRaster::TriangulatedMesh mesh;
    SceneRaster::UVLayout layout;
    SceneRaster::BakeArgs bake = bakeArgs("/card", 16);
    bake.shadingFrame = true;
    EXPECT_FALSE(layout.prepare(mesh, bake, &error));
    EXPECT_FALSE(error.empty());
}
