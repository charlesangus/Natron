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

#pragma once

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <pxr/base/plug/registry.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/NoMaterialFallback.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"

namespace LightLevelsTestUtils {
NATRON_NAMESPACE_USING

const int kSize = 32;
const double kAlbedo = 0.8;
// The levels of the three renderers may differ by this fraction of the expected level, and the
// sampling noise of the path tracers by much less.
const double kTolerance = 0.05;

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
inline void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// False when Storm cannot render here: no 4.5 context could be made, which fails the test only
// under NATRON_TEST_REQUIRE_GL=1.
inline bool
stormOrSkip()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return true;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";
    } else {
        std::printf("[  SKIPPED ] Storm: %s\n", error.c_str());
    }

    return false;
}

// The bundled gtest has no GTEST_SKIP, so the caller leaves MoonRay out on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
inline bool
moonRayOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
        return true;
    }
    const char* reason = "OpenUSD has no hd_moonray plug-in registered; this build image predates the "
                         "MoonRay render delegate (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

// A constant latlong of value, white by default, for the textured dome cases.
class ConstantEnvironment {
public:
    explicit ConstantEnvironment(float value = 1.f)
    {
        static int counter = 0;
        _dir = std::filesystem::temp_directory_path() / ("light_levels_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _path = (_dir / "constant.exr").string();

        const int width = 64;
        const int height = 32;
        const std::vector<float> pixels(width * height * 3, value);
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(_path);
        if (!out) {
            ADD_FAILURE() << OIIO::geterror();

            return;
        }
        const OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::FLOAT);
        EXPECT_TRUE(out->open(_path, spec)) << out->geterror();
        EXPECT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
        EXPECT_TRUE(out->close()) << out->geterror();
    }

    ~ConstantEnvironment()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    const std::string& path() const
    {
        return _path;
    }

private:
    std::filesystem::path _dir;
    std::string _path;
};

enum CardMaterial {
    // The grey diffuse surface below.
    eCardMaterialGrey,
    // No material and no binding, so the renderer's fallback for unbound geometry shades the card.
    eCardMaterialNone,
    // A UsdPreviewSurface with only its diffuseColor authored, at the grey unbound geometry falls
    // back to without displayColor.
    eCardMaterialPreviewSurface,
};

enum CardShape {
    eCardShapeMesh,
    // An implicit Plane of the same extent, which some delegates turn into a mesh themselves.
    eCardShapePlane,
};

// A card at z = 0 facing +Z, far wider than the frame of a camera at z = 10 looking down -Z, lit
// by light alone; a stage of metersPerUnit other than 1 scales the card, the clipping range and the
// camera distance by 1 / metersPerUnit, so the same metres are in view. With eCardMaterialGrey the
// surface has no specular (an IOR of 1 for Cycles, which takes no specular colour), so each pixel is
// albedo / pi times the irradiance there. A non-empty displayColor, a color3f such as
// "(0.5, 0.25, 0.1)", is authored on the card as a constant primvar. With eCardShapePlane the
// card is an implicit Plane rather than a mesh.
inline std::string
litCard(const std::string& light,
        double metersPerUnit,
        CardMaterial material = eCardMaterialGrey,
        const std::string& displayColor = std::string(),
        CardShape shape = eCardShapeMesh)
{
    const double s = 1. / metersPerUnit;
    const std::string clip = std::to_string(0.1 * s) + ", " + std::to_string(1000. * s);
    const std::string eye = std::to_string(10. * s);
    const std::string half = std::to_string(50. * s);
    const std::string corner[4] = { "(-" + half + ", -" + half + ", 0)", "(" + half + ", -" + half + ", 0)", "(" + half + ", " + half + ", 0)", "(-" + half + ", " + half + ", 0)" };
    const std::string color = displayColor.empty() ? std::string() : "        color3f[] primvars:displayColor = [" + displayColor + "] (interpolation = \"constant\")\n";
    const std::string binding = (material == eCardMaterialNone) ? std::string() : "        rel material:binding = </World/Look>\n";
    const std::string grey = std::to_string(NoMaterialFallback::kDiffuseGrey);
    const std::string extent = std::to_string(100. * s);
    const std::string card = (shape == eCardShapePlane)
        ? "    def Plane \"Card\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        uniform token axis = \"Z\"\n"
          "        double width = "
            + extent + "\n" + "        double length = " + extent + "\n"
        : "    def Mesh \"Card\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        uniform token subdivisionScheme = \"none\"\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = ["
            + corner[0] + ", " + corner[1] + ", " + corner[2] + ", " + corner[3] + "]\n"
            + "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = \"vertex\")\n";
    std::string look;
    if (material == eCardMaterialGrey) {
        look = "    def Material \"Look\" {\n"
               "        token outputs:surface.connect = </World/Look/Surface.outputs:surface>\n"
               "        def Shader \"Surface\" {\n"
               "            uniform token info:id = \"UsdPreviewSurface\"\n"
               "            color3f inputs:diffuseColor = (0.8, 0.8, 0.8)\n"
               "            int inputs:useSpecularWorkflow = 1\n"
               "            color3f inputs:specularColor = (0, 0, 0)\n"
               "            float inputs:roughness = 1\n"
               "            float inputs:ior = 1\n"
               "            token outputs:surface\n"
               "        }\n"
               "    }\n";
    } else if (material == eCardMaterialPreviewSurface) {
        look = "    def Material \"Look\" {\n"
               "        token outputs:surface.connect = </World/Look/Surface.outputs:surface>\n"
               "        def Shader \"Surface\" {\n"
               "            uniform token info:id = \"UsdPreviewSurface\"\n"
               "            color3f inputs:diffuseColor = ("
            + grey + ", " + grey + ", " + grey + ")\n"
            + "            token outputs:surface\n"
              "        }\n"
              "    }\n";
    }

    return "#usda 1.0\n"
           "(\n"
           "    metersPerUnit = "
        + std::to_string(metersPerUnit) + "\n"
        + "    upAxis = \"Y\"\n"
          ")\n"
          "def Xform \"World\" {\n"
          "    def Camera \"Cam\" {\n"
          "        float focalLength = 50\n"
          "        float horizontalAperture = 20.955\n"
          "        float verticalAperture = 20.955\n"
          "        float2 clippingRange = ("
        + clip + ")\n"
        + "        double3 xformOp:translate = (0, 0, " + eye + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n"
        + card + color + binding + "    }\n" + look + light + "}\n";
}

// The mean of the red, green and blue of every pixel of the card in layer, rendered by renderer
// with settings under owner, and when channelMeans is not null the mean of each of the three. The
// engine is kept for owner's next render; when freshEngine is not null it says whether this render
// made it. False after a gtest failure.
inline bool
layerLevel(const std::string& renderer,
           const PXR_NS::SdfLayerRefPtr& layer,
           const std::map<std::string, PXR_NS::VtValue>& settings,
           const void* owner,
           double* mean,
           double* channelMeans = nullptr,
           bool* freshEngine = nullptr)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the lit card did not open";

        return false;
    }

    HydraRender::Request request;
    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = kSize;
    request.height = kSize;
    request.renderer = renderer;
    request.settings = settings;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    if (!HydraRender::render(request, &result, &error)) {
        ADD_FAILURE() << renderer << ": " << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kSize * kSize * 4)) {
        ADD_FAILURE() << renderer << " gave " << result.rgba.size() << " values for " << kSize << " x " << kSize << " pixels";

        return false;
    }
    double sums[3] = { 0., 0., 0. };
    for (std::size_t i = 0; i < result.rgba.size(); i += 4) {
        for (int c = 0; c < 3; ++c) {
            sums[c] += double(result.rgba[i + c]);
        }
    }
    *mean = (sums[0] + sums[1] + sums[2]) / (3. * kSize * kSize);
    if (channelMeans) {
        for (int c = 0; c < 3; ++c) {
            channelMeans[c] = sums[c] / (double(kSize) * kSize);
        }
    }
    if (freshEngine) {
        *freshEngine = result.trace.freshEngine;
    }

    return true;
}

// layerLevel() of litCard()'s card lit by light, with material, displayColor and shape, on an
// engine released afterwards.
inline bool
meanLevel(const std::string& renderer,
          const std::string& light,
          double metersPerUnit,
          const std::map<std::string, PXR_NS::VtValue>& settings,
          double* mean,
          CardMaterial material = eCardMaterialGrey,
          const std::string& displayColor = std::string(),
          double* channelMeans = nullptr,
          CardShape shape = eCardShapeMesh)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(litCard(light, metersPerUnit, material, displayColor, shape))) {
        ADD_FAILURE() << "the lit card did not parse";

        return false;
    }

    static const int owner = 0;
    const bool rendered = layerLevel(renderer, layer, settings, &owner, mean, channelMeans);
    HydraRender::release(&owner);

    return rendered;
}

inline std::map<std::string, PXR_NS::VtValue>
cyclesSettings(bool matchLightLevels)
{
    std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(64);
    settings["natron:matchLightLevels"] = PXR_NS::VtValue(matchLightLevels);

    return settings;
}

inline std::map<std::string, PXR_NS::VtValue>
moonRaySettings()
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(8);

    return settings;
}

struct LightCase {
    const char* name;
    std::string light;
    // albedo / pi times the irradiance UsdLux gives the card at the centre of the frame.
    double expected;
    // How much brighter Cycles renders the light with Light Unit Parity off.
    double unmatchedRatio;
    bool moonRay;
    // A light whose intensity is normalized by its area; only the delegate-level tests use these.
    bool normalizedArea;
    double metersPerUnit;
    // The light's surface area in stage units, for the normalized area lights.
    double area = 0.;
};

// Each light gives the card an irradiance of 1 at the centre of the frame (pi times its intensity
// for a dome, whose radiance is that intensity from the whole hemisphere), so the expected level is
// the albedo over pi (the albedo times the intensity for a dome). A stage of metersPerUnit other
// than 1 scales the light's size and distance, like the card's, by 1 / metersPerUnit.
inline std::vector<LightCase>
lightCases(const std::string& environment, double metersPerUnit = 1.)
{
    const double s = 1. / metersPerUnit;

    auto dome = [&environment](const char* intensity) {
        return "    def DomeLight \"Dome\" {\n"
               "        asset inputs:texture:file = @"
            + environment + "@\n"
            + "        token inputs:texture:format = \"latlong\"\n"
              "        float inputs:intensity = "
            + intensity + "\n"
            + "    }\n";
    };

    auto untexturedDome = [](const char* intensity) {
        return "    def DomeLight \"Dome\" {\n"
               "        float inputs:intensity = "
            + std::string(intensity) + "\n"
            + "    }\n";
    };

    auto shaped = [s](const char* type, const char* name, const std::string& shape, double intensity, bool normalize) {
        return "    def " + std::string(type) + " \"" + name + "\" {\n" + shape + "        float inputs:intensity = " + std::to_string(intensity) + "\n"
            + "        bool inputs:normalize = " + (normalize ? "1" : "0") + "\n"
            + "        double3 xformOp:translate = (0, 0, " + std::to_string(40. * s) + ")\n"
            + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
              "    }\n";
    };

    auto sphereShape = [s](double radius) {
        return "        float inputs:radius = " + std::to_string(radius * s) + "\n";
    };

    // Far enough that the irradiance across the frame stays within 1% of the centre's: radiance
    // I over a sphere of radius r at distance d gives I pi r^2 / d^2.
    auto sphereIntensity = [](double radius) {
        return 40. * 40. / (M_PI * radius * radius);
    };
    auto sphereArea = [s](double radius) {
        return 4. * M_PI * radius * s * radius * s;
    };

    // A square of half side b at distance d gives a point under its centre 4 I t atan(t), with
    // t = (b / d) / sqrt(1 + (b / d)^2).
    const double rectSlope = (2. / 40.) / std::sqrt(1. + (2. / 40.) * (2. / 40.));
    const double rectIntensity = 1. / (4. * rectSlope * std::atan(rectSlope));
    const std::string rectShape = "        float inputs:width = " + std::to_string(4. * s) + "\n"
        + "        float inputs:height = " + std::to_string(4. * s) + "\n";
    const double rectArea = 4. * s * 4. * s;

    // A disk of radius r at distance d gives a point under its centre I pi r^2 / (r^2 + d^2).
    const double diskIntensity = (2. * 2. + 40. * 40.) / (M_PI * 2. * 2.);
    const std::string diskShape = sphereShape(2.);
    const double diskArea = M_PI * 2. * s * 2. * s;

    // A normalized light divides its radiance by its world-space surface area (UsdLux's sizeFactor,
    // in stage units), so scaling the intensity by that gives the radiance of the unnormalized
    // light above.
    const std::string sphere = shaped("SphereLight", "Bulb", sphereShape(2.), sphereIntensity(2.), false);
    const std::string rect = shaped("RectLight", "Panel", rectShape, rectIntensity, false);
    const std::string disk = shaped("DiskLight", "Disk", diskShape, diskIntensity, false);
    const std::string normalizedSphere = shaped("SphereLight", "Bulb", sphereShape(2.), sphereIntensity(2.) * sphereArea(2.), true);
    const std::string normalizedBigSphere = shaped("SphereLight", "Bulb", sphereShape(4.), sphereIntensity(4.) * sphereArea(4.), true);
    const std::string normalizedRect = shaped("RectLight", "Panel", rectShape, rectIntensity * rectArea, true);
    const std::string normalizedDisk = shaped("DiskLight", "Disk", diskShape, diskIntensity * diskArea, true);

    // Normalized, the intensity of a distant light is the irradiance it gives.
    const std::string normalizedDistant = "    def DistantLight \"Sun\" {\n"
                                          "        float inputs:angle = 0.53\n"
                                          "        float inputs:intensity = 1\n"
                                          "        bool inputs:normalize = 1\n"
                                          "    }\n";

    // Not normalized, it is radiance over the cone of the angle: 2 pi (1 - cos(angle / 2)).
    const double distantIntensity = 1. / (2. * M_PI * (1. - std::cos(5. * M_PI / 180.)));
    const std::string distant = "    def DistantLight \"Sun\" {\n"
                                "        float inputs:angle = 10\n"
                                "        float inputs:intensity = "
        + std::to_string(distantIntensity) + "\n"
        + "        bool inputs:normalize = 0\n"
          "    }\n";

    std::vector<LightCase> cases;
    cases.push_back({ "dome", dome("1"), kAlbedo, M_PI, true, false, metersPerUnit });
    // Cycles shades a background light's direct light by the light's strength on top of its
    // shader's, so a dome strength other than 1 that reached both would be squared in it.
    cases.push_back({ "dome of intensity 2", dome("2"), 2. * kAlbedo, M_PI, true, false, metersPerUnit });
    cases.push_back({ "untextured dome", untexturedDome("1"), kAlbedo, M_PI, true, false, metersPerUnit });
    cases.push_back({ "untextured dome of intensity 2", untexturedDome("2"), 2. * kAlbedo, M_PI, true, false, metersPerUnit });
    cases.push_back({ "sphere", sphere, kAlbedo / M_PI, 1., true, false, metersPerUnit });
    cases.push_back({ "rect", rect, kAlbedo / M_PI, 1., true, false, metersPerUnit });
    cases.push_back({ "disk", disk, kAlbedo / M_PI, 1., true, false, metersPerUnit });
    cases.push_back({ "normalized sphere", normalizedSphere, kAlbedo / M_PI, 1., true, true, metersPerUnit, sphereArea(2.) });
    cases.push_back({ "normalized sphere of radius 4", normalizedBigSphere, kAlbedo / M_PI, 1., true, true, metersPerUnit, sphereArea(4.) });
    cases.push_back({ "normalized rect", normalizedRect, kAlbedo / M_PI, 1., true, true, metersPerUnit, rectArea });
    cases.push_back({ "normalized disk", normalizedDisk, kAlbedo / M_PI, 1., true, true, metersPerUnit, diskArea });
    cases.push_back({ "normalized distant", normalizedDistant, kAlbedo / M_PI, 4., true, false, metersPerUnit });
    cases.push_back({ "distant", distant, kAlbedo / M_PI, 4., true, false, metersPerUnit });

    return cases;
}
} // namespace LightLevelsTestUtils
