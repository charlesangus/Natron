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
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <pxr/usd/usdLux/diskLight.h>

#include "Engine/Nodes/Generator/LensFlareUsdLights.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
constexpr double kWidth = 300.;
constexpr double kHeight = 200.;
constexpr double kFps = 24.;
const char* const kCamera = "/Cam";

// A camera at the origin looking down -Z with a 36 x 24 mm aperture behind a 50 mm lens, the
// format's aspect: at distance d its frame is d * 36 / 50 wide.
PXR_NS::UsdStageRefPtr
cameraStage(const std::string& tag,
            PXR_NS::SdfLayerRefPtr* layer,
            float verticalAperture = 24.f)
{
    *layer = SceneOps::createNodeLayer(tag);
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(*layer);
    PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath(kCamera));
    camera.CreateFocalLengthAttr().Set(50.f);
    camera.CreateHorizontalApertureAttr().Set(36.f);
    camera.CreateVerticalApertureAttr().Set(verticalAperture);

    return stage;
}

PXR_NS::UsdLuxSphereLight
sphereAt(const PXR_NS::UsdStageRefPtr& stage,
         const std::string& path,
         const PXR_NS::GfVec3d& position)
{
    PXR_NS::UsdLuxSphereLight light = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath(path));
    light.CreateRadiusAttr().Set(0.1f);
    light.CreateIntensityAttr().Set(5.f);
    light.AddTranslateOp().Set(position);

    return light;
}

ScenePayload
payload(const PXR_NS::SdfLayerRefPtr& layer,
        unsigned long long hash)
{
    return SceneOps::appendLayer(ScenePayload(), layer, hash);
}

LensFlareUsdLights::Settings
settingsAt(double frame)
{
    LensFlareUsdLights::Settings settings;
    settings.frame = frame;
    settings.framesPerSecond = kFps;
    settings.format = RectD(0., 0., kWidth, kHeight);

    return settings;
}

const LensFlareUsdLights::Light*
findLight(const LensFlareUsdLights::Result& result,
          const std::string& path)
{
    for (const LensFlareUsdLights::Light& light : result.lights) {
        if (light.path == path) {
            return &light;
        }
    }

    return nullptr;
}

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::printf("[  SKIPPED ] Storm: %s\n", error.c_str());

    return true;
}

// A 2 x 2 rect light 10 in front of the camera, facing it, and with wall, a double-sided quad 5 in
// front of the camera hiding the half of it left of the axis.
PXR_NS::UsdStageRefPtr
rectBehindWall(bool wall,
               PXR_NS::SdfLayerRefPtr* layer)
{
    PXR_NS::UsdStageRefPtr stage = cameraStage(wall ? "LensFlareUsdLightsWall" : "LensFlareUsdLightsNoWall", layer);
    PXR_NS::UsdLuxRectLight rect = PXR_NS::UsdLuxRectLight::Define(stage, PXR_NS::SdfPath("/Rect"));
    rect.CreateWidthAttr().Set(2.f);
    rect.CreateHeightAttr().Set(2.f);
    rect.CreateIntensityAttr().Set(5.f);
    rect.AddTranslateOp().Set(PXR_NS::GfVec3d(0., 0., -10.));
    if (wall) {
        PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/Wall"));
        PXR_NS::VtArray<PXR_NS::GfVec3f> points = {
            PXR_NS::GfVec3f(-10.f, -10.f, -5.f),
            PXR_NS::GfVec3f(0.f, -10.f, -5.f),
            PXR_NS::GfVec3f(0.f, 10.f, -5.f),
            PXR_NS::GfVec3f(-10.f, 10.f, -5.f),
        };
        mesh.CreatePointsAttr().Set(points);
        mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtArray<int> { 4 });
        mesh.CreateFaceVertexIndicesAttr().Set(PXR_NS::VtArray<int> { 0, 1, 2, 3 });
        mesh.CreateDoubleSidedAttr().Set(true);
        mesh.CreateExtentAttr().Set(PXR_NS::VtArray<PXR_NS::GfVec3f> { PXR_NS::GfVec3f(-10.f, -10.f, -5.f), PXR_NS::GfVec3f(0.f, 10.f, -5.f) });
    }

    return stage;
}

// USDRender's depth.Z of the scene through the camera over the test format, bottom row first.
bool
renderDepth(const PXR_NS::UsdStageRefPtr& stage,
            const ScenePayload& scene,
            std::vector<float>* depth,
            std::string* error)
{
    static const int owner = 0;
    HydraRender::Request request;
    request.owner = &owner;
    request.scene = scene;
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = (int)kWidth;
    request.height = (int)kHeight;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(kCamera), request.time, kWidth / kHeight, HydraRender::eFitModeExpand, &request.frustum, error)) {
        return false;
    }
    request.camera = PXR_NS::SdfPath(kCamera);
    request.fit = HydraRender::eFitModeExpand;
    request.pixelAspect = 1.;
    HydraRender::Result result;
    if (!HydraRender::render(request, &result, error)) {
        return false;
    }
    *depth = result.depth;

    return depth->size() == (std::size_t)kWidth * (std::size_t)kHeight;
}

LensFlareUsdLights::DepthSampler
samplerOver(const std::vector<float>& depth)
{
    return [&depth](double x, double y) -> float {
        const int px = (int)std::floor(x);
        const int py = (int)std::floor(y);
        if ((px < 0) || (py < 0) || (px >= (int)kWidth) || (py >= (int)kHeight)) {
            return std::numeric_limits<float>::infinity();
        }

        return depth[(std::size_t)py * (std::size_t)kWidth + (std::size_t)px];
    };
}
} // anonymous namespace

TEST(LensFlareUsdLights, ASphereLightOnTheCameraAxisLandsAtTheFormatCentre)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsAxis", &layer);
    sphereAt(stage, "/Light", PXR_NS::GfVec3d(0., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70001ULL), settingsAt(1.), &result, &error)) << error;
    EXPECT_EQ(std::string(kCamera), result.cameraPath);
    ASSERT_EQ(1u, result.lights.size());
    const LensFlareUsdLights::Light& light = result.lights.front();
    EXPECT_EQ("/Light", light.path);
    EXPECT_NEAR(0.5 * kWidth, light.x, 1e-6);
    EXPECT_NEAR(0.5 * kHeight, light.y, 1e-6);
    EXPECT_NEAR(10., light.depth, 1e-9);
    EXPECT_NEAR(0., light.direction[0], 1e-9);
    EXPECT_NEAR(0., light.direction[1], 1e-9);
    EXPECT_NEAR(1., light.direction[2], 1e-9);
    EXPECT_NEAR(5., light.intensity, 1e-9);
    EXPECT_EQ((std::size_t)kLensFlareDefaultOcclusionSamples, light.samples.size());
}

TEST(LensFlareUsdLights, AnAnimatedLightMovesBetweenFrames)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsAnimated", &layer);
    PXR_NS::UsdLuxSphereLight light = PXR_NS::UsdLuxSphereLight::Define(stage, PXR_NS::SdfPath("/Light"));
    light.CreateIntensityAttr().Set(5.f);
    PXR_NS::UsdGeomXformOp translate = light.AddTranslateOp();
    translate.Set(PXR_NS::GfVec3d(0., 0., -10.), PXR_NS::UsdTimeCode(1.));
    translate.Set(PXR_NS::GfVec3d(2., 0., -10.), PXR_NS::UsdTimeCode(10.));
    const ScenePayload scene = payload(layer, 0x1a70002ULL);

    LensFlareUsdLights::Result first;
    LensFlareUsdLights::Result last;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(scene, settingsAt(1.), &first, &error)) << error;
    ASSERT_TRUE(LensFlareUsdLights::collect(scene, settingsAt(10.), &last, &error)) << error;
    ASSERT_EQ(1u, first.lights.size());
    ASSERT_EQ(1u, last.lights.size());
    EXPECT_NEAR(0.5 * kWidth, first.lights.front().x, 1e-6);
    // At 10 the frame is 7.2 wide, so 2 right of the axis is 2 / 3.6 of the half width.
    EXPECT_NEAR(0.5 * kWidth * (1. + 2. / 3.6), last.lights.front().x, 1e-6);
    EXPECT_NEAR(0.5 * kHeight, last.lights.front().y, 1e-6);
    EXPECT_GT(last.lights.front().direction[0], 0.);
}

TEST(LensFlareUsdLights, OneMoreStopOfExposureDoublesTheIntensity)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsExposure", &layer);
    sphereAt(stage, "/Plain", PXR_NS::GfVec3d(-1., 0., -10.));
    PXR_NS::UsdLuxSphereLight exposed = sphereAt(stage, "/Exposed", PXR_NS::GfVec3d(1., 0., -10.));
    exposed.CreateExposureAttr().Set(1.f);

    LensFlareUsdLights::Settings settings = settingsAt(1.);
    settings.intensityScale = 3.;
    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70003ULL), settings, &result, &error)) << error;
    const LensFlareUsdLights::Light* plain = findLight(result, "/Plain");
    const LensFlareUsdLights::Light* doubled = findLight(result, "/Exposed");
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(doubled != nullptr);
    EXPECT_NEAR(15., plain->intensity, 1e-9);
    EXPECT_NEAR(2. * plain->intensity, doubled->intensity, 1e-9);
}

TEST(LensFlareUsdLights, ColourAndColourTemperatureMakeTheTint)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsColour", &layer);
    PXR_NS::UsdLuxSphereLight coloured = sphereAt(stage, "/Coloured", PXR_NS::GfVec3d(0., 0., -10.));
    coloured.CreateColorAttr().Set(PXR_NS::GfVec3f(1.f, 0.5f, 0.25f));
    PXR_NS::UsdLuxSphereLight warm = sphereAt(stage, "/Warm", PXR_NS::GfVec3d(0., 1., -10.));
    warm.CreateEnableColorTemperatureAttr().Set(true);
    warm.CreateColorTemperatureAttr().Set(3000.f);

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70004ULL), settingsAt(1.), &result, &error)) << error;
    const LensFlareUsdLights::Light* colouredLight = findLight(result, "/Coloured");
    const LensFlareUsdLights::Light* warmLight = findLight(result, "/Warm");
    ASSERT_TRUE(colouredLight != nullptr);
    ASSERT_TRUE(warmLight != nullptr);
    EXPECT_NEAR(1., colouredLight->tint[0], 1e-6);
    EXPECT_NEAR(0.5, colouredLight->tint[1], 1e-6);
    EXPECT_NEAR(0.25, colouredLight->tint[2], 1e-6);
    EXPECT_GT(warmLight->tint[0], warmLight->tint[2]);
}

TEST(LensFlareUsdLights, ALightBehindTheCameraGivesNoFlare)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsBehind", &layer);
    sphereAt(stage, "/Behind", PXR_NS::GfVec3d(0., 0., 5.));
    sphereAt(stage, "/Outside", PXR_NS::GfVec3d(50., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70005ULL), settingsAt(1.), &result, &error)) << error;
    EXPECT_TRUE(findLight(result, "/Behind") == nullptr);
    const LensFlareUsdLights::Light* outside = findLight(result, "/Outside");
    ASSERT_TRUE(outside != nullptr);
    EXPECT_GT(outside->x, kWidth);
}

TEST(LensFlareUsdLights, DistantAndDomeLightsAreSkipped)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsSkipped", &layer);
    PXR_NS::UsdLuxDistantLight::Define(stage, PXR_NS::SdfPath("/Sun"));
    PXR_NS::UsdLuxDomeLight::Define(stage, PXR_NS::SdfPath("/Sky"));
    sphereAt(stage, "/Light", PXR_NS::GfVec3d(0., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70006ULL), settingsAt(1.), &result, &error)) << error;
    ASSERT_EQ(1u, result.lights.size());
    EXPECT_EQ("/Light", result.lights.front().path);
}

TEST(LensFlareUsdLights, LightPatternChoosesTheLights)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsPattern", &layer);
    sphereAt(stage, "/Key", PXR_NS::GfVec3d(-1., 0., -10.));
    sphereAt(stage, "/Fill", PXR_NS::GfVec3d(1., 0., -10.));

    LensFlareUsdLights::Settings settings = settingsAt(1.);
    settings.pattern = "/Key";
    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70007ULL), settings, &result, &error)) << error;
    ASSERT_EQ(1u, result.lights.size());
    EXPECT_EQ("/Key", result.lights.front().path);
}

TEST(LensFlareUsdLights, TheCameraDrivesTheSensorSize)
{
    PXR_NS::SdfLayerRefPtr layer;
    // A square aperture expanded to the 3:2 format is 1.5 times as wide as it is high.
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsSensor", &layer, 36.f);
    sphereAt(stage, "/Light", PXR_NS::GfVec3d(0., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70008ULL), settingsAt(1.), &result, &error)) << error;
    EXPECT_NEAR(54., result.sensorWidthMm, 1e-4);
}

TEST(LensFlareUsdLights, ASceneWithNoCameraIsAnError)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("LensFlareUsdLightsNoCamera");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    sphereAt(stage, "/Light", PXR_NS::GfVec3d(0., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    EXPECT_FALSE(LensFlareUsdLights::collect(payload(layer, 0x1a70009ULL), settingsAt(1.), &result, &error));
    EXPECT_FALSE(error.empty());
}

TEST(LensFlareUsdLights, APointLightHasOneSampleAndADiskLightHasOcclusionSamples)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsSamples", &layer);
    PXR_NS::UsdLuxSphereLight point = sphereAt(stage, "/Point", PXR_NS::GfVec3d(-1., 0., -10.));
    point.CreateTreatAsPointAttr().Set(true);
    PXR_NS::UsdLuxDiskLight disk = PXR_NS::UsdLuxDiskLight::Define(stage, PXR_NS::SdfPath("/Disk"));
    disk.CreateRadiusAttr().Set(1.f);
    disk.AddTranslateOp().Set(PXR_NS::GfVec3d(1., 0., -10.));

    LensFlareUsdLights::Settings settings = settingsAt(1.);
    settings.occlusionSamples = 16;
    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a7000aULL), settings, &result, &error)) << error;
    const LensFlareUsdLights::Light* pointLight = findLight(result, "/Point");
    const LensFlareUsdLights::Light* diskLight = findLight(result, "/Disk");
    ASSERT_TRUE(pointLight != nullptr);
    ASSERT_TRUE(diskLight != nullptr);
    EXPECT_EQ(1u, pointLight->samples.size());
    ASSERT_EQ(16u, diskLight->samples.size());
    for (const LensFlareUsdLights::Sample& sample : diskLight->samples) {
        EXPECT_NEAR(10., sample.depth, 1e-9);
    }
}

TEST(LensFlareUsdLights, ShapedLightsHaveTheAngularRadiusOfTheirShape)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsSizes", &layer);
    PXR_NS::UsdLuxSphereLight point = sphereAt(stage, "/Point", PXR_NS::GfVec3d(-1., 0., -10.));
    point.CreateTreatAsPointAttr().Set(true);
    sphereAt(stage, "/Sphere", PXR_NS::GfVec3d(0., 1., -10.));
    PXR_NS::UsdLuxDiskLight disk = PXR_NS::UsdLuxDiskLight::Define(stage, PXR_NS::SdfPath("/Disk"));
    disk.CreateRadiusAttr().Set(1.f);
    disk.AddTranslateOp().Set(PXR_NS::GfVec3d(1., 0., -10.));

    // The size does not depend on how many points the occlusion test samples, down to one.
    for (const int occlusionSamples : { 16, 1 }) {
        SCOPED_TRACE(occlusionSamples);
        LensFlareUsdLights::Settings settings = settingsAt(1.);
        settings.occlusionSamples = occlusionSamples;
        LensFlareUsdLights::Result result;
        std::string error;
        ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a70010ULL), settings, &result, &error)) << error;
        const LensFlareUsdLights::Light* pointLight = findLight(result, "/Point");
        const LensFlareUsdLights::Light* sphereLight = findLight(result, "/Sphere");
        const LensFlareUsdLights::Light* diskLight = findLight(result, "/Disk");
        ASSERT_TRUE(pointLight != nullptr);
        ASSERT_TRUE(sphereLight != nullptr);
        ASSERT_TRUE(diskLight != nullptr);
        EXPECT_EQ(0., pointLight->angularRadius);
        // About radius / distance: the camera sees the 0.1 sphere and the 1 disk from about 10 away.
        EXPECT_NEAR(0.01, sphereLight->angularRadius, 0.001);
        EXPECT_NEAR(0.1, diskLight->angularRadius, 0.01);
        EXPECT_EQ((size_t)occlusionSamples, diskLight->samples.size());
    }
}

TEST(LensFlareUsdLights, WithNoDepthNothingIsHidden)
{
    LensFlareUsdLights::Light light;
    light.samples.resize(8);
    for (LensFlareUsdLights::Sample& sample : light.samples) {
        sample.depth = 10.;
    }
    EXPECT_EQ(1., LensFlareUsdLights::visibleFraction(light, LensFlareUsdLights::DepthSampler(), 0.01));
}

TEST(LensFlareUsdLights, TheToleranceKeepsALightsOwnSurfaceFromHidingIt)
{
    LensFlareUsdLights::Light light;
    light.samples.resize(4);
    for (LensFlareUsdLights::Sample& sample : light.samples) {
        sample.depth = 10.;
    }
    const LensFlareUsdLights::DepthSampler surface = [](double, double) -> float { return 9.95f; };
    const LensFlareUsdLights::DepthSampler nearer = [](double, double) -> float { return 9.f; };
    EXPECT_EQ(1., LensFlareUsdLights::visibleFraction(light, surface, 0.01));
    EXPECT_EQ(0., LensFlareUsdLights::visibleFraction(light, nearer, 0.01));
}

TEST(LensFlareUsdLights, AWallInFrontOfHalfARectLightHalvesIt)
{
    if (skipWithoutGL()) {
        return;
    }
    for (const bool wall : { true, false }) {
        PXR_NS::SdfLayerRefPtr layer;
        const PXR_NS::UsdStageRefPtr stage = rectBehindWall(wall, &layer);
        const ScenePayload scene = payload(layer, wall ? 0x1a7000bULL : 0x1a7000cULL);

        LensFlareUsdLights::Result result;
        std::string error;
        ASSERT_TRUE(LensFlareUsdLights::collect(scene, settingsAt(1.), &result, &error)) << error;
        const LensFlareUsdLights::Light* rect = findLight(result, "/Rect");
        ASSERT_TRUE(rect != nullptr);
        ASSERT_EQ((std::size_t)kLensFlareDefaultOcclusionSamples, rect->samples.size());

        std::vector<float> depth;
        ASSERT_TRUE(renderDepth(stage, scene, &depth, &error)) << error;
        const double fraction = LensFlareUsdLights::visibleFraction(*rect, samplerOver(depth), kLensFlareDefaultOcclusionTolerance);
        if (wall) {
            EXPECT_NEAR(0.5, fraction, 1. / kLensFlareDefaultOcclusionSamples) << "behind the wall";
        } else {
            EXPECT_EQ(1., fraction) << "with no wall";
        }
    }
}

TEST(LensFlareUsdLights, ALightOnAPixelEdgeBehindAWallIsHidden)
{
    // On the axis of an even format a point light lands exactly between four pixels.
    LensFlareUsdLights::Light light;
    light.x = kWidth / 2.;
    light.y = kHeight / 2.;
    light.depth = 10.;
    LensFlareUsdLights::Sample sample;
    sample.x = light.x;
    sample.y = light.y;
    sample.depth = light.depth;
    light.samples.push_back(sample);
    const std::vector<LensFlareUsdLights::Light> lights(1, light);

    RectD bounds;
    ASSERT_TRUE(LensFlareUsdLights::sampleBounds(lights, &bounds));
    EXPECT_TRUE(bounds.toPixelEnclosing(0, 1.).isNull()) << "the samples alone bound no pixel";

    for (const unsigned int level : { 0u, 1u }) {
        for (const double par : { 1., 2. }) {
            RectD region;
            ASSERT_TRUE(LensFlareUsdLights::depthRegion(lights, par, level, &region));
            const RectI pixels = region.toPixelEnclosing(level, par);
            const double pixelHeight = (double)(1u << level);
            const double pixelWidth = pixelHeight * par;
            const int px = (int)std::floor(light.x / pixelWidth);
            const int py = (int)std::floor(light.y / pixelHeight);
            ASSERT_FALSE(pixels.isNull()) << "level " << level << ", par " << par;
            EXPECT_TRUE(pixels.contains(px, py)) << "level " << level << ", par " << par;

            // A wall 5 in front of the camera fills the fetched pixels; there is no depth outside them.
            const LensFlareUsdLights::DepthSampler fetched = [&](double x,
                                                                 double y) -> float {
                return pixels.contains((int)std::floor(x / pixelWidth), (int)std::floor(y / pixelHeight)) ? 5.f : std::numeric_limits<float>::infinity();
            };
            EXPECT_EQ(0., LensFlareUsdLights::visibleFraction(light, fetched, kLensFlareDefaultOcclusionTolerance)) << "level " << level << ", par " << par;
        }
    }
}

TEST(LensFlareUsdLights, TheCacheKeepsNoAbortedAnswerAndAnAnswerPerFrame)
{
    LensFlareUsdLights::Cache cache(2);
    const auto keyAt = [](double time) {
        LensFlareUsdLights::Cache::Key key;
        key.hash = 0x1a7000dULL;
        key.time = time;
        key.format = RectD(0., 0., kWidth, kHeight);

        return key;
    };
    LensFlareUsdLights::OutcomeEnum outcome = LensFlareUsdLights::eOutcomeOk;
    LensFlareUsdLights::Result result;
    std::string error;

    cache.store(keyAt(1.), LensFlareUsdLights::eOutcomeAborted, LensFlareUsdLights::Result(), std::string());
    EXPECT_FALSE(cache.find(keyAt(1.), &outcome, &result, &error)) << "an aborted evaluation is retried";

    cache.store(keyAt(1.), LensFlareUsdLights::eOutcomeFailed, LensFlareUsdLights::Result(), "failed");
    ASSERT_TRUE(cache.find(keyAt(1.), &outcome, &result, &error));
    EXPECT_EQ(LensFlareUsdLights::eOutcomeFailed, outcome);
    EXPECT_EQ(std::string("failed"), error);

    LensFlareUsdLights::Result lit;
    lit.sensorWidthMm = 36.;
    cache.store(keyAt(2.), LensFlareUsdLights::eOutcomeOk, lit, std::string());
    EXPECT_TRUE(cache.find(keyAt(1.), &outcome, &result, &error)) << "another frame keeps its answer";
    ASSERT_TRUE(cache.find(keyAt(2.), &outcome, &result, &error));
    EXPECT_EQ(LensFlareUsdLights::eOutcomeOk, outcome);
    EXPECT_EQ(36., result.sensorWidthMm);

    cache.store(keyAt(3.), LensFlareUsdLights::eOutcomeOk, lit, std::string());
    EXPECT_FALSE(cache.find(keyAt(1.), &outcome, &result, &error)) << "the oldest answer goes past the capacity";
    EXPECT_TRUE(cache.find(keyAt(2.), &outcome, &result, &error));
    EXPECT_TRUE(cache.find(keyAt(3.), &outcome, &result, &error));
}

TEST(LensFlareUsdLights, AnInvisibleLightGivesNoFlare)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsInvisible", &layer);
    sphereAt(stage, "/Shown", PXR_NS::GfVec3d(-1., 0., -10.));
    sphereAt(stage, "/Hidden/Light", PXR_NS::GfVec3d(1., 0., -10.));
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Hidden")).MakeInvisible();

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a7000eULL), settingsAt(1.), &result, &error)) << error;
    EXPECT_TRUE(findLight(result, "/Shown") != nullptr);
    EXPECT_TRUE(findLight(result, "/Hidden/Light") == nullptr);
}

TEST(LensFlareUsdLights, TheRenderSettingsPrimChoosesTheDefaultCameraAndItsConform)
{
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = cameraStage("LensFlareUsdLightsRenderSettings", &layer);
    PXR_NS::UsdGeomCamera shot = PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath("/Shot"));
    shot.CreateFocalLengthAttr().Set(50.f);
    shot.CreateHorizontalApertureAttr().Set(36.f);
    shot.CreateVerticalApertureAttr().Set(30.f);
    PXR_NS::UsdRenderSettings settings = PXR_NS::UsdRenderSettings::Define(stage, PXR_NS::SdfPath("/Render/Settings"));
    ASSERT_TRUE(settings.CreateCameraRel().SetTargets(PXR_NS::SdfPathVector { shot.GetPath() }));
    ASSERT_TRUE(settings.CreateAspectRatioConformPolicyAttr().Set(PXR_NS::UsdRenderTokens->adjustApertureHeight));
    ASSERT_TRUE(stage->SetMetadata(PXR_NS::UsdRenderTokens->renderSettingsPrimPath, std::string("/Render/Settings")));
    sphereAt(stage, "/Light", PXR_NS::GfVec3d(0., 0., -10.));

    LensFlareUsdLights::Result result;
    std::string error;
    ASSERT_TRUE(LensFlareUsdLights::collect(payload(layer, 0x1a7000fULL), settingsAt(1.), &result, &error)) << error;
    EXPECT_EQ(std::string("/Shot"), result.cameraPath);
    // Its width kept, where expanding the 36 x 30 aperture to the format would widen it to 45.
    EXPECT_NEAR(36., result.sensorWidthMm, 1e-6);
}
