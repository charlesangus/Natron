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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "FlatExrReader.h"
#include "OfxTestPlugins/natronTest/NatronTestPluginIDs.h"
#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"
#endif

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/EffectInstance.h"
#include "Engine/GpuContext.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepFromImage.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HeadlessGLContext.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Nodes/Scene/Utility/UtilityCryptomatte.h"
#include "Engine/Nodes/Scene/Utility/UtilityDeepBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderPass.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/Native/NativeGpuParity.h"
#include "ofxNatron.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AbortableRenderInfo.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuPipelineCache.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/Image.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Gpu/GpuTestDevice.h"
#endif

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const char* const kInstancerFixture = NATRON_TESTS_FIXTURES_DIR "/scene-instancer-prototypes.usda";
const char* const kPurposeFixture = NATRON_TESTS_FIXTURES_DIR "/scene-purposes.usda";
const char* const kNestedInstancesFixture = NATRON_TESTS_FIXTURES_DIR "/scene-nested-instances.usda";
const int kWidth = 200;
const int kHeight = 100;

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
    std::cout << "[  SKIPPED ] USDRender: " << error << std::endl;

    return true;
}

PXR_NS::GfVec2d
windowSize(const PXR_NS::UsdStageRefPtr& stage,
           double aspect,
           HydraRender::FitModeEnum fit)
{
    PXR_NS::GfFrustum frustum;
    std::string error;

    EXPECT_TRUE(HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), PXR_NS::UsdTimeCode(1), aspect, fit, &frustum, &error)) << error;

    return frustum.GetWindow().GetSize();
}

// Where a prim landed in a render: its pixel count and centroid, rows counted from the bottom.
struct Coverage {
    int count = 0;
    double x = 0.;
    double y = 0.;
    float minDepth = std::numeric_limits<float>::infinity();
    float maxDepth = -std::numeric_limits<float>::infinity();
    double red = 0.;
    double blue = 0.;
};

Coverage
coverageOf(const std::string& path,
           int width,
           int height,
           const std::vector<float>& primId,
           const std::vector<float>& depth,
           const std::vector<float>& rgba)
{
    Coverage c;
    const float id = HydraRender::hashToFloat(HydraRender::primPathHash(path));

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * (std::size_t)width + (std::size_t)x;
            if (std::memcmp(&primId[i], &id, sizeof(float)) != 0) {
                continue;
            }
            ++c.count;
            c.x += x;
            c.y += y;
            c.minDepth = std::min(c.minDepth, depth[i]);
            c.maxDepth = std::max(c.maxDepth, depth[i]);
            c.red += rgba[i * 4];
            c.blue += rgba[i * 4 + 2];
        }
    }
    if (c.count) {
        c.x /= c.count;
        c.y /= c.count;
    }

    return c;
}

HydraRender::Request
referenceRequest(const PXR_NS::UsdStageRefPtr& stage,
                 double frame,
                 const void* owner)
{
    HydraRender::Request request;
    std::string error;

    request.owner = owner;
    // The fixture file is the scene's one layer.
    request.scene = SceneOps::appendLayer(ScenePayload(), stage->GetRootLayer(), 1);
    request.time = PXR_NS::UsdTimeCode(frame);
    request.width = kWidth;
    request.height = kHeight;
    EXPECT_TRUE(HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, double(kWidth) / kHeight, HydraRender::eFitModeFill, &request.frustum, &error)) << error;

    return request;
}
} // anonymous namespace

namespace {
// Storm's default resolve keeps one MSAA sample per pixel, off the centre by a fraction of a pixel, so
// its depth moves with the surface's slope and no tolerance on depth alone separates that from a wrong
// ray. USDRenderSingleSampleTest therefore runs Storm with one sample, at the pixel's centre as a ray
// is. Float window depth then leaves a worst difference of 1.2e-6 on the reference scene.
const double kCentreDepthTolerance = 1e-5;

// A centre within rounding of a silhouette can land either side of it, as Storm's fill rule and the
// ray's test need not agree there: 0 pixels on the reference scene and 4 on the nested instances. A
// sampling shift disagrees along whole edges, 26 pixels already for the offset of Storm's MSAA sample.
const std::size_t kSilhouetteTies = 8;

bool
sameBits(float a,
         float b)
{
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

// Holds a render's depth and primId to single-sample Storm's on every pixel, and returns how many
// pixels hit the same prim in both.
std::size_t
expectMatchesSingleSampleStorm(const std::vector<float>& stormDepth,
                               const std::vector<float>& stormPrimId,
                               const std::vector<float>& depth,
                               const std::vector<float>& primId)
{
    std::size_t compared = 0;
    std::size_t primIdFailures = 0;
    std::size_t depthFailures = 0;
    double worst = 0.;

    for (std::size_t i = 0; i < stormDepth.size(); ++i) {
        if (!sameBits(primId[i], stormPrimId[i])) {
            ++primIdFailures;
            continue;
        }
        if (!std::isfinite(stormDepth[i]) && !std::isfinite(depth[i])) {
            continue;
        }
        ++compared;

        const double relative = std::fabs((double)depth[i] - stormDepth[i]) / std::max(std::fabs((double)depth[i]), std::fabs((double)stormDepth[i]));

        worst = std::max(worst, relative);
        if (!(relative <= kCentreDepthTolerance)) {
            ++depthFailures;
        }
    }
    EXPECT_LE(primIdFailures, kSilhouetteTies);
    EXPECT_EQ(0u, depthFailures) << "worst relative depth difference " << worst;
    std::cout << "[ depth  ] " << compared << " pixels, worst relative difference from Storm " << worst << ", " << primIdFailures << " primId differences" << std::endl;

    return compared;
}

std::set<std::string>
primsIn(const std::vector<float>& primId,
        const std::vector<std::string>& candidates)
{
    std::set<std::string> shown;

    for (const std::string& path : candidates) {
        const float value = HydraRender::hashToFloat(HydraRender::primPathHash(path));
        for (const float pixel : primId) {
            if (sameBits(pixel, value)) {
                shown.insert(path);
                break;
            }
        }
    }

    return shown;
}

// Each instance of the nested fixture has its own side of the frame, so a flattened list in the wrong
// order names a wrong instance's path at these pixels.
void
expectNestedInstancesInPlace(const HydraRender::Result& result)
{
    const std::vector<std::string> paths = { "/World/Zed/Upper/Geo", "/World/Zed/Lower/Geo", "/World/Alpha/Upper/Geo", "/World/Alpha/Lower/Geo" };

    for (const std::string& path : paths) {
        EXPECT_EQ(1u, result.primPaths.count(HydraRender::primPathHash(path))) << path;
    }
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float value = result.primId[(std::size_t)y * kWidth + x];
            if (sameBits(value, 0.f)) {
                continue;
            }
            std::uint32_t hash = 0;
            std::memcpy(&hash, &value, sizeof(hash));
            const std::map<std::uint32_t, std::string>::const_iterator found = result.primPaths.find(hash);
            ASSERT_TRUE(found != result.primPaths.end()) << "pixel " << x << ", " << y;
            const std::string& path = found->second;
            ASSERT_EQ(x < kWidth / 2, path.rfind("/World/Zed/", 0) == 0) << path << " at " << x << ", " << y;
            ASSERT_EQ(y >= kHeight / 2, path.find("/Upper/") != std::string::npos) << path << " at " << x << ", " << y;
        }
    }
}
} // anonymous namespace

TEST(USDRenderHeadless, AMissingEGLLibraryIsAClearError)
{
    std::string error;
    std::unique_ptr<HeadlessGLContext> context = HeadlessGLContext::create(&error, "libNatronNoSuchEGL.so.1");

    EXPECT_FALSE(context != nullptr);
    EXPECT_NE(std::string::npos, error.find("OpenGL 4.5")) << error;
    EXPECT_NE(std::string::npos, error.find("no EGL library")) << error;
}

TEST(USDRenderPrimId, HashesAreCryptomattesAndAlwaysFiniteNormalFloats)
{
    // MurmurHash3_x86_32 with seed 0, as Cryptomatte hashes names.
    EXPECT_EQ(0x248bfa47u, HydraRender::primPathHash("hello"));
    // The empty string hashes to 0, whose exponent is that of a denormal: Cryptomatte flips a bit.
    EXPECT_EQ(0x00800000u, HydraRender::primPathHash(""));
    for (int i = 0; i < 2000; ++i) {
        const std::uint32_t hash = HydraRender::primPathHash("/World/Prim" + std::to_string(i));
        const float value = HydraRender::hashToFloat(hash);
        EXPECT_TRUE(std::isnormal(value)) << i;
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        EXPECT_EQ(hash, bits);
    }
}

// A material whose only authored shading is for another renderer is named. One with a surface or
// a volume for this renderer is no warning.
TEST(DelegateSupport, AMaterialWithNoSurfaceForTheRendererIsNamed)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(R"usda(#usda 1.0
def Mesh "OtherSurface" (prepend apiSchemas = ["MaterialBindingAPI"])
{
    rel material:binding = </Looks/OtherSurface>
}
def Mesh "OwnSurface" (prepend apiSchemas = ["MaterialBindingAPI"])
{
    rel material:binding = </Looks/OwnSurface>
}
def Mesh "VolumeAlone" (prepend apiSchemas = ["MaterialBindingAPI"])
{
    rel material:binding = </Looks/VolumeAlone>
}
def Scope "Looks"
{
    def Material "OtherSurface"
    {
        token outputs:moonray:surface.connect = </Looks/OtherSurface/Surface.outputs:out>
        def Shader "Surface"
        {
            uniform token info:id = "DwaBaseMaterial"
            token outputs:out
        }
    }
    def Material "OwnSurface"
    {
        token outputs:cycles:surface.connect = </Looks/OwnSurface/Diffuse.outputs:BSDF>
        def Shader "Diffuse"
        {
            uniform token info:id = "cycles_diffuse_bsdf"
            token outputs:BSDF
        }
    }
    def Material "VolumeAlone"
    {
        token outputs:cycles:volume.connect = </Looks/VolumeAlone/Volume.outputs:volume>
        def Shader "Volume"
        {
            uniform token info:id = "cycles_principled_volume"
            token outputs:volume
        }
    }
}
)usda"));
    DelegateSupport::Support support;
    support.primTypes = { PXR_NS::HdPrimTypeTokens->mesh, PXR_NS::HdPrimTypeTokens->material };
    support.materialRenderContexts = { PXR_NS::TfToken("cycles") };

    const std::string warning = DelegateSupport::warningText(stage, support, "Cycles");
    EXPECT_NE(std::string::npos, warning.find("finds no surface or volume")) << warning;
    EXPECT_NE(std::string::npos, warning.find("/Looks/OtherSurface")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("/Looks/OwnSurface")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("/Looks/VolumeAlone")) << warning;
}

TEST(USDRenderCamera, AnUnknownCameraIsAnErrorNamingItsPath)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    PXR_NS::GfFrustum frustum;
    std::string error;

    EXPECT_FALSE(HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Nope"), PXR_NS::UsdTimeCode(1), 2., HydraRender::eFitModeFill, &frustum, &error));
    EXPECT_NE(std::string::npos, error.find("/World/Nope")) << error;
    // A prim that is not a camera is no camera either.
    error.clear();
    EXPECT_FALSE(HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Box"), PXR_NS::UsdTimeCode(1), 2., HydraRender::eFitModeFill, &frustum, &error));
    EXPECT_NE(std::string::npos, error.find("/World/Box")) << error;

    const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
    ASSERT_EQ(1u, cameras.size());
    EXPECT_EQ("/World/Cam", cameras[0].GetString());
}

TEST(USDRenderCamera, FitModesConformTheApertureToTheFormat)
{
    // The fixture's camera has USD's default 20.955 x 15.2908 aperture, wider than square and
    // narrower than 2:1.
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const double tolerance = 1e-9;

    for (double aspect : { 1., 2. }) {
        for (HydraRender::FitModeEnum fit : { HydraRender::eFitModeFill, HydraRender::eFitModeHorizontal, HydraRender::eFitModeVertical }) {
            const PXR_NS::GfVec2d size = windowSize(stage, aspect, fit);
            EXPECT_NEAR(aspect, size[0] / size[1], tolerance) << aspect << " " << (int)fit;
        }
    }
    const PXR_NS::GfVec2d square[] = {
        windowSize(stage, 1., HydraRender::eFitModeFill), windowSize(stage, 1., HydraRender::eFitModeHorizontal), windowSize(stage, 1., HydraRender::eFitModeVertical)
    };
    // Square: Fill crops the width, as Vertical keeps the height; Horizontal extends the height.
    EXPECT_NEAR(square[0][0], square[2][0], tolerance);
    EXPECT_GT(square[1][0], square[0][0] * 1.3);
    const PXR_NS::GfVec2d wide[] = {
        windowSize(stage, 2., HydraRender::eFitModeFill), windowSize(stage, 2., HydraRender::eFitModeHorizontal), windowSize(stage, 2., HydraRender::eFitModeVertical)
    };
    // 2:1: Fill crops the height, as Horizontal keeps the width; Vertical extends the width.
    EXPECT_NEAR(wide[0][0], wide[1][0], tolerance);
    EXPECT_GT(wide[2][0], wide[0][0] * 1.4);
    // Horizontal keeps the aperture's width whatever the format.
    EXPECT_NEAR(square[1][0], wide[1][0], tolerance);
}

TEST(USDRenderStorm, PlanesHoldColourPlanarDepthAndPrimIdentity)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    HydraRender::Result result;
    std::string error;
    const int owner = 0;

    // The fixture has no light, and renders add none: a distant light shining down -Z, as the
    // camera looks, shows the display colours.
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    const PXR_NS::SdfLayerRefPtr lightLayer = SceneOps::createNodeLayer("light");
    ASSERT_TRUE(bool(lightLayer));
    {
        PXR_NS::UsdStageRefPtr lightStage = PXR_NS::UsdStage::Open(lightLayer);
        ASSERT_TRUE(bool(lightStage));
        ASSERT_TRUE(bool(PXR_NS::UsdLuxDistantLight::Define(lightStage, PXR_NS::SdfPath("/Key"))));
    }
    request.scene = SceneOps::appendLayer(request.scene, lightLayer, 2);
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    const std::size_t pixels = (std::size_t)kWidth * kHeight;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    ASSERT_EQ(pixels, result.depth.size());
    ASSERT_EQ(pixels, result.primId.size());

    const std::uint32_t boxHash = HydraRender::primPathHash("/World/Box");
    const std::uint32_t ballHash = HydraRender::primPathHash("/World/Ball");
    ASSERT_EQ(1u, result.primPaths.count(boxHash));
    ASSERT_EQ(1u, result.primPaths.count(ballHash));
    EXPECT_EQ("/World/Box", result.primPaths[boxHash]);
    EXPECT_EQ("/World/Ball", result.primPaths[ballHash]);

    const Coverage box = coverageOf("/World/Box", kWidth, kHeight, result.primId, result.depth, result.rgba);
    const Coverage ball = coverageOf("/World/Ball", kWidth, kHeight, result.primId, result.depth, result.rgba);
    ASSERT_GT(box.count, 100);
    ASSERT_GT(ball.count, 20);

    // The camera at (1, 1, 10) looks down -Z: the box's front face at z = 1 is 9 away all over,
    // the ball (radius 0.5 at (3, 0, 0)) between 9.5 and 10.
    EXPECT_NEAR(9., box.minDepth, 0.01);
    EXPECT_NEAR(9., box.maxDepth, 0.01);
    EXPECT_GT(ball.minDepth, 9.45f);
    EXPECT_LT(ball.maxDepth, 10.05f);

    // Rows run from the bottom, as Natron's do: both prims lie below the camera, the box to its
    // left and the ball to its right.
    EXPECT_LT(box.y, kHeight / 2.);
    EXPECT_LT(ball.y, kHeight / 2.);
    EXPECT_LT(box.x, kWidth / 2.);
    EXPECT_GT(ball.x, kWidth / 2.);

    // Each is shaded in its display colour: the box red, the ball blue.
    EXPECT_GT(box.red, box.blue);
    EXPECT_GT(ball.blue, ball.red);

    // Nothing was hit in the top-left corner.
    const std::size_t corner = (std::size_t)(kHeight - 1) * kWidth;
    EXPECT_TRUE(std::isinf(result.depth[corner]) && (result.depth[corner] > 0.f));
    EXPECT_EQ(0.f, result.primId[corner]);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(0.f, result.rgba[corner * 4 + c]) << c;
    }
    HydraRender::release(&owner);
}

TEST(USDRenderStorm, TheBallMovesWithItsTimeSamples)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    HydraRender::Result result;
    std::string error;
    const int owner = 0;

    // At frame 24 the ball is at (3, 2, 0), above the camera.
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 24., &owner), &result, &error)) << error;
    const Coverage ball = coverageOf("/World/Ball", kWidth, kHeight, result.primId, result.depth, result.rgba);
    ASSERT_GT(ball.count, 20);
    EXPECT_GT(ball.y, kHeight / 2.);
    HydraRender::release(&owner);
}

// Ten frames with one edit upstream between the fifth and the sixth: one engine renders them
// all, following the edit through its stage. Releasing the owner frees the engine, and the next
// render builds another.
TEST(USDRenderStorm, OneEngineFollowsAnEditAndAReleaseFreesIt)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    std::string error;
    HydraRender::Result result;

    // The edit: a layer above the fixture moving the box up by 2.
    PXR_NS::SdfLayerRefPtr editLayer = PXR_NS::SdfLayer::CreateAnonymous("edit.usda");
    {
        PXR_NS::UsdStageRefPtr editStage = PXR_NS::UsdStage::Open(editLayer);
        PXR_NS::UsdPrim box = editStage->OverridePrim(PXR_NS::SdfPath("/World/Box"));
        PXR_NS::UsdGeomXformable xformable(box);
        ASSERT_TRUE(xformable.AddTranslateOp(PXR_NS::UsdGeomXformOp::PrecisionDouble, PXR_NS::TfToken("edit")).Set(PXR_NS::GfVec3d(0., 2., 0.)));
    }

    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    double boxYBefore = 0.;
    double boxYAfter = 0.;
    for (int frame = 1; frame <= 10; ++frame) {
        HydraRender::Request request = referenceRequest(stage, frame, &owner);
        if (frame > 5) {
            request.scene = SceneOps::appendLayer(request.scene, editLayer, 2);
        }
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << frame << ": " << error;
        const Coverage box = coverageOf("/World/Box", kWidth, kHeight, result.primId, result.depth, result.rgba);
        ASSERT_GT(box.count, 100) << frame;
        if (frame == 5) {
            boxYBefore = box.y;
        } else if (frame == 6) {
            boxYAfter = box.y;
        }
    }
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());
    // The edit reached Storm: the box moved up the image.
    EXPECT_GT(boxYAfter, boxYBefore + 1.);
    EXPECT_EQ(1u, HydraRender::getEngineCount());

    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getEngineCount());
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 1., &owner), &result, &error)) << error;
    EXPECT_EQ(builds + 2, HydraRender::getEngineBuildCount());

    HydraRender::releaseAll();
    EXPECT_EQ(0u, HydraRender::getEngineCount());
}

// Past the memory budget, the least recently used owner's engine goes; the rendering one stays.
TEST(USDRenderStorm, EnginesOverTheBudgetGoLeastRecentlyUsedFirst)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int first = 0;
    const int second = 1;
    std::string error;
    HydraRender::Result result;
    const std::size_t budget = HydraRender::getMemoryBudget();

    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 1., &first), &result, &error)) << error;
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 1., &second), &result, &error)) << error;
    EXPECT_EQ(2u, HydraRender::getEngineCount());

    HydraRender::setMemoryBudget(1);
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    // The second owner renders again, reusing its engine; the first one's goes.
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 2., &second), &result, &error)) << error;
    EXPECT_EQ(1u, HydraRender::getEngineCount());
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    // The first owner renders again with a new engine, and the second one's goes.
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 2., &first), &result, &error)) << error;
    EXPECT_EQ(1u, HydraRender::getEngineCount());
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());

    HydraRender::setMemoryBudget(budget);
    HydraRender::releaseAll();
    EXPECT_EQ(0u, HydraRender::getEngineCount());
}

class USDRenderNodeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // A USDRead of fixture; null after a gtest failure.
    NodePtr createReader(const char* fixture)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* file = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : nullptr;
        if (!file) {
            ADD_FAILURE() << "USDRead is not registered or has no file knob";

            return NodePtr();
        }
        file->setValue(std::string(fixture));

        return reader;
    }

    /**
     * A USDRead of the fixture into a USDRenderSettings whose prim frames /World/Cam at kWidth x
     * kHeight, into a USDRender. *settingsNode gets the USDRenderSettings.
     **/
    NodePtr createRender(const char* fixture = kFixture,
                         NodePtr* settingsNode = nullptr)
    {
        NodePtr reader = createReader(fixture);
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!reader || !settings || !render) {
            ADD_FAILURE() << "USDRead, USDRenderSettings or USDRender is not registered";

            return NodePtr();
        }
        if (!RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight)) {
            return NodePtr();
        }
        connectNodes(reader, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (settingsNode) {
            *settingsNode = settings;
        }

        return render;
    }

    static USDRender* renderOf(const NodePtr& node)
    {
        return node ? dynamic_cast<USDRender*>(node->getEffectInstance().get()) : nullptr;
    }

    // The renderer node renders frame 1 with, empty with *error set if it cannot tell. Asked off
    // the main thread, which is given a provisional answer until a worker read the settings.
    static std::string activeRendererOf(const NodePtr& node,
                                        std::string* error)
    {
        USDRender* render = renderOf(node);
        if (!render) {
            *error = "not a USDRender";

            return std::string();
        }

        return std::async(std::launch::async, [render, error]() {
            std::string id;

            return render->activeRenderer(1., ViewIdx(0), &id, error) ? id : std::string(); }).get();
    }

    // Refreshes effect's Settings Prim menu and waits for its entries.
    static void refreshSettingsPrimMenuOf(USDRender* effect)
    {
        const std::shared_ptr<SceneMenuJob> job = effect->refreshSettingsPrimMenu();
        ASSERT_TRUE(job != nullptr);
        job->wait();
        EXPECT_TRUE(effect->applySettingsPrimMenu(job));
    }

    // The node's output format as its region of definition at frame 1, asked off the main thread
    // as activeRendererOf() is.
    static RectD rodOf(const NodePtr& node)
    {
        return rodAt(node, 1.);
    }

    static RectD rodAt(const NodePtr& node,
                       double time)
    {
        RectD rod;
        USDRender* render = renderOf(node);
        EXPECT_TRUE(render != nullptr);
        if (render) {
            const U64 hash = node->getHashValue();
            rod = std::async(std::launch::async, [render, hash, time]() {
                RectD r;
                EXPECT_EQ(eStatusOK, render->getRegionOfDefinition(hash, time, RenderScale::identity, ViewIdx(0), &r));

                return r; }).get();
        }

        return rod;
    }

    // USDRead, USDRenderSettings framing /World/Cam, a USDEditTransform of /World/Cam, USDRender.
    NodePtr createTransformedRender(NodePtr* settings,
                                    NodePtr* transform)
    {
        NodePtr reader = createReader(kFixture);
        *settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        *transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!reader || !*settings || !*transform || !node) {
            ADD_FAILURE() << "a node of the transformed render could not be created";

            return NodePtr();
        }
        EXPECT_TRUE(RenderSettingsTestUtils::configure(*settings, "/World/Cam", kWidth, kHeight));
        KnobString* pattern = dynamic_cast<KnobString*>((*transform)->getKnobByName(kUSDEditTransformParamPrimPattern).get());
        EXPECT_TRUE(pattern != nullptr);
        if (pattern) {
            pattern->setValue(std::string("/World/Cam"));
        }
        connectNodes(reader, *settings, 0, true);
        connectNodes(*settings, *transform, 0, true);
        connectNodes(*transform, node, 0, true);

        return node;
    }

    static std::list<ImageLayerDesc> allPlanes()
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        layers.push_back(ImageLayerDesc("depth", std::vector<std::string>(1, "Z")));
        layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));

        return layers;
    }
};

TEST_F(USDRenderNodeTest, TheSettingsPrimMenuListsTheScenesRenderSettingsPrims)
{
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    refreshSettingsPrimMenuOf(effect);
    KnobChoice* settingsPrim = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamSettingsPrim).get());
    ASSERT_TRUE(settingsPrim);
    const std::vector<ChoiceOption> entries = settingsPrim->getEntries_mt_safe();
    ASSERT_EQ(2u, entries.size());
    EXPECT_EQ(std::string(kUSDRenderSettingsPrimStageDefault), entries[0].id);
    EXPECT_EQ(std::string(kUSDRenderSettingsDefaultPrimPath), entries[1].id);
    EXPECT_EQ(std::string(kUSDRenderSettingsPrimStageDefault), settingsPrim->getActiveEntry().id);
}

// The prim's resolution and pixel aspect ratio are the node's format.
TEST_F(USDRenderNodeTest, ThePrimsResolutionIsTheFormat)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    RectD rod = rodOf(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ(0., rod.y1);
    EXPECT_EQ((double)kWidth, rod.x2);
    EXPECT_EQ((double)kHeight, rod.y2);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 64, 32, 2.));
    rod = rodOf(node);
    EXPECT_EQ(128., rod.x2);
    EXPECT_EQ(32., rod.y2);
}

namespace {
struct DisplaySourceAnswer {
    bool offered = false;
    int sceneInput = -1;
    bool hasCamera = false;
    // The camera found on the node's input scene at frame 1 with loadSet's payloads.
    std::string cameraPath;
    bool bound = false;
};

// What the node's display hook says at frame 1, asked off the main thread as the viewer does.
DisplaySourceAnswer
displaySourceOffTheMainThread(const EffectInstance* effect,
                              const SceneLoadSetPtr& loadSet = std::make_shared<const SceneLoadSet>(SceneLoadSet::none()))
{
    return std::async(std::launch::async, [effect, loadSet]() {
        DisplaySourceAnswer answer;
        SceneDisplaySource source;
        source.sceneInput = -1;
        answer.offered = effect->getSceneDisplaySource(1., ViewIdx(0), &source);
        answer.sceneInput = source.sceneInput;
        answer.hasCamera = bool(source.camera);
        answer.bound = source.bindOutput.has_value();
        const EffectInstancePtr input = effect->getInput(0);
        ScenePayload scene;
        std::string error;
        const U64 contextId = SceneEvaluationContext::makeId();
        if (input && (input->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), SceneEvaluationContext(contextId, loadSet)), &scene, &error) != EffectInstance::eRenderRoIRetCodeOk)) {
            ADD_FAILURE() << error;
        }
        EffectInstance::retireSceneContextId(contextId);
        if (source.camera) {
            answer.cameraPath = source.camera(scene, loadSet);
        }

        return answer; }).get();
}
} // anonymous namespace

TEST_F(USDRenderNodeTest, TheDisplaySourceCameraIsTheSettingsPrimsWithoutARender)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam2", kWidth, kHeight));
    const DisplaySourceAnswer answer = displaySourceOffTheMainThread(node->getEffectInstance().get());
    EXPECT_TRUE(answer.offered);
    EXPECT_EQ(0, answer.sceneInput);
    EXPECT_TRUE(answer.hasCamera);
    EXPECT_EQ(std::string("/World/Cam2"), answer.cameraPath);
    EXPECT_FALSE(answer.bound);

    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight));
    EXPECT_EQ(std::string("/World/Cam"), displaySourceOffTheMainThread(node->getEffectInstance().get()).cameraPath);
}

TEST_F(USDRenderNodeTest, TheDisplaySourceCameraWithoutASettingsPrimIsTheFirstCamera)
{
    NodePtr reader = createReader(kFixture);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(node != nullptr);
    connectNodes(reader, node, 0, true);
    const DisplaySourceAnswer answer = displaySourceOffTheMainThread(node->getEffectInstance().get());
    EXPECT_TRUE(answer.offered);
    EXPECT_EQ(0, answer.sceneInput);
    EXPECT_EQ(std::string("/World/Cam"), answer.cameraPath);
}

TEST_F(USDRenderNodeTest, TheDisplaySourceWithoutAnInputHasNoCamera)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(node != nullptr);
    const DisplaySourceAnswer answer = displaySourceOffTheMainThread(node->getEffectInstance().get());
    EXPECT_TRUE(answer.offered);
    EXPECT_EQ(0, answer.sceneInput);
    EXPECT_TRUE(answer.cameraPath.empty());
    EXPECT_FALSE(answer.bound);
}

// The first camera of a render loading every payload may sit in a payload the load set leaves
// unloaded: none is given then, rather than a later camera, and none is loaded to find it.
TEST_F(USDRenderNodeTest, TheDisplaySourceCameraWaitsForAnUnloadedPayloadBeforeTheFirstCamera)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string setPath = (dir.path() + QString::fromUtf8("/set.usda")).toStdString();
    const std::string rootPath = (dir.path() + QString::fromUtf8("/root.usda")).toStdString();
    {
        std::FILE* set = std::fopen(setPath.c_str(), "w");
        ASSERT_TRUE(set != nullptr);
        std::fputs("#usda 1.0\n(\n    defaultPrim = \"Set\"\n)\n\ndef Xform \"Set\"\n{\n    def Camera \"Cam\"\n    {\n    }\n}\n", set);
        std::fclose(set);
        std::FILE* root = std::fopen(rootPath.c_str(), "w");
        ASSERT_TRUE(root != nullptr);
        std::fputs("#usda 1.0\n\ndef Xform \"A\" (\n    prepend payload = @./set.usda@\n)\n{\n}\n\ndef Xform \"World\"\n{\n    def Camera \"Cam\"\n    {\n    }\n}\n", root);
        std::fclose(root);
    }
    NodePtr reader = createReader(rootPath.c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(node != nullptr);
    connectNodes(reader, node, 0, true);
    EXPECT_TRUE(displaySourceOffTheMainThread(node->getEffectInstance().get()).cameraPath.empty());
    EXPECT_EQ(std::string("/A/Cam"), displaySourceOffTheMainThread(node->getEffectInstance().get(), SceneLoadSet::everything()).cameraPath);
}

namespace {
// The region of definition of node at time as a viewer request reads it on a render thread: a playback
// frame when playback is set, a request already cancelled when cancelled is. The interaction flag
// makes it a viewer's request, the tree's root being node rather than a viewer.
StatusEnum
viewerRequestRodAt(const NodePtr& node,
                   double time,
                   bool playback,
                   bool cancelled,
                   RectD* rod)
{
    USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    if (!render) {
        ADD_FAILURE() << "not a USDRender";

        return eStatusFailed;
    }
    const U64 hash = node->getHashValue();

    return std::async(std::launch::async, [&]() {
        AbortableRenderInfoPtr info = AbortableRenderInfo::create(true, 0);
        info->setAcceptsRefinement();
        if (playback) {
            info->setPlaybackFrame();
        }
        if (cancelled) {
            info->setAborted();
        }
        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           true /*isRenderUserInteraction*/,
                                           playback /*isSequential*/,
                                           info,
                                           node,
                                           0 /*textureIndex*/,
                                           node->getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());

        return render->getRegionOfDefinition(hash, time, RenderScale::identity, ViewIdx(0), rod); }).get();
}
} // anonymous namespace

TEST_F(USDRenderNodeTest, PlaybackAndStillFramesTakeTheSettingsResolution)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 64, 32, 2.));
    Format project;
    node->getApp()->getProject()->getProjectDefaultFormat(&project);
    ASSERT_FALSE((project.width() == 64) && (project.height() == 32));

    const RectD expected(0., 0., 128., 32.);

    // A playback frame cancelled before its settings were read, as stopping playback cancels the
    // frames in flight, gives no format, and leaves none behind for the frame's later readers. First,
    // so that no summary of the settings is known yet and the cancelled request reads them.
    RectD cancelled;
    if (viewerRequestRodAt(node, 1., true, true, &cancelled) == eStatusOK) {
        EXPECT_EQ(expected, cancelled);
    }

    RectD still;
    ASSERT_EQ(eStatusOK, viewerRequestRodAt(node, 1., false, false, &still));
    EXPECT_EQ(expected, still);
    RectD playback;
    ASSERT_EQ(eStatusOK, viewerRequestRodAt(node, 1., true, false, &playback));
    EXPECT_EQ(expected, playback);
    ASSERT_EQ(eStatusOK, viewerRequestRodAt(node, 2., true, false, &playback));
    EXPECT_EQ(expected, playback);
    ASSERT_EQ(eStatusOK, viewerRequestRodAt(node, 3., false, false, &still));
    EXPECT_EQ(expected, still);
    EXPECT_EQ(expected, rodAt(node, 1.));
}

namespace {
// The output metadata as a reader off the main thread derives it: the main thread is only served
// the primId table a render or such a reader stored.
ImageMetadata
outputMetadataOffTheMainThread(NativeEffectBase* effect)
{
    return std::async(std::launch::async, [effect]() { return effect->getOutputMetadata(1., ViewIdx(0)); }).get();
}
} // anonymous namespace

TEST_F(USDRenderNodeTest, MetadataMapsEveryPrimIdToItsPath)
{
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect);
    const ImageMetadata metadata = outputMetadataOffTheMainThread(effect);
    for (const char* path : { "/World/Box", "/World/Ball" }) {
        char key[32];
        std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", HydraRender::primPathHash(path));
        const std::optional<std::string> value = metadata.getString(key);
        ASSERT_TRUE(value.has_value()) << key;
        EXPECT_EQ(path, *value);
    }
}

TEST_F(USDRenderNodeTest, MetadataNamesInstancerPrototypesAndSkipsGuides)
{
    NodePtr node = createRender(kInstancerFixture);
    ASSERT_TRUE(node != nullptr);
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect);
    const ImageMetadata metadata = outputMetadataOffTheMainThread(effect);
    auto lookup = [&metadata](const char* path) {
        char key[32];
        std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", HydraRender::primPathHash(path));

        return metadata.getString(key);
    };
    for (const char* path : { "/Protos/Cube", "/Protos/Over/Ball", "/World/Plain" }) {
        const std::optional<std::string> value = lookup(path);
        ASSERT_TRUE(value.has_value()) << path;
        EXPECT_EQ(path, *value);
    }
    EXPECT_FALSE(lookup("/World/GuideBall").has_value());
}

TEST_F(USDRenderNodeTest, RendersEveryPlaneThroughTheNode)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    std::vector<RenderedPlane> planes;
    std::string error;

    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error)) << error;
    ASSERT_EQ(3u, planes.size());
    const std::size_t pixels = (std::size_t)kWidth * kHeight;
    ASSERT_EQ(pixels * 4, planes[0].pixels.size());
    ASSERT_EQ(pixels, planes[1].pixels.size());
    ASSERT_EQ(pixels, planes[2].pixels.size());
    const Coverage box = coverageOf("/World/Box", kWidth, kHeight, planes[2].pixels, planes[1].pixels, planes[0].pixels);
    ASSERT_GT(box.count, 100);
    EXPECT_NEAR(9., box.minDepth, 0.01);
    EXPECT_LT(box.y, kHeight / 2.);
    const std::size_t corner = (std::size_t)(kHeight - 1) * kWidth;
    EXPECT_TRUE(std::isinf(planes[1].pixels[corner]));
}

TEST_F(USDRenderNodeTest, OnlyARenderOfThePrimIdPlaneStoresTheTableForTheMainThread)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    char key[32];
    std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", HydraRender::primPathHash("/World/Box"));
    std::vector<RenderedPlane> planes;
    std::string error;

    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    EXPECT_FALSE(effect->getOutputMetadata(1., ViewIdx(0)).getString(key).has_value());

    planes.clear();
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error)) << error;
    EXPECT_EQ(std::optional<std::string>("/World/Box"), effect->getOutputMetadata(1., ViewIdx(0)).getString(key));
}

TEST_F(USDRenderNodeTest, ARenderReusesItsSetupUntilAKnobOrTheTimeMoves)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight != nullptr);
    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    // Clearing every cache, as a render bypassing them does, would purge the node's setups too: only the
    // images go, so that each render runs again.
    auto render = [&](double time) {
        planes.clear();
        appPTR->clearNodeCache();
        appPTR->clearDiskCache();

        return renderNodePlanesDirect(node, time, ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), colour, &planes, &error, false /*byPassCache*/);
    };

    ASSERT_TRUE(render(1.)) << error;
    const std::uint64_t reads = USDRender::renderSetupReadCount();
    const std::uint64_t reuses = USDRender::renderSetupReuseCount();
    const std::vector<float> first = planes[0].pixels;

    ASSERT_TRUE(render(1.)) << error;
    EXPECT_EQ(reads, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 1, USDRender::renderSetupReuseCount());
    EXPECT_EQ(first, planes[0].pixels);

    headlight->setValue(!headlight->getValue());
    ASSERT_TRUE(render(1.)) << error;
    EXPECT_EQ(reads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 1, USDRender::renderSetupReuseCount());

    ASSERT_TRUE(render(1.)) << error;
    EXPECT_EQ(reads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 2, USDRender::renderSetupReuseCount());

    ASSERT_TRUE(render(2.)) << error;
    EXPECT_EQ(reads + 2, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 2, USDRender::renderSetupReuseCount());
}

namespace {
// Every scene worker, not the settings reader's alone: the menu refreshes upstream and on the render
// fill their menus from the main thread when they end, which moves the hashes the summaries are kept
// under, and a refresh that ends after a counter is read moves it. A round of event passes ends
// with every worker idle, and the graph is at rest once a whole round ends no job.
void
settleSceneJobs()
{
    // One deadline for the whole settle, well inside the test's ctest timeout, so that a graph that never rests
    // fails here with a message rather than being killed.
    const std::chrono::seconds kSettleBound(30);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + kSettleBound;
    const auto remainingMs = [&deadline]() {
        return static_cast<int>(std::max<std::chrono::milliseconds::rep>(0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count()));
    };

    for (;;) {
        const std::uint64_t ended = SceneWorker::jobsEnded();
        QCoreApplication::processEvents();
        ASSERT_TRUE(SceneWorker::waitAllIdle(remainingMs())) << "the scene workers were still busy after " << kSettleBound.count() << " s";
        QCoreApplication::processEvents();
        ASSERT_TRUE(SceneWorker::waitAllIdle(remainingMs())) << "the scene workers were still busy after " << kSettleBound.count() << " s";
        if (ended == SceneWorker::jobsEnded()) {
            return;
        }
        if (remainingMs() == 0) {
            ADD_FAILURE() << "the scene jobs still posted one another after " << kSettleBound.count() << " s";

            return;
        }
    }
}
} // namespace

// A transform of the camera alone moves no opinion the settings summary reads and none the render
// setup reads but the camera's, so both are reused and only the camera is read again; an edit of
// the settings prim reads both again.
TEST_F(USDRenderNodeTest, ACameraEditReusesTheSettingsWhileASettingsEditReadsThemAgain)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr reader = createReader(kFixture);
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && settings && transform && node);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight));
    KnobString* pattern = dynamic_cast<KnobString*>(transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    KnobBool* disableMotionBlur = dynamic_cast<KnobBool*>(settings->getKnobByName(kUSDRenderSettingsParamDisableMotionBlur).get());
    ASSERT_TRUE(pattern != nullptr);
    ASSERT_TRUE(translate != nullptr);
    ASSERT_TRUE(disableMotionBlur != nullptr);
    pattern->setValue(std::string("/World/Cam"));
    connectNodes(reader, settings, 0, true);
    connectNodes(settings, transform, 0, true);
    connectNodes(transform, node, 0, true);

    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    // Only the images are cleared, as in ARenderReusesItsSetupUntilAKnobOrTheTimeMoves.
    auto render = [&]() {
        planes.clear();
        appPTR->clearNodeCache();
        appPTR->clearDiskCache();

        return renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), colour, &planes, &error, false /*byPassCache*/);
    };

    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;
    ASSERT_TRUE(render()) << error;
    const std::vector<float> before = planes[0].pixels;
    settleSceneJobs();
    std::uint64_t summaryReads = USDRender::settingsSummaryReadCount();
    const std::uint64_t summaryReuses = USDRender::settingsSummaryReuseCount();
    std::uint64_t setupReads = USDRender::renderSetupReadCount();
    std::uint64_t cameraReads = USDRender::renderSetupCameraReadCount();

    translate->setValue(0.5, ViewSpec::all(), 0);
    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;
    settleSceneJobs();
    EXPECT_EQ(summaryReads, USDRender::settingsSummaryReadCount());
    EXPECT_LT(summaryReuses, USDRender::settingsSummaryReuseCount());
    ASSERT_TRUE(render()) << error;
    EXPECT_EQ(setupReads, USDRender::renderSetupReadCount());
    EXPECT_EQ(cameraReads + 1, USDRender::renderSetupCameraReadCount());
    const std::vector<float> moved = planes[0].pixels;
    EXPECT_NE(before, moved);

    // The setup read whole renders the moved camera as the reused one did.
    appPTR->clearAllCaches();
    ASSERT_TRUE(render()) << error;
    EXPECT_EQ(setupReads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(moved, planes[0].pixels);

    settleSceneJobs();
    summaryReads = USDRender::settingsSummaryReadCount();
    setupReads = USDRender::renderSetupReadCount();
    cameraReads = USDRender::renderSetupCameraReadCount();
    disableMotionBlur->setValue(!disableMotionBlur->getValue());
    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;
    settleSceneJobs();
    EXPECT_LT(summaryReads, USDRender::settingsSummaryReadCount());
    ASSERT_TRUE(render()) << error;
    settleSceneJobs();
    EXPECT_EQ(setupReads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(cameraReads, USDRender::renderSetupCameraReadCount());

    settleSceneJobs();
    summaryReads = USDRender::settingsSummaryReadCount();
    setupReads = USDRender::renderSetupReadCount();
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight + 2));
    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;
    settleSceneJobs();
    EXPECT_LT(summaryReads, USDRender::settingsSummaryReadCount());
    EXPECT_EQ((double)(kHeight + 2), rodOf(node).y2);
    ASSERT_TRUE(render()) << error;
    settleSceneJobs();
    EXPECT_EQ(setupReads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(cameraReads, USDRender::renderSetupCameraReadCount());
}

// No node between the settings and the render authors the settings scope, so the summary is
// found without evaluating the scene.
TEST_F(USDRenderNodeTest, ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene)
{
    NodePtr settings, transform;
    NodePtr node = createTransformedRender(&settings, &transform);
    ASSERT_TRUE(node != nullptr);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != nullptr);
    RectD rod = rodOf(node);
    EXPECT_EQ((double)kWidth, rod.x2);
    EXPECT_EQ((double)kHeight, rod.y2);

    // The summary the edits look for is the one of the scope the graph has at rest.
    settleSceneJobs();
    (void)rodOf(node);
    settleSceneJobs();
    const std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    const std::uint64_t reads = USDRender::settingsSummaryReadCount();
    const std::uint64_t reuses = USDRender::settingsSummaryReuseCount();
    translate->setValue(0.5, ViewSpec::all(), 0);
    rod = rodOf(node);
    translate->setValue(-2., ViewSpec::all(), 1);
    rod = rodOf(node);
    settleSceneJobs();
    EXPECT_EQ(evaluations, USDRender::settingsSummaryEvaluationCount());
    EXPECT_EQ(reads, USDRender::settingsSummaryReadCount());
    EXPECT_LT(reuses, USDRender::settingsSummaryReuseCount());
    EXPECT_EQ((double)kWidth, rod.x2);
    EXPECT_EQ((double)kHeight, rod.y2);
}

// A summary read for the scope while the node's hash moves is not kept for it, so the worker reads
// it again under the new hash: the camera edit after it finds it without evaluating the scene.
TEST_F(USDRenderNodeTest, ASummaryReadWhileTheHashMovesIsReadAgainForTheScope)
{
    NodePtr settings, transform;
    NodePtr node = createTransformedRender(&settings, &transform);
    ASSERT_TRUE(node != nullptr);
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != nullptr);
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight != nullptr);
    (void)rodAt(node, 1.);
    settleSceneJobs();
    (void)rodAt(node, 1.);
    settleSceneJobs();

    // Frame 2 has a scope key of its own and the main thread never asks for it, so nothing but
    // the worker's second read keeps it for the scope.
    struct HookState {
        std::promise<void> entered;
        std::promise<void> release;
        std::shared_future<void> released;
        std::atomic<bool> armed { true };
    };
    const std::shared_ptr<HookState> state = std::make_shared<HookState>();
    state->released = state->release.get_future().share();
    std::future<void> entered = state->entered.get_future();
    USDRender::setSettingsScopeStoreHookForTesting([state](double time) {
        if ((time > 1.5) && state->armed.exchange(false)) {
            state->entered.set_value();
            state->released.wait();
        } });
    const U64 hashBefore = node->getHashValue();
    std::future<RectD> pending = std::async(std::launch::async, [render, hashBefore]() {
        RectD r;
        EXPECT_EQ(eStatusOK, render->getRegionOfDefinition(hashBefore, 2., RenderScale::identity, ViewIdx(0), &r));

        return r; });
    // Destroyed before pending, so that an early return lets the read end before it is joined.
    struct HookRelease {
        std::shared_ptr<HookState> held;
        bool done;

        void now()
        {
            if (done) {
                return;
            }
            done = true;
            USDRender::setSettingsScopeStoreHookForTesting(std::function<void(double)>());
            held->release.set_value();
        }

        ~HookRelease()
        {
            now();
        }
    } hookRelease { state, false };

    ASSERT_TRUE(entered.wait_for(std::chrono::seconds(30)) == std::future_status::ready) << "frame 2's summary was not read for the scope";
    // Taken while the read is held: once released, the worker may read it again before pending returns.
    const std::uint64_t evaluationsAtDrop = USDRender::settingsSummaryEvaluationCount();
    // The Headlight is outside the settings scope: the hash moves, the scope key holds.
    headlight->setValue(!headlight->getValue());
    EXPECT_NE(hashBefore, node->getHashValue());
    hookRelease.now();
    EXPECT_EQ((double)kHeight, pending.get().y2);

    settleSceneJobs();
    EXPECT_LT(evaluationsAtDrop, USDRender::settingsSummaryEvaluationCount());

    const std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    const std::uint64_t reads = USDRender::settingsSummaryReadCount();
    const std::uint64_t reuses = USDRender::settingsSummaryReuseCount();
    translate->setValue(0.5, ViewSpec::all(), 0);
    EXPECT_EQ((double)kHeight, rodAt(node, 2.).y2);
    settleSceneJobs();
    EXPECT_EQ(evaluations, USDRender::settingsSummaryEvaluationCount());
    EXPECT_EQ(reads, USDRender::settingsSummaryReadCount());
    EXPECT_LT(reuses, USDRender::settingsSummaryReuseCount());
}

// The main thread is given a provisional summary while the settings worker reads the frame's. When
// the node's hash moves during that read, the read is not kept; the frame is read again under the
// hash the node is at, and the readers given the provisional summary see the summary of that read
// with no other edit.
// A provisional summary equal to the one read refreshes nothing.
TEST_F(USDRenderNodeTest, AProvisionalSettingsSummaryIsCorrectedWhenTheHashMovesDuringTheRead)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight != nullptr);
    USDRenderSettings* settingsEffect = dynamic_cast<USDRenderSettings*>(settings->getEffectInstance().get());
    ASSERT_TRUE(settingsEffect != nullptr);
    ASSERT_TRUE(settingsEffect->renderSettings() != nullptr);
    KnobInt* udimTile = dynamic_cast<KnobInt*>(settingsEffect->renderSettings()->knob(kRenderDelegateUtilityId, kUtilitySettingUdimTile).get());
    ASSERT_TRUE(udimTile != nullptr);
    const auto settle = [render]() {
        settleSceneJobs();
        EXPECT_TRUE(render->waitForSettingsReads(30000)) << "the settings reads did not end";
    };
    // Asked on the main thread, which never reads the settings itself.
    const auto mainThreadRod = [node, render]() {
        RectD rod;
        EXPECT_EQ(eStatusOK, render->getRegionOfDefinition(node->getHashValue(), 1., RenderScale::identity, ViewIdx(0), &rod));

        return rod;
    };
    // Asked on the main thread through the actions cache, which keeps no RoD derived from a
    // provisional summary.
    const auto cachedRod = [render](U64 hash) {
        RectD rod;
        EXPECT_EQ(eStatusOK, render->getRegionOfDefinition_public(hash, 1., RenderScale::identity, ViewIdx(0), &rod, nullptr));

        return rod;
    };
    const auto isRodCached = [render](U64 hash) {
        return render->isRegionOfDefinitionKnown(hash, 1., RenderScale::identity, ViewIdx(0));
    };
    (void)rodOf(node);
    settle();
    ASSERT_EQ((double)kHeight, mainThreadRod().y2);

    // Without a move of the hash, the provisional summary (the last one read) is corrected.
    std::uint64_t corrections = USDRender::settingsSummaryCorrectionCount();
    U64 givenHash = 0;
    {
        SceneWorker::InteractiveRender holdSettingsReads;
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 64, 32));
        givenHash = node->getHashValue();
        EXPECT_EQ((double)kHeight, cachedRod(givenHash).y2) << "the settings were read before the main thread asked";
        ASSERT_FALSE(isRodCached(givenHash)) << "a provisional RoD was cached";
    }
    settle();
    const std::uint64_t withoutMove = USDRender::settingsSummaryCorrectionCount() - corrections;
    EXPECT_LE(1u, withoutMove);
    const RectD correctedWithoutMove = cachedRod(givenHash);
    EXPECT_EQ(64., correctedWithoutMove.x2) << "the RoD asked after the read is not 64x32";
    EXPECT_EQ(32., correctedWithoutMove.y2) << "the RoD asked after the read is not 64x32";

    // The Headlight is outside the settings scope: it moves the hash while the worker reads frame 1.
    struct HookState {
        std::promise<void> entered;
        std::promise<void> release;
        std::shared_future<void> released;
        std::atomic<bool> armed { true };
    };
    const std::shared_ptr<HookState> state = std::make_shared<HookState>();
    state->released = state->release.get_future().share();
    std::future<void> entered = state->entered.get_future();
    USDRender::setSettingsScopeStoreHookForTesting([state](double time) {
        if ((std::abs(time - 1.) < 0.5) && state->armed.exchange(false)) {
            state->entered.set_value();
            state->released.wait();
        } });
    struct HookRelease {
        std::shared_ptr<HookState> held;
        bool done;

        void now()
        {
            if (done) {
                return;
            }
            done = true;
            USDRender::setSettingsScopeStoreHookForTesting(std::function<void(double)>());
            held->release.set_value();
        }

        ~HookRelease()
        {
            now();
        }
    } hookRelease { state, false };

    corrections = USDRender::settingsSummaryCorrectionCount();
    {
        SceneWorker::InteractiveRender holdSettingsReads;
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 96, 48));
        givenHash = node->getHashValue();
        EXPECT_EQ(32., cachedRod(givenHash).y2) << "the settings were read before the main thread asked";
        ASSERT_FALSE(isRodCached(givenHash)) << "a provisional RoD was cached";
    }
    ASSERT_TRUE(entered.wait_for(std::chrono::seconds(30)) == std::future_status::ready) << "frame 1's summary was not read for the scope";
    headlight->setValue(!headlight->getValue());
    EXPECT_NE(givenHash, node->getHashValue());
    hookRelease.now();
    settle();
    const std::uint64_t withMove = USDRender::settingsSummaryCorrectionCount() - corrections;
    EXPECT_LE(1u, withMove) << "the readers given the provisional summary were not refreshed";
    EXPECT_GE(withoutMove + 1, withMove);
    const RectD correctedWithMove = cachedRod(givenHash);
    EXPECT_EQ(96., correctedWithMove.x2) << "the RoD asked after the read is not 96x48";
    EXPECT_EQ(48., correctedWithMove.y2) << "the RoD asked after the read is not 96x48";
    EXPECT_EQ(48., rodOf(node).y2);

    // A setting the summary does not hold: the provisional summary is the one read.
    corrections = USDRender::settingsSummaryCorrectionCount();
    {
        SceneWorker::InteractiveRender holdSettingsReads;
        udimTile->setValue(udimTile->getValue() + 1);
        EXPECT_EQ(48., mainThreadRod().y2);
    }
    settle();
    EXPECT_EQ(corrections, USDRender::settingsSummaryCorrectionCount()) << "a provisional summary equal to the one read refreshed the readers";
    EXPECT_EQ(48., mainThreadRod().y2);
}

TEST_F(USDRenderNodeTest, ASettingsKnobEditEvaluatesTheSettingsSummaryAgain)
{
    NodePtr settings, transform;
    NodePtr node = createTransformedRender(&settings, &transform);
    ASSERT_TRUE(node != nullptr);
    KnobBool* disableMotionBlur = dynamic_cast<KnobBool*>(settings->getKnobByName(kUSDRenderSettingsParamDisableMotionBlur).get());
    ASSERT_TRUE(disableMotionBlur != nullptr);
    (void)rodOf(node);

    std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    disableMotionBlur->setValue(!disableMotionBlur->getValue());
    (void)rodOf(node);
    EXPECT_LT(evaluations, USDRender::settingsSummaryEvaluationCount());

    evaluations = USDRender::settingsSummaryEvaluationCount();
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight + 2));
    EXPECT_EQ((double)(kHeight + 2), rodOf(node).y2);
    EXPECT_LT(evaluations, USDRender::settingsSummaryEvaluationCount());
}

// The reader's file may hold time samples on the settings prim, so each frame is evaluated once:
// a camera edit then finds both frames without evaluating.
TEST_F(USDRenderNodeTest, ASettingsScopeWithAFileIsEvaluatedOncePerFrame)
{
    NodePtr settings, transform;
    NodePtr node = createTransformedRender(&settings, &transform);
    ASSERT_TRUE(node != nullptr);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != nullptr);
    (void)rodAt(node, 1.);
    settleSceneJobs();
    (void)rodAt(node, 1.);
    settleSceneJobs();

    std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    EXPECT_EQ((double)kHeight, rodAt(node, 2.).y2);
    EXPECT_LT(evaluations, USDRender::settingsSummaryEvaluationCount());

    // A summary read while a menu filled is not kept for the scope, as the node's hash moved under
    // it: the ones the edit looks for are read once the graph is at rest.
    settleSceneJobs();
    (void)rodAt(node, 1.);
    (void)rodAt(node, 2.);
    settleSceneJobs();
    evaluations = USDRender::settingsSummaryEvaluationCount();
    translate->setValue(1., ViewSpec::all(), 0);
    EXPECT_EQ((double)kHeight, rodAt(node, 1.).y2);
    EXPECT_EQ((double)kHeight, rodAt(node, 2.).y2);
    settleSceneJobs();
    EXPECT_EQ(evaluations, USDRender::settingsSummaryEvaluationCount());
}

// Nothing in the scope is animated or reads a file, so one evaluation serves every frame.
TEST_F(USDRenderNodeTest, AStaticSettingsScopeIsEvaluatedOnceForEveryFrame)
{
    NodePtr sphere = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSPHERE));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(sphere && settings && node);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, std::string(), kWidth, kHeight));
    connectNodes(sphere, settings, 0, true);
    connectNodes(settings, node, 0, true);
    EXPECT_EQ((double)kHeight, rodAt(node, 1.).y2);
    settleSceneJobs();
    (void)rodAt(node, 1.);
    settleSceneJobs();

    const std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    EXPECT_EQ((double)kHeight, rodAt(node, 2.).y2);
    EXPECT_EQ((double)kHeight, rodAt(node, 7.).y2);
    settleSceneJobs();
    EXPECT_EQ(evaluations, USDRender::settingsSummaryEvaluationCount());
}

// The AOV spec is keyed on the render settings scope as the summary is: a camera edit finds it
// without reading the scene, and an AOV tick, which moves the scope, reads it again.
TEST_F(USDRenderNodeTest, ACameraOnlyEditFindsTheAovSpecAndAnAovTickReadsItAgain)
{
    NodePtr settings, transform;
    NodePtr node = createTransformedRender(&settings, &transform);
    ASSERT_TRUE(node != nullptr);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != nullptr);
    const EffectInstancePtr effect = node->getEffectInstance();
    ASSERT_TRUE(dynamic_cast<const USDRender*>(effect.get()) != nullptr);
    const auto presentLayers = [&effect]() {
        settleSceneJobs();
        std::list<ImageLayerDesc> layers = std::async(std::launch::async, [effect]() {
            std::list<ImageLayerDesc> found;
            effect->getPresentLayers(1., ViewIdx(0), -1, &found);

            return found; }).get();
        settleSceneJobs();

        return layers;
    };
    const std::list<ImageLayerDesc> before = presentLayers();

    std::uint64_t reads = USDRender::specAovsReadCount();
    const std::uint64_t computes = USDRender::specAovsComputeCount();
    translate->setValue(0.5, ViewSpec::all(), 0);
    std::list<ImageLayerDesc> after = presentLayers();
    translate->setValue(-2., ViewSpec::all(), 1);
    after = presentLayers();
    EXPECT_EQ(reads, USDRender::specAovsReadCount());
    EXPECT_EQ(computes, USDRender::specAovsComputeCount());
    EXPECT_EQ(before.size(), after.size());

    KnobBool* tick = nullptr;
    for (const KnobIPtr& k : settings->getKnobs()) {
        KnobBool* b = dynamic_cast<KnobBool*>(k.get());
        if (b && (k->getName().find("AOVs") != std::string::npos)) {
            tick = b;
            break;
        }
    }
    if (!tick) {
        std::printf("[  SKIPPED ] no renderer lists AOVs here, so USDRenderSettings has no AOV tick to edit\n");

        return;
    }
    reads = USDRender::specAovsReadCount();
    tick->setValue(!tick->getValue());
    // The tick may lie outside the active renderer's namespaces, which leaves the render's hash:
    // a camera edit then asks for the spec under the moved scope.
    translate->setValue(1., ViewSpec::all(), 0);
    (void)presentLayers();
    EXPECT_LT(reads, USDRender::specAovsReadCount());
}

TEST_F(USDRenderNodeTest, APrimCameraTheSceneLacksIsANodeErrorNamingIt)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Gone", kWidth, kHeight));
    std::vector<RenderedPlane> planes;
    std::string error;

    EXPECT_FALSE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error));
    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Gone"))) << message.toStdString();
}

// A Settings Prim the scene has no RenderSettings prim at is the node's error, naming the path.
TEST_F(USDRenderNodeTest, ASettingsPrimTheSceneLacksIsANodeErrorNamingIt)
{
    NodePtr node = createRender();
    ASSERT_TRUE(node != nullptr);
    KnobChoice* settingsPrim = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamSettingsPrim).get());
    ASSERT_TRUE(settingsPrim);
    settingsPrim->setActiveEntry(ChoiceOption("/Render/gone", "/Render/gone", ""));
    std::string error;
    EXPECT_TRUE(activeRendererOf(node, &error).empty());
    EXPECT_NE(std::string::npos, error.find("/Render/gone")) << error;
    std::vector<RenderedPlane> planes;
    std::string renderError;
    EXPECT_FALSE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &renderError));
    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Render/gone"))) << message.toStdString();
}

// A hash read that a layer query sets off refreshes the node's dirty hash, which calls back into
// the node: the query, on the main thread as a connection makes it, must not wait on itself. A
// hang here is a deadlock, left to the test timeout.
TEST_F(USDRenderNodeTest, ALayerQueryUnderADirtyHashCompletes)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight);
    for (int i = 0; i < 8; ++i) {
        disconnectNodes(settings, node, true);
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth + i + 1, kHeight));
        headlight->setValue(!headlight->getValue());
        connectNodes(settings, node, 0, true);
        headlight->setValue(!headlight->getValue());
        EffectInstance::ComponentsNeededMap comps;
        double passThroughTime = 0.;
        int passThroughView = 0;
        int passThroughInput = -1;
        effect->getComponentsNeededAndProduced(1., ViewIdx(0), &comps, &passThroughTime, &passThroughView, &passThroughInput);
        EXPECT_FALSE(comps[-1].empty());
    }
}

// The stub's library is missing (Tests/fixtures/renderDelegates), so it is listed but unavailable.
const char* const kStubRendererId = "NatronTestStubRendererPlugin";

class USDRenderRendererTest
    : public USDRenderNodeTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        RenderDelegates::setUtilityUnavailableForFallback(false);
        getApp()->getProject()->reset(false, true);
        USDRenderNodeTest::TearDown();
    }

    // Saves the project into tmp, resets it and loads the file back.
    bool saveResetLoad(const QTemporaryDir& tmp)
    {
        ProjectPtr project = getApp()->getProject();
        const QString dirPath = tmp.path() + QLatin1Char('/');
        const QString fileName = QString::fromUtf8("usdrender-renderer.ntpz");
        QString savedFilePath;

        if (!project->saveProject(dirPath, fileName, &savedFilePath) || !QFile::exists(savedFilePath)) {
            return false;
        }
        project->reset(false, true);

        return project->loadProject(dirPath, fileName);
    }

    static KnobChoice* rendererKnob(const NodePtr& node)
    {
        return dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamRenderer).get());
    }

    static bool selectRenderer(KnobChoice* knob,
                               const std::string& id)
    {
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                knob->setValue((int)i);

                return true;
            }
        }

        return false;
    }

    // No settings read may straddle a toggle of the availability flag: a read that began before it
    // would resolve Scene Default under the old availability.
    static void settleUntilSettingsRead(const std::vector<NodePtr>& nodes)
    {
        settleSceneJobs();
        for (const NodePtr& node : nodes) {
            USDRender* render = renderOf(node);
            ASSERT_TRUE(render != nullptr);
            ASSERT_TRUE(render->waitForSettingsReads(30000)) << "the settings reads of " << node->getScriptName_mt_safe() << " did not end";
        }
    }

    // Renders node, which must fail, and returns the node's persistent error.
    static std::string renderError(const NodePtr& node)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        EXPECT_FALSE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error));
        if (!node->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }
};

TEST_F(USDRenderRendererTest, TheRendererMenuListsSceneDefaultThenTheRegistry)
{
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), renderer->getActiveEntry().id);
    const std::vector<RenderDelegates::Delegate> delegates = RenderDelegates::list();
    const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
    ASSERT_EQ(delegates.size() + 1, entries.size());
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), entries[0].id);
    EXPECT_EQ(std::string("Scene Default"), entries[0].label);
    for (std::size_t i = 0; i < delegates.size(); ++i) {
        EXPECT_EQ(delegates[i].id, entries[i + 1].id);
    }
}

// The renderer is the Renderer knob's, else the active prim's natron:renderer, else Natron Utility.
TEST_F(USDRenderRendererTest, TheRendererKnobBeatsThePrimWhichBeatsTheFallback)
{
    // No render settings prim: Natron Utility.
    NodePtr bare = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr reader = createReader(kFixture);
    ASSERT_TRUE(bare && reader);
    connectNodes(reader, bare, 0, true);
    std::string error;
    settleSceneJobs();
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(bare, &error)) << error;

    // The prim names the stub.
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(bool(node));
    KnobChoice* defaultRenderer = dynamic_cast<KnobChoice*>(settings->getKnobByName(kUSDRenderSettingsParamDefaultRenderer).get());
    ASSERT_TRUE(defaultRenderer);
    (void)defaultRenderer->setValueFromID(kStubRendererId, 0);
    ASSERT_EQ(std::string(kStubRendererId), defaultRenderer->getActiveEntry().id);
    settleSceneJobs();
    EXPECT_EQ(std::string(kStubRendererId), activeRendererOf(node, &error)) << error;

    // The Renderer knob beats the prim.
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateStormId));
    settleSceneJobs();
    EXPECT_EQ(std::string(kRenderDelegateStormId), activeRendererOf(node, &error)) << error;
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateSceneDefaultId));
    settleSceneJobs();
    EXPECT_EQ(std::string(kStubRendererId), activeRendererOf(node, &error)) << error;

    // A prim that is not active is not used: Natron Utility.
    KnobBool* makeActive = dynamic_cast<KnobBool*>(settings->getKnobByName(kUSDRenderSettingsParamMakeActive).get());
    ASSERT_TRUE(makeActive);
    makeActive->setValue(false);
    settleSceneJobs();
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(node, &error)) << error;
}

// Scene Default without a renderer named by the scene is Natron Utility, and Storm only when Natron
// Utility cannot load; a renderer chosen on the node is never replaced.
TEST_F(USDRenderRendererTest, SceneDefaultFallsBackToNatronUtilityThenStorm)
{
    NodePtr bare = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr reader = createReader(kFixture);
    ASSERT_TRUE(bare && reader);
    connectNodes(reader, bare, 0, true);
    KnobChoice* renderer = rendererKnob(bare);
    ASSERT_TRUE(renderer);
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), renderer->getActiveEntry().id);

    std::string error;
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(bare, &error)) << error;

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateStormId));
    EXPECT_EQ(std::string(kRenderDelegateStormId), activeRendererOf(bare, &error)) << error;

    // Fresh nodes, as a node keeps the renderer it resolved from its settings until they change.
    // Set the flag before any node that could post a settings read; settle before reading, so that
    // no settings read straddles a toggle.
    RenderDelegates::setUtilityUnavailableForFallback(true);
    settleUntilSettingsRead({ bare });
    NodePtr forcedScene = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr forcedUtility = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr forcedReader = createReader(kFixture);
    ASSERT_TRUE(forcedScene && forcedUtility && forcedReader);
    connectNodes(forcedReader, forcedScene, 0, true);
    connectNodes(forcedReader, forcedUtility, 0, true);
    ASSERT_TRUE(selectRenderer(rendererKnob(forcedUtility), kRenderDelegateUtilityId));
    settleUntilSettingsRead({ bare, forcedScene, forcedUtility });
    const std::string unavailable = activeRendererOf(forcedScene, &error);
    const std::string chosen = activeRendererOf(forcedUtility, &error);
    settleUntilSettingsRead({ bare, forcedScene, forcedUtility });
    RenderDelegates::setUtilityUnavailableForFallback(false);
    EXPECT_EQ(std::string(kRenderDelegateStormId), unavailable) << error;
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), chosen) << error;
}

// A node that resolved Scene Default while Natron Utility could load resolves it again once it
// cannot: no summary read under the earlier availability is served under the new one.
TEST_F(USDRenderRendererTest, AvailabilityChangeReResolvesSceneDefault)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr reader = createReader(kFixture);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(reader != nullptr);
    connectNodes(reader, node, 0, true);
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer != nullptr);
    ASSERT_EQ(std::string(kRenderDelegateSceneDefaultId), renderer->getActiveEntry().id);
    settleUntilSettingsRead({ node });
    std::string error;
    ASSERT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(node, &error)) << error;
    settleUntilSettingsRead({ node });

    RenderDelegates::setUtilityUnavailableForFallback(true);
    settleUntilSettingsRead({ node });
    EXPECT_EQ(std::string(kRenderDelegateStormId), activeRendererOf(node, &error)) << error;
    settleUntilSettingsRead({ node });

    RenderDelegates::setUtilityUnavailableForFallback(false);
    settleUntilSettingsRead({ node });
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(node, &error)) << error;
}

// Natron Utility's overscan widens the output by its pixels on every side, and only while Natron
// Utility renders; a UV Unwrap's texels have nothing beyond them.
TEST_F(USDRenderRendererTest, UtilityOverscanGrowsTheOutputOnEverySide)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    USDRenderSettings* effect = dynamic_cast<USDRenderSettings*>(settings->getEffectInstance().get());
    ASSERT_TRUE(effect && effect->renderSettings());
    KnobInt* overscan = dynamic_cast<KnobInt*>(effect->renderSettings()->knob(kRenderDelegateUtilityId, kUtilitySettingOverscan).get());
    KnobChoice* projection = dynamic_cast<KnobChoice*>(effect->renderSettings()->knob(kRenderDelegateUtilityId, kUtilitySettingProjection).get());
    ASSERT_TRUE(overscan && projection);
    overscan->setValue(16);
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateStormId));
    RectD rod = rodOf(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ((double)kWidth, rod.x2);

    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    rod = rodOf(node);
    EXPECT_EQ(-16., rod.x1);
    EXPECT_EQ(-16., rod.y1);
    EXPECT_EQ(kWidth + 16., rod.x2);
    EXPECT_EQ(kHeight + 16., rod.y2);
    EXPECT_EQ(kWidth + 32., rod.width());
    EXPECT_EQ(kHeight + 32., rod.height());

    (void)projection->setValueFromID(kUtilityProjectionUvUnwrap, 0);
    rod = rodOf(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ((double)kWidth, rod.x2);
}

// A USDSetAttribute keys the settings scope with its content wherever its pattern points: an edit
// of one on the settings prim and of one on a camera both evaluate the summary again.
TEST_F(USDRenderRendererTest, ASetAttributeEditEvaluatesTheSettingsSummaryAgainWhateverItsPrim)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    NodePtr onSettings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    NodePtr onCamera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(onSettings && onCamera);
    dynamic_cast<KnobString*>(onSettings->getKnobByName(kUSDSetAttributeParamPrimPattern).get())->setValue(std::string(kUSDRenderSettingsDefaultPrimPath));
    dynamic_cast<KnobString*>(onSettings->getKnobByName(kUSDSetAttributeParamAttributeName).get())->setValue(RenderSettingsPrim::attributeName(kRenderDelegateUtilityId, kUtilitySettingOverscan));
    (void)dynamic_cast<KnobChoice*>(onSettings->getKnobByName(kUSDSetAttributeParamValueType).get())->setValueFromID("int", 0);
    dynamic_cast<KnobString*>(onCamera->getKnobByName(kUSDSetAttributeParamPrimPattern).get())->setValue(std::string("/World/Cam"));
    dynamic_cast<KnobString*>(onCamera->getKnobByName(kUSDSetAttributeParamAttributeName).get())->setValue(std::string("userWeight"));
    (void)dynamic_cast<KnobChoice*>(onCamera->getKnobByName(kUSDSetAttributeParamValueType).get())->setValueFromID("float", 0);
    KnobInt* overscan = dynamic_cast<KnobInt*>(onSettings->getKnobByName(kUSDSetAttributeParamValue).get());
    KnobDouble* weight = dynamic_cast<KnobDouble*>(onCamera->getKnobByName(kUSDSetAttributeParamValue).get());
    ASSERT_TRUE(overscan != nullptr);
    ASSERT_TRUE(weight != nullptr);
    overscan->setValue(8);
    disconnectNodes(settings, node, true);
    connectNodes(settings, onSettings, 0, true);
    connectNodes(onSettings, onCamera, 0, true);
    connectNodes(onCamera, node, 0, true);
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    EXPECT_EQ(-8., rodOf(node).x1);

    std::uint64_t evaluations = USDRender::settingsSummaryEvaluationCount();
    overscan->setValue(12);
    EXPECT_EQ(-12., rodOf(node).x1);
    EXPECT_LT(evaluations, USDRender::settingsSummaryEvaluationCount());

    evaluations = USDRender::settingsSummaryEvaluationCount();
    weight->setValue(2.);
    EXPECT_EQ(-12., rodOf(node).x1);
    EXPECT_LT(evaluations, USDRender::settingsSummaryEvaluationCount());
}

namespace {
const int kBakeTexels = 16;

// A quad with stLines for its UVs and no camera, baked over tile 1001 by a RenderSettings prim with
// cameraLine, of the prim at uvPrim.
std::string
bakeScene(const std::string& cameraLine,
          const std::string& stLines,
          const std::string& uvPrim)
{
    const std::string id = kRenderDelegateUtilityId;

    return std::string("#usda 1.0\n(\n    renderSettingsPrimPath = \"/Render/bake\"\n)\n\n"
                       "def Xform \"World\"\n{\n    def Mesh \"Quad\"\n    {\n"
                       "        uniform token subdivisionScheme = \"none\"\n"
                       "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                       "        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n")
        + stLines + "    }\n}\n\n"
        + "def Scope \"Render\"\n{\n    def RenderSettings \"bake\"\n    {\n" + cameraLine
        + "        uniform int2 resolution = (" + std::to_string(kBakeTexels) + ", " + std::to_string(kBakeTexels) + ")\n"
        + "        token " + RenderSettingsPrim::attributeName(id, kUtilitySettingDevice) + " = \"" + kUtilityDeviceCpu + "\"\n"
        + "        int " + RenderSettingsPrim::attributeName(id, kUtilitySettingPixelSamples) + " = 1\n"
        + "        token " + RenderSettingsPrim::attributeName(id, kUtilitySettingProjection) + " = \"" + kUtilityProjectionUvUnwrap + "\"\n"
        + "        string " + RenderSettingsPrim::attributeName(id, kUtilitySettingUvPrim) + " = \"" + uvPrim + "\"\n"
        + "        string " + RenderSettingsPrim::attributeName(id, kUtilitySettingUvPrimvar) + " = \"st\"\n"
        + "    }\n}\n";
}

const char* const kBakeFaceVaryingSt = "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                                       "            interpolation = \"faceVarying\"\n        )\n";
} // anon namespace

// A bake needs no camera, so a scene without the one its settings name, or without any, still
// bakes; a bake that cannot lay out its prim fails with the reason as the node's error.
TEST_F(USDRenderRendererTest, AUvUnwrapBakesWithoutACameraAndFailsWithItsReasonOnTheNode)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    struct Case {
        const char* name;
        std::string text;
        std::vector<std::string> named;
    };
    const std::string missingCamera = "        rel camera = </World/Cam>\n";
    const std::vector<Case> cases = {
        { "a camera the scene lacks", bakeScene(missingCamera, kBakeFaceVaryingSt, "/World/Quad"), {} },
        { "no camera", bakeScene(std::string(), kBakeFaceVaryingSt, "/World/Quad"), {} },
        { "no primvar", bakeScene(missingCamera, std::string(), "/World/Quad"), { "/World/Quad", "\"st\"" } },
        { "a uniform primvar", bakeScene(missingCamera, "        texCoord2f[] primvars:st = [(0.5, 0.5)] (\n            interpolation = \"uniform\"\n        )\n", "/World/Quad"), { "/World/Quad", "\"st\"", "constant or uniform" } },
        { "no prim", bakeScene(missingCamera, kBakeFaceVaryingSt, "/World/Gone"), { "/World/Gone" } },
    };
    std::vector<std::string> paths;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const QString filePath = tmp.path() + QString::fromUtf8("/bake-%1.usda").arg((int)i);
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(cases[i].text.c_str()), 0);
        paths.push_back(filePath.toStdString());
    }
    NodePtr reader = createReader(paths[0].c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    effect->refreshSettingsPrimMenu();
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);

    for (std::size_t i = 0; i < cases.size(); ++i) {
        const Case& c = cases[i];
        file->setValue(paths[i]);
        appPTR->clearAllCaches();
        node->clearPersistentMessage(false);
        ASSERT_FALSE(node->hasPersistentMessage()) << c.name;
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool rendered = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kBakeTexels, kBakeTexels), allPlanes(), &planes, &error, false);
        if (c.named.empty()) {
            ASSERT_TRUE(rendered) << c.name << ": " << error;
            ASSERT_EQ(3u, planes.size()) << c.name;
            ASSERT_EQ((std::size_t)kBakeTexels * kBakeTexels, planes[2].pixels.size()) << c.name;
            const std::ptrdiff_t empty = std::count(planes[2].pixels.begin(), planes[2].pixels.end(), 0.f);
            EXPECT_EQ(0, empty) << c.name << ": the quad's UVs cover the whole tile";
            QString message;
            int type = -1;
            node->getPersistentMessage(&message, &type, false);
            EXPECT_FALSE(message.contains(QString::fromUtf8("names no camera"))) << c.name << ": " << message.toStdString();
            continue;
        }
        EXPECT_FALSE(rendered) << c.name;
        ASSERT_TRUE(node->hasPersistentMessage()) << c.name;
        QString message;
        int type = -1;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeError, type) << c.name;
        for (const std::string& part : c.named) {
            EXPECT_TRUE(message.contains(QString::fromStdString(part))) << c.name << ": " << message.toStdString();
        }
    }
    HydraRender::releaseAllCpuEngines();
}

namespace {
// A box seen by /World/Cam when withCamera, and by /World/Other too when withOtherCamera, with
// renderScope after it; the stage's metadata makes the prim at settingsPath active when it is not
// empty.
std::string
cameraScene(bool withCamera,
            const std::string& settingsPath,
            const std::string& renderScope,
            bool withOtherCamera = false)
{
    std::string text = "#usda 1.0\n";
    if (!settingsPath.empty()) {
        text += "(\n    renderSettingsPrimPath = \"" + settingsPath + "\"\n)\n";
    }
    text += "\ndef Xform \"World\"\n{\n    def Cube \"Box\"\n    {\n        double size = 2\n    }\n";
    if (withCamera) {
        text += "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n";
    }

    if (withOtherCamera) {
        text += "    def Camera \"Other\"\n    {\n    }\n";
    }

    return text + "}\n\n" + renderScope;
}
} // anon namespace

// A settings prim that names no camera fails the render with an error naming its path, even when the
// scene has a camera to fall back to. A product's camera replaces the prim's only when it has a
// target, as UsdRenderComputeSpec resolves it. Without any settings prim the first camera still
// renders.
TEST_F(USDRenderRendererTest, SettingsWithoutACameraIsAnErrorNamingThePath)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto writeScene = [&tmp](const std::string& name,
                                   const std::string& text) {
        const QString filePath = tmp.path() + QLatin1Char('/') + QString::fromStdString(name);
        QFile file(filePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || (file.write(text.c_str(), (qint64)text.size()) != (qint64)text.size())) {
            ADD_FAILURE() << "cannot write " << filePath.toStdString();

            return std::string();
        }

        return filePath.toStdString();
    };
    const std::string resolution = "        uniform int2 resolution = (" + std::to_string(kWidth) + ", " + std::to_string(kHeight) + ")\n";
    struct Product {
        std::string camera;
        bool vars;
    };
    // /Render/shot authoring primCamera, over products /Render/p0, /Render/p1... in order, each with
    // its camera line and, when vars, a depth RenderVar.
    const auto settingsScope = [&resolution](const std::string& primCamera,
                                             const std::vector<Product>& products) {
        std::string text = "def Scope \"Render\"\n{\n    def RenderSettings \"shot\"\n    {\n" + primCamera + resolution;
        if (!products.empty()) {
            text += "        rel products = [";
            for (std::size_t i = 0; i < products.size(); ++i) {
                text += std::string(i ? ", " : "") + "</Render/p" + std::to_string(i) + ">";
            }
            text += "]\n";
        }
        text += "    }\n";
        for (std::size_t i = 0; i < products.size(); ++i) {
            const std::string name = "p" + std::to_string(i);
            text += "\n    def RenderProduct \"" + name + "\"\n    {\n" + products[i].camera;
            if (products[i].vars) {
                text += "        rel orderedVars = </Render/" + name + "/depth>\n\n";
                text += "        def RenderVar \"depth\"\n        {\n            uniform string sourceName = \"depth\"\n        }\n";
            }
            text += "    }\n";
        }

        return text + "}\n";
    };
    const std::string cam = "        rel camera = </World/Cam>\n";
    const std::string other = "        rel camera = </World/Other>\n";
    const std::string none = "        rel camera = None\n";

    struct Case {
        const char* name;
        std::string scope;
        // Empty when the render succeeds.
        std::vector<std::string> named;
        bool withOtherCamera = false;
    };
    const std::string noCamera = "names no camera to render through";
    const std::string primError = "The render settings prim at /Render/shot " + noCamera;
    const std::vector<Case> cases = {
        { "a prim with no camera relationship", settingsScope(std::string(), {}), { primError } },
        { "a prim whose camera relationship is authored empty", settingsScope(none, {}), { primError } },
        { "a product's empty camera keeps the prim's", settingsScope(cam, { { none, true } }), {} },
        { "a product's camera when the prim names none", settingsScope(std::string(), { { cam, true } }), {} },
        { "an empty camera on a product with no vars", settingsScope(cam, { { none, false } }), {} },
        { "a prim and its product both with no camera", settingsScope(std::string(), { { none, true } }), { primError } },
        { "only the second product empty, keeping the prim's camera", settingsScope(cam, { { other, true }, { none, true } }), { "/Render/p0", "/Render/p1", "differ in camera or resolution" }, true },
    };
    std::vector<std::string> paths;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        paths.push_back(writeScene("settings-" + std::to_string(i) + ".usda", cameraScene(true, "/Render/shot", cases[i].scope, cases[i].withOtherCamera)));
        ASSERT_FALSE(paths.back().empty()) << cases[i].name;
    }
    const std::string noCameraScene = writeScene("no-camera-scene.usda", cameraScene(false, std::string(), std::string()));
    const std::string withCameraScene = writeScene("with-camera-scene.usda", cameraScene(true, std::string(), std::string()));
    ASSERT_FALSE(noCameraScene.empty() || withCameraScene.empty());
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });

    struct Outcome {
        bool rendered = false;
        std::size_t planes = 0;
        std::string error;
        std::string message;
        int type = -1;
    };
    const auto renderOnce = [](const NodePtr& node,
                               const RectI& roi) {
        Outcome out;
        std::vector<RenderedPlane> planes;
        appPTR->clearAllCaches();
        out.rendered = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, roi, allPlanes(), &planes, &out.error, false);
        out.planes = planes.size();
        if (node->hasPersistentMessage()) {
            QString message;
            node->getPersistentMessage(&message, &out.type, false);
            out.message = message.toStdString();
        }

        return out;
    };
    const RectI roi(0, 0, kWidth, kHeight);

    // Prims made active by the stage's metadata, rendered with Scene Default, which picks Natron
    // Utility for a prim that names no renderer.
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const Case& c = cases[i];
        NodePtr reader = createReader(paths[i].c_str());
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        ASSERT_TRUE(reader && node) << c.name;
        connectNodes(reader, node, 0, true);
        ASSERT_EQ(std::string(kRenderDelegateSceneDefaultId), rendererKnob(node)->getActiveEntry().id) << c.name;
        const Outcome out = renderOnce(node, roi);
        if (c.named.empty()) {
            EXPECT_TRUE(out.rendered) << c.name << ": " << out.error;
            EXPECT_NE((int)eMessageTypeError, out.type) << c.name << ": " << out.message;
            EXPECT_EQ(std::string::npos, out.message.find(noCamera)) << c.name << ": " << out.message;
            continue;
        }
        EXPECT_FALSE(out.rendered) << c.name;
        EXPECT_EQ(0u, out.planes) << c.name;
        EXPECT_EQ((int)eMessageTypeError, out.type) << c.name << ": " << out.message;
        for (const std::string& part : c.named) {
            EXPECT_NE(std::string::npos, out.message.find(part)) << c.name << ": " << out.message;
        }
    }

    // The deep render of a prim that names no camera fails with the same error.
    {
        NodePtr reader = createReader(paths[0].c_str());
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        ASSERT_TRUE(reader && node);
        connectNodes(reader, node, 0, true);
        ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
        KnobChoice* outputKind = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamOutputKind).get());
        ASSERT_TRUE(outputKind != nullptr);
        outputKind->setValueFromID("deep", 0);
        ASSERT_EQ(eDataKindDeep, node->getEffectiveOutputDataKind());
        appPTR->clearAllCaches();
        node->clearPersistentMessage(false);
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, node, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(1., RenderScale::identity, 0, ViewIdx(0), false, roi, RectD(), 0, 1.);
        DeepImagePtr image;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->renderDeepRoI(args, &image));
        ASSERT_TRUE(node->hasPersistentMessage());
        QString message;
        int type = -1;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeError, type) << message.toStdString();
        EXPECT_TRUE(message.contains(QString::fromStdString(primError))) << message.toStdString();
    }

    // A USDRenderSettings node over a scene with no camera chooses none.
    NodePtr reader = createReader(noCameraScene.c_str());
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && settings && node);
    // The settings node's Default Renderer is Storm, which needs a GL context the test runners lack.
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, std::string(), kWidth, kHeight));
    connectNodes(reader, settings, 0, true);
    connectNodes(settings, node, 0, true);
    settleSceneJobs();
    {
        const Outcome out = renderOnce(node, roi);
        EXPECT_FALSE(out.rendered);
        EXPECT_EQ(0u, out.planes);
        EXPECT_EQ((int)eMessageTypeError, out.type) << out.message;
        EXPECT_NE(std::string::npos, out.message.find(std::string("The render settings prim at ") + kUSDRenderSettingsDefaultPrimPath + " " + noCamera)) << out.message;
    }

    // The same graph once the scene has a camera and the node chooses it: the error is gone.
    {
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        ASSERT_TRUE(file);
        file->setValue(withCameraScene);
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight));
        settleSceneJobs();
        const Outcome out = renderOnce(node, roi);
        EXPECT_TRUE(out.rendered) << out.error;
        EXPECT_EQ(3u, out.planes);
        EXPECT_NE((int)eMessageTypeError, out.type) << out.message;
        EXPECT_EQ(std::string::npos, out.message.find(noCamera)) << out.message;
    }

    // No settings prim at all: the scene's first camera renders, with a warning saying so.
    {
        NodePtr bareReader = createReader(withCameraScene.c_str());
        NodePtr bare = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        ASSERT_TRUE(bareReader && bare);
        connectNodes(bareReader, bare, 0, true);
        const Outcome out = renderOnce(bare, roi);
        EXPECT_TRUE(out.rendered) << out.error;
        EXPECT_EQ(3u, out.planes);
        EXPECT_EQ((int)eMessageTypeWarning, out.type) << out.message;
        EXPECT_NE(std::string::npos, out.message.find("no active render settings prim")) << out.message;
        EXPECT_EQ(std::string::npos, out.message.find(noCamera)) << out.message;
    }
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
    HydraRender::releaseAllCpuEngines();
}

// The Settings Prim knob beats the stage's renderSettingsPrimPath metadata.
TEST_F(USDRenderRendererTest, TheSettingsPrimKnobBeatsTheStageMetadata)
{
    NodePtr first;
    NodePtr node = createRender(kFixture, &first);
    ASSERT_TRUE(bool(node));
    // A second prim, not active, at another path and size, naming the stub.
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    ASSERT_TRUE(bool(second));
    KnobString* path = dynamic_cast<KnobString*>(second->getKnobByName(kSceneParamPrimPath).get());
    KnobBool* makeActive = dynamic_cast<KnobBool*>(second->getKnobByName(kUSDRenderSettingsParamMakeActive).get());
    KnobChoice* defaultRenderer = dynamic_cast<KnobChoice*>(second->getKnobByName(kUSDRenderSettingsParamDefaultRenderer).get());
    ASSERT_TRUE(path && makeActive && defaultRenderer);
    path->setValue(std::string("/Render/second"));
    makeActive->setValue(false);
    (void)defaultRenderer->setValueFromID(kStubRendererId, 0);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(second, "/World/Cam", 64, 32));
    disconnectNodes(first, node, true);
    connectNodes(first, second, 0, true);
    connectNodes(second, node, 0, true);

    std::string error;
    EXPECT_EQ(std::string(kRenderDelegateStormId), activeRendererOf(node, &error)) << error;
    EXPECT_EQ((double)kWidth, rodOf(node).x2);

    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    refreshSettingsPrimMenuOf(effect);
    KnobChoice* settingsPrim = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamSettingsPrim).get());
    ASSERT_TRUE(settingsPrim);
    const std::vector<ChoiceOption> entries = settingsPrim->getEntries_mt_safe();
    ASSERT_EQ(3u, entries.size());
    (void)settingsPrim->setValueFromID("/Render/second", 0);
    ASSERT_EQ(std::string("/Render/second"), settingsPrim->getActiveEntry().id);
    EXPECT_EQ(std::string(kStubRendererId), activeRendererOf(node, &error)) << error;
    const RectD rod = rodOf(node);
    EXPECT_EQ(64., rod.x2);
    EXPECT_EQ(32., rod.y2);
}

// An unavailable renderer stays chosen across a save and load, and every render is an error naming
// it rather than a Storm render.
TEST_F(USDRenderRendererTest, AnUnavailableRendererSurvivesAReloadAsANodeError)
{
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(selectRenderer(renderer, kStubRendererId));
    const std::size_t stormEngines = HydraRender::getEngineCount();
    std::string message = renderError(node);
    EXPECT_NE(std::string::npos, message.find(kStubRendererId)) << message;
    EXPECT_EQ(stormEngines, HydraRender::getEngineCount());
    const std::string name = node->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveResetLoad(tmp));
    NodePtr loaded = getApp()->getProject()->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobChoice* loadedRenderer = rendererKnob(loaded);
    ASSERT_TRUE(loadedRenderer);
    EXPECT_EQ(std::string(kStubRendererId), loadedRenderer->getActiveEntry().id);
    message = renderError(loaded);
    EXPECT_NE(std::string::npos, message.find(kStubRendererId)) << message;
}

// A saved renderer no plug-in provides is kept, as an entry of its own, and is the node's error.
TEST_F(USDRenderRendererTest, ARendererThatIsNotInstalledIsKeptOnLoad)
{
    const std::string missing = "NatronTestNoSuchRendererPlugin";
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    renderer->appendChoice(ChoiceOption(missing, missing, ""));
    ASSERT_TRUE(selectRenderer(renderer, missing));
    const std::string name = node->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveResetLoad(tmp));
    NodePtr loaded = getApp()->getProject()->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobChoice* loadedRenderer = rendererKnob(loaded);
    ASSERT_TRUE(loadedRenderer);
    EXPECT_EQ(missing, loadedRenderer->getActiveEntry().id);
    const std::vector<ChoiceOption> entries = loadedRenderer->getEntries_mt_safe();
    const int index = loadedRenderer->getValue();
    ASSERT_TRUE((index >= 0) && (index < (int)entries.size()));
    EXPECT_EQ(missing, entries[index].id);
    const std::string message = renderError(loaded);
    EXPECT_NE(std::string::npos, message.find(missing)) << message;
}

// A RenderSettings prim written by hand into a .usda, not by a USDRenderSettings node, read by a
// USDRead: its camera, resolution and cycles:samples are what the render uses. The decoy camera
// comes first in the file, so it is the camera a render without the prim would use.
const char* const kHandWrittenSettings = R"(#usda 1.0
(
    renderSettingsPrimPath = "/Render/shot"
)

def Xform "Decoy"
{
    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 1000, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

def Xform "World"
{
    def Cube "Box"
    {
        double size = 2
    }

    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

def Scope "Render"
{
    def RenderSettings "shot"
    {
        rel camera = </World/Cam>
        uniform int2 resolution = (64, 32)
        uniform token aspectRatioConformPolicy = "cropAperture"
        int cycles:samples = 3
    }
}
)";

TEST_F(USDRenderRendererTest, AHandWrittenRenderSettingsPrimIsHonoured)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString filePath = tmp.path() + QString::fromUtf8("/hand-written-settings.usda");
    {
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(kHandWrittenSettings), 0);
    }
    const std::string path = filePath.toStdString();
    NodePtr reader = createReader(path.c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);

    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    refreshSettingsPrimMenuOf(effect);
    KnobChoice* settingsPrim = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamSettingsPrim).get());
    ASSERT_TRUE(settingsPrim);
    const std::vector<ChoiceOption> entries = settingsPrim->getEntries_mt_safe();
    ASSERT_EQ(2u, entries.size());
    EXPECT_EQ(std::string("/Render/shot"), entries[1].id);

    // The resolution.
    const RectD rod = rodOf(node);
    EXPECT_EQ(64., rod.x2);
    EXPECT_EQ(32., rod.y2);
    std::string error;
    EXPECT_EQ(std::string(kRenderDelegateUtilityId), activeRendererOf(node, &error)) << error;

    // The camera: /World/Cam sees the box, the decoy sees nothing.
    if (!skipWithoutGL()) {
        std::vector<RenderedPlane> planes;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 64, 32), allPlanes(), &planes, &error)) << error;
        ASSERT_EQ(3u, planes.size());
        ASSERT_EQ((std::size_t)64 * 32, planes[1].pixels.size());
        const Coverage box = coverageOf("/World/Box", 64, 32, planes[2].pixels, planes[1].pixels, planes[0].pixels);
        EXPECT_GT(box.count, 20);
        EXPECT_NEAR(9., box.minDepth, 0.01);
    }

    // cycles:samples reaches Cycles.
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateCyclesId));
    std::vector<RenderedPlane> planes;
    std::list<ImageLayerDesc> rgba;
    rgba.push_back(ImageLayerDesc::getRGBAComponents());
    // Bypassing the cache would empty the caches after the render, releasing the engine asked next.
    appPTR->clearAllCaches();
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 64, 32), rgba, &planes, &error, false)) << error;
    PXR_NS::VtValue samples;
    ASSERT_TRUE(HydraRender::engineSetting(effect, "cycles:samples", &samples));
    EXPECT_EQ(PXR_NS::VtValue(3), samples);
    HydraRender::releaseAllCpuEngines();
}

namespace {
// A box seen by /World/Cam, whose shutter opens and closes at open and close; settings, attribute
// lines for the RenderSettings prim, override it.
std::string
shutterScene(double open,
             double close,
             const std::string& settings)
{
    return std::string("#usda 1.0\n(\n    renderSettingsPrimPath = \"/Render/shot\"\n)\n\n"
                       "def Xform \"World\"\n{\n    def Cube \"Box\"\n    {\n        double size = 2\n    }\n\n"
                       "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                       "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                       "        double shutter:open = ")
        + std::to_string(open) + "\n        double shutter:close = " + std::to_string(close) + "\n    }\n}\n\n"
        + "def Scope \"Render\"\n{\n    def RenderSettings \"shot\"\n    {\n        rel camera = </World/Cam>\n"
          "        uniform int2 resolution = (32, 16)\n"
        + settings + "    }\n}\n";
}
} // anon namespace

TEST_F(USDRenderRendererTest, TheShutterReachesNatronUtilityAndTheHash)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string id = kRenderDelegateUtilityId;
    const std::string noBlur = std::string("        bool ") + RenderSettingsPrim::attributeName(id, kUtilitySettingCameraMotionBlur) + " = 0\n"
        + "        bool " + RenderSettingsPrim::attributeName(id, kUtilitySettingTransformMotionBlur) + " = 0\n"
        + "        bool " + RenderSettingsPrim::attributeName(id, kUtilitySettingDeformationMotionBlur) + " = 0\n";
    struct Case {
        const char* name;
        std::string text;
        PXR_NS::GfVec2d interval;
    };
    const std::vector<Case> cases = {
        { "centred", shutterScene(-0.25, 0.25, std::string()), PXR_NS::GfVec2d(-0.25, 0.25) },
        { "opening", shutterScene(0., 0.5, std::string()), PXR_NS::GfVec2d(0., 0.5) },
        { "closing", shutterScene(-0.5, 0., std::string()), PXR_NS::GfVec2d(-0.5, 0.) },
        { "unblurred", shutterScene(0., 0.5, noBlur), PXR_NS::GfVec2d(0., 0.) },
    };
    std::vector<std::string> paths;
    for (const Case& c : cases) {
        const QString filePath = tmp.path() + QString::fromUtf8("/shutter-") + QString::fromUtf8(c.name) + QString::fromUtf8(".usda");
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(c.text.c_str()), 0);
        paths.push_back(filePath.toStdString());
    }
    NodePtr reader = createReader(paths[0].c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    effect->refreshSettingsPrimMenu();
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });

    std::set<U64> hashes;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        file->setValue(paths[i]);
        EXPECT_TRUE(hashes.insert(node->getHashValue()).second) << cases[i].name << " left the hash of another shutter";
        std::vector<RenderedPlane> planes;
        std::list<ImageLayerDesc> rgba;
        rgba.push_back(ImageLayerDesc::getRGBAComponents());
        std::string error;
        appPTR->clearAllCaches();
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 32, 16), rgba, &planes, &error, false)) << cases[i].name << ": " << error;
        PXR_NS::VtValue interval;
        ASSERT_TRUE(HydraRender::engineSetting(effect, kRenderDelegateUtilityShutterSetting, &interval)) << cases[i].name;
        ASSERT_TRUE(interval.IsHolding<PXR_NS::GfVec2d>()) << cases[i].name;
        EXPECT_EQ(cases[i].interval, interval.UncheckedGet<PXR_NS::GfVec2d>()) << cases[i].name;
    }
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
    HydraRender::releaseAllCpuEngines();
}

TEST_F(USDRenderRendererTest, ChangingTheRendererChangesTheHash)
{
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    // A USDRead's hash is a placeholder until its first evaluation walks the file; settle it so the
    // hashes below are not taken across that change.
    std::string error;
    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;
    const U64 stormHash = node->getHashValue();
    ASSERT_TRUE(selectRenderer(renderer, kStubRendererId));
    const U64 stubHash = node->getHashValue();
    EXPECT_NE(stormHash, stubHash);
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateSceneDefaultId));
    EXPECT_EQ(stormHash, node->getHashValue());
}

TEST_F(USDRenderRendererTest, TheRefinementKnobsLeaveTheHashAloneAndFollowTheResolvedRenderer)
{
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    KnobBool* progressive = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProgressive).get());
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    KnobChoice* playback = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamPlaybackSamples).get());
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(progressive);
    ASSERT_TRUE(pause);
    ASSERT_TRUE(playback);
    std::string error;
    ASSERT_FALSE(activeRendererOf(node, &error).empty()) << error;

    EXPECT_TRUE(progressive->getValue());
    EXPECT_FALSE(pause->getValue());
    EXPECT_EQ(std::string(kUSDRenderPlaybackFirstPassId), playback->getActiveEntry().id);

    const U64 hash = node->getHashValue();
    progressive->setValue(false);
    EXPECT_EQ(hash, node->getHashValue());
    pause->setValue(true);
    EXPECT_EQ(hash, node->getHashValue());
    (void)playback->setValueFromID(kUSDRenderPlaybackFinalSamplesId, 0);
    EXPECT_EQ(std::string(kUSDRenderPlaybackFinalSamplesId), playback->getActiveEntry().id);
    EXPECT_EQ(hash, node->getHashValue());

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateStormId));
    EXPECT_FALSE(progressive->isEnabled(0));
    EXPECT_FALSE(pause->isEnabled(0));
    EXPECT_FALSE(playback->isEnabled(0));

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateUtilityId));
    EXPECT_TRUE(progressive->isEnabled(0));
    EXPECT_TRUE(pause->isEnabled(0));
    EXPECT_TRUE(playback->isEnabled(0));
}

// After playback, or once a shown pass's request is gone, the viewer asks again only where a USDRender may give a
// further pass.
TEST_F(USDRenderRendererTest, WithoutARequestOnlyARendererThatRefinesIsAskedForAPass)
{
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    KnobBool* progressive = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProgressive).get());
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(progressive);
    ASSERT_TRUE(pause);
    const EffectInstancePtr effect = node->getEffectInstance();

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateUtilityId));
    EXPECT_TRUE(ViewerInstance::wantsRefinementFollowUp(effect, AbortableRenderInfoPtr()));

    pause->setValue(true);
    EXPECT_FALSE(ViewerInstance::wantsRefinementFollowUp(effect, AbortableRenderInfoPtr()));
    pause->setValue(false);

    progressive->setValue(false);
    EXPECT_FALSE(ViewerInstance::wantsRefinementFollowUp(effect, AbortableRenderInfoPtr()));
    progressive->setValue(true);

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateStormId));
    EXPECT_FALSE(ViewerInstance::wantsRefinementFollowUp(effect, AbortableRenderInfoPtr()));
}

TEST_F(USDRenderRendererTest, APauseEditHeldBackByARenderReachesTheRenderThreads)
{
    struct QueueWritesScope {
        QueueWritesScope() { EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(true); }
        ~QueueWritesScope() { EffectInstance::setQueuesWritesDuringBackgroundRendersForTesting(false); }
    };

    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    const USDRender* render = dynamic_cast<const USDRender*>(node->getEffectInstance().get());
    ASSERT_TRUE(pause != NULL);
    ASSERT_TRUE(render != NULL);
    const auto pausedOnARenderThread = [render]() {
        bool paused = false;
        std::thread reader([&]() { paused = render->refinementPaused(); });
        reader.join();

        return paused;
    };
    EXPECT_FALSE(pausedOnARenderThread());

    for (int on = 1; on >= 0; --on) {
        SCOPED_TRACE(on ? "pausing" : "unpausing");
        const QueueWritesScope queueWrites;
        std::unique_ptr<RenderingFlagSetter> rendering(new RenderingFlagSetter(node));
        const bool before = pause->getRawValue(0);
        pause->setValue(on != 0);
        EXPECT_EQ(before, pause->getRawValue(0)) << "the edit applied while the node rendered";
        EXPECT_EQ(on != 0, render->refinementPaused());
        EXPECT_EQ(on != 0, pausedOnARenderThread());
        rendering.reset();
    }
}

// HDX_MSAA_SAMPLE_COUNT is read once per process and would change the bits of every other Storm render
// in it, so Tests/SuiteProperties.cmake sets it for this suite's process alone.
class USDRenderSingleSampleTest
    : public USDRenderRendererTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderRendererTest::SetUp();
        // Natron Utility too traces one ray through each pixel's centre, and Storm renders the cage,
        // which a level above 0 would refine on the Utility side. Storm has no reflections.
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingSubdivisionSurfaces, PXR_NS::VtValue(false) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) }, { kUtilitySettingRenderMode, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay)) } });
        const char* samples = std::getenv("HDX_MSAA_SAMPLE_COUNT");
        ASSERT_TRUE(samples && (std::strcmp(samples, "1") == 0)) << "run this suite alone with HDX_MSAA_SAMPLE_COUNT=1, as ctest does";
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
        USDRenderRendererTest::TearDown();
    }
};

TEST_F(USDRenderSingleSampleTest, NatronUtilityMatchesStorm)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    const RectI window(0, 0, kWidth, kHeight);
    std::vector<RenderedPlane> storm;
    std::vector<RenderedPlane> utility;
    std::string error;

    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, allPlanes(), &storm, &error)) << error;
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateUtilityId));
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, allPlanes(), &utility, &error)) << error;
    ASSERT_EQ(3u, storm.size());
    ASSERT_EQ(3u, utility.size());

    const std::size_t pixels = (std::size_t)kWidth * kHeight;
    ASSERT_EQ(pixels * 4, utility[0].pixels.size());
    ASSERT_EQ(pixels, utility[1].pixels.size());
    ASSERT_EQ(pixels, utility[2].pixels.size());

    const std::size_t compared = expectMatchesSingleSampleStorm(storm[1].pixels, storm[2].pixels, utility[1].pixels, utility[2].pixels);
    EXPECT_GT(compared, 100u);

    const float boxId = HydraRender::hashToFloat(HydraRender::primPathHash("/World/Box"));
    const float ballId = HydraRender::hashToFloat(HydraRender::primPathHash("/World/Ball"));
    std::size_t boxPixels = 0;
    std::size_t ballPixels = 0;
    for (std::size_t i = 0; i < pixels; ++i) {
        if (sameBits(utility[2].pixels[i], ballId)) {
            ++ballPixels;
        } else if (sameBits(utility[2].pixels[i], boxId)) {
            ++boxPixels;
            // The box has no material and the scene no light, which leaves it unlit.
            EXPECT_EQ(0.f, utility[0].pixels[i * 4]);
            EXPECT_EQ(0.f, utility[0].pixels[i * 4 + 1]);
            EXPECT_EQ(0.f, utility[0].pixels[i * 4 + 2]);
            EXPECT_EQ(1.f, utility[0].pixels[i * 4 + 3]);
        }
    }
    EXPECT_GT(boxPixels, 100u);
    EXPECT_GT(ballPixels, 0u);
}

TEST_F(USDRenderSingleSampleTest, NatronUtilityPicksNestedInstancesAsStormDoes)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kNestedInstancesFixture);
    ASSERT_TRUE(stage);
    const int stormOwner = 0;
    const int utilityOwner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &stormOwner);
    HydraRender::Result storm;
    HydraRender::Result utility;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &storm, &error)) << error;
    expectNestedInstancesInPlace(storm);
    request.owner = &utilityOwner;
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    ASSERT_TRUE(HydraRender::render(request, &utility, &error)) << error;
    EXPECT_GT(expectMatchesSingleSampleStorm(storm.depth, storm.primId, utility.depth, utility.primId), 100u);
    HydraRender::releaseAll();
}

TEST_F(USDRenderRendererTest, ThePurposeKnobsDefaultToRenderOnlyAndChooseWhatEachRendererDraws)
{
    NodePtr node = createRender(kPurposeFixture);
    ASSERT_TRUE(bool(node));
    KnobBool* render = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamRenderPurpose).get());
    KnobBool* proxy = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProxyPurpose).get());
    KnobBool* guide = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamGuidePurpose).get());
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(render && proxy && guide && renderer);
    EXPECT_EQ(std::string("Render Purpose"), render->getLabel());
    EXPECT_EQ(std::string("Proxy Purpose"), proxy->getLabel());
    EXPECT_EQ(std::string("Guide Purpose"), guide->getLabel());
    EXPECT_TRUE(render->getValue());
    EXPECT_FALSE(proxy->getValue());
    EXPECT_FALSE(guide->getValue());

    const std::string defaultPrim = "/World/Default";
    const std::string renderPrim = "/World/Render";
    const std::string proxyPrim = "/World/Proxy";
    const std::string guidePrim = "/World/Guide";
    const std::vector<std::string> prims = { defaultPrim, renderPrim, proxyPrim, guidePrim };
    const auto shown = [&node, &prims]() {
        std::vector<RenderedPlane> planes;
        std::string error;

        EXPECT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error)) << error;

        return planes.size() == 3 ? primsIn(planes[2].pixels, prims) : std::set<std::string>();
    };
    const auto expectToggles = [&]() {
        EXPECT_EQ(std::set<std::string>({ defaultPrim, renderPrim }), shown());
        const U64 defaultHash = node->getHashValue();
        proxy->setValue(true);
        EXPECT_NE(defaultHash, node->getHashValue());
        EXPECT_EQ(std::set<std::string>({ defaultPrim, renderPrim, proxyPrim }), shown());
        render->setValue(false);
        EXPECT_EQ(std::set<std::string>({ defaultPrim, proxyPrim }), shown());
        guide->setValue(true);
        EXPECT_EQ(std::set<std::string>({ defaultPrim, proxyPrim, guidePrim }), shown());
        proxy->setValue(false);
        guide->setValue(false);
        render->setValue(true);
        EXPECT_EQ(std::set<std::string>({ defaultPrim, renderPrim }), shown());
    };

    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateUtilityId));
    expectToggles();
    if (skipWithoutGL()) {
        return;
    }
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateStormId));
    expectToggles();
}

#ifdef NATRON_HAVE_GPU
namespace {
// Puts a forced GPU context in the application's place while it lives, since the application's may
// refuse a CPU-type device. The Utility engines hold the context's runtime, so they go first. A non-zero
// poolBudget caps the runtime's buffer pool, so that a frame runs out of device memory.
class OwnGpuContext {
public:
    explicit OwnGpuContext(std::uint64_t poolBudget = 0)
    {
        GpuContextOptions options;
        std::shared_ptr<std::string> logged = std::make_shared<std::string>();

        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        options.infoLog = [logged](const std::string& line) {
            *logged = line;
        };

        std::unique_ptr<GpuContext> own(new GpuContext(options));

        if (!own->waitForInit(std::chrono::seconds(60)) || !own->isAvailable()) {
            unavailable = logged->empty() ? std::string("the GPU context did not come up") : *logged;

            return;
        }
        if (poolBudget) {
            own->runtime()->pool().setUserBudget(poolBudget);
        }
        _saved = appPTR->swapGpuContextForTests(std::move(own));
        _swapped = true;
    }

    ~OwnGpuContext()
    {
        HydraRender::releaseAll();
        appPTR->clearAllCaches();
        if (_swapped) {
            appPTR->swapGpuContextForTests(std::move(_saved));
        }
    }

    gpu::GpuRuntime* runtime() const
    {
        return _swapped ? appPTR->getGpuContext()->runtime() : nullptr;
    }

    std::string unavailable;

private:
    std::unique_ptr<GpuContext> _saved;
    bool _swapped = false;
};

const std::uint64_t kStarvedPoolBytes = 1024;
} // anon namespace

TEST_F(USDRenderRendererTest, AnAutoUtilityRenderThatFallsBackToTheCpuWarnsOnTheNode)
{
    OwnGpuContext gpu(kStarvedPoolBytes);

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    NodePtr node = createRender();
    ASSERT_TRUE(bool(node));
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateUtilityId));
    HydraRender::releaseAll();

    std::vector<RenderedPlane> planes;
    std::string error;

    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), allPlanes(), &planes, &error)) << error;
    ASSERT_TRUE(node->hasPersistentMessage());

    QString message;
    int type = -1;

    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("out of memory"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Rendered on CPU"))) << message.toStdString();
    HydraRender::releaseAll();
}

TEST_F(USDRenderRendererTest, ARayRenderAfterARasterFallbackClearsTheFallbackWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string id = kRenderDelegateUtilityId;
    const std::string onCpu = std::string("        token ") + RenderSettingsPrim::attributeName(id, kUtilitySettingDevice) + " = \"" + kUtilityDeviceCpu + "\"\n";
    const std::string raster = onCpu + "        token " + RenderSettingsPrim::attributeName(id, kUtilitySettingRenderMode) + " = \"" + kUtilityRenderModeRaster + "\"\n";
    const std::string ray = onCpu + "        token " + RenderSettingsPrim::attributeName(id, kUtilitySettingRenderMode) + " = \"" + kUtilityRenderModeRay + "\"\n";
    std::vector<std::string> paths;
    for (const std::pair<const char*, std::string>& c : { std::make_pair("raster", raster), std::make_pair("ray", ray) }) {
        const QString filePath = tmp.path() + QString::fromUtf8("/mode-") + QString::fromUtf8(c.first) + QString::fromUtf8(".usda");
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(shutterScene(-0.25, 0.25, c.second).c_str()), 0);
        paths.push_back(filePath.toStdString());
    }
    NodePtr reader = createReader(paths[0].c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    effect->refreshSettingsPrimMenu();
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
    const QString fallback = QString::fromUtf8("Render Mode is Raster");

    for (std::size_t i = 0; i < paths.size(); ++i) {
        file->setValue(paths[i]);
        std::vector<RenderedPlane> planes;
        std::list<ImageLayerDesc> rgba;
        rgba.push_back(ImageLayerDesc::getRGBAComponents());
        std::string error;
        appPTR->clearAllCaches();
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 32, 16), rgba, &planes, &error, false)) << paths[i] << ": " << error;

        QString message;
        int type = -1;

        node->getPersistentMessage(&message, &type, false);
        if (i == 0) {
            EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
            EXPECT_TRUE(message.contains(fallback)) << message.toStdString();
        } else {
            EXPECT_EQ((int)eMessageTypeInfo, type) << message.toStdString();
            EXPECT_FALSE(message.contains(fallback)) << message.toStdString();
            EXPECT_TRUE(message.contains(QString::fromUtf8("Rendered on CPU"))) << message.toStdString();
        }
    }
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
    HydraRender::releaseAllCpuEngines();
}

namespace {
struct SchedulerFrame {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameFuturePtr future;
};
} // anon namespace

class USDRenderUtilityGpuTest
    : public USDRenderRendererTest {
protected:
    // Sets the Device menu the settings node shows for Natron Utility to the entry device.
    static bool selectUtilityDevice(const NodePtr& settings,
                                    const std::string& device)
    {
        const USDRenderSettings* effect = dynamic_cast<const USDRenderSettings*>(settings->getEffectInstance().get());
        const RenderSettingsKnobs* knobs = effect ? effect->renderSettings() : nullptr;

        if (!knobs) {
            return false;
        }
        for (const std::pair<std::string, std::string>& setting : knobs->audit(kRenderDelegateUtilityId)) {
            if (setting.first == kUtilitySettingDevice) {
                KnobChoice* knob = dynamic_cast<KnobChoice*>(settings->getKnobByName(setting.second).get());

                return knob && selectRenderer(knob, device);
            }
        }

        return false;
    }

    // Renders root's colour over the format as a frame of the scheduler, with the tasks of gpuNodes
    // placed on the GPU as placeGraph() would if every region were accepted. forViewer renders it as a viewer
    // request that accepts refinement does, keeping the root on the device.
    bool renderFrame(const NodePtr& root,
                     const std::vector<NodePtr>& gpuNodes,
                     SchedulerFrame* run,
                     std::string* error,
                     bool forViewer = false)
    {
        const double time = 1.;

        run->abortInfo = AbortableRenderInfo::create(true, 0);
        if (forViewer) {
            run->abortInfo->setAcceptsRefinement();
        }
        run->stats = std::make_shared<RenderStats>(false);

        ParallelRenderArgsSetter frameArgs(time, ViewIdx(0), forViewer, false, run->abortInfo, root, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, run->stats);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();

        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0, RectD(0, 0, kWidth, kHeight), root, *request) == eStatusFailed) {
            *error = "the request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);
        run->context = FrameRenderContext::create(time, ViewIdx(0), forViewer, false, run->abortInfo, root, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, run->stats);
        run->context->setRequest(request);
        run->context->setWantsRootOnDevice(forViewer);

        FrameGraph graph = RenderScheduler::buildGraph(run->context, root, time, ViewIdx(0), 0);

        if (graph.tasks.empty()) {
            *error = "the frame has no task";

            return false;
        }
        // A root nobody consumes asks for every plane it produces, and a task of several planes stays on the CPU;
        // the viewer narrows its root to the plane it shows the same way.
        graph.tasks.front().components = std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents());

        std::set<const Node*> onGpu;

        for (const NodePtr& node : gpuNodes) {
            onGpu.insert(node.get());
        }

        const FrameRenderContextPtr context = run->context;
        PlacementInputs inputs;

        inputs.canRenderOnGpu = [onGpu, context](const FrameGraph::Task& task, GpuRefusal*) {
            GpuQuery query;
            const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(task.key.node->getEffectInstance().get());

            return onGpu.count(task.key.node.get()) && makeGpuQueryForTask(task, *context, &query) && native && native->canRenderOnGpu(query);
        };
        placeGraph(graph, inputs);
        run->future = appPTR->getRenderScheduler()->submit(run->context, std::move(graph), RenderScheduler::Priority::Interactive);
        if (run->future->wait() != EffectInstance::eRenderRoIRetCodeOk) {
            *error = "the frame failed";

            return false;
        }

        return true;
    }

    static int gpuRunsOf(const SchedulerFrame& run,
                         const NodePtr& node)
    {
        const std::map<std::string, int> runs = run.stats->getGpuTasksPerNode();
        const std::map<std::string, int>::const_iterator found = runs.find(node->getScriptName_mt_safe());

        return (found == runs.end()) ? 0 : found->second;
    }

    // The frame's root colour as float RGBA rows from the bottom one, empty if it has none.
    static std::vector<float> rootRgba(const SchedulerFrame& run)
    {
        const std::map<ImageLayerDesc, ImagePtr> planes = run.future->getRootPlanes();

        if (planes.empty() || !planes.begin()->second || (planes.begin()->second->getBitDepth() != eImageBitDepthFloat)) {
            return std::vector<float>();
        }

        const ImagePtr& image = planes.begin()->second;
        const int nComps = (int)image->getComponentsCount();
        std::vector<float> out((std::size_t)kWidth * kHeight * 4, 0.f);
        Image::ReadAccess access = image->getReadRights();

        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const float* pixel = (const float*)access.pixelAt(x, y);

                if (!pixel) {
                    continue;
                }
                for (int c = 0; c < std::min(nComps, 4); ++c) {
                    out[((std::size_t)y * kWidth + x) * 4 + c] = pixel[c];
                }
            }
        }

        return out;
    }
};

// A GPU frame's colour stays on the device: a GPU Grade reads it there, so the frame downloads only
// its root, and a CPU render downloads the same pixels from the device when it maps them.
TEST_F(USDRenderUtilityGpuTest, AGpuGradeReadsTheGpuFrameOnTheDeviceAndTheCpuMapsTheSamePixels)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    NodePtr settings;
    NodePtr render = createRender(kFixture, &settings);

    ASSERT_TRUE(bool(render));
    ASSERT_TRUE(selectRenderer(rendererKnob(render), kRenderDelegateUtilityId));
    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceGpu));

    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);

    ASSERT_TRUE(bool(grade));
    ASSERT_TRUE(setKnobValues(grade, "multiply", { 2., 2., 2., 2. }));
    ASSERT_TRUE(setKnobValues(grade, "offset", { 0.1, 0.1, 0.1, 0.1 }));
    connectNodes(render, grade, 0, true);
    HydraRender::releaseAll();

    const std::uint64_t mapped = UtilityRenderBuffer::deviceDownloadCount();
    SchedulerFrame graded;
    std::string error;

    ASSERT_TRUE(renderFrame(grade, { render, grade }, &graded, &error)) << error;
    EXPECT_LT(0, gpuRunsOf(graded, render));
    EXPECT_LT(0, gpuRunsOf(graded, grade));
    EXPECT_EQ(0, graded.stats->getUploadCount());
    EXPECT_EQ(1, graded.stats->getDownloadCount()) << "only the root comes back to the host";
    EXPECT_EQ(0, graded.context->getStore().downloadCount());
    EXPECT_EQ(mapped, UtilityRenderBuffer::deviceDownloadCount()) << "the film was mapped on the host";

    SchedulerFrame plain;

    ASSERT_TRUE(renderFrame(render, { render }, &plain, &error)) << error;
    EXPECT_LT(0, gpuRunsOf(plain, render));
    EXPECT_EQ(mapped, UtilityRenderBuffer::deviceDownloadCount()) << "the film was mapped on the host";

    const std::vector<float> onGpu = rootRgba(plain);
    const std::vector<float> gradedOnGpu = rootRgba(graded);
    std::vector<RenderedPlane> planes;

    ASSERT_TRUE(renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    EXPECT_GT(UtilityRenderBuffer::deviceDownloadCount(), mapped) << "the CPU render did not map a GPU frame";
    ASSERT_EQ(1u, planes.size());

    const std::vector<float>& onCpu = planes.front().pixels;

    ASSERT_EQ((std::size_t)kWidth * kHeight * 4, onCpu.size());
    ASSERT_EQ(onCpu.size(), onGpu.size());
    ASSERT_EQ(onCpu.size(), gradedOnGpu.size());
    EXPECT_EQ(0, std::memcmp(onCpu.data(), onGpu.data(), onCpu.size() * sizeof(float)));

    std::size_t covered = 0;

    for (std::size_t i = 0; i < onCpu.size(); i += 4) {
        covered += (onCpu[i + 3] > 0.f) ? 1 : 0;
        for (std::size_t c = 0; c < 3; ++c) {
            const float want = 2.f * onCpu[i + c] + 0.1f;

            ASSERT_NEAR(want, gradedOnGpu[i + c], 1e-5f * std::max(1.f, std::fabs(want))) << "pixel " << (i / 4) << " channel " << c;
        }
    }
    EXPECT_GT(covered, 100u) << "the frame is empty, which proves nothing";
}

// A viewer's GPU frame refines pass by pass only while Progressive is on: off, one render returns the final samples.
TEST_F(USDRenderUtilityGpuTest, WithProgressiveOffAViewerGpuFrameTakesTheFinalSamples)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    NodePtr settings;
    NodePtr render = createRender(kFixture, &settings);

    ASSERT_TRUE(bool(render));
    ASSERT_TRUE(selectRenderer(rendererKnob(render), kRenderDelegateUtilityId));
    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceGpu));

    USDRenderSettings* effect = dynamic_cast<USDRenderSettings*>(settings->getEffectInstance().get());
    const RenderSettingsKnobs* knobs = effect ? effect->renderSettings() : nullptr;
    KnobInt* pixelSamples = knobs ? dynamic_cast<KnobInt*>(knobs->knob(kRenderDelegateUtilityId, kUtilitySettingPixelSamples).get()) : nullptr;

    ASSERT_TRUE(pixelSamples != nullptr);
    // Enough passes that the frame is still refining when its first one is shown.
    pixelSamples->setValue(16);

    KnobBool* progressive = dynamic_cast<KnobBool*>(render->getKnobByName(kUSDRenderParamProgressive).get());

    ASSERT_TRUE(progressive != nullptr);
    HydraRender::releaseAll();

    SchedulerFrame refined;
    std::string error;

    ASSERT_TRUE(renderFrame(render, { render }, &refined, &error, true)) << error;
    EXPECT_LT(0, gpuRunsOf(refined, render));
    EXPECT_TRUE(refined.abortInfo->isRefining()) << "with Progressive on, the frame should stop at a pass";

    progressive->setValue(false);
    HydraRender::releaseAll();

    SchedulerFrame whole;

    ASSERT_TRUE(renderFrame(render, { render }, &whole, &error, true)) << error;
    EXPECT_LT(0, gpuRunsOf(whole, render));
    EXPECT_FALSE(whole.abortInfo->isRefining()) << "with Progressive off, the frame should be rendered to its final samples";
}

namespace {
// Whether native takes the GPU for query, asked off the main thread: the main thread is given the
// settings summary stored before the last edit until a worker reads the new one.
bool
canRenderOnGpuOffTheMainThread(const NativeEffectBase* native,
                               const GpuQuery& query)
{
    return std::async(std::launch::async, [native, &query]() { return native->canRenderOnGpu(query); }).get();
}
} // anon namespace

// An Auto frame that ran out of GPU memory keeps later Auto frames off the GPU, but not a frame the
// Device setting forces onto it.
TEST_F(USDRenderUtilityGpuTest, AnAutoFallbackDoesNotRefuseAForcedGpuRender)
{
    OwnGpuContext gpu(kStarvedPoolBytes);

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    NodePtr settings;
    NodePtr render = createRender(kFixture, &settings);

    ASSERT_TRUE(bool(render));
    ASSERT_TRUE(selectRenderer(rendererKnob(render), kRenderDelegateUtilityId));
    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceAuto));
    HydraRender::releaseAll();

    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(render->getEffectInstance().get());

    ASSERT_TRUE(native);

    GpuQuery query;

    query.time = 1.;
    query.view = ViewIdx(0);
    query.plane = ImageLayerDesc::getRGBAComponents();
    query.nComps = 4;
    query.bitDepth = eImageBitDepthFloat;
    ASSERT_TRUE(canRenderOnGpuOffTheMainThread(native, query));

    SchedulerFrame run;
    std::string error;

    ASSERT_TRUE(renderFrame(render, { render }, &run, &error)) << error;
    ASSERT_FALSE(canRenderOnGpuOffTheMainThread(native, query)) << "the Auto frame did not fall back to the CPU, which proves nothing";

    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceGpu));
    EXPECT_TRUE(canRenderOnGpuOffTheMainThread(native, query)) << "an Auto fallback refused a frame forced onto the GPU";

    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceAuto));
    EXPECT_FALSE(canRenderOnGpuOffTheMainThread(native, query));
    HydraRender::releaseAll();
}

namespace {
// Forces the GPU regions into strips of rows rows while it lives. The row cap alone only bounds the
// height of strips a region already needs, so the buffer range is capped below a whole RGBA frame too.
class StripRows {
public:
    explicit StripRows(int rows)
    {
        const std::uint64_t wholeFrameBytes = (std::uint64_t)kWidth * kHeight * 4 * sizeof(float);

        setGpuStripOverridesForTests(wholeFrameBytes / 2, rows);
    }

    ~StripRows()
    {
        setGpuStripOverridesForTests(0, 0);
    }
};
} // anon namespace

// Each strip of a region copies its window out of one GPU frame, so the frame renders once however
// many strips there are, and gives the pixels the CPU maps.
TEST_F(USDRenderUtilityGpuTest, AStrippedRegionRendersTheUtilityFrameOnce)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    NodePtr settings;
    NodePtr render = createRender(kFixture, &settings);

    ASSERT_TRUE(bool(render));
    ASSERT_TRUE(selectRenderer(rendererKnob(render), kRenderDelegateUtilityId));
    ASSERT_TRUE(selectUtilityDevice(settings, kUtilityDeviceGpu));
    HydraRender::releaseAll();

    const std::uint64_t renders = HydraRender::getEngineRenderCount();
    SchedulerFrame stripped;
    std::string error;

    {
        const StripRows strips(32);

        ASSERT_TRUE(renderFrame(render, { render }, &stripped, &error)) << error;
    }
    EXPECT_LT(0, gpuRunsOf(stripped, render));
    EXPECT_GT(stripped.stats->getDownloadCount(), 1) << "the region did not run as strips";
    EXPECT_EQ(renders + 1, HydraRender::getEngineRenderCount()) << "the strips did not share one frame";

    const std::vector<float> onGpu = rootRgba(stripped);
    std::vector<RenderedPlane> planes;

    ASSERT_TRUE(renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());

    const std::vector<float>& onCpu = planes.front().pixels;

    ASSERT_EQ((std::size_t)kWidth * kHeight * 4, onCpu.size());
    ASSERT_EQ(onCpu.size(), onGpu.size());
    EXPECT_EQ(0, std::memcmp(onCpu.data(), onGpu.data(), onCpu.size() * sizeof(float)));
}
#endif // NATRON_HAVE_GPU

TEST_F(USDRenderRendererTest, TheMetadataFollowsThePurposeKnobs)
{
    NodePtr node = createRender(kPurposeFixture);
    ASSERT_TRUE(bool(node));
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    KnobBool* render = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamRenderPurpose).get());
    KnobBool* proxy = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProxyPurpose).get());
    KnobBool* guide = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamGuidePurpose).get());
    ASSERT_TRUE(effect && render && proxy && guide);
    const auto named = [effect](const char* path) {
        char key[32];
        std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", HydraRender::primPathHash(path));

        return outputMetadataOffTheMainThread(effect).getString(key).has_value();
    };

    EXPECT_TRUE(named("/World/Default"));
    EXPECT_TRUE(named("/World/Render"));
    EXPECT_FALSE(named("/World/Proxy"));
    EXPECT_FALSE(named("/World/Guide"));
    render->setValue(false);
    proxy->setValue(true);
    guide->setValue(true);
    EXPECT_TRUE(named("/World/Default"));
    EXPECT_FALSE(named("/World/Render"));
    EXPECT_TRUE(named("/World/Proxy"));
    EXPECT_TRUE(named("/World/Guide"));
}

// Each level of a nested instancer multiplies the flattened instance list, and the decoded path names
// the instance only if its index counts through the levels in the order Storm's does.
TEST(USDRenderRenderers, NatronUtilityDecodesNestedInstancesToTheirOwnPaths)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kNestedInstancesFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    HydraRender::Result utility;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &utility, &error)) << error;
    expectNestedInstancesInPlace(utility);
    HydraRender::releaseAll();
}

// The abort is first polled 20 ms in, and the render is large enough to be drawing tiles by then and
// nowhere near done. Keeping the engine is the proof the delegate stopped: one that cannot stop has
// its engine dropped.
TEST(USDRenderRenderers, CancellingNatronUtilityStopsItKeepsItsEngineAndTheNextRenderWorks)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    HydraRender::Result before;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &before, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();

    HydraRender::Request large = request;
    large.width = 4096;
    large.height = 4096;
    large.aborted = []() { return true; };
    HydraRender::Result cancelled;
    EXPECT_FALSE(HydraRender::render(large, &cancelled, &error));
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());

    HydraRender::Result after;
    error.clear();
    ASSERT_TRUE(HydraRender::render(request, &after, &error)) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    ASSERT_EQ(before.depth.size(), after.depth.size());
    EXPECT_EQ(0, std::memcmp(before.depth.data(), after.depth.data(), before.depth.size() * sizeof(float)));
    EXPECT_EQ(0, std::memcmp(before.primId.data(), after.primId.data(), before.primId.size() * sizeof(float)));
    HydraRender::releaseAll();
}

// A new seed changes only how the frame samples, so the engine, its synced scene and its structures stay; a
// subdivision level changes what the meshes sync to, so the engine is made again.
TEST(USDRenderRenderers, ANewSeedKeepsNatronUtilitysEngine)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
    request.settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    request.settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(2);
    request.settings[kUtilitySettingSeed] = PXR_NS::VtValue(1);
    HydraRender::Result first;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &first, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    const std::uint64_t renders = HydraRender::getEngineRenderCount();

    request.settings[kUtilitySettingSeed] = PXR_NS::VtValue(2);
    HydraRender::Result reseeded;
    ASSERT_TRUE(HydraRender::render(request, &reseeded, &error)) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_LT(renders, HydraRender::getEngineRenderCount()) << "the new seed was not rendered";
    EXPECT_EQ(first.primId.size(), reseeded.primId.size());

    request.settings[kUtilitySettingSubdivisionSurfaces] = PXR_NS::VtValue(true);
    HydraRender::Result subdivided;
    ASSERT_TRUE(HydraRender::render(request, &subdivided, &error)) << error;
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());
    HydraRender::releaseAll();
}

// How points draw is chosen per frame, so changing the shape or the blend keeps the engine and draws a frame under it.
TEST(USDRenderRenderers, ChangingThePointShapeOrBlendKeepsNatronUtilitysEngine)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
    request.settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    request.settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(1);
    HydraRender::Result first;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &first, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    std::uint64_t renders = HydraRender::getEngineRenderCount();
    const char* const changes[][2] = {
        { kUtilitySettingPointShape, kUtilityPointShapeSphere },
        { kUtilitySettingPointShape, kUtilityPointShapePixel },
        { kUtilitySettingPointBlend, kUtilityPointBlendAdditive },
    };

    for (const auto& change : changes) {
        request.settings[change[0]] = PXR_NS::VtValue(PXR_NS::TfToken(change[1]));
        HydraRender::Result changed;
        ASSERT_TRUE(HydraRender::render(request, &changed, &error)) << change[0] << " " << change[1] << ": " << error;
        EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << change[0] << " " << change[1];
        EXPECT_LT(renders, HydraRender::getEngineRenderCount()) << change[0] << " " << change[1] << " was not rendered";
        renders = HydraRender::getEngineRenderCount();
    }
    HydraRender::releaseAll();
}

namespace {
float
maxDifference(const std::vector<float>& a,
              const std::vector<float>& b)
{
    float largest = 0.f;

    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        largest = std::max(largest, std::fabs(a[i] - b[i]));
    }

    return largest;
}
} // anon namespace

// A setting at the delegate's default is left out of the request, so changing the samples, the seed or the mode
// for the first time adds a key, and changing it back removes one; neither makes the engine again, and the frame
// is the one a fresh engine draws.
TEST(USDRenderRenderers, ChangingASettingFromOrToItsDefaultKeepsNatronUtilitysEngine)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    const int freshOwner = 1;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
    request.settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    HydraRender::Result first;
    std::string error;

    ASSERT_TRUE(HydraRender::render(request, &first, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();

    request.settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(2);
    request.settings[kUtilitySettingSeed] = PXR_NS::VtValue(5);
    HydraRender::Result changed;
    ASSERT_TRUE(HydraRender::render(request, &changed, &error)) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "a setting moved off its default made the engine again";

    HydraRender::Request fresh = request;
    fresh.owner = &freshOwner;
    HydraRender::Result expected;
    ASSERT_TRUE(HydraRender::render(fresh, &expected, &error)) << error;
    ASSERT_EQ(expected.rgba.size(), changed.rgba.size());
    EXPECT_LT(maxDifference(expected.rgba, changed.rgba), 1e-5f);

    request.settings.erase(kUtilitySettingPixelSamples);
    request.settings.erase(kUtilitySettingSeed);
    HydraRender::Result back;
    ASSERT_TRUE(HydraRender::render(request, &back, &error)) << error;
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount()) << "only the fresh owner's engine was made";
    ASSERT_EQ(first.rgba.size(), back.rgba.size());
    EXPECT_LT(maxDifference(first.rgba, back.rgba), 1e-5f);
    HydraRender::releaseAll();
}

// A box at the origin seen by /World/Cam from 10 units away, with no render settings prim.
const char* const kAovWorld = R"(#usda 1.0

def Xform "World"
{
    def Cube "Box"
    {
        double size = 2
    }

    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
)";

// The vars of the prim the USDRenderSettings node authors: depth, normal and a raw AOV no delegate
// has. A primvar no prim has would not do: Cycles and Storm render any primvar AOV, as zeros.
const char* const kDepthNormalNopeVars = R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/depth>, </Render/product/normal>, </Render/product/nope>]

        def RenderVar "depth"
        {
            uniform string sourceName = "depth"
        }

        def RenderVar "normal"
        {
            uniform string sourceName = "normal"
        }

        def RenderVar "nope"
        {
            uniform string sourceName = "nope"
        }
    }
}
)";

const char* const kUnrelatedRenderer = "NatronTestAovRenderer";

// A Cycles pass and a primvar, for every delegate.
const char* const kDiffuseAndStVars = R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/diffuse>, </Render/product/st>]

        def RenderVar "diffuse"
        {
            uniform string sourceName = "cycles:diffuse_direct"
            uniform token dataType = "color3f"
        }

        def RenderVar "st"
        {
            uniform string sourceName = "st"
            uniform token sourceType = "primvar"
            uniform token dataType = "texCoord2f"
        }
    }
}
)";

class USDRenderAovTest
    : public USDRenderRendererTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::releaseAllCpuEngines();
        RenderSettingsKnobs::setDescriptorsForTests(kUnrelatedRenderer, RenderSettingsKnobs::DescriptorList());
        USDRenderRendererTest::TearDown();
    }

    // Writes text to name in tmp and returns its path, empty after a gtest failure.
    static std::string writeScene(const QTemporaryDir& tmp,
                                  const char* name,
                                  const std::string& text)
    {
        const QString filePath = tmp.path() + QLatin1Char('/') + QString::fromUtf8(name);
        QFile file(filePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || (file.write(text.c_str(), (qint64)text.size()) != (qint64)text.size())) {
            ADD_FAILURE() << "cannot write " << filePath.toStdString();

            return std::string();
        }

        return filePath.toStdString();
    }

    // The layers node gives at frame 1, after the main thread has followed its last render, asked
    // off the main thread, which is given a provisional answer while a worker reads the scene.
    static std::list<ImageLayerDesc> presentLayers(const NodePtr& node)
    {
        QCoreApplication::processEvents();
        const EffectInstancePtr effect = node->getEffectInstance();

        return std::async(std::launch::async, [effect]() {
            std::list<ImageLayerDesc> layers;
            effect->getPresentLayers(1., ViewIdx(0), -1, &layers);

            return layers; }).get();
    }

    static const ImageLayerDesc* findLayer(const std::list<ImageLayerDesc>& layers,
                                           const std::string& id)
    {
        for (const ImageLayerDesc& layer : layers) {
            if (layer.getLayerID() == id) {
                return &layer;
            }
        }

        return nullptr;
    }

    // Writes frame 1 of node through a native Write as an uncompressed 32-bit float EXR at path, every channel in
    // one part, and reads it back into image; false after a gtest failure.
    bool writeAndReadExr(const NodePtr& node,
                         const std::string& path,
                         FlatExrImage* image)
    {
        NodePtr writer = createNativeWriter();
        if (!writer) {
            ADD_FAILURE() << "no native Write";

            return false;
        }
        connectNodes(node, writer, 0, true);
        KnobChoice* partSplitting = dynamic_cast<KnobChoice*>(writer->getKnobByName("partSplitting").get());
        KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(writer->getKnobByName("bitDepth").get());
        KnobChoice* compression = dynamic_cast<KnobChoice*>(writer->getKnobByName("compression").get());
        KnobChannelSet* writerChannels = dynamic_cast<KnobChannelSet*>(writer->getKnobByName(kNodeParamChannelSet).get());
        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
        if (!partSplitting || !bitDepth || !compression || !writerChannels || !writerEffect) {
            ADD_FAILURE() << "the native Write lacks a knob this test sets";

            return false;
        }
        partSplitting->setValueFromID("single", 0);
        bitDepth->setValueFromID("32f", 0);
        compression->setValueFromID("none", 0);
        writerChannels->setAll();
        writer->setOutputFilesForWriter(path);
        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
        std::string error;
        if (!QFile::exists(QString::fromStdString(path)) || !readFlatExr(path, image, &error)) {
            ADD_FAILURE() << "cannot read " << path << ": " << error;

            return false;
        }

        return true;
    }

    // The metadata a native Read of the file at path gives frame 1; empty after a gtest failure.
    ImageMetadata readMetadata(const std::string& path)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
        KnobFile* readFile = read ? dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get()) : nullptr;
        if (!readFile) {
            ADD_FAILURE() << "no native Read";

            return ImageMetadata();
        }
        readFile->setValue(path);
        read->getEffectInstance()->dropCachedMetadata();
        NativeEffectBase* readEffect = dynamic_cast<NativeEffectBase*>(read->getEffectInstance().get());
        if (!readEffect) {
            ADD_FAILURE() << "the native Read is no NativeEffectBase";

            return ImageMetadata();
        }

        return readEffect->getOutputMetadata(1., ViewIdx(0));
    }

    static std::string persistentMessage(const NodePtr& node,
                                         int* type)
    {
        *type = -1;
        if (!node->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        node->getPersistentMessage(&message, type, false);

        return message.toStdString();
    }

    // Changes the first setting of rendererId the settings node has a bool, int or double knob for.
    static bool nudgeASetting(const NodePtr& settingsNode,
                              const std::string& rendererId)
    {
        USDRenderSettings* settings = dynamic_cast<USDRenderSettings*>(settingsNode->getEffectInstance().get());
        const RenderSettingsKnobs* knobs = settings ? settings->renderSettings() : nullptr;
        if (!knobs) {
            return false;
        }
        for (const std::pair<std::string, std::string>& entry : knobs->audit(rendererId)) {
            const KnobIPtr k = entry.second.empty() ? KnobIPtr() : knobs->knob(rendererId, entry.first);
            if (KnobBool* b = dynamic_cast<KnobBool*>(k.get())) {
                b->setValue(!b->getValue());

                return true;
            } else if (KnobInt* i = dynamic_cast<KnobInt*>(k.get())) {
                i->setValue(i->getValue() + 1);

                return true;
            } else if (KnobDouble* d = dynamic_cast<KnobDouble*>(k.get())) {
                d->setValue(d->getValue() + 0.5);

                return true;
            }
        }

        return false;
    }

    // A USDRead's hash is a placeholder until an evaluation walks the file it names. With a
    // renderer chosen, nothing on the USDRender's hash path evaluates upstream, so the walk
    // would otherwise land at whichever later call first evaluates the reader.
    static void settleReader(const NodePtr& reader)
    {
        ASSERT_TRUE(bool(reader));
        ScenePayload scene;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &scene, &error)) << error;
    }
};

TEST_F(USDRenderAovTest, RenderVarsRenderTheirLayersAndAWarningNamesTheVarNoneRendersFor)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string plain = writeScene(tmp, "plain.usda", kAovWorld);
    const std::string withVars = writeScene(tmp, "vars.usda", std::string(kAovWorld) + kDepthNormalNopeVars);
    ASSERT_FALSE(plain.empty() || withVars.empty());
    const int width = kWidth;
    const int height = kHeight;
    const std::size_t pixels = (std::size_t)width * height;
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(AovLayers::depthLayer());
    layers.push_back(AovLayers::normalLayer());

    // No vars: the layers every Cycles render has, and no warning.
    NodePtr node = createRender(plain.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateCyclesId));
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, width, height), layers, &planes, &error)) << error;
    int type = -1;
    EXPECT_EQ(std::string(), persistentMessage(node, &type));
    std::vector<std::string> ids;
    for (const ImageLayerDesc& layer : presentLayers(node)) {
        ids.push_back(layer.getLayerID());
    }
    std::vector<std::string> builtIn = { ImageLayerDesc::getRGBAComponents().getLayerID(), "depth", "primId", "normal" };
    std::sort(ids.begin(), ids.end());
    std::sort(builtIn.begin(), builtIn.end());
    EXPECT_EQ(builtIn, ids);

    KnobFile* file = dynamic_cast<KnobFile*>(node->getInput(0)->getInput(0)->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);
    file->setValue(withVars);
    planes.clear();
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, width, height), layers, &planes, &error)) << error;
    ASSERT_EQ(3u, planes.size());
    ASSERT_EQ(pixels * 4, planes[0].pixels.size());
    ASSERT_EQ(pixels, planes[1].pixels.size());
    ASSERT_EQ(pixels * 3, planes[2].pixels.size());
    const std::size_t centre = (std::size_t)(height / 2) * width + (std::size_t)(width / 2);
    EXPECT_NEAR(1.f, planes[0].pixels[centre * 4 + 3], 1e-3f);
    EXPECT_NEAR(9.f, planes[1].pixels[centre], 0.05f);
    EXPECT_GT(std::fabs(planes[2].pixels[centre * 3 + 2]), 0.5f);
    const std::string message = persistentMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message;
    EXPECT_NE(std::string::npos, message.find("/Render/product/nope")) << message;
    EXPECT_EQ(std::string::npos, message.find("/Render/product/depth")) << message;
    EXPECT_EQ(std::string::npos, message.find("/Render/product/normal")) << message;
    const std::list<ImageLayerDesc> present = presentLayers(node);
    EXPECT_TRUE(findLayer(present, "depth"));
    EXPECT_TRUE(findLayer(present, "normal"));
    EXPECT_FALSE(findLayer(present, "nope"));
}

TEST_F(USDRenderAovTest, TheLayersAndHashFollowTheRenderVarsOfTheRenderer)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string plain = writeScene(tmp, "plain.usda", kAovWorld);
    const std::string withVars = writeScene(tmp, "vars.usda", std::string(kAovWorld) + kDiffuseAndStVars);
    ASSERT_FALSE(plain.empty() || withVars.empty());
    // Storm's delegate declares no settings when it cannot be made here, so the unrelated delegate is a test one.
    RenderSettingsKnobs::Descriptor flag;
    flag.key = "flag";
    flag.name = "Flag";
    flag.defaultValue = PXR_NS::VtValue(false);
    RenderSettingsKnobs::setDescriptorsForTests(kUnrelatedRenderer, RenderSettingsKnobs::DescriptorList(1, flag));
    NodePtr settingsNode;
    NodePtr node = createRender(plain.c_str(), &settingsNode);
    ASSERT_TRUE(node && settingsNode);
    KnobChoice* renderer = rendererKnob(node);
    ASSERT_TRUE(renderer);
    ASSERT_TRUE(selectRenderer(renderer, kRenderDelegateCyclesId));
    EXPECT_FALSE(findLayer(presentLayers(node), "diffuse_direct"));
    const NodePtr reader = settingsNode->getInput(0);
    settleReader(reader);
    const U64 plainHash = node->getHashValue();

    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);
    file->setValue(withVars);
    settleReader(reader);
    const U64 varsHash = node->getHashValue();
    EXPECT_NE(plainHash, varsHash);
    std::list<ImageLayerDesc> present = presentLayers(node);
    const ImageLayerDesc* diffuse = findLayer(present, "diffuse_direct");
    const ImageLayerDesc* st = findLayer(present, "st");
    ASSERT_TRUE(diffuse && st);
    EXPECT_EQ(std::vector<std::string>({ "R", "G", "B" }), diffuse->getChannels());
    // Nothing has rendered st yet, so the authored texCoord2f sets its channels, not the renderer's format.
    EXPECT_EQ(std::vector<std::string>({ "U", "V" }), st->getChannels());
    std::list<ImageLayerDesc> available;
    node->getEffectInstance()->getAvailableLayers(1., ViewIdx(0), -1, &available);
    EXPECT_TRUE(findLayer(available, "diffuse_direct"));
    EXPECT_TRUE(findLayer(available, "st"));

    // Another delegate's settings are not Cycles': the render, its hash and its layers stay.
    ASSERT_TRUE(nudgeASetting(settingsNode, kUnrelatedRenderer));
    EXPECT_EQ(varsHash, node->getHashValue());
    present = presentLayers(node);
    EXPECT_TRUE(findLayer(present, "diffuse_direct"));
    EXPECT_TRUE(findLayer(present, "st"));
    ASSERT_TRUE(nudgeASetting(settingsNode, kRenderDelegateCyclesId));
    EXPECT_NE(varsHash, node->getHashValue());

    if (!PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
        std::printf("[  SKIPPED ] OpenUSD has no hd_moonray plug-in registered; the switch to MoonRay is not checked\n");

        return;
    }
    ASSERT_TRUE(selectRenderer(renderer, kMoonRayRendererId));
    present = presentLayers(node);
    EXPECT_FALSE(findLayer(present, "diffuse_direct"));
    EXPECT_TRUE(findLayer(present, "st"));
}

// A file's own product renders with no USDRenderSettings node: its camera and resolution beat the
// settings prim's, and each var is a layer under its authored name.
TEST_F(USDRenderAovTest, AFilesRenderVarsRenderWithoutASettingsNode)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    NodePtr reader = createReader(NATRON_TESTS_FIXTURES_DIR "/scene-rendervars.usda");
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect);
    effect->refreshSettingsPrimMenu();
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateCyclesId));
    const RectD rod = rodOf(node);
    EXPECT_EQ(64., rod.x2);
    EXPECT_EQ(48., rod.y2);

    std::list<ImageLayerDesc> present = presentLayers(node);
    const ImageLayerDesc* depth = findLayer(present, "depth");
    const ImageLayerDesc* normal = findLayer(present, "normal");
    const ImageLayerDesc* instance = findLayer(present, "instance");
    ASSERT_TRUE(depth && normal && instance);
    EXPECT_FALSE(findLayer(present, "instanceId"));
    EXPECT_EQ(1u, instance->getChannels().size());
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(*depth);
    layers.push_back(*normal);
    layers.push_back(*instance);
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, 64, 48), layers, &planes, &error)) << error;
    ASSERT_EQ(4u, planes.size());
    const std::size_t pixels = (std::size_t)64 * 48;
    ASSERT_EQ(pixels * 4, planes[0].pixels.size());
    ASSERT_EQ(pixels, planes[1].pixels.size());
    ASSERT_EQ(pixels * 3, planes[2].pixels.size());
    ASSERT_EQ(pixels, planes[3].pixels.size());
    // The settings prim's camera looks away from the box; the product's looks at it.
    const std::size_t centre = (std::size_t)24 * 64 + 32;
    EXPECT_NEAR(1.f, planes[0].pixels[centre * 4 + 3], 1e-3f);
    EXPECT_NEAR(9.f, planes[1].pixels[centre], 0.05f);
    present = presentLayers(node);
    EXPECT_TRUE(findLayer(present, "depth"));
    EXPECT_TRUE(findLayer(present, "normal"));
    EXPECT_TRUE(findLayer(present, "instance"));
    int type = -1;
    EXPECT_EQ(std::string(), persistentMessage(node, &type));
}

namespace {
// Cycles' own normal pass, and the colour under a layer of another name with a setting for the delegate.
const char* const kOwnNormalAndNamedColourVars = R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/ownNormal>, </Render/product/colour>]

        def RenderVar "ownNormal"
        {
            uniform string sourceName = "cycles:normal"
        }

        def RenderVar "colour"
        {
            uniform string sourceName = "color"
            string natron:layer = "beauty"
            int driver:parameters:aov:natronTestSetting = 1
        }
    }
}
)";
} // anon namespace

namespace {
// Two boxes side by side, seen by /World/Cam, with the Utility AOVs a compositor takes.
const char* const kUtilityAovWorld = R"(#usda 1.0

def Xform "World"
{
    def Cube "Left"
    {
        double size = 1
        double3 xformOp:translate = (-0.8, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Cube "Right"
    {
        double size = 1
        double3 xformOp:translate = (0.8, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/N>, </Render/product/motionFwd>, </Render/product/CryptoObject00>]

        def RenderVar "N"
        {
            uniform string sourceName = "N"
        }

        def RenderVar "motionFwd"
        {
            uniform string sourceName = "motionFwd"
        }

        def RenderVar "CryptoObject00"
        {
            uniform string sourceName = "CryptoObject00"
        }
    }
}
)";

// Reads a Cryptomatte manifest, a flat JSON object of strings, into name -> hash digits.
bool
decodeManifest(const std::string& json,
               std::map<std::string, std::string>* names)
{
    std::size_t i = 0;
    auto readString = [&json, &i](std::string* out) {
        if ((i >= json.size()) || (json[i] != '"')) {
            return false;
        }
        for (++i; (i < json.size()) && (json[i] != '"'); ++i) {
            if ((json[i] == '\\') && (i + 1 < json.size())) {
                ++i;
            }
            out->push_back(json[i]);
        }
        ++i;

        return i <= json.size();
    };
    if (json.empty() || (json[i++] != '{')) {
        return false;
    }
    while ((i < json.size()) && (json[i] != '}')) {
        std::string name;
        std::string hash;
        if (!readString(&name) || (i >= json.size()) || (json[i++] != ':') || !readString(&hash)) {
            return false;
        }
        (*names)[name] = hash;
        if ((i < json.size()) && (json[i] == ',')) {
            ++i;
        }
    }

    return true;
}

// The name a Cryptomatte pixel's rank gives: the id float's bits are the hash the manifest lists.
bool
decodeRank(const std::map<std::string, std::string>& manifest,
           float id,
           std::string* name)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &id, sizeof(bits));
    char digits[9];
    std::snprintf(digits, sizeof(digits), "%08x", bits);
    for (const std::pair<const std::string, std::string>& entry : manifest) {
        if (entry.second == digits) {
            *name = entry.first;

            return true;
        }
    }

    return false;
}
} // anon namespace

namespace {
// Boxes seen by /World/Cam, which the settings node frames; each at 9.5 units from it.
std::string
deepCubeScene(bool right)
{
    std::string text = "#usda 1.0\n\ndef Xform \"World\"\n{\n"
                       "    def Cube \"Left\"\n    {\n        double size = 1\n"
                       "        double3 xformOp:translate = (-0.8, 0, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n";
    if (right) {
        text += "    def Cube \"Right\"\n    {\n        double size = 1\n"
                "        double3 xformOp:translate = (0.8, 0, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n";
    }
    text += "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}
} // anon namespace

class USDRenderDeepTest
    : public USDRenderAovTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderAovTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
        USDRenderAovTest::TearDown();
    }

    // A USDRender of scene under renderer, lit by its headlight, whose Output is deep when deep is set.
    NodePtr createLitRender(const std::string& scene,
                            const char* renderer,
                            bool deep)
    {
        NodePtr node = createRender(scene.c_str());
        if (!node) {
            return NodePtr();
        }
        KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
        KnobChoice* outputKind = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamOutputKind).get());
        if (!headlight || !outputKind || !selectRenderer(rendererKnob(node), renderer)) {
            ADD_FAILURE() << "USDRender lacks the Headlight or Output knob, or the renderer";

            return NodePtr();
        }
        headlight->setValue(true);
        if (deep) {
            outputKind->setValueFromID("deep", 0);
            EXPECT_EQ(eDataKindDeep, node->getEffectiveOutputDataKind());
        }

        return node;
    }

    NodePtr createAfter(const char* pluginID,
                        const NodePtr& input,
                        int inputNb = 0)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (!node) {
            ADD_FAILURE() << pluginID << " is not registered";

            return NodePtr();
        }
        connectNodes(input, node, inputNb, true);

        return node;
    }

    // The RGBA of node's frame 1, empty with a gtest failure when it cannot be rendered.
    bool renderRgba(const NodePtr& node,
                    RenderedPlane* plane)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || planes.empty() || (planes[0].channels.size() != 4)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }

    // node's deep data over the frame, rendered as the scheduler does.
    bool renderDeepImage(const NodePtr& node,
                         DeepImagePtr* image)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, node, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(1., RenderScale::identity, 0, ViewIdx(0), false, RectI(0, 0, kWidth, kHeight), RectD(), 0, 1.);
        const bool ok = node->getEffectInstance()->renderDeepRoI(args, image) == EffectInstance::eRenderRoIRetCodeOk;

        QString message;
        int messageType = 0;
        if (!ok && node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &messageType, false);
        }
        EXPECT_TRUE(ok) << message.toStdString();

        return ok && (*image != nullptr);
    }

    // The coverage of pixel (x, y) of image: its samples' alphas composited front to back.
    static float flattenedAlpha(const DeepImage& image,
                                int x,
                                int y)
    {
        std::vector<std::string> names;
        std::vector<DeepSample> samples;

        if (!DeepFlatten::getSamplesAtPixel(image, x, y, &names, &samples)) {
            return 0.f;
        }
        const std::size_t alphaIndex = std::find(names.begin(), names.end(), "A") - names.begin();
        float transparency = 1.f;

        for (const DeepSample& sample : samples) {
            transparency *= 1.f - sample.channels[alphaIndex];
        }

        return 1.f - transparency;
    }

    // A deep USDRender of the two boxes whose Deep Content is opacity when opacityOnly.
    NodePtr createDeepRender(const std::string& path,
                             bool opacityOnly)
    {
        NodePtr node = createLitRender(path, kRenderDelegateUtilityId, true);
        if (!node) {
            return NodePtr();
        }
        KnobChoice* content = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamDeepContent).get());
        if (!content) {
            ADD_FAILURE() << "USDRender lacks the Deep Content knob";

            return NodePtr();
        }
        content->setValueFromID(opacityOnly ? "opacity" : "full", 0);

        return node;
    }
};

// A deep render flattened with DeepToImage is the flat render.
TEST_F(USDRenderDeepTest, DeepOutputFlattensToTheFlatRender)
{
    const std::string scene = deepCubeScene(true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-cubes.usda", scene);
    ASSERT_FALSE(path.empty());
    NodePtr flat = createLitRender(path, kRenderDelegateUtilityId, false);
    NodePtr deep = createLitRender(path, kRenderDelegateUtilityId, true);
    ASSERT_TRUE(flat && deep);
    NodePtr toImage = createAfter(PLUGINID_NATRON_DEEPTOIMAGE, deep);
    ASSERT_TRUE(bool(toImage));

    RenderedPlane expected;
    RenderedPlane actual;
    ASSERT_TRUE(renderRgba(flat, &expected));
    ASSERT_TRUE(renderRgba(toImage, &actual));
    ASSERT_EQ(expected.pixels.size(), actual.pixels.size());
    int covered = 0;
    for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
        EXPECT_NEAR(expected.pixels[i], actual.pixels[i], 2e-3f) << "value " << i;
        covered += (i % 4 == 3) && (expected.pixels[i] > 0.5f);
    }
    EXPECT_GT(covered, 0) << "the flat render shows no surface";
}

// A deep render held out by a card in front of one box loses that box and keeps the other.
TEST_F(USDRenderDeepTest, DeepOutputIsHeldOutByADeepFromImageCard)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string both = writeScene(tmp, "both.usda", deepCubeScene(true));
    const std::string leftOnly = writeScene(tmp, "left.usda", deepCubeScene(false));
    ASSERT_FALSE(both.empty() || leftOnly.empty());
    NodePtr deep = createLitRender(both, kRenderDelegateUtilityId, true);
    NodePtr flat = createLitRender(both, kRenderDelegateUtilityId, false);
    NodePtr cardImage = createLitRender(leftOnly, kRenderDelegateUtilityId, false);
    ASSERT_TRUE(deep && flat && cardImage);
    NodePtr card = createAfter(PLUGINID_NATRON_DEEPFROMIMAGE, cardImage);
    ASSERT_TRUE(bool(card));
    KnobDouble* depth = dynamic_cast<KnobDouble*>(card->getKnobByName("depth").get());
    ASSERT_TRUE(depth != nullptr);
    depth->setValue(1.);
    NodePtr merge = createAfter(PLUGINID_NATRON_DEEPMERGE, deep, 0);
    ASSERT_TRUE(bool(merge));
    connectNodes(card, merge, 1, true);
    KnobChoice* operation = dynamic_cast<KnobChoice*>(merge->getKnobByName("operation").get());
    ASSERT_TRUE(operation != nullptr);
    operation->setValueFromID("holdout", 0);
    NodePtr toImage = createAfter(PLUGINID_NATRON_DEEPTOIMAGE, merge);
    ASSERT_TRUE(bool(toImage));

    RenderedPlane scene;
    RenderedPlane cardPlane;
    RenderedPlane held;
    ASSERT_TRUE(renderRgba(flat, &scene));
    ASSERT_TRUE(renderRgba(cardImage, &cardPlane));
    ASSERT_TRUE(renderRgba(toImage, &held));
    ASSERT_EQ(scene.pixels.size(), held.pixels.size());
    ASSERT_EQ(scene.pixels.size(), cardPlane.pixels.size());
    int gone = 0;
    int kept = 0;
    for (std::size_t p = 0; p < scene.pixels.size() / 4; ++p) {
        const float cardAlpha = cardPlane.pixels[p * 4 + 3];
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(scene.pixels[p * 4 + (std::size_t)c] * (1.f - cardAlpha), held.pixels[p * 4 + (std::size_t)c], 2e-3f) << "pixel " << p << " channel " << c;
        }
        const float alpha = scene.pixels[p * 4 + 3];
        gone += (alpha > 0.5f) && (cardAlpha > 0.5f);
        kept += (alpha > 0.5f) && (cardAlpha < 0.5f);
    }
    EXPECT_GT(gone, 0) << "the card holds out nothing";
    EXPECT_GT(kept, 0) << "the card holds out the whole render";
}

// Opacity Only gives exactly A, Z and ZBack, and the same coverage as Full.
TEST_F(USDRenderDeepTest, OpacityOnlyHasOnlyAlphaAndDepthAndTheCoverageOfFull)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-cubes.usda", deepCubeScene(true));
    ASSERT_FALSE(path.empty());
    NodePtr full = createDeepRender(path, false);
    NodePtr opacity = createDeepRender(path, true);
    ASSERT_TRUE(full && opacity);

    DeepImagePtr fullImage;
    DeepImagePtr opacityImage;
    ASSERT_TRUE(renderDeepImage(full, &fullImage));
    ASSERT_TRUE(renderDeepImage(opacity, &opacityImage));

    std::set<std::string> names;
    for (const std::pair<const std::string, DeepChannelBuffer>& channel : opacityImage->getChannels()) {
        names.insert(channel.first);
    }
    EXPECT_EQ((std::set<std::string> { "A", "Z", "ZBack" }), names);
    EXPECT_TRUE(fullImage->hasChannel("R") && fullImage->hasChannel("B"));

    int covered = 0;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float expected = flattenedAlpha(*fullImage, x, y);

            EXPECT_NEAR(expected, flattenedAlpha(*opacityImage, x, y), 1e-4f) << "pixel " << x << "," << y;
            covered += expected > 0.5f;
        }
    }
    EXPECT_GT(covered, 0) << "the render shows no surface";
}

// The bins of an opacity-only deep frame leave out the colour's floats: with no AOV bound, a bin is its base floats alone.
TEST_F(USDRenderDeepTest, OpacityOnlyBinsHoldNoColourFloats)
{
    WavefrontAovs flat;
    UtilityDeepSettings fullSettings;
    UtilityDeepSettings opacitySettings;
    opacitySettings.opacityOnly = true;
    UtilityDeepBuffer fullBuffer(PXR_NS::SdfPath("/aov_deep_full"));
    UtilityDeepBuffer opacityBuffer(PXR_NS::SdfPath("/aov_deep_opacity"));

    ASSERT_TRUE(fullBuffer.Allocate(PXR_NS::GfVec3i(16, 16, 1), PXR_NS::HdFormatFloat32Vec4, false));
    ASSERT_TRUE(opacityBuffer.Allocate(PXR_NS::GfVec3i(16, 16, 1), PXR_NS::HdFormatFloat32Vec4, false));
    UtilityDeepFilm fullFilm(fullBuffer, flat, std::string(), fullSettings);
    UtilityDeepFilm opacityFilm(opacityBuffer, flat, std::string(), opacitySettings);

    const std::size_t slotCount = fullSettings.workingSamples;

    EXPECT_EQ(std::size_t(kKernelDeepHeaderFloats) + slotCount * (kKernelDeepBaseFloats + kKernelDeepColorFloats), fullBuffer.binFloatsPerPixel());
    EXPECT_EQ(std::size_t(kKernelDeepHeaderFloats) + slotCount * kKernelDeepBaseFloats, opacityBuffer.binFloatsPerPixel());
    EXPECT_TRUE(fullFilm.aovs().has(UtilityAov::Color));
    EXPECT_FALSE(opacityFilm.aovs().has(UtilityAov::Color));
}

// A RenderVar naming an AOV every render has, normal or primId, gives the deep output its channels.
TEST_F(USDRenderDeepTest, BuiltInRenderVarsGiveDeepLayers)
{
    const std::string scene = deepCubeScene(true) + R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/normal>, </Render/product/primId>]

        def RenderVar "normal"
        {
            uniform string sourceName = "normal"
        }

        def RenderVar "primId"
        {
            uniform string sourceName = "primId"
        }
    }
}
)";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-builtins.usda", scene);
    ASSERT_FALSE(path.empty());
    NodePtr node = createDeepRender(path, false);
    ASSERT_TRUE(bool(node));

    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(node, &image));
    EXPECT_TRUE(image->hasChannel(DeepLayers::channelName(AovLayers::primIdLayer(), 0)));
    EXPECT_TRUE(image->hasChannel(DeepLayers::channelName(AovLayers::normalLayer(), 0)));
    EXPECT_TRUE(image->hasChannel(DeepLayers::channelName(AovLayers::normalLayer(), 2)));
}

// A deep primId holds what the flat primId holds for the same prim, the hash of its path, so that the two and the
// primId metadata match: the delegate's own prim indices mean nothing past its render.
TEST_F(USDRenderDeepTest, DeepPrimIdIsTheFlatPrimId)
{
    const std::string scene = deepCubeScene(true) + R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/primId>]

        def RenderVar "primId"
        {
            uniform string sourceName = "primId"
        }
    }
}
)";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-primid.usda", scene);
    ASSERT_FALSE(path.empty());
    NodePtr flat = createLitRender(path, kRenderDelegateUtilityId, false);
    NodePtr deep = createDeepRender(path, false);
    ASSERT_TRUE(flat && deep);

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(flat, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    const std::vector<float>& flatIds = planes[0].pixels;
    ASSERT_EQ((std::size_t)kWidth * kHeight, flatIds.size());

    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(deep, &image));
    const std::string primIdChannel = DeepLayers::channelName(AovLayers::primIdLayer(), 0);
    ASSERT_TRUE(image->hasChannel(primIdChannel));

    const float left = HydraRender::hashToFloat(HydraRender::primPathHash("/World/Left"));
    const float right = HydraRender::hashToFloat(HydraRender::primPathHash("/World/Right"));
    int matched[2] = { 0, 0 };
    for (int y = 1; y < kHeight - 1; ++y) {
        for (int x = 1; x < kWidth - 1; ++x) {
            const float id = flatIds[(std::size_t)y * kWidth + x];
            if (sameBits(id, 0.f)) {
                continue;
            }
            // Pixels on a silhouette may see another prim first in one render than in the other.
            bool interior = true;
            for (int d = 0; interior && (d < 4); ++d) {
                const int nx = x + (d == 0) - (d == 1);
                const int ny = y + (d == 2) - (d == 3);
                interior = sameBits(flatIds[(std::size_t)ny * kWidth + nx], id);
            }
            if (!interior) {
                continue;
            }
            std::vector<std::string> names;
            std::vector<DeepSample> samples;
            ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, x, y, &names, &samples)) << "pixel " << x << "," << y;
            ASSERT_FALSE(samples.empty()) << "pixel " << x << "," << y;
            const std::size_t channel = std::find(names.begin(), names.end(), primIdChannel) - names.begin();
            ASSERT_LT(channel, names.size());
            const DeepSample* front = &samples[0];
            for (const DeepSample& sample : samples) {
                if (sample.z < front->z) {
                    front = &sample;
                }
            }
            const float deepId = front->channels[channel];
            EXPECT_TRUE(sameBits(id, deepId)) << "pixel " << x << "," << y << ": flat " << id << ", deep " << deepId;
            if (sameBits(deepId, left)) {
                ++matched[0];
            } else if (sameBits(deepId, right)) {
                ++matched[1];
            }
        }
    }
    EXPECT_GT(matched[0], 0) << "no interior pixel of /World/Left";
    EXPECT_GT(matched[1], 0) << "no interior pixel of /World/Right";
}

// With deepFlatUnread the Utility renderer draws no flat pass, so the flat primId it hands back holds nothing hit, and
// the full deep samples, whose per-sample AOVs are named by the flat ones, are the same as with the flat pass drawn.
TEST_F(USDRenderDeepTest, FlatUnreadSkipsTheFlatPassAndKeepsTheDeepSamples)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-flat-unread.usda", deepCubeScene(true));
    ASSERT_FALSE(path.empty());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path);
    ASSERT_TRUE(stage);

    const auto renderWith = [&stage](bool flatUnread,
                                     const void* owner,
                                     HydraRender::Result* result) {
        HydraRender::Request request = referenceRequest(stage, 1., owner);
        request.renderer = kRenderDelegateUtilityId;
        request.headlight = true;
        request.settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
        HydraRender::Aov deepAov;
        deepAov.name = PXR_NS::TfToken("deep");
        deepAov.settings[kHydraDeepAovSettingFlatUnread] = PXR_NS::VtValue(flatUnread);
        request.aovs.push_back(deepAov);
        std::string error;
        const bool ok = HydraRender::render(request, result, &error);
        EXPECT_TRUE(ok) << error;

        return ok;
    };
    const int unreadOwner = 0;
    const int readOwner = 0;
    HydraRender::Result unread;
    HydraRender::Result read;
    ASSERT_TRUE(renderWith(true, &unreadOwner, &unread));
    ASSERT_TRUE(renderWith(false, &readOwner, &read));
    HydraRender::releaseAll();

    const auto hits = [](const std::vector<float>& primIds) {
        std::size_t count = 0;
        for (float id : primIds) {
            count += sameBits(id, 0.f) ? 0 : 1;
        }

        return count;
    };
    EXPECT_GT(hits(read.primId), 0u);
    EXPECT_EQ(0u, hits(unread.primId));

    ASSERT_TRUE(read.deep.valid()) << read.deepFailure;
    ASSERT_TRUE(unread.deep.valid()) << unread.deepFailure;
    EXPECT_EQ(read.deep.channelNames, unread.deep.channelNames);
    EXPECT_NE(std::find(unread.deep.channelNames.begin(), unread.deep.channelNames.end(), "primId.id"), unread.deep.channelNames.end());
    EXPECT_GT(unread.deep.samples->channels[0].size(), 0u);
    EXPECT_EQ(read.deep.samples->sampleCounts, unread.deep.samples->sampleCounts);
    EXPECT_EQ(read.deep.samples->offsets, unread.deep.samples->offsets);
    ASSERT_EQ(read.deep.samples->channels.size(), unread.deep.samples->channels.size());
    for (std::size_t c = 0; c < read.deep.samples->channels.size(); ++c) {
        const std::vector<float>& a = read.deep.samples->channels[c];
        const std::vector<float>& b = unread.deep.samples->channels[c];
        ASSERT_EQ(a.size(), b.size()) << read.deep.channelNames[c];
        EXPECT_EQ(0, std::memcmp(a.data(), b.data(), a.size() * sizeof(float))) << read.deep.channelNames[c];
    }
}

// A deep merge holdout by a card gives the same coverage with the opacity-only render as with the full one.
TEST_F(USDRenderDeepTest, OpacityOnlyIsHeldOutLikeFull)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string both = writeScene(tmp, "both.usda", deepCubeScene(true));
    const std::string leftOnly = writeScene(tmp, "left.usda", deepCubeScene(false));
    ASSERT_FALSE(both.empty() || leftOnly.empty());
    NodePtr cardImage = createLitRender(leftOnly, kRenderDelegateUtilityId, false);
    ASSERT_TRUE(bool(cardImage));
    NodePtr card = createAfter(PLUGINID_NATRON_DEEPFROMIMAGE, cardImage);
    ASSERT_TRUE(bool(card));
    KnobDouble* depth = dynamic_cast<KnobDouble*>(card->getKnobByName("depth").get());
    ASSERT_TRUE(depth != nullptr);
    depth->setValue(1.);

    DeepImagePtr held[2];
    for (int i = 0; i < 2; ++i) {
        NodePtr deep = createDeepRender(both, i == 1);
        ASSERT_TRUE(bool(deep));
        NodePtr merge = createAfter(PLUGINID_NATRON_DEEPMERGE, deep, 0);
        ASSERT_TRUE(bool(merge));
        connectNodes(card, merge, 1, true);
        KnobChoice* operation = dynamic_cast<KnobChoice*>(merge->getKnobByName("operation").get());
        ASSERT_TRUE(operation != nullptr);
        operation->setValueFromID("holdout", 0);
        ASSERT_TRUE(renderDeepImage(merge, &held[i]));
    }
    int kept = 0;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float full = flattenedAlpha(*held[0], x, y);

            EXPECT_NEAR(full, flattenedAlpha(*held[1], x, y), 1e-4f) << "pixel " << x << "," << y;
            kept += full > 0.5f;
        }
    }
    EXPECT_GT(kept, 0) << "the holdout removes the whole render";
}

// A renderer with no deep output is the node's error, naming it.
TEST_F(USDRenderDeepTest, ARendererWithoutDeepOutputIsAnErrorNamingIt)
{
    if (skipWithoutGL()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-cubes.usda", deepCubeScene(true));
    ASSERT_FALSE(path.empty());
    NodePtr deep = createLitRender(path, kRenderDelegateStormId, true);
    ASSERT_TRUE(bool(deep));
    NodePtr toImage = createAfter(PLUGINID_NATRON_DEEPTOIMAGE, deep);
    ASSERT_TRUE(bool(toImage));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    renderNodePlanesDirect(toImage, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error);
    ASSERT_TRUE(deep->hasPersistentMessage());
    QString message;
    int type = 0;
    deep->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Storm"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("deep"))) << message.toStdString();
}

TEST_F(USDRenderAovTest, UtilityAovsGiveTheirLayersAndAWriteCarriesTheCryptomatteHeader)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string scene = writeScene(tmp, "utility-aovs.usda", kUtilityAovWorld);
    ASSERT_FALSE(scene.empty());
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
    NodePtr node = createRender(scene.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));

    const std::list<ImageLayerDesc> present = presentLayers(node);
    const ImageLayerDesc* normal = findLayer(present, "N");
    const ImageLayerDesc* motion = findLayer(present, "motionFwd");
    const ImageLayerDesc* crypto = findLayer(present, "CryptoObject00");
    ASSERT_TRUE(normal && motion && crypto);
    EXPECT_EQ(std::vector<std::string>({ "X", "Y", "Z" }), normal->getChannels());
    EXPECT_EQ(std::vector<std::string>({ "X", "Y" }), motion->getChannels());
    EXPECT_EQ(std::vector<std::string>({ "R", "G", "B", "A" }), crypto->getChannels());

    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(writer));
    connectNodes(node, writer, 0, true);
    KnobChoice* partSplitting = dynamic_cast<KnobChoice*>(writer->getKnobByName("partSplitting").get());
    KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(writer->getKnobByName("bitDepth").get());
    KnobChoice* compression = dynamic_cast<KnobChoice*>(writer->getKnobByName("compression").get());
    KnobChannelSet* writerChannels = dynamic_cast<KnobChannelSet*>(writer->getKnobByName(kNodeParamChannelSet).get());
    ASSERT_TRUE(partSplitting && bitDepth && compression && writerChannels);
    partSplitting->setValueFromID("single", 0);
    bitDepth->setValueFromID("32f", 0);
    compression->setValueFromID("none", 0);
    writerChannels->setAll();
    const std::string path = (tmp.path() + QLatin1String("/out.exr")).toStdString();
    writer->setOutputFilesForWriter(path);
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != nullptr);
    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
    getApp()->startWritersRendering(eRenderModeBlocking, works);
    ASSERT_TRUE(QFile::exists(QString::fromStdString(path)));
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});

    FlatExrImage image;
    std::string error;
    ASSERT_TRUE(readFlatExr(path, &image, &error)) << error;
    for (const char* channel : { "N.X", "N.Y", "N.Z", "motionFwd.X", "motionFwd.Y", "CryptoObject00.R", "CryptoObject00.G", "CryptoObject00.B", "CryptoObject00.A" }) {
        EXPECT_NE(-1, image.channelIndex(channel)) << channel;
    }

    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
    ASSERT_TRUE(bool(read));
    KnobFile* readFile = dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get());
    ASSERT_TRUE(readFile != nullptr);
    readFile->setValue(path);
    read->getEffectInstance()->dropCachedMetadata();
    NativeEffectBase* readEffect = dynamic_cast<NativeEffectBase*>(read->getEffectInstance().get());
    ASSERT_TRUE(readEffect != nullptr);
    const ImageMetadata metadata = readEffect->getOutputMetadata(1., ViewIdx(0));
    const QByteArray digest = QCryptographicHash::hash(QByteArray("CryptoObject"), QCryptographicHash::Md5).toHex();
    const std::string prefix = std::string("exr/cryptomatte/") + digest.left(7).constData() + "/";
    EXPECT_EQ(std::optional<std::string>("CryptoObject"), metadata.getString(prefix + "name"));
    EXPECT_EQ(std::optional<std::string>("MurmurHash3_32"), metadata.getString(prefix + "hash"));
    EXPECT_EQ(std::optional<std::string>("uint32_to_float32"), metadata.getString(prefix + "conversion"));
    const std::optional<std::string> manifestText = metadata.getString(prefix + "manifest");
    ASSERT_TRUE(manifestText.has_value());
    EXPECT_FALSE(metadata.getString("exr/aov/CryptoObject00/manifest").has_value());
    std::map<std::string, std::string> manifest;
    ASSERT_TRUE(decodeManifest(*manifestText, &manifest)) << *manifestText;

    // Rank 0 of a pixel inside a box is the box, covering all of it.
    const int row = image.y1 + image.height / 2;
    const int leftColumn = image.x1 + (int)std::lround(image.width * (0.5 - 0.8 / (2. * 2.096)));
    const int rightColumn = image.x1 + (int)std::lround(image.width * (0.5 + 0.8 / (2. * 2.096)));
    std::string leftName;
    std::string rightName;
    ASSERT_TRUE(decodeRank(manifest, image.at(leftColumn, row, "CryptoObject00.R"), &leftName));
    ASSERT_TRUE(decodeRank(manifest, image.at(rightColumn, row, "CryptoObject00.R"), &rightName));
    EXPECT_EQ("/World/Left", leftName);
    EXPECT_EQ("/World/Right", rightName);
    EXPECT_NEAR(1.f, image.at(leftColumn, row, "CryptoObject00.G"), 1e-3f);
    EXPECT_NEAR(1.f, image.at(rightColumn, row, "CryptoObject00.G"), 1e-3f);
    EXPECT_NEAR(0.f, image.at(leftColumn, row, "CryptoObject00.A"), 1e-3f);
    HydraRender::releaseAllCpuEngines();
}

TEST_F(USDRenderAovTest, ACryptomatteHeaderTakesTheNameOfTheLayersItsRanksAreWrittenTo)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string text(kUtilityAovWorld);
    const std::string source("uniform string sourceName = \"CryptoObject00\"");
    const std::size_t sourceAt = text.find(source);
    ASSERT_NE(std::string::npos, sourceAt);
    text.insert(sourceAt + source.size(), "\n            string natron:layer = \"MyCrypto00\"");
    const std::string scene = writeScene(tmp, "utility-crypto-layer.usda", text);
    ASSERT_FALSE(scene.empty());
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
    NodePtr node = createRender(scene.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));

    const std::string path = (tmp.path() + QLatin1String("/crypto.exr")).toStdString();
    FlatExrImage image;
    const bool written = writeAndReadExr(node, path, &image);
    HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
    ASSERT_TRUE(written);
    EXPECT_NE(-1, image.channelIndex("MyCrypto00.R"));
    EXPECT_EQ(-1, image.channelIndex("CryptoObject00.R"));

    const ImageMetadata metadata = readMetadata(path);
    const auto keyOf = [](const char* name) {
        return std::string("exr/cryptomatte/") + QCryptographicHash::hash(QByteArray(name), QCryptographicHash::Md5).toHex().left(7).constData() + "/";
    };
    const std::string prefix = keyOf("MyCrypto");
    EXPECT_EQ(std::optional<std::string>("MyCrypto"), metadata.getString(prefix + "name"));
    EXPECT_FALSE(metadata.getString(keyOf("CryptoObject") + "name").has_value());
    const std::optional<std::string> manifestText = metadata.getString(prefix + "manifest");
    ASSERT_TRUE(manifestText.has_value());
    std::map<std::string, std::string> manifest;
    ASSERT_TRUE(decodeManifest(*manifestText, &manifest)) << *manifestText;

    const int row = image.y1 + image.height / 2;
    const int leftColumn = image.x1 + (int)std::lround(image.width * (0.5 - 0.8 / (2. * 2.096)));
    std::string leftName;
    ASSERT_TRUE(decodeRank(manifest, image.at(leftColumn, row, "MyCrypto00.R"), &leftName));
    EXPECT_EQ("/World/Left", leftName);
    HydraRender::releaseAllCpuEngines();
}

// A primvar AOV of each type the two boxes author, rendered: the box's value in the first of the layer's three
// channels for a scalar, in its first three for a vector, the channels a value lacks zero.
TEST_F(USDRenderAovTest, APrimvarAovShowsScalarAndVectorPrimvarsOfEveryWidth)
{
    struct Case {
        const char* left;
        float leftExpected[3];
        const char* right;
        float rightExpected[3];
    };
    const Case cases[] = {
        { "float primvars:mask = 0.25", { 0.25f, 0.f, 0.f }, "float2 primvars:mask = (0.5, 0.75)", { 0.5f, 0.75f, 0.f } },
        { "int primvars:mask = 3", { 3.f, 0.f, 0.f }, "float4 primvars:mask = (0.1, 0.2, 0.3, 0.4)", { 0.1f, 0.2f, 0.3f } },
        { "double primvars:mask = 0.5", { 0.5f, 0.f, 0.f }, "double3 primvars:mask = (0.6, 0.7, 0.8)", { 0.6f, 0.7f, 0.8f } },
    };
    int index = 0;
    for (const Case& c : cases) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        std::string text(kUtilityAovWorld);
        for (const std::pair<const char*, const char*>& box : { std::make_pair("def Cube \"Left\"\n    {", c.left), std::make_pair("def Cube \"Right\"\n    {", c.right) }) {
            const std::size_t at = text.find(box.first);
            ASSERT_NE(std::string::npos, at) << box.first;
            text.insert(at + std::strlen(box.first), std::string("\n        ") + box.second);
        }
        const std::size_t productAt = text.find("    def RenderProduct \"product\"");
        ASSERT_NE(std::string::npos, productAt);
        text.replace(productAt, std::string::npos,
                     "    def RenderProduct \"product\"\n    {\n        rel orderedVars = [</Render/product/mask>]\n\n"
                     "        def RenderVar \"mask\"\n        {\n            uniform token sourceType = \"primvar\"\n"
                     "            uniform string sourceName = \"mask\"\n            uniform token dataType = \"float3\"\n        }\n    }\n}\n");
        const std::string name = "utility-primvar-" + std::to_string(index) + ".usda";
        const std::string scene = writeScene(tmp, name.c_str(), text);
        ASSERT_FALSE(scene.empty());
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
        NodePtr node = createRender(scene.c_str());
        ASSERT_TRUE(bool(node));
        ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
        const std::list<ImageLayerDesc> present = presentLayers(node);
        const ImageLayerDesc* mask = findLayer(present, "mask");
        ASSERT_TRUE(mask != nullptr) << c.left << " / " << c.right;
        const std::vector<std::string> channels = mask->getChannels();
        ASSERT_EQ(3u, channels.size());

        const std::string path = (tmp.path() + QLatin1String("/primvar.exr")).toStdString();
        FlatExrImage image;
        const bool written = writeAndReadExr(node, path, &image);
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
        ASSERT_TRUE(written);
        const int row = image.y1 + image.height / 2;
        const int leftColumn = image.x1 + (int)std::lround(image.width * (0.5 - 0.8 / (2. * 2.096)));
        const int rightColumn = image.x1 + (int)std::lround(image.width * (0.5 + 0.8 / (2. * 2.096)));
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const std::string channel = "mask." + channels[i];
            EXPECT_NEAR(c.leftExpected[i], image.at(leftColumn, row, channel), 1e-4f) << c.left << ", " << channel;
            EXPECT_NEAR(c.rightExpected[i], image.at(rightColumn, row, channel), 1e-4f) << c.right << ", " << channel;
        }
        HydraRender::releaseAllCpuEngines();
        ++index;
    }
}

// Scene Default on a stage whose settings prim names no renderer: the main thread's first layer
// query, made before the settings worker read the prim, has none of the RenderVars' layers. Once
// the worker read them the node refreshes its readers once, and the main thread lists them, as a
// viewer's layer menu must without being reconnected.
TEST_F(USDRenderAovTest, AProvisionalLayerAnswerIsCorrectedOnceTheSettingsAreRead)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // With no USDRenderSettings node downstream, only the stage's metadata makes the prim active,
    // and only the prim names the camera: UsdRenderComputeSpec drops a product whose camera it
    // cannot find, and the product's RenderVars with it.
    std::string text(kUtilityAovWorld);
    const std::string header("#usda 1.0\n");
    ASSERT_EQ(0u, text.find(header));
    text.replace(0, header.size(), "#usda 1.0\n(\n    renderSettingsPrimPath = \"/Render/rendersettings\"\n)\n");
    const std::string products("rel products = </Render/product>");
    const std::size_t productsAt = text.find(products);
    ASSERT_NE(std::string::npos, productsAt);
    text.insert(productsAt, "rel camera = </World/Cam>\n        ");
    const std::string scene = writeScene(tmp, "utility-scene-default.usda", text);
    ASSERT_FALSE(scene.empty());
    settleSceneJobs();
    NodePtr reader = createReader(scene.c_str());
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    USDRender* effect = renderOf(node);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(std::string(kRenderDelegateSceneDefaultId), rendererKnob(node)->getActiveEntry().id);
    const auto mainThreadLayerIds = [effect]() {
        EffectInstance::ComponentsNeededMap comps;
        double passThroughTime = 0.;
        int passThroughView = 0;
        int passThroughInput = -1;
        effect->getComponentsNeededAndProduced(1., ViewIdx(0), &comps, &passThroughTime, &passThroughView, &passThroughInput);
        std::set<std::string> ids;
        for (const ImageLayerDesc& layer : comps[-1]) {
            ids.insert(layer.getLayerID());
        }

        return ids;
    };

    std::uint64_t refreshes = 0;
    std::set<std::string> provisional;
    std::set<std::string> settled;
    const auto joined = [](const std::set<std::string>& ids) {
        std::string text;
        for (const std::string& id : ids) {
            text += (text.empty() ? "" : ", ") + id;
        }

        return "{" + text + "}";
    };
    // Asking for the renderer reads the settings, which would end the provisional state the held reads keep.
    const auto describe = [&](bool askRenderer) {
        std::string rendererError("not asked while the settings reads are held");
        const std::string renderer = askRenderer ? activeRendererOf(node, &rendererError) : std::string();
        KnobChoice* primKnob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamSettingsPrim).get());
        const std::string chosenPrim = primKnob ? primKnob->getActiveEntry().id : std::string("<no knob>");
        std::string primError;
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(scene);
        const PXR_NS::UsdRenderSettings prim = RenderSettingsPrim::activePrim(stage,
                                                                              (chosenPrim == kUSDRenderSettingsPrimStageDefault) ? std::string() : chosenPrim,
                                                                              &primError);
        std::string camera;
        if (prim) {
            PXR_NS::SdfPathVector targets;
            prim.GetCameraRel().GetForwardedTargets(&targets);
            for (const PXR_NS::SdfPath& target : targets) {
                camera += (camera.empty() ? "" : ", ") + target.GetString();
            }
        }

        return "\n  settled layers: " + joined(settled) + "\n  provisional layers: " + joined(provisional) + "\n  active renderer: " + (renderer.empty() ? "<none: " + rendererError + ">" : renderer) + "\n  Settings Prim knob: " + chosenPrim + "\n  active settings prim: " + (prim ? prim.GetPath().GetString() : "<none: " + primError + ">") + " (camera <" + camera + ">)" + "\n  layer refreshes since the provisional answer: " + std::to_string(USDRender::specLayersRefreshCount() - refreshes);
    };
    {
        // Holds the settings worker's read, so that the query below is answered before it.
        SceneWorker::InteractiveRender holdSettingsReads;
        connectNodes(reader, node, 0, true);
        refreshes = USDRender::specLayersRefreshCount();
        provisional = mainThreadLayerIds();
        ASSERT_EQ(0u, provisional.count("N")) << "the settings were read before the first layer query" << describe(false);
        EXPECT_EQ(0u, provisional.count("motionFwd")) << describe(false);
    }
    settleSceneJobs();
    EXPECT_EQ(refreshes + 1, USDRender::specLayersRefreshCount()) << describe(true);
    settled = mainThreadLayerIds();
    EXPECT_EQ(1u, settled.count("N")) << describe(true);
    EXPECT_EQ(1u, settled.count("motionFwd")) << describe(true);
    EXPECT_EQ(1u, settled.count("CryptoObject00")) << describe(true);
    settleSceneJobs();
    EXPECT_EQ(refreshes + 1, USDRender::specLayersRefreshCount()) << "the layers were refreshed again with nothing changed" << describe(true);
}

// A script renders a Write as the first thing after building the graph: nothing waits for the
// settings worker, and connecting the Write asks the render's metadata on the main thread, which is
// given the provisional summary.
class USDRenderFirstRenderTest
    : public USDRenderAovTest {
protected:
    static constexpr int kProjectWidth = 640;
    static constexpr int kProjectHeight = 360;

    virtual void SetUp() OVERRIDE
    {
        USDRenderAovTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kProjectWidth, kProjectHeight, "firstRender", 1.));
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) } });
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, {});
        USDRenderAovTest::TearDown();
    }

    // Connects a native Write writing path to node and returns it, null after a gtest failure.
    NodePtr connectWriter(const NodePtr& node,
                          const std::string& path)
    {
        NodePtr writer = createNativeWriter(path);
        if (!writer) {
            ADD_FAILURE() << "no native Write";

            return NodePtr();
        }
        connectNodes(node, writer, 0, true);

        return writer;
    }

    /**
     * Asks the metadata of node at frame 1 on the main thread and tells whether that answer was
     * kept in the actions cache. Probed under the very hash getMetadata() derived under, so
     * that a kept answer is never missed for a key that differs from the one it was stored at.
     **/
    static bool mainThreadMetadataKept(const NodePtr& node)
    {
        U64 hash = 0;
        const NodeMetadataConstPtr metadata = node->getEffectInstance()->getMetadata(1., ViewIdx(0), &hash);
        EXPECT_TRUE(metadata != nullptr);
        EXPECT_NE(0u, hash) << "the metadata answer was never validated";

        return node->getEffectInstance()->hasMetadataInCache(hash, 1., ViewIdx(0));
    }

    // Renders frame 1 of writer blocking and returns the format a Read of path gives; empty after a gtest failure.
    RectI renderAndReadFormat(const NodePtr& writer,
                              const std::string& path)
    {
        OutputEffectInstance* writerEffect = writer ? dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get()) : nullptr;
        if (!writerEffect) {
            ADD_FAILURE() << "the Write is no OutputEffectInstance";

            return RectI();
        }
        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
        if (!QFile::exists(QString::fromStdString(path))) {
            ADD_FAILURE() << "the Write wrote no " << path;

            return RectI();
        }
        NodePtr read = createWorkingSpaceRead(path);
        if (!read) {
            return RectI();
        }
        const NodeMetadataConstPtr metadata = read->getEffectInstance()->getMetadata(1., ViewIdx(0));
        if (!metadata) {
            ADD_FAILURE() << "no metadata for a Read of " << path;

            return RectI();
        }

        return metadata->getOutputFormat();
    }
};

TEST_F(USDRenderFirstRenderTest, TheFirstWriteRenderHasTheFormatTheSettingsName)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QLatin1String("/first.exr")).toStdString();
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    // The settings prim names Storm by default, which needs an OpenGL context the test hosts lack.
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    NodePtr writer;
    {
        // No read of these settings ends before the connection and the probe ask.
        SceneWorker::InteractiveRender holdSettingsReads;
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 320, 180));
        writer = connectWriter(node, path);
        ASSERT_TRUE(writer != nullptr);
        EXPECT_FALSE(mainThreadMetadataKept(node)) << "the metadata derived from the provisional summary was cached";
    }

    const RectI format = renderAndReadFormat(writer, path);
    EXPECT_EQ(320, format.width());
    EXPECT_EQ(180, format.height());
    // The render read the settings and built frame 1's prim-id table, so the answer is complete.
    EXPECT_TRUE(mainThreadMetadataKept(node)) << "a complete metadata answer was not cached";
}

// A consumer reading frames 1 to 2 of the render widens its input over the range, through a summary
// the actions cache keeps under the render's hash; one built from provisional answers would be
// read again by the render thread under that same hash.
TEST_F(USDRenderFirstRenderTest, ARangeSummaryOfProvisionalAnswersIsNotCached)
{
    NodePtr settings;
    NodePtr node = createRender(kFixture, &settings);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateUtilityId));
    NodePtr window = createNode(QString::fromUtf8(kNatronTestFrameWindowPluginID));
    ASSERT_TRUE(window != nullptr);
    KnobIntPtr frameRange = std::dynamic_pointer_cast<KnobInt>(window->getKnobByName(kNatronTestFrameWindowParamFrameRange));
    KnobBoolPtr absolute = std::dynamic_pointer_cast<KnobBool>(window->getKnobByName(kNatronTestFrameWindowParamAbsolute));
    ASSERT_TRUE(frameRange && absolute);
    absolute->setValue(true);
    frameRange->setValue(1, ViewSpec::all(), 0);
    frameRange->setValue(2, ViewSpec::all(), 1);
    {
        SceneWorker::InteractiveRender holdSettingsReads;
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", 320, 180));
        connectNodes(node, window, 0, true);
        const EffectInstancePtr windowEffect = window->getEffectInstance();
        const FramesNeededMap needed = windowEffect->getFramesNeeded_public(windowEffect->getRenderHash(), 1., ViewIdx(0), 0);
        const FramesNeededMap::const_iterator source = needed.find(0);
        ASSERT_TRUE(source != needed.end());
        const FrameRangesMap::const_iterator ranges = source->second.find(ViewIdx(0));
        ASSERT_TRUE(ranges != source->second.end());
        ASSERT_EQ(1u, ranges->second.size());
        ASSERT_EQ(1., ranges->second[0].min);
        ASSERT_EQ(2., ranges->second[0].max);

        EXPECT_TRUE(windowEffect->getMetadata(1., ViewIdx(0)) != nullptr);
        U64 hash = 0;
        EXPECT_TRUE(node->getEffectInstance()->getMetadata(1., ViewIdx(0), &hash) != nullptr);
        ASSERT_NE(0u, hash) << "the metadata answer was never validated";
        EXPECT_FALSE(node->getEffectInstance()->hasRangeMetadataSummaryInCache(hash, ViewIdx(0), 1., 2.)) << "the range summary of provisional answers was cached";
    }
}

TEST_F(USDRenderFirstRenderTest, TheFirstWriteRenderWithoutASettingsPrimHasTheProjectFormat)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QLatin1String("/first.exr")).toStdString();
    NodePtr reader = createReader(kFixture);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && node);
    connectNodes(reader, node, 0, true);
    NodePtr writer = connectWriter(node, path);
    ASSERT_TRUE(writer != nullptr);

    const RectI format = renderAndReadFormat(writer, path);
    EXPECT_EQ(kProjectWidth, format.width());
    EXPECT_EQ(kProjectHeight, format.height());
    EXPECT_TRUE(mainThreadMetadataKept(node)) << "a complete metadata answer was not cached";
}

// Each format switched to is rendered on the main thread before any read of the settings ends,
// when the main thread is otherwise given the last format read. Every rendered format reaches past
// the one read before it, so that an image planned for that one would lose what lies beyond it.
class USDRenderFormatSwitchTest
    : public USDRenderFirstRenderTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderFirstRenderTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(1));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        USDRenderFirstRenderTest::TearDown();
    }

    struct AlphaCoverage {
        int count = 0;
        RectI box;
    };

    // The pixels of an RGBA plane with an alpha over one half, and their bounding box.
    static AlphaCoverage alphaCoverageOf(const RenderedPlane& rgba)
    {
        AlphaCoverage coverage;
        const int width = rgba.window.width();
        const int height = rgba.window.height();
        bool any = false;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const std::size_t index = ((std::size_t)y * (std::size_t)width + (std::size_t)x) * 4 + 3;
                if ((index >= rgba.pixels.size()) || (rgba.pixels[index] <= 0.5f)) {
                    continue;
                }
                ++coverage.count;
                const RectI pixel(x, y, x + 1, y + 1);
                if (any) {
                    coverage.box.merge(pixel);
                } else {
                    coverage.box = pixel;
                }
                any = true;
            }
        }

        return coverage;
    }

    // The colour plane of frame 1 over the whole of a width x height format; false after a gtest failure.
    static bool renderColour(const NodePtr& node,
                             int width,
                             int height,
                             RenderedPlane* plane)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, width, height), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) {
            ADD_FAILURE() << "the " << width << "x" << height << " render failed: " << error;

            return false;
        }
        if (planes.size() != 1u) {
            ADD_FAILURE() << "the " << width << "x" << height << " render gave " << planes.size() << " planes";

            return false;
        }
        *plane = planes[0];

        return true;
    }

    void expectEveryFormatRendersWhole(const char* renderer)
    {
        NodePtr settings;
        NodePtr node = createRender(kFixture, &settings);
        ASSERT_TRUE(node != nullptr);
        ASSERT_TRUE(selectRenderer(rendererKnob(node), renderer));
        RenderedPlane plane;
        ASSERT_TRUE(renderColour(node, kWidth, kHeight, &plane));
        settleSceneJobs();

        struct Switch {
            std::vector<std::pair<int, int>> passedThrough;
            int width;
            int height;
        };
        // The last format read is 200x100 before the first switch.
        const std::vector<Switch> switches = {
            { { { 64, 64 }, { 300, 50 } }, 96, 240 },
            { {}, 320, 80 },
            { { { 40, 40 } }, kWidth, kHeight },
        };
        std::vector<RenderedPlane> raced;
        for (const Switch& to : switches) {
            SceneWorker::InteractiveRender holdSettingsReads;
            for (const std::pair<int, int>& format : to.passedThrough) {
                ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", format.first, format.second));
            }
            ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", to.width, to.height));
            ASSERT_TRUE(renderColour(node, to.width, to.height, &plane));
            raced.push_back(plane);
        }

        for (std::size_t i = 0; i < switches.size(); ++i) {
            const Switch& to = switches[i];
            ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", to.width, to.height));
            settleSceneJobs();
            RenderedPlane settled;
            ASSERT_TRUE(renderColour(node, to.width, to.height, &settled));
            const AlphaCoverage expected = alphaCoverageOf(settled);
            const AlphaCoverage got = alphaCoverageOf(raced[i]);
            ASSERT_GT(expected.count, 20) << "nothing of the scene shows at " << to.width << "x" << to.height;
            // One sample per pixel of a fixed seed leaves a path tracer's edges all but steady.
            const int slack = (std::string(renderer) == kRenderDelegateCyclesId) ? std::max(4, expected.count / 50) : 0;
            EXPECT_NEAR(expected.count, got.count, slack) << "the render right after the switch to " << to.width << "x" << to.height << " is not of that format";
            EXPECT_EQ(expected.box, got.box) << "the render right after the switch to " << to.width << "x" << to.height << " is not of that format";
        }
    }
};

TEST_F(USDRenderFormatSwitchTest, NatronUtilityRendersTheFormatSwitchedTo)
{
    expectEveryFormatRendersWhole(kRenderDelegateUtilityId);
}

TEST_F(USDRenderFormatSwitchTest, StormRendersTheFormatSwitchedTo)
{
    if (skipWithoutGL()) {
        return;
    }
    expectEveryFormatRendersWhole(kRenderDelegateStormId);
}

TEST_F(USDRenderFormatSwitchTest, CyclesRendersTheFormatSwitchedTo)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectEveryFormatRendersWhole(kRenderDelegateCyclesId);
}

// A texCoord2f var keeps its two channels when Cycles gives three: a render after the first moves
// neither the layers nor the metadata.
TEST_F(USDRenderAovTest, ARenderedTexCoordLayerSettles)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string withVars = writeScene(tmp, "vars.usda", std::string(kAovWorld) + kDiffuseAndStVars);
    ASSERT_FALSE(withVars.empty());
    NodePtr node = createRender(withVars.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateCyclesId));
    const std::list<ImageLayerDesc> declared = presentLayers(node);
    const ImageLayerDesc* st = findLayer(declared, "st");
    ASSERT_TRUE(st != nullptr);
    EXPECT_EQ(std::vector<std::string>({ "U", "V" }), st->getChannels());
    const std::list<ImageLayerDesc> layers(1, *st);
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error)) << error;
    QCoreApplication::processEvents();
    const U64 revision = node->getMetadataRevision();
    planes.clear();
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error)) << error;
    QCoreApplication::processEvents();
    EXPECT_EQ(revision, node->getMetadataRevision()) << "the second render of st queued a metadata refresh";
    const std::list<ImageLayerDesc> rendered = presentLayers(node);
    st = findLayer(rendered, "st");
    ASSERT_TRUE(st != nullptr);
    EXPECT_EQ(std::vector<std::string>({ "U", "V" }), st->getChannels());
}

// On the list hdCycles publishes, its cycles:normal pass is the normal every Cycles render has,
// not a second layer of that name; a var of the colour keeps the rgba layer and says its own
// layer is ignored.
TEST_F(USDRenderAovTest, ACyclesPassOfAnAovEveryRenderHasRendersToItsLayer)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::vector<std::string> published = DelegateSupport::availableAovs(kRenderDelegateCyclesId);
    if (std::find(published.begin(), published.end(), "cycles:normal") == published.end()) {
        std::printf("[  SKIPPED ] hdCycles publishes no cycles:normal pass\n");

        return;
    }
    EXPECT_EQ(std::string("cycles:normal"), RenderSettingsPrim::delegateAovName("cycles:normal", kRenderDelegateCyclesId));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string withVars = writeScene(tmp, "vars.usda", std::string(kAovWorld) + kOwnNormalAndNamedColourVars);
    ASSERT_FALSE(withVars.empty());
    NodePtr node = createRender(withVars.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(selectRenderer(rendererKnob(node), kRenderDelegateCyclesId));
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(AovLayers::normalLayer());
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error, false)) << error;
    ASSERT_EQ(2u, planes.size());
    const std::size_t centre = (std::size_t)(kHeight / 2) * kWidth + (std::size_t)(kWidth / 2);
    ASSERT_EQ((std::size_t)kWidth * kHeight * 3, planes[1].pixels.size());
    EXPECT_GT(std::fabs(planes[1].pixels[centre * 3 + 2]), 0.5f);

    int type = -1;
    const std::string message = persistentMessage(node, &type);
    EXPECT_EQ(std::string::npos, message.find("/Render/product/ownNormal")) << message;
    EXPECT_NE(std::string::npos, message.find("/Render/product/colour")) << message;
    EXPECT_NE(std::string::npos, message.find("beauty")) << message;
    int normals = 0;
    for (const ImageLayerDesc& layer : presentLayers(node)) {
        normals += (layer.getLayerID() == "normal") ? 1 : 0;
        EXPECT_NE(std::string("beauty"), layer.getLayerID());
        EXPECT_NE(std::string("cycles_normal"), layer.getLayerID());
    }
    EXPECT_EQ(1, normals);

    // The colour var's setting reaches the delegate's colour AOV.
    PXR_NS::VtDictionary settings;
    const void* owner = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    ASSERT_TRUE(HydraRender::engineAovSettings(owner, "color", &settings));
    PXR_NS::VtDictionary::const_iterator setting = settings.find("driver:parameters:aov:natronTestSetting");
    ASSERT_TRUE(setting != settings.end());
    EXPECT_EQ(PXR_NS::VtValue(1), setting->second);
}

// A viewer's request for a path-traced frame takes each pass the renderer gathers until its
// samples are in; only the final frame enters the cache.
class USDRenderViewerRefineTest
    : public USDRenderAovTest {
protected:
    static constexpr int kRefineSamples = 64;

    // Appends to passes what the test read after a viewer request: the pass, the time, the progress and
    // whether the request still refines. Printed with NATRON_TEST_PROBE set, or with a failed final check.
    static void probePass(std::string* passes,
                          int pass,
                          const USDRender::RefinementProgress& progress,
                          bool refining)
    {
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();

        *passes += " [pass " + std::to_string(pass) + " " + std::to_string(ms) + " ms: " + std::to_string(progress.samples) + " of " + std::to_string(progress.targetSamples) + (progress.partial ? " partial" : " final") + (refining ? ", refining]" : ", done]");
    }

    static void printPasses(const char* test,
                            const std::string& passes,
                            bool failed)
    {
        if (failed || utilityProfile::probeEnabled()) {
            std::printf("[  PROBE   ] %s read:%s\n", test, passes.c_str());
            std::fflush(stdout);
        }
    }

    // A Cycles USDRender of the box at samples samples, stopping after timeLimit seconds where that is not 0; null
    // after a gtest failure.
    NodePtr createCyclesRender(const QTemporaryDir& tmp,
                               int sampleCount = kRefineSamples,
                               double timeLimit = 0.)
    {
        const std::string scene = writeScene(tmp, "refine.usda", kAovWorld);
        NodePtr settingsNode;
        NodePtr node = scene.empty() ? NodePtr() : createRender(scene.c_str(), &settingsNode);
        if (!node || !settingsNode || !selectRenderer(rendererKnob(node), kRenderDelegateCyclesId)) {
            ADD_FAILURE() << "no Cycles USDRender";

            return NodePtr();
        }
        USDRenderSettings* settings = dynamic_cast<USDRenderSettings*>(settingsNode->getEffectInstance().get());
        const RenderSettingsKnobs* knobs = settings ? settings->renderSettings() : nullptr;
        KnobInt* samples = knobs ? dynamic_cast<KnobInt*>(knobs->knob(kRenderDelegateCyclesId, "cycles:samples").get()) : nullptr;
        if (!samples) {
            ADD_FAILURE() << "the settings node has no cycles:samples knob";

            return NodePtr();
        }
        samples->setValue(sampleCount);
        if (timeLimit != 0.) {
            KnobDouble* limit = dynamic_cast<KnobDouble*>(knobs->knob(kRenderDelegateCyclesId, "cycles:time_limit").get());
            if (!limit) {
                ADD_FAILURE() << "the settings node has no cycles:time_limit knob";

                return NodePtr();
            }
            limit->setValue(timeLimit);
        }
        if (KnobBool* adaptive = dynamic_cast<KnobBool*>(knobs->knob(kRenderDelegateCyclesId, "cycles:integrator:use_adaptive_sampling").get())) {
            adaptive->setValue(false);
        }
        settleReader(settingsNode->getInput(0));

        return node;
    }

    // Renders the colour of node at frame 1 through the cache as a viewer request that accepts
    // refinement does, and returns that request's info; null after a gtest failure. Given request, renders
    // roi as another window of that request.
    static AbortableRenderInfoPtr renderForViewer(const NodePtr& node,
                                                  const RectI& roi = RectI(0, 0, kWidth, kHeight),
                                                  AbortableRenderInfoPtr request = AbortableRenderInfoPtr())
    {
        AbortableRenderInfoPtr info = request ? request : AbortableRenderInfo::create(true, 0);
        info->setAcceptsRefinement();

        return renderRequest(node, 1., info, roi);
    }

    // Renders the colour of node at time as the viewer's playback asks for a frame, and returns that
    // request's info; null after a gtest failure.
    static AbortableRenderInfoPtr renderPlaybackFrame(const NodePtr& node,
                                                      double time)
    {
        AbortableRenderInfoPtr info = AbortableRenderInfo::create(true, 0);
        info->setAcceptsRefinement();
        info->setPlaybackFrame();

        return renderRequest(node, time, info, RectI(0, 0, kWidth, kHeight));
    }

    // Renders the colour of node at time as the viewer's current-frame request does.
    static AbortableRenderInfoPtr renderViewerFrame(const NodePtr& node,
                                                    double time)
    {
        AbortableRenderInfoPtr info = AbortableRenderInfo::create(true, 0);
        info->setAcceptsRefinement();

        return renderRequest(node, time, info, RectI(0, 0, kWidth, kHeight));
    }

    static AbortableRenderInfoPtr renderRequest(const NodePtr& node,
                                                double time,
                                                const AbortableRenderInfoPtr& info,
                                                const RectI& roi)
    {
        // The tree's root is node rather than a viewer: the interaction flag is what makes it a viewer's render.
        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           true /*isRenderUserInteraction*/,
                                           info->isPlaybackFrame() /*isSequential*/,
                                           info,
                                           node,
                                           0 /*textureIndex*/,
                                           node->getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());
        const RectD window(0., 0., kWidth, kHeight);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, window, node, *request) == eStatusFailed) {
            ADD_FAILURE() << "request pass failed";

            return AbortableRenderInfoPtr();
        }
        frameArgs.updateNodesRequest(*request);
        std::list<ImageLayerDesc> components;
        components.push_back(ImageLayerDesc::getRGBAComponents());
        EffectInstance::RenderRoIArgs args(time,
                                           RenderScale::fromMipmapLevel(0),
                                           0 /*mipmapLevel*/,
                                           ViewIdx(0),
                                           false /*byPassCache*/,
                                           roi,
                                           RectD(),
                                           components,
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           0 /*caller*/,
                                           eStorageModeRAM,
                                           time);
        std::map<ImageLayerDesc, ImagePtr> planes;
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        try {
            code = node->getEffectInstance()->renderRoI(args, &planes);
        } catch (const std::exception& e) {
            ADD_FAILURE() << "renderRoI failed: " << e.what();

            return AbortableRenderInfoPtr();
        }
        if ((code != EffectInstance::eRenderRoIRetCodeOk) || planes.empty()) {
            ADD_FAILURE() << "renderRoI failed";

            return AbortableRenderInfoPtr();
        }

        return info;
    }

    static std::string persistentMessage(const NodePtr& node)
    {
        if (!node->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }
};

TEST_F(USDRenderViewerRefineTest, AViewerRequestTakesPartialPassesUntilTheFinalSamples)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* progressive = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProgressive).get());
    ASSERT_TRUE(progressive != nullptr);
    EXPECT_TRUE(progressive->getValue());

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    USDRender::RefinementProgress progress = render->refinementProgress();
    EXPECT_TRUE(progress.partial);
    EXPECT_EQ(kRefineSamples, progress.targetSamples);
    EXPECT_GT(progress.samples, 0);
    EXPECT_LT(progress.samples, kRefineSamples);

    int lastSamples = progress.samples;
    std::string passes;
    probePass(&passes, -1, progress, info->isRefining());
    for (int pass = 0; info->isRefining() && (pass < 4 * kRefineSamples); ++pass) {
        info = renderForViewer(node);
        ASSERT_TRUE(bool(info));
        progress = render->refinementProgress();
        probePass(&passes, pass, progress, info->isRefining());
        EXPECT_GE(progress.samples, lastSamples);
        lastSamples = progress.samples;
    }
    printPasses("partial passes", passes, info->isRefining() || progress.partial || (progress.samples != kRefineSamples));
    EXPECT_FALSE(info->isRefining());
    EXPECT_FALSE(progress.partial);
    EXPECT_EQ(kRefineSamples, progress.samples);
    EXPECT_EQ(std::string::npos, persistentMessage(node).find("engine was lost")) << persistentMessage(node);
}

TEST_F(USDRenderViewerRefineTest, AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    NodePtr merge = createNode(QString::fromUtf8("Merge"));
    ASSERT_TRUE(bool(merge));
    connectNodes(node, merge, 0, true);
    const EffectInstancePtr viewed = merge->getEffectInstance();

    AbortableRenderInfoPtr info = renderForViewer(merge);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_TRUE(info->isRefiningSource(node.get()));
    EXPECT_TRUE(info->isRefiningOutputOf(viewed.get()));
    EXPECT_TRUE(ViewerInstance::getRefinementSource(viewed, info) == node->getEffectInstance());
    EXPECT_TRUE(ViewerInstance::wantsRefinementFollowUp(viewed, info));
    int lastSamples = render->refinementProgress().samples;
    EXPECT_GT(lastSamples, 0);
    EXPECT_LT(lastSamples, kRefineSamples);

    std::string passes;
    probePass(&passes, -1, render->refinementProgress(), info->isRefining());
    // Each request renders the next pass: no partial output of the Merge or the render was cached.
    for (int pass = 0; info->isRefining() && (pass < 4 * kRefineSamples); ++pass) {
        const std::uint64_t renders = HydraRender::getEngineRenderCount();
        info = renderForViewer(merge);
        ASSERT_TRUE(bool(info));
        probePass(&passes, pass, render->refinementProgress(), info->isRefining());
        EXPECT_LT(renders, HydraRender::getEngineRenderCount()) << "pass " << pass;
        EXPECT_GE(render->refinementProgress().samples, lastSamples);
        lastSamples = render->refinementProgress().samples;
    }
    printPasses("through a merge", passes, info->isRefining() || (render->refinementProgress().samples != kRefineSamples));
    EXPECT_FALSE(info->isRefining());
    EXPECT_FALSE(ViewerInstance::wantsRefinementFollowUp(viewed, info));
    EXPECT_EQ(kRefineSamples, render->refinementProgress().samples);

    // The final pass is cached.
    const std::uint64_t converged = HydraRender::getEngineRenderCount();
    info = renderForViewer(merge);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(info->isRefining());
    EXPECT_EQ(converged, HydraRender::getEngineRenderCount());
}

TEST_F(USDRenderViewerRefineTest, ViewerParamsCarryTheCountsOfAPartialPassAndClearOnTheFinalOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    ASSERT_TRUE(pause != nullptr);

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());
    const USDRender::RefinementProgress progress = render->refinementProgress();

    UpdateViewerParams params;
    params.abortInfo = info;
    params.refining = info->isRefining();
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &params);
    EXPECT_EQ(progress.samples, params.refineSamples);
    EXPECT_EQ(kRefineSamples, params.refineTargetSamples);
    EXPECT_GT(params.refineSamples, 0);
    EXPECT_LT(params.refineSamples, params.refineTargetSamples);
    EXPECT_FALSE(params.refinePaused);

    // The counts are the request's own: a pass rendered for another request leaves them as they were.
    AbortableRenderInfoPtr later = renderForViewer(node);
    ASSERT_TRUE(bool(later));
    ASSERT_GT(render->refinementProgress().samples, progress.samples);
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &params);
    EXPECT_EQ(progress.samples, params.refineSamples);
    UpdateViewerParams unmarked;
    unmarked.abortInfo = AbortableRenderInfo::create(true, 0);
    unmarked.refining = true;
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &unmarked);
    EXPECT_EQ(-1, unmarked.refineSamples);
    EXPECT_EQ(-1, unmarked.refineTargetSamples);

    pause->setValue(true);
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &params);
    EXPECT_TRUE(params.refinePaused);
    pause->setValue(false);

    params.refining = false;
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &params);
    EXPECT_EQ(-1, params.refineSamples);
    EXPECT_EQ(-1, params.refineTargetSamples);
    EXPECT_FALSE(params.refinePaused);

    for (int pass = 0; info->isRefining() && (pass < 4 * kRefineSamples); ++pass) {
        info = renderForViewer(node);
        ASSERT_TRUE(bool(info));
    }
    ASSERT_FALSE(info->isRefining());
    params.abortInfo = info;
    params.refining = info->isRefining();
    ViewerInstance::noteRefinementProgress(node->getEffectInstance(), &params);
    EXPECT_EQ(-1, params.refineSamples);
}

TEST_F(USDRenderViewerRefineTest, WithProgressiveOffAViewerRequestTakesTheFinalSamples)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    KnobBool* progressive = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamProgressive).get());
    ASSERT_TRUE(progressive != nullptr);
    const U64 hash = node->getHashValue();
    progressive->setValue(false);
    EXPECT_EQ(hash, node->getHashValue());

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(info->isRefining());
}

TEST_F(USDRenderViewerRefineTest, AnEngineLostTwiceRendersTheFinalSamplesWithAWarning)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());

    // The first loss starts the frame again, without a word.
    HydraRender::release(render);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_TRUE(render->refinementProgress().partial);
    EXPECT_EQ(std::string::npos, persistentMessage(node).find("engine was lost")) << persistentMessage(node);

    HydraRender::release(render);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(info->isRefining());
    const USDRender::RefinementProgress progress = render->refinementProgress();
    EXPECT_FALSE(progress.partial);
    EXPECT_EQ(kRefineSamples, progress.samples);
    EXPECT_NE(std::string::npos, persistentMessage(node).find("engine was lost twice while refining; rendered the final samples without refinement."))
        << persistentMessage(node);

    // A new hash clears it.
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight != nullptr);
    headlight->setValue(!headlight->getValue());
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_EQ(std::string::npos, persistentMessage(node).find("engine was lost twice")) << persistentMessage(node);
}

// The windows of one request all copy the pass that found a loss, which counts once for them all.
TEST_F(USDRenderViewerRefineTest, ALossCountsOnceForEveryWindowOfTheRequestThatFoundIt)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());

    HydraRender::release(render);
    const AbortableRenderInfoPtr request = AbortableRenderInfo::create(true, 0);
    ASSERT_TRUE(bool(renderForViewer(node, RectI(0, 0, kWidth / 2, kHeight), request)));
    ASSERT_TRUE(bool(renderForViewer(node, RectI(kWidth / 2, 0, kWidth, kHeight), request)));
    EXPECT_TRUE(request->isRefining());
    EXPECT_TRUE(render->refinementProgress().partial);
    EXPECT_EQ(std::string::npos, persistentMessage(node).find("engine was lost")) << persistentMessage(node);

    // A loss in a later request is the second.
    HydraRender::release(render);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(info->isRefining());
    EXPECT_NE(std::string::npos, persistentMessage(node).find("engine was lost twice while refining")) << persistentMessage(node);
}

TEST_F(USDRenderViewerRefineTest, PausingHoldsTheNextPassAndUnpausingContinuesFromTheSamplesGathered)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    ASSERT_TRUE(pause != nullptr);
    KnobChoice* playback = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamPlaybackSamples).get());
    ASSERT_TRUE(playback != nullptr);
    const EffectInstancePtr source = node->getEffectInstance();

    ASSERT_TRUE(bool(renderForViewer(node)));
    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());
    const int secondPass = render->refinementProgress().samples;
    EXPECT_TRUE(ViewerInstance::wantsRefinementFollowUp(source, info));

    // The pass shown when the node is paused stays the last one: the viewer asks for no other.
    const U64 hash = node->getHashValue();
    pause->setValue(true);
    EXPECT_EQ(hash, node->getHashValue());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        EXPECT_FALSE(ViewerInstance::wantsRefinementFollowUp(source, info));
        EXPECT_EQ(secondPass, render->refinementProgress().samples);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // A request of its own while paused, as a zoom or a redraw makes, is served at the samples gathered.
    info = renderForViewer(node, RectI(kWidth / 4, kHeight / 4, kWidth / 2, kHeight / 2));
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_EQ(secondPass, render->refinementProgress().samples);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_EQ(secondPass, render->refinementProgress().samples);

    // Neither knob restarts the frame or moves its hash.
    (void)playback->setValueFromID(kUSDRenderPlaybackFinalSamplesId, 0);
    EXPECT_EQ(hash, node->getHashValue());
    EXPECT_EQ(secondPass, render->refinementProgress().samples);

    pause->setValue(false);
    EXPECT_TRUE(ViewerInstance::wantsRefinementFollowUp(source, info));
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_GT(render->refinementProgress().samples, secondPass);
}

TEST_F(USDRenderViewerRefineTest, TurningPauseOnPausesTheRendererAtTheSamplesShown)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    ASSERT_TRUE(pause != nullptr);

    ASSERT_TRUE(bool(renderForViewer(node)));
    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());
    const int secondPass = render->refinementProgress().samples;
    EXPECT_FALSE(HydraRender::enginePaused(render));

    // The toggle alone pauses the renderer, with no request rendering.
    pause->setValue(true);
    EXPECT_TRUE(HydraRender::enginePaused(render));
    EXPECT_EQ(secondPass, render->refinementProgress().samples);

    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_EQ(secondPass, render->refinementProgress().samples);
    EXPECT_TRUE(HydraRender::enginePaused(render));

    pause->setValue(false);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(HydraRender::enginePaused(render));
    EXPECT_GT(render->refinementProgress().samples, secondPass);
}

TEST_F(USDRenderViewerRefineTest, TimePausedDoesNotCountAgainstTheTimeLimit)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // More samples than the limit leaves time for: only the limit ends the frame.
    const double limitSeconds = 3.;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp, 100000, limitSeconds);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobBool* pause = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamPauseRefinement).get());
    ASSERT_TRUE(pause != nullptr);

    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    ASSERT_TRUE(info->isRefining());
    const int beforePause = render->refinementProgress().samples;

    pause->setValue(true);
    ASSERT_TRUE(HydraRender::enginePaused(render));
    std::this_thread::sleep_for(std::chrono::duration<double>(limitSeconds + 2.));
    pause->setValue(false);

    // Counted in wall time the limit would have passed during the pause, the frame ending at the samples it had.
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    const USDRender::RefinementProgress afterPause = render->refinementProgress();
    EXPECT_TRUE(afterPause.partial);
    EXPECT_GE(afterPause.samples, beforePause);
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_GT(render->refinementProgress().samples, afterPause.samples);
}

TEST_F(USDRenderViewerRefineTest, ZoomingBetweenPassesKeepsAccumulatingAndAHashChangeRestarts)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);

    ASSERT_TRUE(bool(renderForViewer(node)));
    const int firstPass = render->refinementProgress().samples;
    ASSERT_GT(firstPass, 0);
    AbortableRenderInfoPtr info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    const int secondPass = render->refinementProgress().samples;
    EXPECT_GT(secondPass, firstPass);

    // A smaller region of interest, as a zoom asks for, is served by the same engine.
    info = renderForViewer(node, RectI(kWidth / 4, kHeight / 4, kWidth / 2, kHeight / 2));
    ASSERT_TRUE(bool(info));
    EXPECT_GT(render->refinementProgress().samples, secondPass);
    const int zoomed = render->refinementProgress().samples;

    // A new render hash starts again at the first pass, and what it shows is a pass of the new hash.
    KnobBool* headlight = dynamic_cast<KnobBool*>(node->getKnobByName(kUSDRenderParamHeadlight).get());
    ASSERT_TRUE(headlight != nullptr);
    const U64 hash = node->getHashValue();
    headlight->setValue(!headlight->getValue());
    EXPECT_NE(hash, node->getHashValue());
    info = renderForViewer(node);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_EQ(firstPass, render->refinementProgress().samples);
    EXPECT_LT(render->refinementProgress().samples, zoomed);
}

// Playback shows one uncached pass per frame with First Pass; the frame it
// stops on then refines as the viewer asks for it again. Playback renders are driven here through the
// request flags the viewer's playback sets, as a headless test has no viewer playing.
TEST_F(USDRenderViewerRefineTest, FirstPassPlaybackShowsOneUncachedPassPerFrameAndTheStoppedFrameRefines)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    USDRender* render = renderOf(node);
    ASSERT_TRUE(render != nullptr);
    KnobChoice* playback = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamPlaybackSamples).get());
    ASSERT_TRUE(playback != nullptr);
    EXPECT_EQ(kUSDRenderPlaybackFirstPassId, playback->getActiveEntry().id);

    for (int frame = 1; frame <= 3; ++frame) {
        const std::uint64_t renders = HydraRender::getEngineRenderCount();
        const AbortableRenderInfoPtr info = renderPlaybackFrame(node, frame);
        ASSERT_TRUE(bool(info));
        EXPECT_TRUE(info->isRefining()) << "frame " << frame;
        EXPECT_EQ(renders + 1, HydraRender::getEngineRenderCount()) << "frame " << frame;
        const USDRender::RefinementProgress progress = render->refinementProgress();
        EXPECT_TRUE(progress.partial) << "frame " << frame;
        EXPECT_LT(progress.samples, kRefineSamples) << "frame " << frame;
    }

    // A frame played before was not cached: playing it again renders it again.
    const std::uint64_t replayed = HydraRender::getEngineRenderCount();
    AbortableRenderInfoPtr info = renderPlaybackFrame(node, 1.);
    ASSERT_TRUE(bool(info));
    EXPECT_TRUE(info->isRefining());
    EXPECT_LT(replayed, HydraRender::getEngineRenderCount());

    // Stopped on frame 3, the viewer's requests take it to its final samples.
    ASSERT_TRUE(bool(renderPlaybackFrame(node, 3.)));
    info = renderViewerFrame(node, 3.);
    ASSERT_TRUE(bool(info));
    for (int pass = 0; info->isRefining() && (pass < 4 * kRefineSamples); ++pass) {
        info = renderViewerFrame(node, 3.);
        ASSERT_TRUE(bool(info));
    }
    EXPECT_FALSE(info->isRefining());
    const USDRender::RefinementProgress progress = render->refinementProgress();
    EXPECT_FALSE(progress.partial);
    EXPECT_EQ(kRefineSamples, progress.samples);
}

TEST_F(USDRenderViewerRefineTest, FinalSamplesPlaybackRendersEachFrameFinalAndCachesIt)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createCyclesRender(tmp);
    ASSERT_TRUE(bool(node));
    KnobChoice* playback = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamPlaybackSamples).get());
    ASSERT_TRUE(playback != nullptr);
    const U64 hash = node->getHashValue();
    (void)playback->setValueFromID(kUSDRenderPlaybackFinalSamplesId, 0);
    EXPECT_EQ(hash, node->getHashValue());

    for (int frame = 1; frame <= 3; ++frame) {
        const AbortableRenderInfoPtr info = renderPlaybackFrame(node, frame);
        ASSERT_TRUE(bool(info));
        EXPECT_FALSE(info->isRefining()) << "frame " << frame;
    }

    // Played again, frame 1 comes from the cache.
    const std::uint64_t replayed = HydraRender::getEngineRenderCount();
    const AbortableRenderInfoPtr info = renderPlaybackFrame(node, 1.);
    ASSERT_TRUE(bool(info));
    EXPECT_FALSE(info->isRefining());
    EXPECT_EQ(replayed, HydraRender::getEngineRenderCount());
}

// Free GPU Memory drops USDRender's Storm engines and the device buffers the GPU runtime's pool
// keeps free, and the next render and allocation make what they need again.
TEST_F(USDRenderNodeTest, FreeGpuMemoryReleasesEnginesAndPooledBuffers)
{
    if (skipWithoutGL()) {
        return;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    std::string error;
    HydraRender::Result result;

#ifdef NATRON_HAVE_GPU
    // A context of the test's own, since the application's may refuse a CPU-type device.
    GpuContextOptions options;
    options.mode = GpuResolvedMode::Force;
    options.device = gputest::cpuFallbackSelector();
    options.infoLog = [](const std::string&) { };
    std::unique_ptr<GpuContext> own(new GpuContext(options));
    const bool haveGpu = own->waitForInit(std::chrono::seconds(60)) && own->isAvailable();
    gpu::GpuRuntime* runtime = haveGpu ? own->runtime() : nullptr;
    // Puts the application's context back however the test ends.
    struct RestoreContext {
        std::unique_ptr<GpuContext> saved;
        bool swapped = false;
        ~RestoreContext()
        {
            if (swapped) {
                appPTR->swapGpuContextForTests(std::move(saved));
            }
        }
    } restore;
    if (haveGpu) {
        restore.saved = appPTR->swapGpuContextForTests(std::move(own));
        restore.swapped = true;
    } else {
        reportNoGpu("the GPU context did not come up; only the Storm engines are checked");
    }
    // A buffer acquired and dropped stays in the pool, free for the next acquire.
    const VkDeviceSize bytes = 1u << 20;
    if (runtime) {
        runtime->pool().trim();
        gpu::GpuBufferHandle handle;
        const gpu::GpuStatus status = runtime->acquire(bytes, handle);
        ASSERT_TRUE(status.ok()) << status.message;
    }
    if (runtime) {
        const gpu::GpuBufferPoolStats pooled = runtime->pool().stats();
        EXPECT_EQ(0u, pooled.liveBytes);
        EXPECT_GE(pooled.pooledBytes, (std::uint64_t)bytes);
    }
#endif

    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 1., &owner), &result, &error)) << error;
    EXPECT_EQ(1u, HydraRender::getEngineCount());

    appPTR->freeGpuMemory();
    EXPECT_EQ(0u, HydraRender::getEngineCount());
#ifdef NATRON_HAVE_GPU
    if (runtime) {
        const gpu::GpuBufferPoolStats freed = runtime->pool().stats();
        EXPECT_EQ(0u, freed.liveBytes);
        EXPECT_EQ(0u, freed.pooledBytes);
    }
#endif

    // Rendering goes on: the next render builds an engine, and the next acquire allocates a buffer.
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    ASSERT_TRUE(HydraRender::render(referenceRequest(stage, 2., &owner), &result, &error)) << error;
    EXPECT_EQ(1u, HydraRender::getEngineCount());
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());
    const Coverage box = coverageOf("/World/Box", kWidth, kHeight, result.primId, result.depth, result.rgba);
    EXPECT_GT(box.count, 100);
#ifdef NATRON_HAVE_GPU
    if (runtime) {
        const std::uint64_t allocations = runtime->pool().allocationCount();
        gpu::GpuBufferHandle handle;
        const gpu::GpuStatus status = runtime->acquire(bytes, handle);
        EXPECT_TRUE(status.ok()) << status.message;
        EXPECT_EQ(allocations + 1, runtime->pool().allocationCount());
    }
#endif

    HydraRender::releaseAll();
    EXPECT_EQ(0u, HydraRender::getEngineCount());
}

#ifdef NATRON_HAVE_GPU
// Free GPU Memory has a Natron Utility engine, which renders on a thread of its own, give back its
// tracer and its film, and empties the pool of them once it did; the engine itself stays.
TEST_F(USDRenderNodeTest, FreeGpuMemoryReleasesNatronUtilityGpuMemory)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request = referenceRequest(stage, 1., &owner);
    request.renderer = kRenderDelegateUtilityId;
    request.settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceGpu));
    HydraRender::Result result;
    std::string error;

    HydraRender::releaseAll();
    gpu.runtime()->pool().trim();
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    ASSERT_EQ(0u, result.device.rfind("GPU", 0)) << result.device;
    const std::size_t engines = HydraRender::getCpuEngineCount();
    EXPECT_GT(gpu.runtime()->pool().stats().liveBytes, 0u);

    appPTR->freeGpuMemory();
    // Waits for the engine's thread to run what Free GPU Memory queued on it.
    EXPECT_EQ(engines, HydraRender::getCpuEngineCount());

    const gpu::GpuBufferPoolStats freed = gpu.runtime()->pool().stats();

    EXPECT_EQ(0u, freed.liveBytes);
    EXPECT_EQ(0u, freed.pooledBytes);

    const std::uint64_t builds = HydraRender::getEngineBuildCount();

    error.clear();
    request.time = PXR_NS::UsdTimeCode(2.);
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    EXPECT_EQ(0u, result.device.rfind("GPU", 0)) << result.device;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());

    const Coverage box = coverageOf("/World/Box", kWidth, kHeight, result.primId, result.depth, result.rgba);

    EXPECT_GT(box.count, 100);
    HydraRender::release(&owner);
    // Waits for the engine, which holds the context's runtime, to go before the context does.
    EXPECT_EQ(engines - 1, HydraRender::getCpuEngineCount());
}

namespace {
typedef HydraRender::ProgressiveRender ProgressiveRender;

const std::chrono::seconds kProgressiveTimeout(60);
// The first frame on a device compiles every Natron Utility kernel at the worker's low priority, which beside other
// suites on llvmpipe has taken past 120 s: a render that keeps finishing kernels or samples is waited for, one that
// holds still for kProgressiveStall, which covers the largest kernel's compile, is not.
const std::chrono::seconds kProgressiveStall(240);
const std::chrono::seconds kProgressiveConvergeLimit(480);

// A progressive render of stage's root layer synced into a SceneStage, as the 3D viewer drives one. Its
// worker outlives the render, holding the GPU runtime, so the destructor waits for it to end before the
// test's GPU context goes.
class StageProgressiveRender {
public:
    explicit StageProgressiveRender(const PXR_NS::UsdStageRefPtr& stage)
    {
        EXPECT_TRUE(_stage.isValid());
        _stage.sync(SceneOps::appendLayer(ScenePayload(), stage->GetRootLayer(), 1));

        SceneStage* sceneStage = &_stage;

        _render.reset(new ProgressiveRender(&_stageLock, [sceneStage](SceneStageSnapshot* into) {
            *into = sceneStage->getSnapshot();

            return true; }, std::function<void()>()));
    }

    ~StageProgressiveRender()
    {
        _render.reset();
        EXPECT_TRUE(ProgressiveRender::waitForDetachedWorkers(int(std::chrono::milliseconds(kProgressiveTimeout).count())));
    }

    ProgressiveRender& render()
    {
        return *_render;
    }

private:
    SceneStage _stage;
    std::mutex _stageLock;
    std::unique_ptr<ProgressiveRender> _render;
};

// Renders the reference scene through the 3D viewer's progressive engine with Natron Utility forced onto the GPU,
// its colour left on the device as the viewer asks for it.
void
startUtilityOnGpu(ProgressiveRender& render,
                  const PXR_NS::UsdStageRefPtr& stage,
                  const void* owner)
{
    ProgressiveRender::View view;

    view.frustum = referenceRequest(stage, 1., owner).frustum;
    view.width = kWidth;
    view.height = kHeight;
    view.time = PXR_NS::UsdTimeCode(1.);
    RenderDelegates::list();
    render.setDeviceColor(true);
    render.setSettings({ { kUtilitySettingDevice, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceGpu)) } });
    render.setRenderer(kRenderDelegateUtilityId);
    render.setThreads([]() { return 0; });
    render.setView(view);
}

// The converged frame of a restart at least as late as minRestart, null with *error set when the render fails, holds
// still for kProgressiveStall, with no kernel of runtime's built and no sample or frame of its own, or does not
// converge within kProgressiveConvergeLimit.
std::shared_ptr<const ProgressiveRender::Frame>
convergedFrame(const ProgressiveRender& render,
               const gpu::GpuRuntime& runtime,
               std::uint64_t minRestart,
               std::string* error)
{
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    const Clock::time_point end = start + kProgressiveConvergeLimit;
    Clock::time_point moved = start;
    std::size_t kernels = runtime.pipelines().stats().kernelBuilds;
    int samples = -1;
    std::uint64_t frames = 0;
    std::uint64_t restarts = 0;

    for (Clock::time_point now = start; now < end; now = Clock::now()) {
        const ProgressiveRender::Status status = render.getStatus();
        const std::shared_ptr<const ProgressiveRender::Frame> frame = render.getFrame();
        const std::size_t built = runtime.pipelines().stats().kernelBuilds;

        if (!status.error.empty()) {
            *error = status.error;

            return std::shared_ptr<const ProgressiveRender::Frame>();
        }
        if (status.converged && frame && frame->converged && (frame->restart == status.restarts) && (status.restarts >= minRestart)) {
            return frame;
        }
        if ((built != kernels) || (status.samples != samples) || (status.frames != frames) || (status.restarts != restarts)) {
            kernels = built;
            samples = status.samples;
            frames = status.frames;
            restarts = status.restarts;
            moved = now;
        } else if (now - moved >= kProgressiveStall) {
            *error = "the render held still for " + std::to_string(kProgressiveStall.count()) + " s, " + std::to_string(kernels) + " kernels built, at " + std::to_string(samples) + " samples, frame " + std::to_string(frames) + " of restart " + std::to_string(restarts);

            return std::shared_ptr<const ProgressiveRender::Frame>();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    *error = "the render did not converge in " + std::to_string(kProgressiveConvergeLimit.count()) + " s";

    return std::shared_ptr<const ProgressiveRender::Frame>();
}
} // anon namespace

// The 3D viewer's Natron Utility engine renders nothing more once converged, so Free GPU Memory has its own
// worker give its GPU memory back; the frame shown is published again from host memory.
TEST_F(USDRenderNodeTest, FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    StageProgressiveRender progressive(stage);
    ProgressiveRender& render = progressive.render();
    std::string error;

    HydraRender::releaseAll();
    gpu.runtime()->pool().trim();
    startUtilityOnGpu(render, stage, &owner);

    const std::shared_ptr<const ProgressiveRender::Frame> first = convergedFrame(render, *gpu.runtime(), 1, &error);

    ASSERT_TRUE(bool(first)) << error;
    ASSERT_TRUE(bool(first->deviceColor)) << "the frame is not on the GPU";

    std::vector<PXR_NS::GfHalf> before;

    ASSERT_TRUE(render.hostColor(*first, &before, &error)) << error;
    EXPECT_GT(gpu.runtime()->pool().stats().liveBytes, 0u);

    appPTR->freeGpuMemory();

    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + kProgressiveTimeout;
    gpu::GpuBufferPoolStats freed = gpu.runtime()->pool().stats();
    std::shared_ptr<const ProgressiveRender::Frame> hosted = render.getFrame();

    while (((freed.liveBytes != 0) || (freed.pooledBytes != 0) || !hosted || hosted->deviceColor) && (std::chrono::steady_clock::now() < end)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        freed = gpu.runtime()->pool().stats();
        hosted = render.getFrame();
    }
    EXPECT_EQ(0u, freed.liveBytes) << "the frame held here keeps no film";
    EXPECT_EQ(0u, freed.pooledBytes);
    ASSERT_TRUE(bool(hosted));
    EXPECT_FALSE(bool(hosted->deviceColor));
    EXPECT_EQ(first->restart, hosted->restart);
    EXPECT_TRUE(hosted->rgba == before) << "the frame published again is not the one shown";

    render.invalidate();

    const std::shared_ptr<const ProgressiveRender::Frame> again = convergedFrame(render, *gpu.runtime(), first->restart + 1, &error);

    ASSERT_TRUE(bool(again)) << error;
    EXPECT_TRUE(bool(again->deviceColor)) << "the render after Free GPU Memory is not on the GPU";
}

// A converged progressive Natron Utility render issues no further frame that would notice a lost device, so the
// loss releaser has its worker drop the runtime it holds, and the runtime recovers.
TEST_F(USDRenderNodeTest, AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kFixture);
    ASSERT_TRUE(stage);
    const int owner = 0;
    StageProgressiveRender progressive(stage);
    ProgressiveRender& render = progressive.render();
    std::string error;

    HydraRender::releaseAll();
    startUtilityOnGpu(render, stage, &owner);

    const std::shared_ptr<const ProgressiveRender::Frame> first = convergedFrame(render, *gpu.runtime(), 1, &error);

    ASSERT_TRUE(bool(first)) << error;
    ASSERT_TRUE(bool(first->deviceColor)) << "the frame is not on the GPU";

    GpuContext* context = appPTR->getGpuContext();
    gpu::GpuRuntime* runtime = gpu.runtime();
    const std::uint64_t generation = context->generation();

    runtime->device().injectFault(gpu::GpuFaultPlan::Kind::DeviceLost, 1);

    gpu::GpuBufferHandle handle;

    EXPECT_EQ(VK_ERROR_DEVICE_LOST, runtime->acquire(1 << 20, handle).result);
    ASSERT_TRUE(runtime->isLost());

    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + kProgressiveTimeout;
    bool recovered = context->recoverIfLost();

    while (!recovered && (std::chrono::steady_clock::now() < end)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        recovered = context->recoverIfLost();
    }
    ASSERT_TRUE(recovered) << "the progressive render kept the lost runtime";
    EXPECT_NE(generation, context->generation());

    render.invalidate();

    const std::shared_ptr<const ProgressiveRender::Frame> again = convergedFrame(render, *gpu.runtime(), first->restart + 1, &error);

    ASSERT_TRUE(bool(again)) << error;
    EXPECT_TRUE(bool(again->deviceColor)) << "the render after the recovery is not on the GPU";
}
#endif
