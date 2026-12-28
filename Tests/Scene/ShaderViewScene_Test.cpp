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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QStringList>

#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewScene.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
struct Built {
    ShaderView::Scene scene;
    UsdStageRefPtr stage;
};

Built
build(const ShaderView::SceneSettings& settings)
{
    Built out;
    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("shader-view-test.usda");
    QStringList warnings;
    EXPECT_TRUE(ShaderView::authorScene(settings, layer, &out.scene, &warnings)) << warnings.join(QString::fromUtf8("; ")).toStdString();
    out.stage = UsdStage::Open(layer);

    return out;
}

ShaderView::SceneSettings
shapeSettings(ShaderView::ShapeEnum shape,
              double size = 1.)
{
    ShaderView::SceneSettings settings;
    settings.shape = shape;
    settings.size = size;

    return settings;
}

struct ShapeData {
    std::vector<GfVec3d> points;
    VtVec2fArray st;
    VtVec3fArray normals;
    VtVec3fArray tangents;
    VtIntArray counts;
    VtIntArray indices;
    TfToken normalsInterpolation;
    TfToken stInterpolation;
    TfToken tangentsInterpolation;
    TfToken subdivisionScheme;
};

ShapeData
readShape(const Built& built)
{
    ShapeData data;
    EXPECT_EQ(std::size_t(1), built.scene.bindingPaths.size());
    if (built.scene.bindingPaths.empty() || !built.stage) {
        return data;
    }
    const UsdGeomMesh mesh(built.stage->GetPrimAtPath(built.scene.bindingPaths[0]));
    EXPECT_TRUE(bool(mesh));
    if (!mesh) {
        return data;
    }
    VtVec3fArray points;
    mesh.GetPointsAttr().Get(&points);
    UsdGeomXformCache xforms;
    const GfMatrix4d toWorld = xforms.GetLocalToWorldTransform(mesh.GetPrim());
    for (const GfVec3f& p : points) {
        data.points.push_back(toWorld.Transform(GfVec3d(p)));
    }
    mesh.GetNormalsAttr().Get(&data.normals);
    data.normalsInterpolation = mesh.GetNormalsInterpolation();
    mesh.GetFaceVertexCountsAttr().Get(&data.counts);
    mesh.GetFaceVertexIndicesAttr().Get(&data.indices);
    mesh.GetSubdivisionSchemeAttr().Get(&data.subdivisionScheme);
    const UsdGeomPrimvarsAPI primvars(mesh);
    const UsdGeomPrimvar st = primvars.GetPrimvar(TfToken(ShaderView::kStPrimvar));
    EXPECT_TRUE(st && st.ComputeFlattened(&data.st));
    data.stInterpolation = st ? st.GetInterpolation() : TfToken();
    const UsdGeomPrimvar tangents = primvars.GetPrimvar(TfToken(ShaderView::kTangentsPrimvar));
    EXPECT_TRUE(tangents && tangents.ComputeFlattened(&data.tangents));
    data.tangentsInterpolation = tangents ? tangents.GetInterpolation() : TfToken();

    return data;
}

GfFrustum
cameraFrustum(const Built& built)
{
    const UsdGeomCamera camera(built.stage ? built.stage->GetPrimAtPath(built.scene.camera) : UsdPrim());
    EXPECT_TRUE(bool(camera));

    return camera ? camera.GetCamera(UsdTimeCode::Default()).GetFrustum() : GfFrustum();
}

std::vector<GfVec3d>
project(const GfFrustum& frustum,
        const std::vector<GfVec3d>& points)
{
    const GfMatrix4d toNdc = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    std::vector<GfVec3d> out;
    for (const GfVec3d& p : points) {
        out.push_back(toNdc.Transform(p));
    }

    return out;
}

struct UvTriangle {
    GfVec2d a;
    GfVec2d b;
    GfVec2d c;
};

std::vector<UvTriangle>
uvTriangles(const ShapeData& data,
            const GfVec2f& offset)
{
    std::vector<UvTriangle> out;
    std::size_t start = 0;
    for (int count : data.counts) {
        for (int k = 1; k + 1 < count; ++k) {
            const int i0 = data.indices[start];
            const int i1 = data.indices[start + k];
            const int i2 = data.indices[start + k + 1];
            out.push_back(UvTriangle { GfVec2d(data.st[i0] - offset), GfVec2d(data.st[i1] - offset), GfVec2d(data.st[i2] - offset) });
        }
        start += count;
    }

    return out;
}

double
cross2(const GfVec2d& a,
       const GfVec2d& b)
{
    return a[0] * b[1] - a[1] * b[0];
}

// Samples the UV square on a grid offset off the islands' edges and counts the samples strictly
// inside more than one triangle.
int
overlappingSamples(const std::vector<UvTriangle>& triangles,
                   int resolution)
{
    std::vector<std::uint8_t> hits((std::size_t)resolution * resolution, 0);
    int overlaps = 0;
    const double offsetX = 0.3183098861837907;
    const double offsetY = 0.7071067811865476;
    for (const UvTriangle& t : triangles) {
        if (cross2(t.b - t.a, t.c - t.a) <= 1e-14) {
            continue;
        }
        const double minU = std::min({ t.a[0], t.b[0], t.c[0] });
        const double maxU = std::max({ t.a[0], t.b[0], t.c[0] });
        const double minV = std::min({ t.a[1], t.b[1], t.c[1] });
        const double maxV = std::max({ t.a[1], t.b[1], t.c[1] });
        const int i0 = std::max(0, (int)std::floor(minU * resolution) - 1);
        const int i1 = std::min(resolution - 1, (int)std::ceil(maxU * resolution) + 1);
        const int j0 = std::max(0, (int)std::floor(minV * resolution) - 1);
        const int j1 = std::min(resolution - 1, (int)std::ceil(maxV * resolution) + 1);
        for (int j = j0; j <= j1; ++j) {
            for (int i = i0; i <= i1; ++i) {
                const GfVec2d p((i + offsetX) / resolution, (j + offsetY) / resolution);
                if ((cross2(t.b - t.a, p - t.a) > 1e-12) && (cross2(t.c - t.b, p - t.b) > 1e-12) && (cross2(t.a - t.c, p - t.c) > 1e-12)) {
                    std::uint8_t& hit = hits[(std::size_t)j * resolution + i];
                    if (hit == 1) {
                        ++overlaps;
                    }
                    hit = (std::uint8_t)std::min(2, hit + 1);
                }
            }
        }
    }

    return overlaps;
}

const ShaderView::ShapeEnum kShapes[] = { ShaderView::eShapeTile, ShaderView::eShapeSphere, ShaderView::eShapeShaderBall };
} // namespace

TEST(ShaderViewSceneTest, TheTileFillsTheImageExactlyAtAnySize)
{
    for (double size : { 0.25, 1., 3.7 }) {
        const Built built = build(shapeSettings(ShaderView::eShapeTile, size));
        const ShapeData data = readShape(built);
        ASSERT_FALSE(data.points.empty());
        const GfFrustum frustum = cameraFrustum(built);
        EXPECT_EQ(GfFrustum::Orthographic, frustum.GetProjectionType());

        GfRange3d bounds;
        for (const GfVec3d& p : data.points) {
            bounds.UnionWith(p);
        }
        const GfVec3d lo = bounds.GetMin();
        const GfVec3d hi = bounds.GetMax();
        EXPECT_NEAR(size, hi[0] - lo[0], 1e-6 * size);
        EXPECT_NEAR(size, hi[1] - lo[1], 1e-6 * size);
        const std::vector<GfVec3d> corners = { GfVec3d(lo[0], lo[1], 0.), GfVec3d(hi[0], lo[1], 0.), GfVec3d(hi[0], hi[1], 0.), GfVec3d(lo[0], hi[1], 0.) };
        const std::vector<GfVec3d> expected = { GfVec3d(-1., -1., 0.), GfVec3d(1., -1., 0.), GfVec3d(1., 1., 0.), GfVec3d(-1., 1., 0.) };
        const std::vector<GfVec3d> ndc = project(frustum, corners);
        for (std::size_t i = 0; i < corners.size(); ++i) {
            EXPECT_NEAR(expected[i][0], ndc[i][0], 1e-5) << "size " << size << ", corner " << i;
            EXPECT_NEAR(expected[i][1], ndc[i][1], 1e-5) << "size " << size << ", corner " << i;
        }
        const GfVec2d clip(frustum.GetNearFar().GetMin(), frustum.GetNearFar().GetMax());
        const GfMatrix4d view = frustum.ComputeViewMatrix();
        for (const GfVec3d& p : data.points) {
            const double depth = -view.Transform(p)[2];
            EXPECT_GT(depth, clip[0]);
            EXPECT_LT(depth, clip[1]);
        }
    }
}

TEST(ShaderViewSceneTest, UdimTilesOffsetSt)
{
    GfVec2f offset;
    ASSERT_TRUE(ShaderView::udimOffset(1001, &offset));
    EXPECT_EQ(GfVec2f(0.f, 0.f), offset);
    ASSERT_TRUE(ShaderView::udimOffset(1010, &offset));
    EXPECT_EQ(GfVec2f(9.f, 0.f), offset);
    ASSERT_TRUE(ShaderView::udimOffset(1011, &offset));
    EXPECT_EQ(GfVec2f(0.f, 1.f), offset);
    ASSERT_TRUE(ShaderView::udimOffset(1012, &offset));
    EXPECT_EQ(GfVec2f(1.f, 1.f), offset);
    EXPECT_FALSE(ShaderView::udimOffset(1000, &offset));

    for (ShaderView::ShapeEnum shape : kShapes) {
        ShaderView::SceneSettings settings = shapeSettings(shape);
        settings.udimTile = 1012;
        const Built built = build(settings);
        EXPECT_EQ(GfVec2f(1.f, 1.f), built.scene.stOffset);
        const ShapeData data = readShape(built);
        ASSERT_FALSE(data.st.empty());
        for (const GfVec2f& st : data.st) {
            EXPECT_GE(st[0], 1.f);
            EXPECT_LE(st[0], 2.f);
            EXPECT_GE(st[1], 1.f);
            EXPECT_LE(st[1], 2.f);
        }
    }

    const Built tile = build(ShaderView::SceneSettings());
    const ShapeData tileData = readShape(tile);
    ShaderView::SceneSettings settings;
    settings.udimTile = 1012;
    const ShapeData offsetData = readShape(build(settings));
    ASSERT_EQ(tileData.st.size(), offsetData.st.size());
    for (std::size_t i = 0; i < tileData.st.size(); ++i) {
        EXPECT_EQ(tileData.st[i] + GfVec2f(1.f, 1.f), offsetData.st[i]);
    }
}

TEST(ShaderViewSceneTest, EveryShapesUvsLieInTheUnitSquareWithoutOverlap)
{
    for (ShaderView::ShapeEnum shape : kShapes) {
        const Built built = build(shapeSettings(shape));
        const ShapeData data = readShape(built);
        ASSERT_FALSE(data.st.empty()) << "shape " << shape;
        EXPECT_EQ(UsdGeomTokens->vertex, data.stInterpolation);
        ASSERT_EQ(data.points.size(), data.st.size());
        for (const GfVec2f& st : data.st) {
            EXPECT_GE(st[0], 0.f);
            EXPECT_LE(st[0], 1.f);
            EXPECT_GE(st[1], 0.f);
            EXPECT_LE(st[1], 1.f);
        }
        const std::vector<UvTriangle> triangles = uvTriangles(data, built.scene.stOffset);
        int flipped = 0;
        for (const UvTriangle& t : triangles) {
            if (cross2(t.b - t.a, t.c - t.a) < -1e-14) {
                ++flipped;
            }
        }
        EXPECT_EQ(0, flipped) << "shape " << shape;
        EXPECT_EQ(0, overlappingSamples(triangles, 1024)) << "shape " << shape;
    }
}

TEST(ShaderViewSceneTest, EveryShapeHasNormalsAndTangentsMatchingItsWinding)
{
    for (ShaderView::ShapeEnum shape : kShapes) {
        const Built built = build(shapeSettings(shape));
        const ShapeData data = readShape(built);
        ASSERT_FALSE(data.points.empty()) << "shape " << shape;
        EXPECT_EQ(UsdGeomTokens->none, data.subdivisionScheme);
        EXPECT_EQ(UsdGeomTokens->vertex, data.normalsInterpolation);
        EXPECT_EQ(UsdGeomTokens->vertex, data.tangentsInterpolation);
        ASSERT_EQ(data.points.size(), data.normals.size());
        ASSERT_EQ(data.points.size(), data.tangents.size());
        int bad = 0;
        for (std::size_t i = 0; i < data.points.size(); ++i) {
            const GfVec3d n(data.normals[i]);
            const GfVec3d t(data.tangents[i]);
            if ((std::abs(n.GetLength() - 1.) > 1e-4) || (std::abs(t.GetLength() - 1.) > 1e-4) || (std::abs(GfDot(n, t)) > 1e-4)) {
                ++bad;
            }
        }
        EXPECT_EQ(0, bad) << "shape " << shape;

        int against = 0;
        std::size_t start = 0;
        for (int count : data.counts) {
            GfVec3d area(0.);
            GfVec3d normal(0.);
            for (int k = 0; k < count; ++k) {
                const int i = data.indices[start + k];
                area += GfCross(data.points[i], data.points[data.indices[start + (k + 1) % count]]);
                normal += GfVec3d(data.normals[i]);
            }
            if (GfDot(area, normal) <= 0.) {
                ++against;
            }
            start += count;
        }
        EXPECT_EQ(0, against) << "shape " << shape;
    }
}

TEST(ShaderViewSceneTest, TheSphereAndShaderBallFitTheFrameTheSameAtAnySize)
{
    for (ShaderView::ShapeEnum shape : { ShaderView::eShapeSphere, ShaderView::eShapeShaderBall }) {
        std::vector<GfVec3d> reference;
        for (double size : { 1., 2.5, 0.3 }) {
            const Built built = build(shapeSettings(shape, size));
            const ShapeData data = readShape(built);
            ASSERT_FALSE(data.points.empty());
            const GfFrustum frustum = cameraFrustum(built);
            EXPECT_EQ(GfFrustum::Perspective, frustum.GetProjectionType());
            const std::vector<GfVec3d> ndc = project(frustum, data.points);
            const GfMatrix4d view = frustum.ComputeViewMatrix();
            double reach = 0.;
            for (std::size_t i = 0; i < ndc.size(); ++i) {
                const double depth = -view.Transform(data.points[i])[2];
                EXPECT_GT(depth, frustum.GetNearFar().GetMin());
                EXPECT_LT(depth, frustum.GetNearFar().GetMax());
                EXPECT_LE(std::abs(ndc[i][0]), 1.);
                EXPECT_LE(std::abs(ndc[i][1]), 1.);
                reach = std::max({ reach, std::abs(ndc[i][0]), std::abs(ndc[i][1]) });
            }
            EXPECT_GT(reach, 0.6) << "shape " << shape << ", size " << size;
            if (reference.empty()) {
                reference = ndc;
            } else {
                ASSERT_EQ(reference.size(), ndc.size());
                for (std::size_t i = 0; i < ndc.size(); ++i) {
                    EXPECT_NEAR(reference[i][0], ndc[i][0], 1e-4);
                    EXPECT_NEAR(reference[i][1], ndc[i][1], 1e-4);
                }
            }
        }
    }
}

TEST(ShaderViewSceneTest, TheShaderBallHasAFewThousandPolygons)
{
    const ShapeData data = readShape(build(shapeSettings(ShaderView::eShapeShaderBall)));
    EXPECT_GE(data.counts.size(), std::size_t(1000));
    EXPECT_LE(data.counts.size(), std::size_t(10000));
}

TEST(ShaderViewSceneTest, UnlitScenesHaveNoLights)
{
    for (ShaderView::ShapeEnum shape : kShapes) {
        const Built built = build(shapeSettings(shape));
        ASSERT_TRUE(bool(built.stage));
        EXPECT_TRUE(built.scene.lights.empty());
        for (const UsdPrim& prim : built.stage->Traverse()) {
            EXPECT_FALSE(prim.HasAPI<UsdLuxLightAPI>()) << prim.GetPath().GetString();
        }
    }
}

TEST(ShaderViewSceneTest, ALitWhiteDiffuseTileDoesNotClip)
{
    ShaderView::SceneSettings settings;
    settings.lit = true;
    const Built built = build(settings);
    ASSERT_TRUE(bool(built.stage));
    ASSERT_EQ(std::size_t(2), built.scene.lights.size());

    const UsdLuxDomeLight dome(built.stage->GetPrimAtPath(built.scene.lights[0]));
    const UsdLuxDistantLight key(built.stage->GetPrimAtPath(built.scene.lights[1]));
    ASSERT_TRUE(bool(dome));
    ASSERT_TRUE(bool(key));
    bool visible = true;
    EXPECT_TRUE(dome.GetPrim().GetAttribute(TfToken(kLightVisibleInPrimaryRayAttribute)).Get(&visible));
    EXPECT_FALSE(visible);

    const auto radiance = [](const UsdLuxLightAPI& light) {
        float intensity = 0.f;
        float exposure = 0.f;
        GfVec3f color(1.f);
        light.GetIntensityAttr().Get(&intensity);
        light.GetExposureAttr().Get(&exposure);
        light.GetColorAttr().Get(&color);
        return double(intensity) * std::pow(2., double(exposure)) * double(std::max({ color[0], color[1], color[2] }));
    };
    const double domeRadiance = radiance(UsdLuxLightAPI(dome));
    bool normalized = false;
    key.GetNormalizeAttr().Get(&normalized);
    ASSERT_TRUE(normalized);
    const double keyIlluminance = radiance(UsdLuxLightAPI(key));

    UsdGeomXformCache xforms;
    GfVec3d towardKey = xforms.GetLocalToWorldTransform(key.GetPrim()).TransformDir(GfVec3d(0., 0., 1.));
    ASSERT_GT(towardKey.Normalize(), 0.);
    const ShapeData data = readShape(built);
    ASSERT_FALSE(data.normals.empty());
    const GfVec3d tileNormal(data.normals[0]);

    // A white Lambertian surface under a uniform dome of radiance L reflects L, and under a
    // distant light of illuminance E at incidence theta reflects E cos(theta) / pi.
    const double tile = domeRadiance + keyIlluminance * std::max(0., GfDot(tileNormal, towardKey)) / M_PI;
    const double brightest = domeRadiance + keyIlluminance / M_PI;
    EXPECT_GT(GfDot(tileNormal, towardKey), 0.3);
    EXPECT_LT(brightest, 1.);
    EXPECT_LT(tile, 1.);
    EXPECT_GT(tile, 0.5);
}

TEST(ShaderViewSceneTest, AnEnvironmentImageLightsWithARotatedDomeOnly)
{
    ShaderView::SceneSettings settings;
    settings.shape = ShaderView::eShapeSphere;
    settings.lit = true;
    settings.environmentPath = "/tmp/environment.exr";
    settings.environmentRotation = 75.;
    const Built built = build(settings);
    ASSERT_TRUE(bool(built.stage));
    ASSERT_EQ(std::size_t(1), built.scene.lights.size());
    const UsdLuxDomeLight dome(built.stage->GetPrimAtPath(built.scene.lights[0]));
    ASSERT_TRUE(bool(dome));
    SdfAssetPath texture;
    EXPECT_TRUE(dome.GetTextureFileAttr().Get(&texture));
    EXPECT_EQ(settings.environmentPath, texture.GetAssetPath());

    UsdGeomXformCache xforms;
    const GfVec3d forward = xforms.GetLocalToWorldTransform(dome.GetPrim()).TransformDir(GfVec3d(0., 0., 1.));
    const GfVec3d expected = GfMatrix4d(1.).SetRotate(GfRotation(GfVec3d(0., 1., 0.), 75.)).TransformDir(GfVec3d(0., 0., 1.));
    EXPECT_NEAR(0., (forward - expected).GetLength(), 1e-5);
}

TEST(ShaderViewSceneTest, OutOfRangeSettingsAreRefused)
{
    ShaderView::SceneSettings zeroSize;
    zeroSize.size = 0.;
    ShaderView::SceneSettings lowTile;
    lowTile.udimTile = 1000;
    ShaderView::SceneSettings noSubdivisions;
    noSubdivisions.tileSubdivisions = 0;
    for (const ShaderView::SceneSettings& settings : { zeroSize, lowTile, noSubdivisions }) {
        ShaderView::Scene scene;
        QStringList warnings;
        EXPECT_FALSE(ShaderView::authorScene(settings, SdfLayer::CreateAnonymous("shader-view-test.usda"), &scene, &warnings));
        EXPECT_FALSE(warnings.isEmpty());
    }
}

TEST(ShaderViewSceneTest, TheSceneExposesItsCameraAndBindingPoint)
{
    const Built built = build(shapeSettings(ShaderView::eShapeShaderBall));
    ASSERT_TRUE(bool(built.stage));
    EXPECT_EQ(SdfPath(ShaderView::kRootPath).AppendChild(TfToken(ShaderView::kCameraName)), built.scene.camera);
    EXPECT_TRUE(bool(UsdGeomCamera(built.stage->GetPrimAtPath(built.scene.camera))));
    ASSERT_EQ(std::size_t(1), built.scene.bindingPaths.size());
    EXPECT_TRUE(bool(UsdGeomMesh(built.stage->GetPrimAtPath(built.scene.bindingPaths[0]))));
    EXPECT_EQ(UsdGeomTokens->y, UsdGeomGetStageUpAxis(built.stage));
}
