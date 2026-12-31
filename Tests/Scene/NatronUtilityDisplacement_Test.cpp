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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/rotation.h>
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
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/hio/types.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityDisplacement.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"

#include <QString>
#include <QTemporaryDir>

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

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

    const UtilityDisplacementSource constant = UtilityDisplacementSource::fromMaterial(material, &asset);

    EXPECT_EQ(nullptr, constant.texture);
    EXPECT_FLOAT_EQ(0.5f, constant.constant);

    material.displacementTexture = ref;

    const UtilityDisplacementSource textured = UtilityDisplacementSource::fromMaterial(material, &asset);

    ASSERT_EQ(&*material.displacementTexture, textured.texture);
    EXPECT_EQ(&asset, textured.asset);
    EXPECT_NEAR(0.9375f, utilityDisplacementBound(textured), 1e-6f);

    material.kind = UtilityMaterialDesc::eKindUnsupported;

    const UtilityDisplacementSource unsupported = UtilityDisplacementSource::fromMaterial(material, &asset);

    EXPECT_EQ(nullptr, unsupported.texture);
    EXPECT_FLOAT_EQ(0.f, unsupported.constant);
    EXPECT_FLOAT_EQ(0.f, utilityDisplacementBound(unsupported));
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

// A Catmull-Clark sheet of n by n quads whose point in column x of row y is at(x, y), each quad wound x, then y, so
// that its normal is the first axis crossed with the second, bound to a UsdPreviewSurface displacing it by
// displacement through the material's displacement terminal.
std::string
displacedSheet(int n,
               float displacement,
               const std::function<GfVec3d(int, int)>& at)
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
            const GfVec3d point = at(x, y);

            usda << ((x || y) ? ", " : "") << "(" << point[0] << ", " << point[1] << ", " << point[2] << ")";
        }
    }
    usda << "]\n"
            "    uniform token subdivisionScheme = \"catmullClark\"\n"
            "    rel material:binding = </Mat>\n"
            "}\n";

    return usda.str();
}

// A grid of n by n quads, 20 units wide in z = 0 and wound to face the camera on +z.
std::string
displacedGrid(int n,
              float displacement)
{
    return displacedSheet(n, displacement, [n](int x, int y) {
        return GfVec3d(-10. + 20. * x / n, -10. + 20. * y / n, 0.);
    });
}

// The stage through the engine the node drives the delegate with, on the CPU device.
class DisplacementRender {
public:
    explicit DisplacementRender(const std::string& usda,
                                const char* device = kUtilityDeviceCpu)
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
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(device)));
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

    // Every edge diced to the rate in pixels the camera sees, a mesh out of view diced offscreenScale times coarser.
    void setPixelDicing(float rate,
                        int maxLevel,
                        float offscreenScale)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(true));
        _engine->SetRendererSetting(TfToken(kUtilitySettingAdaptiveSpace), VtValue(TfToken(kUtilityAdaptiveSpacePixel)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDicingRate), VtValue(rate));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxSubdivisionLevel), VtValue(maxLevel));
        _engine->SetRendererSetting(TfToken(kUtilitySettingOffscreenDicingScale), VtValue(offscreenScale));
    }

    void setSetting(const char* key,
                    const VtValue& value)
    {
        _engine->SetRendererSetting(TfToken(key), value);
    }

    // One world unit is one pixel, the frame x and y from -8 to 8.
    void setOrthographic()
    {
        _orthographic = true;
    }

    // A box filter a pixel wide over side by side samples, which raster takes as that many passes.
    void setBoxSamples(int side)
    {
        setSetting(kUtilitySettingPixelSamples, VtValue(side));
        setSetting(kUtilitySettingRasterSamples, VtValue(side * side));
        setSetting(kUtilitySettingPixelFilter, VtValue(TfToken(kUtilityFilterBox)));
        setSetting(kUtilitySettingFilterWidth, VtValue(1.f));
    }

    void setRenderMode(const char* mode)
    {
        setSetting(kUtilitySettingRenderMode, VtValue(TfToken(mode)));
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

        if (_orthographic) {
            camera.SetOrthographic(-kRenderSize / 2., kRenderSize / 2., -kRenderSize / 2., kRenderSize / 2., 1., 100.);
        } else {
            camera.SetPerspective(45., 1., 0.1, 1000.);
        }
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

    void restart()
    {
        EXPECT_TRUE(_engine->RestartRenderer());
    }

    // A stop from inside the render, which must not wait for the frame it runs in.
    void stopWithoutWaiting()
    {
        ASSERT_TRUE(_delegate != nullptr);
        EXPECT_TRUE(_delegate->Stop(false));
    }

    std::size_t stat(const char* key) const
    {
        return VtDictionaryGet<std::size_t>(_engine->GetRenderStats(), key, VtDefault = std::size_t(0));
    }

    std::string text(const char* key) const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), key, VtDefault = std::string());
    }

    // The colour buffer's alpha, row by row from the bottom of the frame.
    std::vector<float> alpha() const
    {
        std::vector<float> values;
        HdRenderBuffer* const buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);

        if (!buffer) {
            ADD_FAILURE() << "no colour buffer";

            return values;
        }

        const GfVec4f* const pixels = static_cast<const GfVec4f*>(buffer->Map());

        for (int i = 0; i < kRenderSize * kRenderSize; ++i) {
            values.push_back(pixels[i][3]);
        }
        buffer->Unmap();

        return values;
    }

    // The geometry at path as the scene holds it; empty when the scene has none there.
    UtilityScene::Geometry grid(const char* path = kGridPath) const
    {
        UtilityScene* const scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        EXPECT_TRUE(scene != nullptr);
        if (scene) {
            for (const auto& entry : scene->snapshot().geometries) {
                if (entry.second.path == SdfPath(path)) {
                    return entry.second;
                }
            }
        }
        ADD_FAILURE() << "no geometry at " << path;

        return UtilityScene::Geometry();
    }

    UsdStageRefPtr stage;

private:
    SdfLayerRefPtr _layer;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
    bool _orthographic = false;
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
// Big enough that displacing the diced grid polls the stop check more than once.
const int kStopGrid = 16;
const int kStopLevel = 4;

// Clears the displacement poll hook however the test ends.
struct PollHookScope {
    explicit PollHookScope(std::function<void()> hook)
    {
        utilitySetDisplacementPollHookForTests(std::move(hook));
    }

    ~PollHookScope()
    {
        utilitySetDisplacementPollHookForTests(std::function<void()>());
    }
};
} // anon namespace

// A displacement edit evaluates the grid again and displaces it; the stop is raised from the displacement's own
// first poll of the stop check, so it lands inside the displacement every run. The scene must keep the previous
// displaced points whole, and the edit must land in full once the delegate restarts.
TEST(NatronUtilityDisplacementRender, AStopWhileDisplacingKeepsThePreviousPoints)
{
    ASSERT_GT(std::size_t((kStopGrid << kStopLevel) + 1) * std::size_t((kStopGrid << kStopLevel) + 1), 2 * kUtilityDisplacementBatch);

    DisplacementRender render(displacedGrid(kStopGrid, 0.25f));

    render.setLevel(kStopLevel);
    render.render();

    const UtilityScene::Geometry previous = render.grid();

    expectGridAt(previous, 0.25f, false);

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t pointUpdates = render.stat(kUtilityStatPointUpdates);
    std::atomic<int> polls { 0 };

    render.setDisplacement(0.75f);
    {
        const PollHookScope hook([&]() {
            if (polls.fetch_add(1) == 0) {
                render.stopWithoutWaiting();
            }
        });

        render.renderOnce();
    }
    ASSERT_GT(UtilitySubdivSurfaces::stats().evaluations, before.evaluations) << "the render ended without evaluating the surfaces again";
    ASSERT_EQ(1, polls.load()) << "the displacement went on polling after the stop";
    ASSERT_EQ(pointUpdates, render.stat(kUtilityStatPointUpdates)) << "the displacement finished despite the stop";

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

namespace {
// A sheet of 4 by 4 quads, x from -6 to 6, whose rows run from z = 4 to z = -4 along y = lift - 0.75 z, then
// shifted along z. Seen down -z it is a band of 6 pixels, nearly edge-on; its normal is (0, 0.8, 0.6), facing the
// camera, so that displacing it by d moves it by (0, 0.8 d, 0.6 d).
const double kSheetSlope = 0.75;
const double kSheetRise = 0.8;
const double kSheetDepth = 0.6;

std::string
tiltedSheet(float displacement,
            double lift,
            double shift)
{
    const int n = 4;

    return displacedSheet(n, displacement, [=](int x, int y) {
        const double z = 4. - 8. * y / n;

        return GfVec3d(-6. + 12. * x / n, lift - kSheetSlope * z, z + shift);
    });
}

// The sheet as it renders: its colour alpha row by row from the bottom, its dicing and the device it drew on.
struct SheetFrame {
    std::vector<float> alpha;
    std::size_t triangles = 0;
    std::string device;
    std::string sceneWarning;
    std::string warning;
};

SheetFrame
renderFrame(DisplacementRender& render,
            const char* path = kGridPath)
{
    render.setOrthographic();
    render.setBoxSamples(4);
    render.render();

    SheetFrame frame;

    frame.alpha = render.alpha();
    frame.triangles = render.grid(path).triangles.size();
    frame.device = render.text(kUtilityStatDevice);
    frame.sceneWarning = render.text(kUtilityStatSceneWarning);
    frame.warning = render.text(kUtilityStatWarning);

    return frame;
}

SheetFrame
renderSheet(const std::string& usda,
            const char* device,
            const std::function<void(DisplacementRender&)>& configure)
{
    DisplacementRender render(usda, device);

    configure(render);

    return renderFrame(render);
}

struct Span {
    int low = -1;
    int high = -1;
    int count = 0;
};

// The rows of column x that are more than half covered.
Span
columnRun(const std::vector<float>& alpha,
          int x)
{
    Span run;

    for (int y = 0; y < kRenderSize; ++y) {
        if (alpha[y * kRenderSize + x] > 0.5f) {
            run.low = run.count ? run.low : y;
            run.high = y;
            ++run.count;
        }
    }

    return run;
}

float
coverage(const std::vector<float>& alpha)
{
    float sum = 0.f;

    for (const float a : alpha) {
        sum += a;
    }

    return sum;
}

void
expectSameMask(const std::vector<float>& expected,
               const std::vector<float>& actual,
               float tolerance)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i], actual[i], tolerance) << "pixel " << i % kRenderSize << ", " << i / kRenderSize;
    }
}

// How many pixels less than half covered have covered ones on both sides of them along their row or along their
// column: holes in a mask whose rows and columns are each one run.
int
holesIn(const std::vector<float>& alpha)
{
    int holes = 0;

    for (int line = 0; line < kRenderSize; ++line) {
        for (const bool rows : { true, false }) {
            int first = -1;
            int last = -1;

            for (int i = 0; i < kRenderSize; ++i) {
                if (alpha[rows ? line * kRenderSize + i : i * kRenderSize + line] > 0.5f) {
                    first = first < 0 ? i : first;
                    last = i;
                }
            }
            for (int i = first + 1; first >= 0 && i < last; ++i) {
                holes += alpha[rows ? line * kRenderSize + i : i * kRenderSize + line] > 0.5f ? 0 : 1;
            }
        }
    }

    return holes;
}

enum class Device {
    Cpu,
    Gpu,
};

void
PrintTo(Device device,
        std::ostream* os)
{
    *os << (device == Device::Cpu ? "Cpu" : "Gpu");
}

// The delegate on the CPU, or on the GPU, whose first frame compiles its kernels.
class NatronUtilityDisplacementDevice : public ::testing::TestWithParam<Device> {
protected:
    void SetUp() OVERRIDE
    {
        if (GetParam() == Device::Cpu) {
            _ready = true;

            return;
        }
#ifdef NATRON_HAVE_GPU
        _gpu.reset(new UtilityGpuRuntime);
        GPUTEST_DEVICE_OR_SKIP(_gpu->unavailable.empty(), _gpu->unavailable);

        const std::string missing = _gpu->missingSupport();

        if (!missing.empty()) {
            GPUTEST_SKIP() << missing;
        }
        _ready = true;
#else
        std::printf("[  SKIPPED ] Natron was built without the Vulkan backend, so there is no GPU to render on\n");
#endif
    }

    bool ready() const
    {
        return _ready;
    }

    const char* device() const
    {
        return GetParam() == Device::Cpu ? kUtilityDeviceCpu : kUtilityDeviceGpu;
    }

    void expectDevice(const SheetFrame& frame) const
    {
        EXPECT_EQ(0u, frame.device.find(GetParam() == Device::Cpu ? "CPU" : "GPU")) << frame.device;
    }

private:
    bool _ready = false;
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<UtilityGpuRuntime> _gpu;
#endif
};
} // anon namespace

// Seen down -z the sheet is a band 6 pixels tall, its edges on pixel edges, so its coverage is whole pixels. The
// displaced band is the undisplaced one moved by 0.8 d up the frame, which is what the same sheet placed at that
// height without displacement draws.
TEST_P(NatronUtilityDisplacementDevice, ADisplacedEdgeOnPlaneRisesByTheDisplacementOnScreen)
{
    if (!ready()) {
        return;
    }

    const float d = 5.f;
    const auto level = [](DisplacementRender& render) {
        render.setLevel(2);
    };
    const SheetFrame still = renderSheet(tiltedSheet(0.f, 0., 0.), device(), level);
    const SheetFrame displaced = renderSheet(tiltedSheet(d, 0., 0.), device(), level);
    const SheetFrame placed = renderSheet(tiltedSheet(0.f, kSheetRise * d, kSheetDepth * d), device(), level);

    expectDevice(displaced);
    EXPECT_EQ(std::string(), displaced.sceneWarning);

    const Span before = columnRun(still.alpha, 8);
    const Span after = columnRun(displaced.alpha, 8);

    EXPECT_EQ(5, before.low);
    EXPECT_EQ(10, before.high);
    EXPECT_EQ(6, before.count);
    EXPECT_EQ(5 + 4, after.low);
    EXPECT_EQ(10 + 4, after.high);
    EXPECT_EQ(6, after.count);
    for (int x = 2; x <= 13; ++x) {
        EXPECT_EQ(after.low, columnRun(displaced.alpha, x).low) << "column " << x;
        EXPECT_EQ(after.high, columnRun(displaced.alpha, x).high) << "column " << x;
    }
    EXPECT_EQ(0, columnRun(displaced.alpha, 1).count);
    EXPECT_EQ(0, columnRun(displaced.alpha, 14).count);
    EXPECT_NEAR(72.f, coverage(still.alpha), 0.1f);
    EXPECT_NEAR(72.f, coverage(displaced.alpha), 0.1f);
    expectSameMask(placed.alpha, displaced.alpha, 1e-3f);
}

// Placed just below the frame, the sheet is out of view; displaced by 15 it is brought up to y from -5 to 1. Its
// edges are 3 pixels along x and 1.5 across, diced at 0.5 pixels to 8 by 4 segments in view and a quarter of that
// out of it. The padded dicing must give it the in-view rate, the one the same sheet placed in view draws at.
TEST_P(NatronUtilityDisplacementDevice, APlaneDisplacedIntoViewIsDicedAtTheOnScreenRate)
{
    if (!ready()) {
        return;
    }

    const float d = 15.f;
    const auto pixelRate = [](DisplacementRender& render) {
        render.setPixelDicing(0.5f, 5, 4.f);
    };
    const SheetFrame below = renderSheet(tiltedSheet(0.f, -14., 0.), device(), pixelRate);
    const SheetFrame displaced = renderSheet(tiltedSheet(d, -14., 0.), device(), pixelRate);
    const SheetFrame placed = renderSheet(tiltedSheet(0.f, -14. + kSheetRise * d, kSheetDepth * d), device(), pixelRate);

    expectDevice(displaced);
    EXPECT_EQ(0.f, coverage(below.alpha));
    EXPECT_EQ(3, columnRun(displaced.alpha, 8).low);
    EXPECT_EQ(8, columnRun(displaced.alpha, 8).high);
    EXPECT_GT(placed.triangles, below.triangles) << "the control must tell the in-view rate from the offscreen one";
    EXPECT_EQ(placed.triangles, displaced.triangles);
    expectSameMask(placed.alpha, displaced.alpha, 1e-3f);
}

INSTANTIATE_TEST_CASE_P(Devices, NatronUtilityDisplacementDevice, ::testing::Values(Device::Cpu, Device::Gpu));

namespace {
const char* const kCubePath = "/Cube";

// A ramp along x, black to white, whose texels the displacement reads by the face-varying st.
bool
writeRampTexture(const std::string& path)
{
    const int size = 16;
    std::vector<unsigned char> bytes;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const unsigned char value = static_cast<unsigned char>(std::lround(255. * x / (size - 1)));

            bytes.insert(bytes.end(), { value, value, value, 255 });
        }
    }

    HioImage::StorageSpec spec;

    spec.width = size;
    spec.height = size;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// A Catmull-Clark cube of side 8, turned to show a vertical edge and the top, displaced along its normals by the
// ramp at path times 0.5. Every face has its own st island, so each cage corner reads the ramp at 0 on some
// faces and at 1 on others, the seam the displacement must weld.
std::string
seamedCube(const std::string& path)
{
    const GfMatrix4d turn = GfMatrix4d().SetRotate(GfRotation(GfVec3d(0., 1., 0.), 45.)) * GfMatrix4d().SetRotate(GfRotation(GfVec3d(1., 0., 0.), 30.));
    const double h = 4.;
    const double corners[8][3] = { { -h, -h, h }, { h, -h, h }, { -h, h, h }, { h, h, h }, { -h, h, -h }, { h, h, -h }, { -h, -h, -h }, { h, -h, -h } };
    std::ostringstream usda;

    usda << "#usda 1.0\n"
            "def Material \"Mat\" {\n"
            "    token outputs:surface.connect = </Mat/Surface.outputs:surface>\n"
            "    token outputs:displacement.connect = </Mat/Surface.outputs:displacement>\n"
            "    def Shader \"Surface\" {\n"
            "        uniform token info:id = \"UsdPreviewSurface\"\n"
            "        color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
            "        float inputs:displacement.connect = </Mat/Height.outputs:r>\n"
            "        token outputs:surface\n"
            "        token outputs:displacement\n"
            "    }\n"
            "    def Shader \"Height\" {\n"
            "        uniform token info:id = \"UsdUVTexture\"\n"
            "        asset inputs:file = @"
         << path << "@\n"
                    "        token inputs:sourceColorSpace = \"raw\"\n"
                    "        float4 inputs:scale = (0.5, 0.5, 0.5, 1)\n"
                    "        float2 inputs:st.connect = </Mat/St.outputs:result>\n"
                    "        float outputs:r\n"
                    "    }\n"
                    "    def Shader \"St\" {\n"
                    "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                    "        string inputs:varname = \"st\"\n"
                    "        float2 outputs:result\n"
                    "    }\n"
                    "}\n"
                    "def Mesh \"Cube\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                    "    uniform token subdivisionScheme = \"catmullClark\"\n"
                    "    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                    "    int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
                    "    point3f[] points = [";
    for (int c = 0; c < 8; ++c) {
        const GfVec3d point = turn.Transform(GfVec3d(corners[c][0], corners[c][1], corners[c][2]));

        usda << (c ? ", " : "") << "(" << point[0] << ", " << point[1] << ", " << point[2] << ")";
    }
    usda << "]\n    texCoord2f[] primvars:st = [";
    for (int f = 0; f < 6; ++f) {
        usda << (f ? ", " : "") << "(0, 0), (1, 0), (1, 1), (0, 1)";
    }
    usda << "] (interpolation = \"faceVarying\")\n"
            "    rel material:binding = </Mat>\n"
            "}\n";

    return usda.str();
}

// Every edge of the triangles, points within 1e-3 of each other counting as one, borders exactly two of them.
void
expectWatertight(const UtilityScene::Geometry& mesh)
{
    std::map<std::array<long, 3>, int> welded;
    std::map<std::pair<int, int>, int> edges;
    std::vector<int> ids;

    for (const GfVec3f& point : mesh.points) {
        const std::array<long, 3> key = { std::lround(point[0] * 1e3), std::lround(point[1] * 1e3), std::lround(point[2] * 1e3) };

        ids.push_back(welded.emplace(key, static_cast<int>(welded.size())).first->second);
    }
    for (const GfVec3i& triangle : mesh.triangles) {
        for (int e = 0; e < 3; ++e) {
            const int a = ids[triangle[e]];
            const int b = ids[triangle[(e + 1) % 3]];

            if (a != b) {
                ++edges[std::make_pair(std::min(a, b), std::max(a, b))];
            }
        }
    }

    int open = 0;

    for (const auto& edge : edges) {
        open += edge.second == 2 ? 0 : 1;
    }
    EXPECT_FALSE(edges.empty());
    EXPECT_EQ(0, open) << "of " << edges.size() << " edges";
}
} // anon namespace

// A crack along a seam shows only where a face's back is not drawn behind it, and the renderer draws both sides, so
// the mask alone cannot tell a cracked closed mesh from a whole one; the watertight check on the diced triangles can.
TEST_P(NatronUtilityDisplacementDevice, AClosedMeshWithAFaceVaryingStSeamHasNoCracks)
{
    if (!ready()) {
        return;
    }

    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string path = dir.filePath(QString::fromUtf8("ramp.png")).toStdString();

    ASSERT_TRUE(writeRampTexture(path));

    DisplacementRender render(seamedCube(path), device());

    render.setLevel(3);

    const SheetFrame frame = renderFrame(render, kCubePath);

    expectDevice(frame);
    EXPECT_EQ(std::string(), frame.sceneWarning);

    const UtilityScene::Geometry cube = render.grid(kCubePath);

    EXPECT_GT(cube.points.size(), std::size_t(6 * 9 * 9 / 2));
    expectWatertight(cube);
    EXPECT_GT(coverage(frame.alpha), 40.f);
    EXPECT_EQ(0, holesIn(frame.alpha));
}

namespace {
// A Catmull-Clark grid of 4 by 4 quads in z = 0 with vertex primvars st and st1, its diffuse colour read from the ramp
// at path by st and its displacement, a constant 0.25 through a texture, by heightPrimvar.
std::string
twoTextureGrid(const std::string& path,
               const char* heightPrimvar)
{
    const int n = 4;
    std::ostringstream usda;

    usda << "#usda 1.0\n"
            "def Material \"Mat\" {\n"
            "    token outputs:surface.connect = </Mat/Surface.outputs:surface>\n"
            "    token outputs:displacement.connect = </Mat/Surface.outputs:displacement>\n"
            "    def Shader \"Surface\" {\n"
            "        uniform token info:id = \"UsdPreviewSurface\"\n"
            "        color3f inputs:diffuseColor.connect = </Mat/Colour.outputs:rgb>\n"
            "        float inputs:displacement.connect = </Mat/Height.outputs:r>\n"
            "        token outputs:surface\n"
            "        token outputs:displacement\n"
            "    }\n"
            "    def Shader \"Colour\" {\n"
            "        uniform token info:id = \"UsdUVTexture\"\n"
            "        asset inputs:file = @"
         << path << "@\n"
                    "        float2 inputs:st.connect = </Mat/St.outputs:result>\n"
                    "        float3 outputs:rgb\n"
                    "    }\n"
                    "    def Shader \"Height\" {\n"
                    "        uniform token info:id = \"UsdUVTexture\"\n"
                    "        asset inputs:file = @"
         << path << "@\n"
                    "        token inputs:sourceColorSpace = \"raw\"\n"
                    "        float4 inputs:scale = (0, 0, 0, 0)\n"
                    "        float4 inputs:bias = (0.25, 0.25, 0.25, 0.25)\n"
                    "        float2 inputs:st.connect = </Mat/HeightSt.outputs:result>\n"
                    "        float outputs:r\n"
                    "    }\n"
                    "    def Shader \"St\" {\n"
                    "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                    "        string inputs:varname = \"st\"\n"
                    "        float2 outputs:result\n"
                    "    }\n"
                    "    def Shader \"HeightSt\" {\n"
                    "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                    "        string inputs:varname = \""
         << heightPrimvar << "\"\n"
                             "        float2 outputs:result\n"
                             "    }\n"
                             "}\n"
                             "def Mesh \"Grid\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                             "    uniform token subdivisionScheme = \"catmullClark\"\n"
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

    std::ostringstream points;
    std::ostringstream st;

    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            const char* const comma = (x || y) ? ", " : "";

            points << comma << "(" << -10. + 20. * x / n << ", " << -10. + 20. * y / n << ", 0)";
            st << comma << "(" << double(x) / n << ", " << double(y) / n << ")";
        }
    }
    usda << "]\n    point3f[] points = [" << points.str() << "]\n"
         << "    texCoord2f[] primvars:st = [" << st.str() << "] (interpolation = \"vertex\")\n"
         << "    texCoord2f[] primvars:st1 = [" << st.str() << "] (interpolation = \"vertex\")\n"
         << "    rel material:binding = </Mat>\n"
            "}\n";

    return usda.str();
}
} // anon namespace

// A displacement texture on a second coordinate set makes the material unsupported, and what the renderer cannot
// shade it must not displace either; the same material reading one set displaces the grid.
TEST(NatronUtilityDisplacementRender, AnUnsupportedMaterialDoesNotDisplace)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string path = dir.filePath(QString::fromUtf8("ramp.png")).toStdString();

    ASSERT_TRUE(writeRampTexture(path));
    {
        DisplacementRender render(twoTextureGrid(path, "st"));

        render.setLevel(2);
        render.render();
        expectGridAt(render.grid(), 0.25f, false);
    }

    DisplacementRender render(twoTextureGrid(path, "st1"));

    render.setLevel(2);
    render.render();
    EXPECT_GT(render.grid().points.size(), std::size_t(5 * 5));
    expectGridAt(render.grid(), 0.f, false);
}

#ifdef NATRON_HAVE_GPU
// Raster mode draws the diced, displaced triangles the rays hit: the band is where the rays put it, on pixel edges.
TEST(NatronUtilityDisplacementRender, RasterModeDrawsTheSilhouetteRayModeDoes)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    std::string missing = runtime.missingSupport();

    if (missing.empty()) {
        missing = runtime.missingRasterSupport();
    }
    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    const auto render = [](const char* mode) {
        return renderSheet(tiltedSheet(5.f, 0., 0.), kUtilityDeviceGpu, [mode](DisplacementRender& r) {
            r.setLevel(2);
            r.setRenderMode(mode);
        });
    };
    const SheetFrame ray = render(kUtilityRenderModeRay);
    const SheetFrame raster = render(kUtilityRenderModeRaster);

    EXPECT_EQ(0u, raster.device.find("GPU")) << raster.device;
    EXPECT_EQ(std::string::npos, raster.warning.find("Ray mode")) << raster.warning;
    EXPECT_EQ(9, columnRun(ray.alpha, 8).low);
    EXPECT_EQ(14, columnRun(ray.alpha, 8).high);
    EXPECT_EQ(9, columnRun(raster.alpha, 8).low);
    EXPECT_EQ(14, columnRun(raster.alpha, 8).high);
    EXPECT_NEAR(coverage(ray.alpha), coverage(raster.alpha), 0.5f);
    expectSameMask(ray.alpha, raster.alpha, 0.25f);
}
#endif

// The displacement texture stays pooled across frames, so a second frame over an unchanged scene finds the same
// texture and leaves the diced mesh alone.
TEST(NatronUtilityDisplacementRender, ATexturedDisplacementDoesNotReDiceWhenNothingChanged)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string path = dir.filePath(QString::fromUtf8("ramp.png")).toStdString();

    ASSERT_TRUE(writeRampTexture(path));

    DisplacementRender render(twoTextureGrid(path, "st"));

    render.setLevel(2);
    render.render();
    expectGridAt(render.grid(), 0.25f, false);

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t pointUpdates = render.stat(kUtilityStatPointUpdates);
    const std::size_t topologyBuilds = render.stat(kUtilityStatTopologyBuilds);

    render.render();

    EXPECT_EQ(pointUpdates, render.stat(kUtilityStatPointUpdates));
    EXPECT_EQ(topologyBuilds, render.stat(kUtilityStatTopologyBuilds));
    EXPECT_EQ(before.evaluations, UtilitySubdivSurfaces::stats().evaluations);
    EXPECT_EQ(before.tessellationsStarted, UtilitySubdivSurfaces::stats().tessellationsStarted);
}
