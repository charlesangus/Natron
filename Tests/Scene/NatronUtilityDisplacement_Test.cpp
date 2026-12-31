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

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hio/types.h>
#include <pxr/imaging/pxOsd/meshTopology.h>
#include <pxr/imaging/pxOsd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityDisplacement.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
struct Grid {
    VtVec3fArray points;
    VtVec3fArray normals;
    VtVec3iArray triangles;
    VtVec2fArray st;
};

// The unit square in z = 0 cut into segments by segments cells of two triangles each, wound so that their face
// normals point up the normals, +z, unless reversed; st is the point's x and y.
Grid
makeGrid(int segments,
         bool reversed = false)
{
    Grid grid;
    const int row = segments + 1;

    for (int j = 0; j <= segments; ++j) {
        for (int i = 0; i <= segments; ++i) {
            const float x = static_cast<float>(i) / segments;
            const float y = static_cast<float>(j) / segments;

            grid.points.push_back(GfVec3f(x, y, 0.f));
            grid.normals.push_back(GfVec3f(0.f, 0.f, 1.f));
            grid.st.push_back(GfVec2f(x, y));
        }
    }
    for (int j = 0; j < segments; ++j) {
        for (int i = 0; i < segments; ++i) {
            const int a = j * row + i;
            const int b = a + 1;
            const int c = a + row + 1;
            const int d = a + row;

            grid.triangles.push_back(reversed ? GfVec3i(a, c, b) : GfVec3i(a, b, c));
            grid.triangles.push_back(reversed ? GfVec3i(a, d, c) : GfVec3i(a, c, d));
        }
    }

    return grid;
}

// A width by height float image whose texel at (x, y) is value(x, y), through the converter the loader uses, rows
// from the bottom.
UtilityTextureImage
makeImage(int width,
          int height,
          const std::function<GfVec4f(int, int)>& value)
{
    std::vector<GfVec4f> pixels;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            pixels.push_back(value(x, y));
        }
    }

    UtilityTextureImage image;

    image.width = width;
    image.height = height;
    image.levels = utilityMipLevels(width, height);
    EXPECT_TRUE(utilityConvertTexels(reinterpret_cast<const unsigned char*>(pixels.data()), pixels.size(), HioTypeFloat, 4, false, &image));

    return image;
}

UtilityTextureAsset
singleTileAsset(const UtilityTextureImage& image)
{
    UtilityTextureAsset asset;

    asset.tiles.push_back(std::make_shared<const UtilityTextureImage>(image));

    return asset;
}

UtilityTextureRef
wrappedRef(UtilityTextureRef::Wrap wrap)
{
    UtilityTextureRef ref;

    ref.asset = "displacement.exr";
    ref.wrapS = wrap;
    ref.wrapT = wrap;
    ref.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    return ref;
}

UtilityDisplacementSource
constantSource(float constant)
{
    UtilityDisplacementSource source;

    source.constant = constant;

    return source;
}

UtilityDisplacementSt
vertexSt(const VtVec2fArray& values)
{
    UtilityDisplacementSt st;

    st.values = values;
    st.binding = UtilityScene::eColorBindingVertex;

    return st;
}

void
expectVec(const GfVec3f& expected,
          const GfVec3f& actual,
          float tolerance,
          std::size_t index)
{
    EXPECT_NEAR(expected[0], actual[0], tolerance) << "point " << index;
    EXPECT_NEAR(expected[1], actual[1], tolerance) << "point " << index;
    EXPECT_NEAR(expected[2], actual[2], tolerance) << "point " << index;
}
} // anon namespace

TEST(NatronUtilityDisplacement, AConstantMovesAPlaneAlongItsNormal)
{
    const Grid grid = makeGrid(4);
    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, nullptr, grid.triangles, UtilityDisplacementSt(), constantSource(0.25f), UtilityDisplacementStopCheck(), &displaced));
    ASSERT_EQ(grid.points.size(), displaced.points.size());
    ASSERT_EQ(grid.points.size(), displaced.normals.size());
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        expectVec(grid.points[p] + GfVec3f(0.f, 0.f, 0.25f), displaced.points[p], 1e-6f, p);
        expectVec(GfVec3f(0.f, 0.f, 1.f), displaced.normals[p], 1e-6f, p);
    }
    EXPECT_TRUE(displaced.motion == nullptr);
    EXPECT_FLOAT_EQ(0.25f, displaced.bound);
    EXPECT_FLOAT_EQ(0.3f, utilityDisplacementBound(constantSource(-0.3f)));
}

TEST(NatronUtilityDisplacement, AReversedWindingKeepsTheNormalsSide)
{
    const Grid grid = makeGrid(4, true);
    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, nullptr, grid.triangles, UtilityDisplacementSt(), constantSource(0.25f), UtilityDisplacementStopCheck(), &displaced));
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        expectVec(GfVec3f(0.f, 0.f, 1.f), displaced.normals[p], 1e-6f, p);
    }
}

TEST(NatronUtilityDisplacement, ASineHeightTextureMatchesAnalyticHeightsAndNormals)
{
    const int segments = 128;
    const int texels = 128;
    const float amplitude = 0.05f;
    const double twoPi = 2. * M_PI;
    const Grid grid = makeGrid(segments);
    const UtilityTextureAsset asset = singleTileAsset(makeImage(texels, texels, [&](int x, int) {
        const float v = static_cast<float>(std::sin(twoPi * (x + 0.5) / texels));

        return GfVec4f(v, v, v, 1.f);
    }));
    UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapRepeat);

    ref.scale = GfVec4f(amplitude);

    UtilityDisplacementSource source;

    source.texture = &ref;
    source.asset = &asset;

    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, nullptr, grid.triangles, vertexSt(grid.st), source, UtilityDisplacementStopCheck(), &displaced));
    ASSERT_EQ(grid.points.size(), displaced.points.size());
    EXPECT_NEAR(amplitude, displaced.bound, 1e-4f);
    for (int j = 0; j <= segments; ++j) {
        for (int i = 0; i <= segments; ++i) {
            const std::size_t p = static_cast<std::size_t>(j) * (segments + 1) + i;
            const double x = static_cast<double>(i) / segments;
            const float height = static_cast<float>(amplitude * std::sin(twoPi * x));

            expectVec(GfVec3f(grid.points[p][0], grid.points[p][1], height), displaced.points[p], 1e-3f, p);
            if (i == 0 || j == 0 || i == segments || j == segments) {
                continue;
            }

            GfVec3f normal(static_cast<float>(-amplitude * twoPi * std::cos(twoPi * x)), 0.f, 1.f);

            normal.Normalize();
            expectVec(normal, displaced.normals[p], 6e-3f, p);
        }
    }
}

TEST(NatronUtilityDisplacement, ASeamPointAveragesItsCornersReadsAndMovesOnce)
{
    // A height equal to u away from the borders, at every level a lookup this wide reads.
    const UtilityTextureAsset asset = singleTileAsset(makeImage(16, 16, [](int x, int) {
        const float v = (x + 0.5f) / 16.f;

        return GfVec4f(v, v, v, 1.f);
    }));
    const UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapClamp);
    UtilityDisplacementSource source;

    source.texture = &ref;
    source.asset = &asset;

    VtVec3fArray points;
    VtVec3fArray normals;
    VtVec3iArray triangles;

    points.push_back(GfVec3f(0.f, 0.f, 0.f));
    points.push_back(GfVec3f(1.f, 0.f, 0.f));
    points.push_back(GfVec3f(1.f, 1.f, 0.f));
    points.push_back(GfVec3f(0.f, 1.f, 0.f));
    for (int p = 0; p < 4; ++p) {
        normals.push_back(GfVec3f(0.f, 0.f, 1.f));
    }
    triangles.push_back(GfVec3i(0, 1, 2));
    triangles.push_back(GfVec3i(0, 2, 3));

    // Points 0 and 2 lie on the seam, read near u = 0.25 by the first triangle and near u = 0.75 by the second.
    UtilityDisplacementSt st;

    st.binding = UtilityScene::eColorBindingCorner;
    st.values.push_back(GfVec2f(0.2f, 0.2f));
    st.values.push_back(GfVec2f(0.3f, 0.2f));
    st.values.push_back(GfVec2f(0.3f, 0.3f));
    st.values.push_back(GfVec2f(0.7f, 0.2f));
    st.values.push_back(GfVec2f(0.8f, 0.3f));
    st.values.push_back(GfVec2f(0.7f, 0.3f));

    VtFloatArray amounts;

    ASSERT_TRUE(utilityDisplacementAmounts(points.size(), triangles, st, source, UtilityDisplacementStopCheck(), &amounts));
    ASSERT_EQ(4u, amounts.size());
    EXPECT_NEAR(0.45f, amounts[0], 1e-4f);
    EXPECT_NEAR(0.3f, amounts[1], 1e-4f);
    EXPECT_NEAR(0.55f, amounts[2], 1e-4f);
    EXPECT_NEAR(0.7f, amounts[3], 1e-4f);

    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(points, normals, nullptr, triangles, st, source, UtilityDisplacementStopCheck(), &displaced));
    ASSERT_EQ(4u, displaced.points.size());
    expectVec(GfVec3f(0.f, 0.f, 0.45f), displaced.points[0], 1e-4f, 0);
    expectVec(GfVec3f(1.f, 1.f, 0.55f), displaced.points[2], 1e-4f, 2);
    // Both triangles still index the one moved seam point, so their shared edge stays closed.
    EXPECT_EQ(triangles[0][0], triangles[1][0]);
    EXPECT_EQ(triangles[0][2], triangles[1][1]);
}

TEST(NatronUtilityDisplacement, ANonFiniteReadDisplacesByZero)
{
    const Grid grid = makeGrid(2);
    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, nullptr, grid.triangles, UtilityDisplacementSt(), constantSource(std::numeric_limits<float>::quiet_NaN()), UtilityDisplacementStopCheck(), &displaced));
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        expectVec(grid.points[p], displaced.points[p], 0.f, p);
        expectVec(GfVec3f(0.f, 0.f, 1.f), displaced.normals[p], 1e-6f, p);
    }
    EXPECT_EQ(0.f, displaced.bound);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const UtilityTextureAsset asset = singleTileAsset(makeImage(2, 2, [nan](int, int) { return GfVec4f(nan, nan, nan, 1.f); }));
    const UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapClamp);
    UtilityDisplacementSource source;

    source.texture = &ref;
    source.asset = &asset;

    VtFloatArray amounts;

    ASSERT_TRUE(utilityDisplacementAmounts(grid.points.size(), grid.triangles, vertexSt(grid.st), source, UtilityDisplacementStopCheck(), &amounts));
    ASSERT_EQ(grid.points.size(), amounts.size());
    for (std::size_t p = 0; p < amounts.size(); ++p) {
        EXPECT_EQ(0.f, amounts[p]) << "point " << p;
    }
}

TEST(NatronUtilityDisplacement, MissingStReadsTheFallback)
{
    const Grid grid = makeGrid(2);
    UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapClamp);

    ref.fallback = GfVec4f(0.125f, 0.f, 0.f, 1.f);

    UtilityDisplacementSource source;

    source.texture = &ref;

    VtFloatArray amounts;

    ASSERT_TRUE(utilityDisplacementAmounts(grid.points.size(), grid.triangles, UtilityDisplacementSt(), source, UtilityDisplacementStopCheck(), &amounts));
    ASSERT_EQ(grid.points.size(), amounts.size());
    for (std::size_t p = 0; p < amounts.size(); ++p) {
        EXPECT_FLOAT_EQ(0.125f, amounts[p]) << "point " << p;
    }
}

TEST(NatronUtilityDisplacement, TheSourceAndBoundComeFromTheMaterial)
{
    const UtilityTextureAsset asset = singleTileAsset(makeImage(16, 1, [](int x, int) {
        const float v = (x + 0.5f) / 16.f;

        return GfVec4f(v, v, v, 1.f);
    }));
    UtilityMaterialDesc material;
    UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapClamp);

    ref.scale = GfVec4f(2.f);
    ref.bias = GfVec4f(-1.f);
    material.displacement = 0.5f;
    material.textureRefs.push_back(ref);

    const UtilityDisplacementSource constant = UtilityDisplacementSource::fromMaterial(material, &asset);

    EXPECT_EQ(nullptr, constant.texture);
    EXPECT_FLOAT_EQ(0.5f, constant.constant);

    material.displacementTexture = 0;

    const UtilityDisplacementSource textured = UtilityDisplacementSource::fromMaterial(material, &asset);

    ASSERT_EQ(&material.textureRefs[0], textured.texture);
    EXPECT_EQ(&asset, textured.asset);
    EXPECT_NEAR(0.9375f, utilityDisplacementBound(textured), 1e-6f);
}

TEST(NatronUtilityDisplacement, AStopEndsWithinABatchAndLeavesTheOutputs)
{
    const Grid grid = makeGrid(200);
    int polls = 0;
    const UtilityDisplacementStopCheck stop = [&polls]() {
        ++polls;

        return true;
    };

    ASSERT_GT(grid.triangles.size(), kUtilityDisplacementBatch);

    UtilityDisplaced displaced;

    displaced.points.push_back(GfVec3f(7.f));
    displaced.bound = 7.f;
    EXPECT_FALSE(utilityDisplace(grid.points, grid.normals, nullptr, grid.triangles, UtilityDisplacementSt(), constantSource(0.25f), stop, &displaced));
    EXPECT_EQ(1, polls);
    ASSERT_EQ(1u, displaced.points.size());
    EXPECT_EQ(GfVec3f(7.f), displaced.points[0]);
    EXPECT_TRUE(displaced.normals.empty());
    EXPECT_EQ(7.f, displaced.bound);

    const UtilityTextureAsset asset = singleTileAsset(makeImage(4, 4, [](int, int) { return GfVec4f(1.f); }));
    const UtilityTextureRef ref = wrappedRef(UtilityTextureRef::eWrapClamp);
    UtilityDisplacementSource source;

    source.texture = &ref;
    source.asset = &asset;

    VtFloatArray amounts(1, 7.f);

    polls = 0;
    EXPECT_FALSE(utilityDisplacementAmounts(grid.points.size(), grid.triangles, vertexSt(grid.st), source, stop, &amounts));
    EXPECT_EQ(1, polls);
    ASSERT_EQ(1u, amounts.size());
    EXPECT_EQ(7.f, amounts[0]);

    VtVec3fArray points(1, GfVec3f(7.f));
    VtVec3fArray normals;
    const VtFloatArray quarter(grid.points.size(), 0.25f);

    polls = 0;
    EXPECT_FALSE(utilityDisplacePoints(grid.points, grid.normals, grid.triangles, quarter, stop, &points, &normals));
    EXPECT_EQ(1, polls);
    ASSERT_EQ(1u, points.size());
    EXPECT_TRUE(normals.empty());

    const Grid small = makeGrid(4);

    polls = 0;
    EXPECT_TRUE(utilityDisplace(small.points, small.normals, nullptr, small.triangles, UtilityDisplacementSt(), constantSource(0.25f), stop, &displaced));
    EXPECT_EQ(0, polls);
    EXPECT_EQ(small.points.size(), displaced.points.size());
}

TEST(NatronUtilityDisplacement, EachMotionStepMovesAlongItsOwnNormals)
{
    const Grid grid = makeGrid(4);
    const std::shared_ptr<UtilityScene::PointMotion> motion = std::make_shared<UtilityScene::PointMotion>();
    VtVec3fArray turnedPoints;
    VtVec3fArray turnedNormals;

    // A quarter turn about x, which takes +z to -y.
    for (const GfVec3f& p : grid.points) {
        turnedPoints.push_back(GfVec3f(p[0], -p[2], p[1]));
        turnedNormals.push_back(GfVec3f(0.f, -1.f, 0.f));
    }
    motion->times = { -0.25, 0.25 };
    motion->points = { grid.points, turnedPoints };
    motion->normals = { grid.normals, turnedNormals };
    motion->radii.push_back(VtFloatArray(1, 3.f));

    UtilityDisplaced displaced;

    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, motion, grid.triangles, UtilityDisplacementSt(), constantSource(0.5f), UtilityDisplacementStopCheck(), &displaced));
    ASSERT_TRUE(displaced.motion != nullptr);
    EXPECT_EQ(motion->times, displaced.motion->times);
    ASSERT_EQ(1u, displaced.motion->radii.size());
    EXPECT_TRUE(motion->radii[0] == displaced.motion->radii[0]);
    ASSERT_EQ(2u, displaced.motion->points.size());
    ASSERT_EQ(2u, displaced.motion->normals.size());
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        expectVec(grid.points[p] + GfVec3f(0.f, 0.f, 0.5f), displaced.motion->points[0][p], 1e-6f, p);
        expectVec(GfVec3f(0.f, 0.f, 1.f), displaced.motion->normals[0][p], 1e-6f, p);
        expectVec(turnedPoints[p] + GfVec3f(0.f, -0.5f, 0.f), displaced.motion->points[1][p], 1e-6f, p);
        expectVec(GfVec3f(0.f, -1.f, 0.f), displaced.motion->normals[1][p], 1e-6f, p);
    }

    // Steps without normals of their own move along those of their unmoved surface.
    const std::shared_ptr<UtilityScene::PointMotion> bare = std::make_shared<UtilityScene::PointMotion>();

    bare->times = motion->times;
    bare->points = motion->points;
    ASSERT_TRUE(utilityDisplace(grid.points, grid.normals, bare, grid.triangles, UtilityDisplacementSt(), constantSource(0.5f), UtilityDisplacementStopCheck(), &displaced));
    ASSERT_TRUE(displaced.motion != nullptr);
    ASSERT_EQ(2u, displaced.motion->points.size());
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        expectVec(turnedPoints[p] + GfVec3f(0.f, -0.5f, 0.f), displaced.motion->points[1][p], 1e-6f, p);
        expectVec(GfVec3f(0.f, -1.f, 0.f), displaced.motion->normals[1][p], 1e-6f, p);
    }
}

namespace {
const char* const kGridPath = "/Grid";
const char* const kSurfacePath = "/Mat/Surface";
const int kRenderSize = 16;

// A Catmull-Clark grid of n by n quads, 20 units wide in z = 0 and wound to face the camera on +z, bound to a
// UsdPreviewSurface displacing it by displacement through the material's displacement terminal.
std::string
displacedGrid(int n,
              float displacement)
{
    std::ostringstream usda;

    usda << "#usda 1.0\n"
            "def Material \"Mat\" {\n"
            "    token outputs:surface.connect = </Mat/Surface.outputs:surface>\n"
            "    token outputs:displacement.connect = </Mat/Surface.outputs:displacement>\n"
            "    def Shader \"Surface\" {\n"
            "        uniform token info:id = \"UsdPreviewSurface\"\n"
            "        color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
            "        float inputs:displacement = "
         << displacement << "\n"
                            "        token outputs:surface\n"
                            "        token outputs:displacement\n"
                            "    }\n"
                            "}\n"
                            "def Mesh \"Grid\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                            "    int[] faceVertexCounts = [";
    for (int f = 0; f < n * n; ++f) {
        usda << (f ? ", " : "") << 4;
    }
    usda << "]\n    int[] faceVertexIndices = [";
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int corner = y * (n + 1) + x;

            usda << ((x || y) ? ", " : "") << corner << ", " << corner + 1 << ", " << corner + n + 2 << ", " << corner + n + 1;
        }
    }
    usda << "]\n    point3f[] points = [";
    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            usda << ((x || y) ? ", " : "") << "(" << -10. + 20. * x / n << ", " << -10. + 20. * y / n << ", 0)";
        }
    }
    usda << "]\n"
            "    uniform token subdivisionScheme = \"catmullClark\"\n"
            "    rel material:binding = </Mat>\n"
            "}\n";

    return usda.str();
}

// The stage through the engine the node drives the delegate with, on the CPU device.
class DisplacementRender {
public:
    explicit DisplacementRender(const std::string& usda)
    {
        RenderDelegates::list();
        _layer = SdfLayer::CreateAnonymous(".usda");
        EXPECT_TRUE(_layer->ImportFromString(usda));
        stage = UsdStage::Open(_layer);

        UsdImagingGLEngine::Parameters parameters;

        parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
        parameters.gpuEnabled = false;
        {
            const EngineLifecycle::Section section;

            _engine.reset(new UsdImagingGLEngine(parameters));
        }
        _delegate = UtilityRenderDelegate::lastLive();
        EXPECT_TRUE(_delegate != nullptr);
        _engine->SetEnablePresentation(false);
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color }));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(kUtilityDeviceCpu)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
    }

    // Every cage edge diced into 2^level segments, measured in the mesh's own units.
    void setLevel(int level)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(true));
        _engine->SetRendererSetting(TfToken(kUtilitySettingAdaptiveSpace), VtValue(TfToken(kUtilityAdaptiveSpaceObject)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDicingRate), VtValue(1e-4f));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxSubdivisionLevel), VtValue(level));
    }

    void setSubdivisionSurfaces(bool on)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(on));
    }

    void setDisplacement(float displacement)
    {
        ASSERT_TRUE(stage->GetPrimAtPath(SdfPath(kSurfacePath)).GetAttribute(TfToken("inputs:displacement")).Set(displacement));
    }

    void setDiffuseColor(const GfVec3f& color)
    {
        ASSERT_TRUE(stage->GetPrimAtPath(SdfPath(kSurfacePath)).GetAttribute(TfToken("inputs:diffuseColor")).Set(color));
    }

    void render()
    {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

        renderOnce();
        while (!_engine->IsConverged() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            renderOnce();
        }
        EXPECT_TRUE(_engine->IsConverged());
    }

    void renderOnce()
    {
        GfFrustum camera;

        camera.SetPerspective(45., 1., 0.1, 1000.);
        camera.SetPosition(GfVec3d(0., 0., 30.));
        _engine->SetRenderBufferSize(GfVec2i(kRenderSize, kRenderSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kRenderSize, kRenderSize)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        _engine->Render(stage->GetPseudoRoot(), params);
    }

    bool stop()
    {
        return _engine->StopRenderer();
    }

    void restart()
    {
        EXPECT_TRUE(_engine->RestartRenderer());
    }

    std::size_t stat(const char* key) const
    {
        return VtDictionaryGet<std::size_t>(_engine->GetRenderStats(), key, VtDefault = std::size_t(0));
    }

    // The grid as the scene holds it; empty when the scene has no geometry at its path.
    UtilityScene::Geometry grid() const
    {
        UtilityScene* const scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        EXPECT_TRUE(scene != nullptr);
        if (scene) {
            for (const auto& entry : scene->snapshot().geometries) {
                if (entry.second.path == SdfPath(kGridPath)) {
                    return entry.second;
                }
            }
        }
        ADD_FAILURE() << "no geometry at " << kGridPath;

        return UtilityScene::Geometry();
    }

    UsdStageRefPtr stage;

private:
    SdfLayerRefPtr _layer;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
};

// Every point of the grid at height z, a cage z = 0 displaced by z along its +z normals.
void
expectGridAt(const UtilityScene::Geometry& grid,
             float z,
             bool checkNormals)
{
    ASSERT_FALSE(grid.points.empty());
    for (std::size_t p = 0; p < grid.points.size(); ++p) {
        ASSERT_NEAR(z, grid.points[p][2], 1e-4f) << "point " << p;
    }
    if (checkNormals) {
        ASSERT_EQ(grid.points.size(), grid.normals.size());
        for (std::size_t p = 0; p < grid.normals.size(); ++p) {
            expectVec(GfVec3f(0.f, 0.f, 1.f), grid.normals[p], 1e-4f, p);
        }
    }
}
} // anon namespace

TEST(NatronUtilityDisplacementRender, AConstantMovesADicedPlaneAlongItsNormal)
{
    DisplacementRender render(displacedGrid(4, 0.25f));

    render.setLevel(2);
    render.render();

    const UtilityScene::Geometry grid = render.grid();

    EXPECT_GT(grid.points.size(), std::size_t(5 * 5));
    expectGridAt(grid, 0.25f, true);
}

TEST(NatronUtilityDisplacementRender, AMeshNotDicedIsNotDisplaced)
{
    DisplacementRender render(displacedGrid(4, 0.25f));

    render.setSubdivisionSurfaces(false);
    render.render();

    const UtilityScene::Geometry grid = render.grid();

    EXPECT_EQ(std::size_t(5 * 5), grid.points.size());
    expectGridAt(grid, 0.f, false);
}

TEST(NatronUtilityDisplacementRender, ADisplacementEditDisplacesAgainWithoutDicingAgain)
{
    DisplacementRender render(displacedGrid(4, 0.25f));

    render.setLevel(2);
    render.render();
    expectGridAt(render.grid(), 0.25f, false);

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t topologyBuilds = render.stat(kUtilityStatTopologyBuilds);

    render.setDisplacement(-0.5f);
    render.render();

    const UtilitySubdivSurfaces::Stats after = UtilitySubdivSurfaces::stats();

    EXPECT_EQ(before.tessellations, after.tessellations);
    EXPECT_EQ(before.tessellationsStarted, after.tessellationsStarted);
    EXPECT_GT(after.evaluations, before.evaluations);
    EXPECT_EQ(topologyBuilds, render.stat(kUtilityStatTopologyBuilds));
    expectGridAt(render.grid(), -0.5f, true);

    render.setDisplacement(0.f);
    render.render();
    expectGridAt(render.grid(), 0.f, true);
    EXPECT_EQ(after.tessellations, UtilitySubdivSurfaces::stats().tessellations);
}

TEST(NatronUtilityDisplacementRender, ADiffuseOnlyEditDoesNotDisplaceAgain)
{
    DisplacementRender render(displacedGrid(4, 0.25f));

    render.setLevel(2);
    render.render();

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t pointUpdates = render.stat(kUtilityStatPointUpdates);
    const std::size_t topologyBuilds = render.stat(kUtilityStatTopologyBuilds);

    render.setDiffuseColor(GfVec3f(0.9f, 0.1f, 0.1f));
    render.render();

    const UtilitySubdivSurfaces::Stats after = UtilitySubdivSurfaces::stats();

    EXPECT_EQ(before.evaluations, after.evaluations);
    EXPECT_EQ(before.tessellationsStarted, after.tessellationsStarted);
    EXPECT_EQ(pointUpdates, render.stat(kUtilityStatPointUpdates));
    EXPECT_EQ(topologyBuilds, render.stat(kUtilityStatTopologyBuilds));
    expectGridAt(render.grid(), 0.25f, true);
}

namespace {
const int kStopGrid = 96;
const int kStopLevel = 4;

// How long evaluating the stop grid's limit surface takes here, which the render's own evaluation of it then
// takes too: one evaluation of the diced grid, timed.
std::chrono::microseconds
stopGridEvaluationTime()
{
    const int n = kStopGrid;
    VtIntArray counts(n * n, 4);
    VtIntArray indices;
    VtVec3fArray points;

    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int corner = y * (n + 1) + x;

            indices.push_back(corner);
            indices.push_back(corner + 1);
            indices.push_back(corner + n + 2);
            indices.push_back(corner + n + 1);
        }
    }
    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            points.push_back(GfVec3f(-10.f + 20.f * x / n, -10.f + 20.f * y / n, 0.f));
        }
    }

    std::string error;
    const PxOsdMeshTopology topology(PxOsdOpenSubdivTokens->catmullClark, PxOsdOpenSubdivTokens->rightHanded, counts, indices);
    const UtilitySubdivSurfacesPtr surfaces = UtilitySubdivSurfaces::get(topology, std::vector<VtIntArray>(), &error);

    EXPECT_TRUE(surfaces != nullptr) << error;
    if (!surfaces) {
        return std::chrono::microseconds(0);
    }

    UtilitySubdivSurfaces::Outcome outcome = UtilitySubdivSurfaces::Outcome::Failed;
    const UtilitySubdivTessellationPtr tessellation = UtilitySubdivTessellation::make(surfaces, std::vector<int>(surfaces->edgeCount(), 1 << kStopLevel), std::vector<int>(), UtilitySubdivSurfaces::StopCheck(), &outcome, &error);

    EXPECT_TRUE(tessellation != nullptr) << error;
    if (!tessellation) {
        return std::chrono::microseconds(0);
    }

    VtVec3fArray refined;
    VtVec3fArray normals;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    EXPECT_TRUE(tessellation->evaluate(points, &refined, &normals, UtilitySubdivSurfaces::StopCheck()));

    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
}
} // anon namespace

// A displacement edit evaluates the huge grid again and displaces it; the stop lands once that evaluation has had
// half again its own time to finish, so in the displacement that follows it. The scene must keep the previous
// displaced points whole, and the edit must land in full once the delegate restarts.
TEST(NatronUtilityDisplacementRender, AStopWhileDisplacingKeepsThePreviousPoints)
{
    typedef std::chrono::steady_clock Clock;
    const std::chrono::microseconds evaluation = stopGridEvaluationTime();
    DisplacementRender render(displacedGrid(kStopGrid, 0.25f));

    render.setLevel(kStopLevel);
    render.render();

    const UtilityScene::Geometry previous = render.grid();

    expectGridAt(previous, 0.25f, false);

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t pointUpdates = render.stat(kUtilityStatPointUpdates);

    render.setDisplacement(0.75f);

    std::atomic<bool> returned { false };
    std::thread thread([&]() {
        render.renderOnce();
        returned.store(true);
    });
    const Clock::time_point giveUp = Clock::now() + std::chrono::seconds(60);

    while (UtilitySubdivSurfaces::stats().evaluations == before.evaluations && !returned.load() && Clock::now() < giveUp) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }

    const bool evaluating = UtilitySubdivSurfaces::stats().evaluations > before.evaluations && !returned.load();

    std::this_thread::sleep_for(evaluation + evaluation / 2);

    const bool stopped = render.stop();

    thread.join();
    ASSERT_TRUE(evaluating) << "the render ended without evaluating the surfaces again";
    EXPECT_TRUE(stopped);
    ASSERT_EQ(pointUpdates, render.stat(kUtilityStatPointUpdates)) << "the displacement finished before the stop landed";

    const UtilityScene::Geometry kept = render.grid();

    ASSERT_EQ(previous.points.size(), kept.points.size());
    EXPECT_TRUE(previous.points == kept.points);
    EXPECT_TRUE(previous.normals == kept.normals);
    EXPECT_EQ(before.tessellations, UtilitySubdivSurfaces::stats().tessellations);

    render.restart();
    render.render();
    expectGridAt(render.grid(), 0.75f, false);
    EXPECT_EQ(before.tessellations, UtilitySubdivSurfaces::stats().tessellations);
}
