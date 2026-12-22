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
#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/SceneGuides.h"

#include <pxr/base/gf/vec2f.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/portalLight.h>
#include <pxr/usd/usdLux/shapingAPI.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_USING

using PXR_NS::GfVec2d;
using PXR_NS::GfVec3d;

namespace {
const double kLength = 10.;
const GfVec3d kCameraPosition(1., 2., 3.);

bool
hasPoint(const std::vector<GfVec3d>& points,
         const GfVec3d& p)
{
    for (const GfVec3d& q : points) {
        if ((q - p).GetLength() < 1e-6) {
            return true;
        }
    }

    return false;
}

PXR_NS::UsdGeomCamera
defineCamera(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path,
             bool orthographic)
{
    PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath(path));

    camera.AddTranslateOp().Set(kCameraPosition);
    if (orthographic) {
        camera.CreateProjectionAttr().Set(PXR_NS::UsdGeomTokens->orthographic);
        // 20 by 10 tenths of a unit: a 2 by 1 box.
        camera.CreateHorizontalApertureAttr().Set(20.f);
        camera.CreateVerticalApertureAttr().Set(10.f);
    } else {
        camera.CreateFocalLengthAttr().Set(50.f);
        camera.CreateHorizontalApertureAttr().Set(36.f);
        camera.CreateVerticalApertureAttr().Set(24.f);
    }

    return camera;
}

std::vector<SceneGuides::Guide>
guidesOf(const PXR_NS::UsdStageRefPtr& stage)
{
    return SceneGuides::buildGuides(stage, SceneGuides::findGuidePrims(stage), PXR_NS::UsdTimeCode::Default(), kLength);
}

// A volume at path whose density field reads grid gridName of file, the index-th of that name
// when index is not negative.
PXR_NS::UsdVolVolume
defineVolume(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path,
             const std::string& file,
             const std::string& gridName,
             int index = -1)
{
    PXR_NS::UsdVolVolume volume = PXR_NS::UsdVolVolume::Define(stage, PXR_NS::SdfPath(path));
    const PXR_NS::SdfPath fieldPath = PXR_NS::SdfPath(path).AppendChild(PXR_NS::TfToken("density"));
    PXR_NS::UsdVolOpenVDBAsset field = PXR_NS::UsdVolOpenVDBAsset::Define(stage, fieldPath);

    field.CreateFilePathAttr().Set(PXR_NS::SdfAssetPath(file));
    field.CreateFieldNameAttr().Set(PXR_NS::TfToken(gridName));
    if (index >= 0) {
        field.CreateFieldIndexAttr().Set(index);
    }
    volume.CreateFieldRelationship(PXR_NS::TfToken("density"), fieldPath);

    return volume;
}

const char* const kGrids = NATRON_TESTS_FIXTURES_DIR "/volume-grids.vdb";
// A sphere of radius 0.5 at x = -0.625 on frame 1 and x = +0.625 on frame 2.
const char* const kSphere1 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const char* const kSphere2 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0002.vdb";

// A volume at path whose density field reads the sphere sequence's density grid, its filePath
// sampled at frames 1 and 2.
PXR_NS::UsdVolVolume
defineSphereSequence(const PXR_NS::UsdStageRefPtr& stage,
                     const std::string& path)
{
    PXR_NS::UsdVolVolume volume = defineVolume(stage, path, kSphere1, "density");
    const PXR_NS::UsdVolOpenVDBAsset field(stage->GetPrimAtPath(PXR_NS::SdfPath(path).AppendChild(PXR_NS::TfToken("density"))));
    const PXR_NS::UsdAttribute filePath = field.GetFilePathAttr();
    filePath.Clear();
    filePath.Set(PXR_NS::SdfAssetPath(kSphere1), PXR_NS::UsdTimeCode(1.));
    filePath.Set(PXR_NS::SdfAssetPath(kSphere2), PXR_NS::UsdTimeCode(2.));

    return volume;
}

// A reader of stage that counts its reads in *reads.
SceneGuides::VolumeFileBounds::StageReader
readerOf(const PXR_NS::UsdStageRefPtr& stage,
         std::atomic<int>* reads)
{
    return [stage, reads](const SceneGuides::VolumeFileBounds::StageRead& read) {
        ++*reads;
        read(stage);
    };
}

double
centreX(const PXR_NS::GfRange3d& box)
{
    return (box.GetMin()[0] + box.GetMax()[0]) * 0.5;
}
} // anonymous namespace

TEST(SceneGuides, PerspectiveCameraFrustumMatchesGfCamera)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomCamera camera = defineCamera(stage, "/Cam", false);
    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);

    ASSERT_EQ(guides.size(), 1u);
    EXPECT_EQ(guides[0].path, "/Cam");
    EXPECT_EQ(guides[0].kind, SceneGuides::eGuideKindCamera);
    const std::vector<GfVec3d>& segments = guides[0].segments;
    ASSERT_FALSE(segments.empty());
    EXPECT_EQ(segments.size() % 2, 0u);

    PXR_NS::GfFrustum frustum = camera.GetCamera(PXR_NS::UsdTimeCode::Default()).GetFrustum();
    frustum.SetNearFar(PXR_NS::GfRange1d(1., kLength));
    const std::vector<GfVec3d> corners = frustum.ComputeCorners();
    ASSERT_EQ(corners.size(), 8u);
    for (int i = 4; i < 8; ++i) {
        EXPECT_TRUE(hasPoint(segments, corners[i])) << "far corner " << i;
    }
    // A 50 mm lens on a 36x24 back spans 36/50 by 24/50 of the distance.
    const double halfWidth = kLength * 18. / 50.;
    const double halfHeight = kLength * 12. / 50.;
    EXPECT_TRUE(hasPoint(segments, kCameraPosition + GfVec3d(-halfWidth, -halfHeight, -kLength)));
    EXPECT_TRUE(hasPoint(segments, kCameraPosition + GfVec3d(halfWidth, halfHeight, -kLength)));
    EXPECT_TRUE(hasPoint(segments, kCameraPosition));
    bool hasLights = true;
    SceneGuides::findGuidePrims(stage, &hasLights);
    EXPECT_FALSE(hasLights);
}

TEST(SceneGuides, CameraFrustumFollowsApertureAndGuideSizeCappedByFarClip)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomCamera camera = defineCamera(stage, "/Cam", false);
    camera.CreateVerticalApertureAttr().Set(12.f);
    std::vector<SceneGuides::Guide> guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), 1u);
    EXPECT_TRUE(hasPoint(guides[0].segments, kCameraPosition + GfVec3d(kLength * 18. / 50., kLength * 6. / 50., -kLength)));

    camera.CreateClippingRangeAttr().Set(PXR_NS::GfVec2f(0.1f, 4.f));
    guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), 1u);
    EXPECT_TRUE(hasPoint(guides[0].segments, kCameraPosition + GfVec3d(4. * 18. / 50., 4. * 6. / 50., -4.)));
    EXPECT_FALSE(hasPoint(guides[0].segments, kCameraPosition + GfVec3d(kLength * 18. / 50., kLength * 6. / 50., -kLength)));
}

TEST(SceneGuides, FindsCamerasAndLightsInsideInstanceProxies)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Proto"));
    defineCamera(stage, "/Proto/Cam", false);
    PXR_NS::UsdLuxDiskLight::Define(stage, PXR_NS::SdfPath("/Proto/Light"));
    PXR_NS::UsdPrim instance = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Inst")).GetPrim();
    instance.GetReferences().AddInternalReference(PXR_NS::SdfPath("/Proto"));
    instance.SetInstanceable(true);

    bool hasLights = false;
    int underInstance = 0;
    for (const SceneGuides::GuidePrim& prim : SceneGuides::findGuidePrims(stage, &hasLights)) {
        if (prim.path.HasPrefix(PXR_NS::SdfPath("/Inst"))) {
            ++underInstance;
        }
    }
    EXPECT_EQ(underInstance, 2);
    EXPECT_TRUE(hasLights);
}

TEST(SceneGuides, OrthographicCameraIsABox)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineCamera(stage, "/Ortho", true);
    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);

    ASSERT_EQ(guides.size(), 1u);
    const std::vector<GfVec3d>& segments = guides[0].segments;
    for (int i = 0; i < 8; ++i) {
        const GfVec3d corner((i & 1) ? 1. : -1., (i & 2) ? 0.5 : -0.5, (i & 4) ? -kLength : 0.);
        EXPECT_TRUE(hasPoint(segments, kCameraPosition + corner)) << "box corner " << i;
    }
    // The four edges along the view are parallel: no apex.
    int depthEdges = 0;
    for (std::size_t k = 0; k + 1 < segments.size(); k += 2) {
        const GfVec3d d = segments[k + 1] - segments[k];
        if ((std::abs(d[0]) < 1e-9) && (std::abs(d[1]) < 1e-9) && (std::abs(std::abs(d[2]) - kLength) < 1e-9)) {
            ++depthEdges;
        }
    }
    EXPECT_EQ(depthEdges, 4);
    EXPECT_FALSE(hasPoint(segments, kCameraPosition + GfVec3d(0., 0., -kLength)));
}

TEST(SceneGuides, EachLightTypeHasLinesAtItsPosition)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    struct Expected {
        const char* path;
        SceneGuides::GuideKindEnum kind;
        GfVec3d position;
    };
    const std::vector<Expected> expected = {
        { "/Distant", SceneGuides::eGuideKindDistantLight, GfVec3d(5., 0., -2.) },
        { "/Sphere", SceneGuides::eGuideKindSphereLight, GfVec3d(5., 10., -2.) },
        { "/Rect", SceneGuides::eGuideKindRectLight, GfVec3d(5., 20., -2.) },
        { "/Disk", SceneGuides::eGuideKindDiskLight, GfVec3d(5., 30., -2.) },
        { "/Cylinder", SceneGuides::eGuideKindCylinderLight, GfVec3d(5., 40., -2.) },
        { "/Dome", SceneGuides::eGuideKindDomeLight, GfVec3d(5., 50., -2.) },
        { "/Dome1", SceneGuides::eGuideKindDomeLight, GfVec3d(5., 60., -2.) },
    };
    PXR_NS::UsdLuxDistantLight::Define(stage, PXR_NS::SdfPath("/Distant"));
    PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Sphere")).CreateRadiusAttr().Set(2.f);
    PXR_NS::UsdLuxRectLight::Define(stage, PXR_NS::SdfPath("/Rect"));
    PXR_NS::UsdLuxDiskLight::Define(stage, PXR_NS::SdfPath("/Disk"));
    PXR_NS::UsdLuxCylinderLight::Define(stage, PXR_NS::SdfPath("/Cylinder"));
    PXR_NS::UsdLuxDomeLight::Define(stage, PXR_NS::SdfPath("/Dome"));
    PXR_NS::UsdLuxDomeLight_1::Define(stage, PXR_NS::SdfPath("/Dome1"));
    for (const Expected& e : expected) {
        PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath(e.path))).AddTranslateOp().Set(e.position);
    }
    // A mesh carrying the light API is drawn by Storm; an invisible light gets no guide.
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/MeshLight"));
    PXR_NS::UsdLuxLightAPI::Apply(mesh.GetPrim());
    PXR_NS::UsdLuxSphereLight hidden = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Hidden"));
    hidden.CreateVisibilityAttr().Set(PXR_NS::UsdGeomTokens->invisible);

    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), expected.size());
    bool hasLights = false;
    SceneGuides::findGuidePrims(stage, &hasLights);
    EXPECT_TRUE(hasLights);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const SceneGuides::Guide& guide = guides[i];
        EXPECT_EQ(guide.path, expected[i].path);
        EXPECT_EQ(guide.kind, expected[i].kind) << guide.path;
        ASSERT_FALSE(guide.segments.empty()) << guide.path;
        PXR_NS::GfRange3d box;
        for (const GfVec3d& p : guide.segments) {
            box.UnionWith(p);
        }
        EXPECT_TRUE(box.Contains(expected[i].position)) << guide.path;
        EXPECT_GT(box.GetSize().GetLength(), 0.) << guide.path;
        EXPECT_LT((box.GetMidpoint() - expected[i].position).GetLength(), kLength) << guide.path;
    }
    // The sphere's guide is its radius.
    EXPECT_TRUE(hasPoint(guides[1].segments, expected[1].position + GfVec3d(2., 0., 0.)));
}

TEST(SceneGuides, SizedLightGuidesUseAuthoredSizeInWorldSpace)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdLuxRectLight rect = PXR_NS::UsdLuxRectLight::Define(stage, PXR_NS::SdfPath("/Rect"));
    rect.CreateWidthAttr().Set(2.f);
    rect.CreateHeightAttr().Set(1.f);
    rect.AddTranslateOp().Set(GfVec3d(10., 20., 30.));
    rect.AddScaleOp(PXR_NS::UsdGeomXformOp::PrecisionDouble).Set(GfVec3d(3., 4., 1.));
    PXR_NS::UsdLuxSphereLight sphere = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Sphere"));
    sphere.CreateRadiusAttr().Set(0.5f);
    sphere.AddTranslateOp().Set(GfVec3d(-5., 0., 0.));

    // A guide size far from the lights' own sizes must not change what they draw.
    for (const double length : { 0.1, 10., 100. }) {
        const std::vector<SceneGuides::Guide> guides = SceneGuides::buildGuides(stage, SceneGuides::findGuidePrims(stage), PXR_NS::UsdTimeCode::Default(), length);
        ASSERT_EQ(guides.size(), 2u);
        ASSERT_EQ(guides[0].path, "/Rect");
        ASSERT_EQ(guides[1].path, "/Sphere");

        // The rectangle is 2 by 1 scaled by 3 by 4: 6 by 4 in world space. Only the points in its
        // plane count; the arrow leaves the plane along Z.
        PXR_NS::GfRange3d rectBox;
        for (const GfVec3d& p : guides[0].segments) {
            if (std::abs(p[2] - 30.) < 1e-9) {
                rectBox.UnionWith(p);
            }
        }
        EXPECT_NEAR(rectBox.GetSize()[0], 6., 1e-5) << length;
        EXPECT_NEAR(rectBox.GetSize()[1], 4., 1e-5) << length;
        EXPECT_NEAR(rectBox.GetMidpoint()[0], 10., 1e-5) << length;
        EXPECT_NEAR(rectBox.GetMidpoint()[1], 20., 1e-5) << length;

        PXR_NS::GfRange3d sphereBox;
        for (const GfVec3d& p : guides[1].segments) {
            sphereBox.UnionWith(p);
        }
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT_NEAR(sphereBox.GetSize()[axis], 1., 1e-5) << length << " axis " << axis;
        }
        EXPECT_TRUE(hasPoint(guides[1].segments, GfVec3d(-4.5, 0., 0.))) << length;
    }
}

TEST(SceneGuides, PortalLightIsItsRectangleWithInwardTicks)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdLuxPortalLight portal = PXR_NS::UsdLuxPortalLight::Define(stage, PXR_NS::SdfPath("/Portal"));
    portal.CreateWidthAttr().Set(4.f);
    portal.CreateHeightAttr().Set(2.f);
    portal.AddTranslateOp().Set(GfVec3d(1., 2., 3.));

    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), 1u);
    EXPECT_EQ(guides[0].kind, SceneGuides::eGuideKindPortalLight);
    EXPECT_STREQ(SceneGuides::getGuideKindName(guides[0].kind), "portalLight");
    const std::vector<GfVec3d>& segments = guides[0].segments;
    const GfVec3d at(1., 2., 3.);
    EXPECT_TRUE(hasPoint(segments, at + GfVec3d(-2., -1., 0.)));
    EXPECT_TRUE(hasPoint(segments, at + GfVec3d(2., 1., 0.)));
    // Four edges and four ticks, each tick leaving an edge's midpoint toward the centre.
    EXPECT_EQ(segments.size(), 16u);
    EXPECT_TRUE(hasPoint(segments, at + GfVec3d(0., -1., 0.)));
    EXPECT_TRUE(hasPoint(segments, at + GfVec3d(0., -1. + 0.4, 0.)));
    EXPECT_TRUE(hasPoint(segments, at + GfVec3d(2. - 0.4, 0., 0.)));
}

TEST(SceneGuides, ShapedSphereLightDrawsItsConeBelowNinetyDegrees)
{
    for (const double angle : { 30., 60. }) {
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
        PXR_NS::UsdLuxSphereLight sphere = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Sphere"));
        sphere.CreateRadiusAttr().Set(0.5f);
        PXR_NS::UsdLuxShapingAPI shaping = PXR_NS::UsdLuxShapingAPI::Apply(sphere.GetPrim());
        shaping.CreateShapingConeAngleAttr().Set((float)angle);

        const std::vector<SceneGuides::Guide> guides = guidesOf(stage);
        ASSERT_EQ(guides.size(), 1u);
        const std::vector<GfVec3d>& segments = guides[0].segments;
        const double radius = kLength * std::tan(angle * M_PI / 180.);
        // The circle at the display length, and a line from the origin to each of its four axes.
        EXPECT_TRUE(hasPoint(segments, GfVec3d(radius, 0., -kLength))) << angle;
        EXPECT_TRUE(hasPoint(segments, GfVec3d(-radius, 0., -kLength))) << angle;
        EXPECT_TRUE(hasPoint(segments, GfVec3d(0., radius, -kLength))) << angle;
        EXPECT_TRUE(hasPoint(segments, GfVec3d(0., -radius, -kLength))) << angle;
        // Three radius circles of 32 segments, the cone circle, and four lines.
        EXPECT_EQ(segments.size(), (3u * 32u + 32u + 4u) * 2u) << angle;
    }
}

TEST(SceneGuides, ConeSoftnessAddsADashedInnerCircle)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdLuxSphereLight sphere = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Sphere"));
    PXR_NS::UsdLuxShapingAPI shaping = PXR_NS::UsdLuxShapingAPI::Apply(sphere.GetPrim());
    shaping.CreateShapingConeAngleAttr().Set(40.f);
    const std::size_t hard = guidesOf(stage)[0].segments.size();
    shaping.CreateShapingConeSoftnessAttr().Set(0.5f);

    const std::vector<GfVec3d>& segments = guidesOf(stage)[0].segments;
    const double inner = kLength * std::tan(20. * M_PI / 180.);
    EXPECT_TRUE(hasPoint(segments, GfVec3d(inner, 0., -kLength)));
    EXPECT_GT(segments.size(), hard);
    // Eight dashes of four segments each.
    EXPECT_EQ(segments.size() - hard, 8u * 4u * 2u);
    // 33.75 degrees falls in the gap after the first dash.
    const double gap = 33.75 * M_PI / 180.;
    EXPECT_FALSE(hasPoint(segments, GfVec3d(inner * std::cos(gap), inner * std::sin(gap), -kLength)));
}

TEST(SceneGuides, NoConeAtNinetyDegreesOrWithoutShaping)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdLuxSphereLight plain = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Plain"));
    plain.CreateRadiusAttr().Set(0.5f);
    PXR_NS::UsdLuxSphereLight wide = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Wide"));
    wide.CreateRadiusAttr().Set(0.5f);
    PXR_NS::UsdLuxShapingAPI::Apply(wide.GetPrim()).CreateShapingConeAngleAttr().Set(90.f);
    PXR_NS::UsdLuxSphereLight beyond = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Beyond"));
    beyond.CreateRadiusAttr().Set(0.5f);
    PXR_NS::UsdLuxShapingAPI::Apply(beyond.GetPrim()).CreateShapingConeAngleAttr().Set(120.f);

    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), 3u);
    for (const SceneGuides::Guide& guide : guides) {
        EXPECT_EQ(guide.segments.size(), 3u * 32u * 2u) << guide.path;
    }
}

TEST(SceneGuides, HitTestAndRect)
{
    PXR_NS::GfFrustum frustum;
    frustum.SetPerspective(60., 1., 0.1, 100.);
    const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), 200, 200);

    SceneGuides::Guide line;
    line.path = "/Line";
    line.segments = { GfVec3d(-1., 0., -5.), GfVec3d(1., 0., -5.) };
    SceneGuides::Guide far = line;
    far.path = "/Far";
    far.segments = { GfVec3d(-1., 5., -5.), GfVec3d(1., 5., -5.) };
    const std::vector<SceneGuides::Guide> guides = { line, far };

    GfVec3d world;
    EXPECT_EQ(SceneGuides::hitTest(view, guides, GfVec2d(100., 102.), "", &world), 0);
    EXPECT_LT((world - GfVec3d(0., 0., -5.)).GetLength(), 0.1);
    EXPECT_EQ(SceneGuides::hitTest(view, guides, GfVec2d(100., 120.), "", &world), -1);
    EXPECT_EQ(SceneGuides::hitTest(view, guides, GfVec2d(100., 100.), "/Line", &world), -1);

    const std::vector<int> inRect = SceneGuides::guidesInRect(view, guides, GfVec2d(90., 90.), GfVec2d(110., 110.), "");
    ASSERT_EQ(inRect.size(), 1u);
    EXPECT_EQ(inRect[0], 0);
    EXPECT_TRUE(SceneGuides::guidesInRect(view, guides, GfVec2d(0., 150.), GfVec2d(50., 199.), "").empty());
}

TEST(SceneGuides, HitTestSkipsSegmentsBehindWhatWasDrawn)
{
    PXR_NS::GfFrustum frustum;
    frustum.SetPerspective(60., 1., 0.1, 100.);
    const SceneGizmo::View view(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), 200, 200);

    // The back line crosses the pixel; the front one passes a pixel or two from it.
    SceneGuides::Guide back;
    back.path = "/Back";
    back.segments = { GfVec3d(-1., 0., -10.), GfVec3d(1., 0., -10.) };
    SceneGuides::Guide front;
    front.path = "/Front";
    front.segments = { GfVec3d(-1., -0.05, -5.), GfVec3d(1., -0.05, -5.) };
    const std::vector<SceneGuides::Guide> guides = { back, front };
    const GfVec2d pixel(100., 100.);

    GfVec3d world;
    EXPECT_EQ(SceneGuides::hitTest(view, guides, pixel, "", &world), 0);
    // A surface at z = -7 hides the back line there.
    const double surface = view.viewProjection.Transform(GfVec3d(0., 0., -7.))[2];
    EXPECT_EQ(SceneGuides::hitTest(view, guides, pixel, "", &world, surface), 1);
    EXPECT_LT((world - GfVec3d(0., -0.05, -5.)).GetLength(), 0.1);
    // One at z = -3 hides both.
    const double nearer = view.viewProjection.Transform(GfVec3d(0., 0., -3.))[2];
    EXPECT_EQ(SceneGuides::hitTest(view, guides, pixel, "", &world, nearer), -1);
}

TEST(SceneGuides, VolumeIsABoxOfItsExtentInWorldSpace)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdVolVolume volume = PXR_NS::UsdVolVolume::Define(stage, PXR_NS::SdfPath("/Smoke"));
    PXR_NS::VtVec3fArray extent(2);
    extent[0] = PXR_NS::GfVec3f(-1.f, -2.f, -3.f);
    extent[1] = PXR_NS::GfVec3f(1.f, 2.f, 3.f);
    volume.CreateExtentAttr().Set(extent);
    volume.AddTranslateOp().Set(GfVec3d(5., 0., 0.));

    const std::vector<SceneGuides::Guide> guides = guidesOf(stage);
    ASSERT_EQ(guides.size(), 1u);
    EXPECT_EQ(guides[0].kind, SceneGuides::eGuideKindVolume);
    EXPECT_STREQ(SceneGuides::getGuideKindName(guides[0].kind), "volume");
    // Twelve edges.
    EXPECT_EQ(guides[0].segments.size(), 24u);
    EXPECT_TRUE(hasPoint(guides[0].segments, GfVec3d(4., -2., -3.)));
    EXPECT_TRUE(hasPoint(guides[0].segments, GfVec3d(6., 2., 3.)));
    EXPECT_TRUE(hasPoint(guides[0].segments, GfVec3d(4., 2., 3.)));
    const PXR_NS::GfRange3d world = guides[0].bounds.ComputeAlignedRange();
    EXPECT_LT((world.GetMin() - GfVec3d(4., -2., -3.)).GetLength(), 1e-6);
    EXPECT_LT((world.GetMax() - GfVec3d(6., 2., 3.)).GetLength(), 1e-6);
    // The files are never read when the extent is authored.
    std::atomic<int> reads(0);
    SceneGuides::VolumeFileBounds files(readerOf(stage, &reads), std::function<void()>());
    EXPECT_EQ(SceneGuides::buildGuides(stage, SceneGuides::findGuidePrims(stage), PXR_NS::UsdTimeCode::Default(), kLength, &files).size(), 1u);
    files.waitIdle();
    EXPECT_EQ(reads.load(), 0);
    EXPECT_EQ(files.generation(), 0u);
}

TEST(SceneGuides, VolumeWithoutExtentUsesItsFieldsFileBounds)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineVolume(stage, "/First", kGrids, "density");
    // The second grid named density, at index (10, 0, 0).
    defineVolume(stage, "/Second", kGrids, "density", 1);

    const std::vector<SceneGuides::GuidePrim> prims = SceneGuides::findGuidePrims(stage);
    ASSERT_EQ(prims.size(), 2u);
    const PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    const PXR_NS::GfRange3d first = SceneGuides::computeVolumeFileBounds(stage->GetPrimAtPath(PXR_NS::SdfPath("/First")), time);
    const PXR_NS::GfRange3d second = SceneGuides::computeVolumeFileBounds(stage->GetPrimAtPath(PXR_NS::SdfPath("/Second")), time);
    // A 2^3 block of 0.1 voxels from index 0: its voxels' extents span -0.05 to 0.15.
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(first.GetMin()[i], -0.05, 1e-6) << i;
        EXPECT_NEAR(first.GetMax()[i], 0.15, 1e-6) << i;
    }
    EXPECT_NEAR(second.GetMin()[0], 0.95, 1e-6);
    EXPECT_NEAR(second.GetMax()[0], 1.15, 1e-6);
    EXPECT_NEAR(second.GetMax()[1], 0.15, 1e-6);

    const std::vector<SceneGuides::Guide> guides = SceneGuides::buildGuides(stage, prims, PXR_NS::UsdTimeCode::Default(), kLength);
    ASSERT_EQ(guides.size(), 2u);
    EXPECT_EQ(guides[0].segments.size(), 24u);
    EXPECT_TRUE(hasPoint(guides[0].segments, GfVec3d(-0.05, -0.05, -0.05)));
    EXPECT_TRUE(hasPoint(guides[0].segments, GfVec3d(0.15, 0.15, 0.15)));
}

TEST(SceneGuides, VolumeWithMissingFileHasNoGuide)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineVolume(stage, "/Missing", NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb", "density");

    const std::vector<SceneGuides::GuidePrim> prims = SceneGuides::findGuidePrims(stage);
    ASSERT_EQ(prims.size(), 1u);
    EXPECT_TRUE(SceneGuides::computeVolumeFileBounds(stage->GetPrimAtPath(PXR_NS::SdfPath("/Missing")), PXR_NS::UsdTimeCode::Default()).IsEmpty());
    EXPECT_TRUE(SceneGuides::buildGuides(stage, prims, PXR_NS::UsdTimeCode::Default(), kLength).empty());
}

TEST(SceneGuides, HitVolumeTakesTheNearestBoxTheRayEnters)
{
    SceneGuides::Guide back;
    back.path = "/Back";
    back.kind = SceneGuides::eGuideKindVolume;
    back.bounds = PXR_NS::GfBBox3d(PXR_NS::GfRange3d(GfVec3d(-1., -1., -12.), GfVec3d(1., 1., -8.)));
    SceneGuides::Guide front = back;
    front.path = "/Front";
    front.bounds = PXR_NS::GfBBox3d(PXR_NS::GfRange3d(GfVec3d(-1., -1., -6.), GfVec3d(1., 1., -4.)));
    // A line guide crossing the ray, which hitVolume ignores.
    SceneGuides::Guide line;
    line.path = "/Line";
    line.segments = { GfVec3d(-1., 0., -2.), GfVec3d(1., 0., -2.) };
    const std::vector<SceneGuides::Guide> guides = { back, line, front };

    GfVec3d enter, exit;
    EXPECT_EQ(SceneGuides::hitVolume(PXR_NS::GfRay(GfVec3d(0., 0., 0.), GfVec3d(0., 0., -1.)), guides, &enter, &exit), 2);
    EXPECT_LT((enter - GfVec3d(0., 0., -4.)).GetLength(), 1e-6);
    EXPECT_LT((exit - GfVec3d(0., 0., -6.)).GetLength(), 1e-6);
    // From inside a box, it is entered where the ray starts.
    EXPECT_EQ(SceneGuides::hitVolume(PXR_NS::GfRay(GfVec3d(0., 0., -9.), GfVec3d(0., 0., -1.)), guides, &enter, &exit), 0);
    EXPECT_LT((enter - GfVec3d(0., 0., -9.)).GetLength(), 1e-6);
    // Boxes behind the ray's start and off to the side are missed.
    EXPECT_EQ(SceneGuides::hitVolume(PXR_NS::GfRay(GfVec3d(0., 0., -13.), GfVec3d(0., 0., -1.)), guides, &enter, &exit), -1);
    EXPECT_EQ(SceneGuides::hitVolume(PXR_NS::GfRay(GfVec3d(5., 0., 0.), GfVec3d(0., 0., -1.)), guides, &enter, &exit), -1);
}

TEST(SceneGuides, ATimeSampledFilePathGivesEachTimeItsFilesBox)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineSphereSequence(stage, "/Sphere");
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Sphere"));

    const PXR_NS::GfRange3d frame1 = SceneGuides::computeVolumeFileBounds(prim, PXR_NS::UsdTimeCode(1.));
    const PXR_NS::GfRange3d frame2 = SceneGuides::computeVolumeFileBounds(prim, PXR_NS::UsdTimeCode(2.));
    ASSERT_FALSE(frame1.IsEmpty());
    ASSERT_FALSE(frame2.IsEmpty());
    EXPECT_NEAR(centreX(frame1), -0.625, 0.05);
    EXPECT_NEAR(centreX(frame2), 0.625, 0.05);

    const std::vector<SceneGuides::GuidePrim> prims = SceneGuides::findGuidePrims(stage);
    for (double time : { 1., 2. }) {
        const std::vector<SceneGuides::Guide> guides = SceneGuides::buildGuides(stage, prims, PXR_NS::UsdTimeCode(time), kLength);
        ASSERT_EQ(guides.size(), 1u) << time;
        EXPECT_NEAR(centreX(guides[0].bounds.GetRange()), centreX((time == 1.) ? frame1 : frame2), 1e-6) << time;
    }
}

// The worker signals a read after it has gone idle, so waitIdle() returning does not mean the
// callback has run.
static bool
waitForCount(const std::atomic<int>& count,
             int expected)
{
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (count.load() < expected && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return count.load() >= expected;
}

// Asked for a time not yet read, it answers the box last read for the volume and reads the new
// time's files on its own thread; a time read before is answered from what was read, until the
// stage changes.
TEST(SceneGuides, VolumeFileBoundsReadsEachTimeOffTheCallingThread)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineSphereSequence(stage, "/Sphere");
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Sphere"));
    const PXR_NS::GfRange3d frame1 = SceneGuides::computeVolumeFileBounds(prim, PXR_NS::UsdTimeCode(1.));
    const PXR_NS::GfRange3d frame2 = SceneGuides::computeVolumeFileBounds(prim, PXR_NS::UsdTimeCode(2.));
    ASSERT_NE(frame1, frame2);
    std::atomic<int> reads(0);
    std::atomic<int> landed(0);
    SceneGuides::VolumeFileBounds files(readerOf(stage, &reads), [&landed]() { ++landed; });

    // Never read: nothing to stand in.
    EXPECT_TRUE(files.bounds(prim, PXR_NS::UsdTimeCode(1.)).IsEmpty());
    files.waitIdle();
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(1.)), frame1);
    EXPECT_TRUE(waitForCount(landed, 1));
    EXPECT_EQ(landed.load(), 1);

    // Frame 1's box stands in until frame 2's lands.
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(2.)), frame1);
    files.waitIdle();
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(2.)), frame2);
    EXPECT_EQ(files.generation(), 2u);

    // Both times are kept.
    const int readsBefore = reads.load();
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(1.)), frame1);
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(2.)), frame2);
    files.waitIdle();
    EXPECT_EQ(reads.load(), readsBefore);

    // Guides built through it draw the box of their time.
    const std::vector<SceneGuides::GuidePrim> prims = SceneGuides::findGuidePrims(stage);
    for (double time : { 1., 2. }) {
        const std::vector<SceneGuides::Guide> guides = SceneGuides::buildGuides(stage, prims, PXR_NS::UsdTimeCode(time), kLength, &files);
        ASSERT_EQ(guides.size(), 1u) << time;
        EXPECT_EQ(guides[0].bounds.GetRange(), (time == 1.) ? frame1 : frame2) << time;
    }

    // A changed stage reads a time again, its old box standing in meanwhile.
    files.invalidate();
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(1.)), frame1);
    files.waitIdle();
    EXPECT_GT(reads.load(), readsBefore);
    EXPECT_EQ(files.bounds(prim, PXR_NS::UsdTimeCode(1.)), frame1);
}

namespace {
std::vector<std::string>
describe(const SceneGuides::GuideScan& scan)
{
    std::vector<std::string> lines;

    for (const SceneGuides::GuidePrim& prim : scan.guidePrims) {
        lines.push_back(prim.path.GetString() + " " + SceneGuides::getGuideKindName(prim.kind));
    }
    for (const PXR_NS::SdfPath& light : scan.lights) {
        lines.push_back(light.GetString() + " light");
    }

    return lines;
}

// /World/Top, a camera, then three payloads of a camera and a disk light each, the last instanced.
struct PayloadStage {
    // The payloads name the asset by its anonymous identifier, which resolves only while the layer
    // lives, so the asset is held for as long as the stage may load it.
    PXR_NS::SdfLayerRefPtr asset;
    PXR_NS::UsdStageRefPtr stage;
};

PayloadStage
openPayloadStage()
{
    PayloadStage opened;
    PXR_NS::SdfLayerRefPtr asset = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!asset->ImportFromString(R"(#usda 1.0
(
    defaultPrim = "Asset"
)
def Xform "Asset"
{
    def Camera "Cam"
    {
    }
    def DiskLight "Light"
    {
    }
}
)")) {
        return opened;
    }
    const std::string payload = "@" + asset->GetIdentifier() + "@";
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    const std::string text = std::string("#usda 1.0\n") + "def Xform \"World\"\n{\n"
        + "    def Camera \"Top\"\n    {\n    }\n"
        + "    def Xform \"A\" (\n        payload = " + payload + "\n    )\n    {\n    }\n"
        + "    def Xform \"B\" (\n        payload = " + payload + "\n    )\n    {\n    }\n"
        + "    def Xform \"C\" (\n        instanceable = true\n        payload = " + payload + "\n    )\n    {\n    }\n"
        + "}\n";
    if (!root->ImportFromString(text)) {
        return opened;
    }
    opened.asset = asset;
    opened.stage = PXR_NS::UsdStage::Open(root, PXR_NS::UsdStage::LoadNone);

    return opened;
}

void
loadAndUpdate(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& path,
              bool load,
              SceneGuides::GuideScan* scan)
{
    if (load) {
        stage->Load(path);
    } else {
        stage->Unload(path);
    }
    SceneGuides::replaceGuidesUnder(path, SceneGuides::scanGuidesUnder(stage->GetPrimAtPath(path)), scan);
}
} // anonymous namespace

TEST(SceneGuides, AScanKeptByLoadsAndUnloadsMatchesAScanOfTheWholeStage)
{
    const PayloadStage opened = openPayloadStage();
    const PXR_NS::UsdStageRefPtr& stage = opened.stage;
    ASSERT_TRUE(stage);
    SceneGuides::GuideScan scan = SceneGuides::scanGuidesUnder(stage->GetPseudoRoot());
    EXPECT_EQ(describe(scan), std::vector<std::string>({ "/World/Top camera" }));

    loadAndUpdate(stage, PXR_NS::SdfPath("/World/B"), true, &scan);
    EXPECT_EQ(describe(scan), describe(SceneGuides::scanGuidesUnder(stage->GetPseudoRoot())));
    EXPECT_EQ(scan.guidePrims.size(), std::size_t(3));
    loadAndUpdate(stage, PXR_NS::SdfPath("/World/C"), true, &scan);
    loadAndUpdate(stage, PXR_NS::SdfPath("/World/A"), true, &scan);
    EXPECT_EQ(describe(scan), describe(SceneGuides::scanGuidesUnder(stage->GetPseudoRoot())));
    EXPECT_EQ(scan.guidePrims.size(), std::size_t(7)) << "the instance's camera and light are inside instance proxies";
    EXPECT_EQ(scan.lights.size(), std::size_t(3));
    loadAndUpdate(stage, PXR_NS::SdfPath("/World/B"), false, &scan);
    EXPECT_EQ(describe(scan), describe(SceneGuides::scanGuidesUnder(stage->GetPseudoRoot())));
    EXPECT_EQ(scan.guidePrims.size(), std::size_t(5));

    std::vector<std::string> found;
    bool hasLights = false;
    for (const SceneGuides::GuidePrim& prim : SceneGuides::findGuidePrims(stage, &hasLights)) {
        found.push_back(prim.path.GetString() + " " + SceneGuides::getGuideKindName(prim.kind));
    }
    std::sort(found.begin(), found.end());
    std::vector<std::string> kept = describe(scan);
    kept.resize(scan.guidePrims.size());
    EXPECT_EQ(kept, found) << "the scan finds what findGuidePrims() finds";
    EXPECT_EQ(!scan.lights.empty(), hasLights);
}

TEST(SceneGuides, AScanOfAPrimTheTraversalDoesNotReachFindsNothing)
{
    const PayloadStage opened = openPayloadStage();
    const PXR_NS::UsdStageRefPtr& stage = opened.stage;
    ASSERT_TRUE(stage);
    EXPECT_TRUE(SceneGuides::scanGuidesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A"))).guidePrims.empty()) << "unloaded";
    stage->Load(PXR_NS::SdfPath("/World/A"));
    EXPECT_EQ(SceneGuides::scanGuidesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A"))).guidePrims.size(), std::size_t(2));
    stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).SetActive(false);
    EXPECT_TRUE(SceneGuides::scanGuidesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A"))).guidePrims.empty()) << "under an inactive prim";
    EXPECT_TRUE(SceneGuides::scanGuidesUnder(PXR_NS::UsdPrim()).guidePrims.empty());
}

TEST(SceneGuides, PathsSortInTheOrderATraversalMeetsThem)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    defineCamera(stage, "/World/Zeta/Cam", false);
    defineCamera(stage, "/World/Alpha/Cam", false);
    defineCamera(stage, "/World/Alpha/Inner/Cam", false);
    defineCamera(stage, "/Next", false);

    const std::vector<PXR_NS::SdfPath> sorted = SceneGuides::sortInTraversalOrder(stage,
                                                                                  { PXR_NS::SdfPath("/Next"), PXR_NS::SdfPath("/Missing"),
                                                                                    PXR_NS::SdfPath("/World/Alpha/Cam"), PXR_NS::SdfPath("/World/Alpha/Inner/Cam"),
                                                                                    PXR_NS::SdfPath("/World/Zeta/Cam") });
    std::vector<std::string> paths;
    for (const PXR_NS::SdfPath& path : sorted) {
        paths.push_back(path.GetString());
    }
    std::vector<std::string> traversed;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomCamera>()) {
            traversed.push_back(prim.GetPath().GetString());
        }
    }
    traversed.push_back("/Missing");
    EXPECT_EQ(paths, traversed);
    EXPECT_EQ(paths.front(), "/World/Zeta/Cam") << "sibling order, not path order";
}
