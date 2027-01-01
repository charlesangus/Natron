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

#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include "Global/Macros.h"

#include <cmath>
#include <cstddef>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const int kRenderSize = 64;
const char* const kCameraPath = "/Cam";

enum Variant {
    eUnchanged,
    eMeshBox,
    eAuthoredOptics,
    eFreeCamera,
    ePlusDome,
    eRayMode,
    eNormalized
};

std::string
cubePrim()
{
    return "def Cube \"Cube\" {\n"
           "    double size = 2\n"
           "    color3f[] primvars:displayColor = [(0.8, 0.8, 0.8)]\n"
           "}\n";
}

std::string
meshBoxPrim()
{
    return "def Mesh \"Cube\" {\n"
           "    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
           "    int[] faceVertexIndices = [0, 1, 2, 3, 4, 7, 6, 5, 0, 4, 5, 1, 1, 5, 6, 2, 2, 6, 7, 3, 3, 7, 4, 0]\n"
           "    point3f[] points = [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1), (-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1)]\n"
           "    color3f[] primvars:displayColor = [(0.8, 0.8, 0.8)]\n"
           "}\n";
}

// UsdLux gives an un-normalized distant light's intensity as radiance over its cone, so the light a
// surface gets scales with pi * sin^2(angle / 2): about 6.7e-5 at the default 0.53 degrees, which
// leaves this scene near black. With inputs:normalize on, intensity is illuminance, whatever the angle.
std::string
distantLightPrim(bool normalized)
{
    return "def DistantLight \"Sun\" {\n"
        + std::string(normalized ? "    bool inputs:normalize = 1\n" : "")
        + "    float inputs:intensity = 3\n"
          "}\n";
}

std::string
domeLightPrim()
{
    return "def DomeLight \"Dome\" {\n"
           "    float inputs:intensity = 0.1\n"
           "}\n";
}

std::string
cameraPrim(bool authoredOptics)
{
    std::string optics;

    if (authoredOptics) {
        optics = "    float focalLength = 50\n"
                 "    float horizontalAperture = 20.955\n"
                 "    float verticalAperture = 15.2908\n"
                 "    float2 clippingRange = (0.1, 1000)\n";
    }

    return "def Camera \"Cam\" {\n"
        + optics
        + "    double3 xformOp:translate = (0, 0, 10)\n"
          "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "}\n";
}

std::string
usdaFor(Variant variant,
        bool normalized)
{
    return std::string("#usda 1.0\n")
        + (variant == eMeshBox ? meshBoxPrim() : cubePrim())
        + distantLightPrim(normalized)
        + (variant == ePlusDome ? domeLightPrim() : std::string())
        + cameraPrim(variant == eAuthoredOptics);
}

float
luminance(float r,
          float g,
          float b)
{
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

struct Shot {
    float centreLuminance = 0.f;
    std::size_t coveredPixels = 0;
    std::string report;
};

class NatronUtilityBlackFrame : public ::testing::TestWithParam<Variant> {
protected:
    void renderCentre(const char* device,
                      bool normalized,
                      Shot* shot)
    {
        RenderDelegates::list();

        SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

        ASSERT_TRUE(layer->ImportFromString(usdaFor(GetParam(), normalized)));

        UsdStageRefPtr stage = UsdStage::Open(layer);

        ASSERT_TRUE(bool(stage));

        HydraRender::Request request;
        HydraRender::Result result;
        std::string error;

        request.owner = this;
        request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
        request.time = UsdTimeCode(1.);
        request.width = kRenderSize;
        request.height = kRenderSize;
        request.renderer = kRenderDelegateUtilityId;
        request.settings[kUtilitySettingDevice] = VtValue(TfToken(device));
        if (GetParam() == eRayMode) {
            request.settings[kUtilitySettingRenderMode] = VtValue(TfToken(kUtilityRenderModeRay));
        }
        if (GetParam() != eFreeCamera) {
            request.camera = SdfPath(kCameraPath);
        }
        ASSERT_TRUE(HydraRender::cameraFrustum(stage, SdfPath(kCameraPath), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) << error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
        HydraRender::releaseAll();

        const std::size_t pixels = std::size_t(kRenderSize) * kRenderSize;

        ASSERT_EQ(pixels * 4, result.rgba.size());

        const std::size_t centre = std::size_t(kRenderSize / 2) * kRenderSize + kRenderSize / 2;
        const float r = result.rgba[centre * 4];
        const float g = result.rgba[centre * 4 + 1];
        const float b = result.rgba[centre * 4 + 2];
        const float a = result.rgba[centre * 4 + 3];
        std::size_t litPixels = 0;
        std::size_t coveredPixels = 0;

        for (std::size_t i = 0; i < pixels; ++i) {
            if (luminance(result.rgba[i * 4], result.rgba[i * 4 + 1], result.rgba[i * 4 + 2]) > 0.05f) {
                ++litPixels;
            }
            if (result.primId.size() == pixels && result.primId[i] != 0.f) {
                ++coveredPixels;
            }
        }

        std::ostringstream report;

        report << "centre rgba = (" << r << ", " << g << ", " << b << ", " << a << ")";
        if (result.depth.size() == pixels) {
            report << ", centre depth = " << result.depth[centre];
        }
        if (result.primId.size() == pixels) {
            report << ", centre primId = " << result.primId[centre];
        }
        report << "; " << coveredPixels << " of " << pixels << " pixels hit a prim, " << litPixels << " are lit; primPaths hit =";
        if (result.primPaths.empty()) {
            report << " (none)";
        }
        for (const auto& entry : result.primPaths) {
            report << " " << entry.second;
        }
        report << "; device = " << result.device << "; warning = [" << result.warning << "]; errors = [" << result.errors << "]";

        shot->centreLuminance = luminance(r, g, b);
        shot->coveredPixels = coveredPixels;
        shot->report = report.str();
    }

    void renderAndCheck(const char* device)
    {
        Shot shot;

        renderCentre(device, GetParam() == eNormalized, &shot);
        if (HasFatalFailure()) {
            return;
        }
        if (GetParam() == ePlusDome) {
            EXPECT_GT(shot.centreLuminance, 0.05f) << shot.report;
            return;
        }

        // The face looks straight at the light, so its diffuse term alone is 3 lux * 0.8 / pi; the
        // upper bound leaves room for the fallback surface's specular lobe.
        const double lambert = 3. * 0.8 / M_PI;

        if (GetParam() == eNormalized) {
            EXPECT_GT(shot.centreLuminance, 0.9 * lambert) << shot.report;
            EXPECT_LT(shot.centreLuminance, 1.3 * lambert) << shot.report;
            return;
        }
        EXPECT_GT(shot.coveredPixels, std::size_t(0)) << shot.report;
        EXPECT_NE(std::string::npos, shot.report.find("/Cube")) << shot.report;

        Shot normalizedShot;

        renderCentre(device, true, &normalizedShot);
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_GT(normalizedShot.centreLuminance, 0.f) << normalizedShot.report;

        // Both terms scale with the light, so the ratio is the cone factor alone.
        const double sinHalfAngle = std::sin(0.53 * M_PI / 360.);
        const double coneFactor = M_PI * sinHalfAngle * sinHalfAngle;

        EXPECT_GT(shot.centreLuminance, 0.9 * lambert * coneFactor) << shot.report;
        EXPECT_LT(shot.centreLuminance, 1.3 * lambert * coneFactor) << shot.report;
        EXPECT_NEAR(coneFactor, shot.centreLuminance / normalizedShot.centreLuminance, 0.02 * coneFactor)
            << shot.report << "; normalized: " << normalizedShot.report;
    }
};
} // anon namespace

TEST_P(NatronUtilityBlackFrame, CentreMatchesUsdLuxOnCpu)
{
    renderAndCheck(kUtilityDeviceCpu);
}

#ifdef NATRON_HAVE_GPU
TEST_P(NatronUtilityBlackFrame, CentreMatchesUsdLuxOnGpu)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }
    renderAndCheck(kUtilityDeviceGpu);
}
#endif

INSTANTIATE_TEST_CASE_P(Unchanged, NatronUtilityBlackFrame, ::testing::Values(eUnchanged));
INSTANTIATE_TEST_CASE_P(MeshBox, NatronUtilityBlackFrame, ::testing::Values(eMeshBox));
INSTANTIATE_TEST_CASE_P(AuthoredOptics, NatronUtilityBlackFrame, ::testing::Values(eAuthoredOptics));
INSTANTIATE_TEST_CASE_P(FreeCamera, NatronUtilityBlackFrame, ::testing::Values(eFreeCamera));
INSTANTIATE_TEST_CASE_P(PlusDome, NatronUtilityBlackFrame, ::testing::Values(ePlusDome));
INSTANTIATE_TEST_CASE_P(RayMode, NatronUtilityBlackFrame, ::testing::Values(eRayMode));
INSTANTIATE_TEST_CASE_P(Normalized, NatronUtilityBlackFrame, ::testing::Values(eNormalized));
