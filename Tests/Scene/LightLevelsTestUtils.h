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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include <pxr/usd/usdLux/blackbody.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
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

// A constant white latlong for the dome, as Storm lights nothing with a dome that has no texture.
class WhiteEnvironment {
public:
    WhiteEnvironment()
    {
        static int counter = 0;
        _dir = std::filesystem::temp_directory_path() / ("cycles_light_levels_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _path = (_dir / "white.exr").string();

        const int width = 64;
        const int height = 32;
        const std::vector<float> pixels(width * height * 3, 1.f);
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

    ~WhiteEnvironment()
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

// What a lit card holds besides the card and the light. The defaults are the plain card of litCard().
struct CardOptions {
    double cameraHeight = 10.;
    // A black square of this half side at occluderHeight, facing the card; none when 0. Above the
    // camera, the camera does not see it but the light's path to the card crosses it.
    double occluderHalfSize = 0.;
    double occluderHeight = 20.;
    double diffuseColor = 0.8;
    PXR_NS::GfVec3d specularColor = PXR_NS::GfVec3d(0.);
    double roughness = 1.;
    // Cycles takes its specular from the IOR alone, so a card meant to show specular needs one above 1.
    double ior = 1.;
    // Off, the card takes the metallic workflow, its specular from ior at the default metallic of 0.
    // A card meant to show specular on MoonRay needs it: MoonRay's UsdPreviewSurface adds no
    // specular lobe in the specular workflow.
    bool specularWorkflow = true;
};

inline std::string
usdNumber(double value)
{
    char text[32];

    std::snprintf(text, sizeof(text), "%.9g", value);

    return text;
}

// Half the width of card a camera of litCard() sees from height, in stage units.
inline double
cardHalfWidth(double cameraHeight)
{
    return cameraHeight * 20.955 / (2. * 50.);
}

// A grey diffuse card at z = 0 facing +Z, far wider than the frame of a camera at z = 10 looking
// down -Z, lit by light alone; a stage of metersPerUnit other than 1 scales the card, the clipping
// range and the camera distance by 1 / metersPerUnit, so the same metres are in view. The surface has no specular (an IOR of 1 for Cycles, which takes
// no specular colour), so each pixel is albedo / pi times the irradiance there.
inline std::string
litCard(const std::string& light,
        double metersPerUnit,
        const CardOptions& options)
{
    const double s = 1. / metersPerUnit;
    const std::string clip = std::to_string(0.1 * s) + ", " + std::to_string(1000. * s);
    const std::string eye = std::to_string(options.cameraHeight * s);
    const std::string half = std::to_string(50. * s);
    const std::string corner[4] = { "(-" + half + ", -" + half + ", 0)", "(" + half + ", -" + half + ", 0)", "(" + half + ", " + half + ", 0)", "(-" + half + ", " + half + ", 0)" };
    const PXR_NS::GfVec3d& specular = options.specularColor;

    std::string occluder;
    if (options.occluderHalfSize > 0.) {
        const std::string h = std::to_string(options.occluderHalfSize * s);
        const std::string z = std::to_string(options.occluderHeight * s);
        occluder = "    def Mesh \"Occluder\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                   "        uniform token subdivisionScheme = \"none\"\n"
                   "        uniform bool doubleSided = 1\n"
                   "        int[] faceVertexCounts = [4]\n"
                   "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                   "        point3f[] points = [(-"
            + h + ", -" + h + ", " + z + "), (-" + h + ", " + h + ", " + z + "), (" + h + ", " + h + ", " + z + "), (" + h + ", -" + h + ", " + z + ")]\n"
            + "        normal3f[] normals = [(0, 0, -1), (0, 0, -1), (0, 0, -1), (0, 0, -1)] (interpolation = \"vertex\")\n"
              "        rel material:binding = </World/Black>\n"
              "    }\n"
              "    def Material \"Black\" {\n"
              "        token outputs:surface.connect = </World/Black/Surface.outputs:surface>\n"
              "        def Shader \"Surface\" {\n"
              "            uniform token info:id = \"UsdPreviewSurface\"\n"
              "            color3f inputs:diffuseColor = (0, 0, 0)\n"
              "            int inputs:useSpecularWorkflow = 1\n"
              "            color3f inputs:specularColor = (0, 0, 0)\n"
              "            float inputs:ior = 1\n"
              "            token outputs:surface\n"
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
          "    def Mesh \"Card\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        uniform token subdivisionScheme = \"none\"\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = ["
        + corner[0] + ", " + corner[1] + ", " + corner[2] + ", " + corner[3] + "]\n"
        + "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = \"vertex\")\n"
          "        rel material:binding = </World/Grey>\n"
          "    }\n"
          "    def Material \"Grey\" {\n"
          "        token outputs:surface.connect = </World/Grey/Surface.outputs:surface>\n"
          "        def Shader \"Surface\" {\n"
          "            uniform token info:id = \"UsdPreviewSurface\"\n"
          "            color3f inputs:diffuseColor = ("
        + usdNumber(options.diffuseColor) + ", " + usdNumber(options.diffuseColor) + ", " + usdNumber(options.diffuseColor) + ")\n"
        + "            int inputs:useSpecularWorkflow = " + (options.specularWorkflow ? "1" : "0") + "\n"
        + "            color3f inputs:specularColor = ("
        + usdNumber(specular[0]) + ", " + usdNumber(specular[1]) + ", " + usdNumber(specular[2]) + ")\n"
        + "            float inputs:roughness = " + usdNumber(options.roughness) + "\n"
        + "            float inputs:ior = " + usdNumber(options.ior) + "\n"
        + "            token outputs:surface\n"
          "        }\n"
          "    }\n"
        + occluder + light + "}\n";
}

inline std::string
litCard(const std::string& light,
        double metersPerUnit)
{
    return litCard(light, metersPerUnit, CardOptions());
}

// Renders usda, a scene of litCard(), through its camera into *rgba, size by size pixels of four
// values each. False after a gtest failure.
inline bool
renderLitCard(const std::string& renderer,
              const std::string& usda,
              const std::map<std::string, PXR_NS::VtValue>& settings,
              std::vector<float>* rgba,
              int size = kSize)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(usda)) {
        ADD_FAILURE() << "the lit card did not parse";

        return false;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the lit card did not open";

        return false;
    }

    static const int owner = 0;
    HydraRender::Request request;
    request.owner = &owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = size;
    request.height = size;
    request.renderer = renderer;
    request.settings = settings;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << renderer << ": " << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(size * size * 4)) {
        ADD_FAILURE() << renderer << " gave " << result.rgba.size() << " values for " << size << " x " << size << " pixels";

        return false;
    }
    *rgba = result.rgba;

    return true;
}

// A rectangle of pixels, columns [x0, x1) and rows [y0, y1).
struct CardRegion {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
};

inline CardRegion
wholeFrame(int size = kSize)
{
    CardRegion region;
    region.x1 = size;
    region.y1 = size;

    return region;
}

// The mean red, green and blue of region of a size by size frame.
inline PXR_NS::GfVec3d
regionMean(const std::vector<float>& rgba,
           const CardRegion& region,
           int size = kSize)
{
    PXR_NS::GfVec3d sum(0.);
    int count = 0;
    for (int y = std::max(0, region.y0); y < std::min(size, region.y1); ++y) {
        for (int x = std::max(0, region.x0); x < std::min(size, region.x1); ++x) {
            const std::size_t pixel = (std::size_t(y) * size + x) * 4;
            sum += PXR_NS::GfVec3d(rgba[pixel], rgba[pixel + 1], rgba[pixel + 2]);
            ++count;
        }
    }

    return count > 0 ? sum / count : sum;
}

inline PXR_NS::GfVec3d
meanRgb(const std::vector<float>& rgba,
        int size = kSize)
{
    return regionMean(rgba, wholeFrame(size), size);
}

// The square of pixels reach around the one that sees the card point (x, y), from a camera at
// cameraHeight; rows go up the card's Y, as the frames the renderers return do.
inline CardRegion
cardRegionAt(double x,
             double y,
             double cameraHeight,
             int reach,
             int size = kSize)
{
    const double half = cardHalfWidth(cameraHeight);
    const int column = static_cast<int>(std::floor((x / half + 1.) * size / 2.));
    const int row = static_cast<int>(std::floor((y / half + 1.) * size / 2.));
    CardRegion region;
    region.x0 = std::max(0, column - reach);
    region.x1 = std::min(size, column + reach + 1);
    region.y0 = std::max(0, row - reach);
    region.y1 = std::min(size, row + reach + 1);

    return region;
}

// The mean of level over the card each pixel of region sees, from a camera at cameraHeight, taken
// at samples by samples points in each pixel so that it averages what a pixel covers.
inline PXR_NS::GfVec3d
regionAverage(const CardRegion& region,
              double cameraHeight,
              const std::function<PXR_NS::GfVec3d(double x, double y)>& level,
              int size = kSize,
              int samples = 4)
{
    const double half = cardHalfWidth(cameraHeight);
    PXR_NS::GfVec3d sum(0.);
    int count = 0;
    for (int row = region.y0; row < region.y1; ++row) {
        for (int column = region.x0; column < region.x1; ++column) {
            for (int j = 0; j < samples; ++j) {
                for (int i = 0; i < samples; ++i) {
                    const double x = (-1. + 2. * (column + (i + 0.5) / samples) / size) * half;
                    const double y = (-1. + 2. * (row + (j + 0.5) / samples) / size) * half;
                    sum += level(x, y);
                    ++count;
                }
            }
        }
    }

    return count > 0 ? sum / count : sum;
}

// The mean of the red, green and blue of every pixel of the card lit by light, rendered by
// renderer with settings. False after a gtest failure.
inline bool
meanLevel(const std::string& renderer,
          const std::string& light,
          double metersPerUnit,
          const std::map<std::string, PXR_NS::VtValue>& settings,
          double* mean)
{
    std::vector<float> rgba;
    if (!renderLitCard(renderer, litCard(light, metersPerUnit), settings, &rgba)) {
        return false;
    }
    double sum = 0.;
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        sum += double(rgba[i]) + double(rgba[i + 1]) + double(rgba[i + 2]);
    }
    *mean = sum / (3. * kSize * kSize);

    return true;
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

// A fresh directory under the temporary directory, removed with everything in it.
class ScratchDirectory {
public:
    explicit ScratchDirectory(const std::string& stem)
    {
        static int counter = 0;
        _dir = std::filesystem::temp_directory_path() / (stem + "_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
    }

    ~ScratchDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    ScratchDirectory(const ScratchDirectory&) = delete;
    ScratchDirectory& operator=(const ScratchDirectory&) = delete;

    std::string file(const std::string& name) const
    {
        return (_dir / name).string();
    }

private:
    std::filesystem::path _dir;
};

// The UsdLux cone of a ShapingAPI light toward a direction offAxis degrees from its -Z axis.
inline double
coneFactor(double offAxis,
           double coneAngle,
           double softness)
{
    if (offAxis > coneAngle) {
        return 0.;
    }
    const double start = (1. - std::min(1., std::max(0., softness))) * coneAngle;
    if (offAxis <= start) {
        return 1.;
    }
    const double t = (offAxis - start) / (coneAngle - start);

    return 1. - t * t * (3. - 2. * t);
}

// The UsdLux focus toward a direction offAxis degrees from the light's -Z axis, per channel.
inline PXR_NS::GfVec3d
focusFactor(double offAxis,
            double focus,
            const PXR_NS::GfVec3d& focusTint = PXR_NS::GfVec3d(0.))
{
    const double f = std::pow(std::abs(std::cos(offAxis * M_PI / 180.)), focus);

    return focusTint + f * (PXR_NS::GfVec3d(1.) - focusTint);
}

// The profile angle, in degrees, that UsdLux's shaping:ies:angleScale reads toward a direction
// offAxis degrees from the light's -Z axis.
inline double
iesProfileAngle(double offAxis,
                double angleScale)
{
    if (angleScale > 0.) {
        return offAxis / angleScale;
    }
    if (angleScale < 0.) {
        return (offAxis - 180.) / -angleScale + 180.;
    }

    return offAxis;
}

// A photometric type C profile with one horizontal angle: candela at vertical angles in degrees
// from straight down, rising from 0 to 180.
struct IesProfile {
    std::vector<double> angles;
    std::vector<double> candela;
};

// The candela of profile at angle degrees, linear between its angles and 0 past them.
inline double
iesCandela(const IesProfile& profile,
           double angle)
{
    const std::vector<double>& a = profile.angles;
    if (a.empty() || (angle < a.front()) || (angle > a.back())) {
        return 0.;
    }
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (angle <= a[i]) {
            const double t = (a[i] > a[i - 1]) ? (angle - a[i - 1]) / (a[i] - a[i - 1]) : 1.;

            return profile.candela[i - 1] + t * (profile.candela[i] - profile.candela[i - 1]);
        }
    }

    return profile.candela.back();
}

// The candela of profile averaged over the whole sphere, (1 / 4 pi) times its integral over solid
// angle, which shaping:ies:normalize divides by.
inline double
iesMeanCandela(const IesProfile& profile,
               int steps = 4096)
{
    double sum = 0.;
    for (int i = 0; i < steps; ++i) {
        const double theta = (i + 0.5) * M_PI / steps;
        sum += iesCandela(profile, theta * 180. / M_PI) * std::sin(theta);
    }

    return 0.5 * sum * M_PI / steps;
}

// profile as an LM-63 file in a directory of its own, removed with it.
class IesFile {
public:
    explicit IesFile(const IesProfile& profile)
        : _dir("light_features_ies")
        , _path(_dir.file("profile.ies"))
    {
        std::ofstream out(_path);
        out << "IESNA:LM-63-2002\n[TEST] generated\nTILT=NONE\n";
        out << "1 -1 1 " << profile.angles.size() << " 1 1 2 0 0 0\n1 1 0\n";
        for (std::size_t i = 0; i < profile.angles.size(); ++i) {
            out << (i ? " " : "") << usdNumber(profile.angles[i]);
        }
        out << "\n0\n";
        for (std::size_t i = 0; i < profile.candela.size(); ++i) {
            out << (i ? " " : "") << usdNumber(profile.candela[i]);
        }
        out << "\n";
        EXPECT_TRUE(bool(out)) << "could not write " << _path;
    }

    const std::string& path() const
    {
        return _path;
    }

private:
    ScratchDirectory _dir;
    std::string _path;
};

inline PXR_NS::GfVec3d
blackbodyRgb(double kelvin)
{
    return PXR_NS::GfVec3d(PXR_NS::UsdLuxBlackbodyTemperatureAsRgb(static_cast<float>(kelvin)));
}

// A point of a light's surface, the unit normal it emits along there, and the area per unit of
// the surface's parameters around it.
struct EmitterSample {
    PXR_NS::GfVec3d position;
    PXR_NS::GfVec3d normal;
    double jacobian = 0.;
};

// A light's emitting surface over the parameters [0, 1]^2.
typedef std::function<EmitterSample(double u, double v)> EmitterSurface;

// A UsdLux disk light at centre, emitting down -Z.
inline EmitterSurface
diskEmitter(const PXR_NS::GfVec3d& centre,
            double radius)
{
    return [centre, radius](double u, double v) {
        const double r = radius * std::sqrt(u);
        const double phi = 2. * M_PI * v;
        EmitterSample sample;
        sample.position = centre + PXR_NS::GfVec3d(r * std::cos(phi), r * std::sin(phi), 0.);
        sample.normal = PXR_NS::GfVec3d(0., 0., -1.);
        sample.jacobian = M_PI * radius * radius;

        return sample;
    };
}

// A UsdLux rect light at centre, width along X and height along Y, emitting down -Z.
inline EmitterSurface
rectEmitter(const PXR_NS::GfVec3d& centre,
            double width,
            double height)
{
    return [centre, width, height](double u, double v) {
        EmitterSample sample;
        sample.position = centre + PXR_NS::GfVec3d((u - 0.5) * width, (v - 0.5) * height, 0.);
        sample.normal = PXR_NS::GfVec3d(0., 0., -1.);
        sample.jacobian = width * height;

        return sample;
    };
}

// The side of a UsdLux cylinder light at centre, its axis along X; its caps do not emit.
inline EmitterSurface
cylinderEmitter(const PXR_NS::GfVec3d& centre,
                double radius,
                double length)
{
    return [centre, radius, length](double u, double v) {
        const double phi = 2. * M_PI * v;
        const PXR_NS::GfVec3d normal(0., std::cos(phi), std::sin(phi));
        EmitterSample sample;
        sample.position = centre + PXR_NS::GfVec3d((u - 0.5) * length, 0., 0.) + radius * normal;
        sample.normal = normal;
        sample.jacobian = 2. * M_PI * radius * length;

        return sample;
    };
}

// The irradiance at point, facing normal, from surface emitting radiance evenly, by the midpoint
// rule over steps by steps parameter cells; nothing occludes.
inline double
surfaceIrradiance(const EmitterSurface& surface,
                  const PXR_NS::GfVec3d& point,
                  const PXR_NS::GfVec3d& normal,
                  double radiance,
                  int steps = 256)
{
    double sum = 0.;
    for (int j = 0; j < steps; ++j) {
        for (int i = 0; i < steps; ++i) {
            const EmitterSample sample = surface((i + 0.5) / steps, (j + 0.5) / steps);
            const PXR_NS::GfVec3d toLight = sample.position - point;
            const double d2 = toLight.GetLengthSq();
            if (d2 <= 0.) {
                continue;
            }
            const double d = std::sqrt(d2);
            const double cosPoint = PXR_NS::GfDot(normal, toLight) / d;
            const double cosLight = -PXR_NS::GfDot(sample.normal, toLight) / d;
            if ((cosPoint > 0.) && (cosLight > 0.)) {
                sum += cosPoint * cosLight / d2 * sample.jacobian;
            }
        }
    }

    return radiance * sum / (double(steps) * steps);
}

enum DomeTextureFormatEnum {
    eDomeTextureFormatAutomatic,
    eDomeTextureFormatLatlong,
    eDomeTextureFormatMirroredBall,
    eDomeTextureFormatAngular,
    eDomeTextureFormatCubeMapVerticalCross,
};

inline const char*
domeTextureFormatToken(DomeTextureFormatEnum format)
{
    switch (format) {
    case eDomeTextureFormatAutomatic:
        return "automatic";
    case eDomeTextureFormatLatlong:
        return "latlong";
    case eDomeTextureFormatMirroredBall:
        return "mirroredBall";
    case eDomeTextureFormatAngular:
        return "angular";
    case eDomeTextureFormatCubeMapVerticalCross:
        return "cubeMapVerticalCross";
    }

    return "";
}

inline void
domeTextureSize(DomeTextureFormatEnum format,
                int* width,
                int* height)
{
    switch (format) {
    case eDomeTextureFormatAutomatic:
    case eDomeTextureFormatLatlong:
        *width = 64;
        *height = 32;
        break;
    case eDomeTextureFormatMirroredBall:
    case eDomeTextureFormatAngular:
        *width = 64;
        *height = 64;
        break;
    case eDomeTextureFormatCubeMapVerticalCross:
        *width = 48;
        *height = 64;
        break;
    }
}

// Odd in t and flat at -1 and 1 away from 0, so that an axis direction reads the same colour from
// every texel near it however coarse the image.
inline double
environmentPlateau(double t)
{
    const double a = std::min(1., std::max(0., (std::abs(t) - 0.1) / 0.5));
    const double step = a * a * (3. - 2. * a);

    return (t < 0.) ? -step : step;
}

// The radiance of the test environment toward the light-space direction d: +Z and -Z differ
// strongly, and each of the six axes has a colour of its own.
inline PXR_NS::GfVec3d
environmentColour(const PXR_NS::GfVec3d& d)
{
    const PXR_NS::GfVec3d n = d.GetNormalized();

    return PXR_NS::GfVec3d(0.5, 0.5, 0.5)
        + environmentPlateau(n[0]) * PXR_NS::GfVec3d(0.05, -0.1, 0.05)
        + environmentPlateau(n[1]) * PXR_NS::GfVec3d(-0.05, 0.1, 0.05)
        + environmentPlateau(n[2]) * PXR_NS::GfVec3d(0.4, 0.1, -0.3);
}

// The light-space direction the texture coordinate (u, v) of format looks along, v = 0 being the
// top row; false off the image's map. UsdLux sets only the latlong layout (+Y up, +Z at the
// centre); the others put +Z at the centre too, the cross with +Z at its middle face.
inline bool
domeTexelDirection(DomeTextureFormatEnum format,
                   double u,
                   double v,
                   PXR_NS::GfVec3d* direction)
{
    switch (format) {
    case eDomeTextureFormatAutomatic:
    case eDomeTextureFormatLatlong: {
        const double lon = M_PI * (1. - 2. * u);
        const double lat = M_PI * (0.5 - v);
        *direction = PXR_NS::GfVec3d(std::sin(lon) * std::cos(lat), std::sin(lat), std::cos(lon) * std::cos(lat));

        return true;
    }
    case eDomeTextureFormatMirroredBall:
    case eDomeTextureFormatAngular: {
        const double s = 2. * u - 1.;
        const double t = 1. - 2. * v;
        const double r = std::sqrt(s * s + t * t);
        if (r > 1.) {
            return false;
        }
        const double theta = (format == eDomeTextureFormatAngular) ? M_PI * r : 2. * std::asin(r);
        const double side = (r > 0.) ? std::sin(theta) / r : 0.;
        *direction = PXR_NS::GfVec3d(side * s, side * t, std::cos(theta));

        return true;
    }
    case eDomeTextureFormatCubeMapVerticalCross: {
        const int column = std::min(2, std::max(0, static_cast<int>(std::floor(u * 3.))));
        const int row = std::min(3, std::max(0, static_cast<int>(std::floor(v * 4.))));
        const double s = 2. * (u * 3. - column) - 1.;
        const double t = 1. - 2. * (v * 4. - row);
        if ((row == 0) && (column == 1)) {
            *direction = PXR_NS::GfVec3d(-s, 1., -t);
        } else if ((row == 1) && (column == 0)) {
            *direction = PXR_NS::GfVec3d(1., t, s);
        } else if ((row == 1) && (column == 1)) {
            *direction = PXR_NS::GfVec3d(-s, t, 1.);
        } else if ((row == 1) && (column == 2)) {
            *direction = PXR_NS::GfVec3d(-1., t, -s);
        } else if ((row == 2) && (column == 1)) {
            *direction = PXR_NS::GfVec3d(-s, -1., t);
        } else if ((row == 3) && (column == 1)) {
            *direction = PXR_NS::GfVec3d(-s, -t, -1.);
        } else {
            return false;
        }
        direction->Normalize();

        return true;
    }
    }

    return false;
}

// The texture coordinate of format that looks along the light-space direction d, v = 0 being the
// top row: the inverse of domeTexelDirection.
inline PXR_NS::GfVec2d
domeTextureCoordinate(DomeTextureFormatEnum format,
                      const PXR_NS::GfVec3d& d)
{
    const PXR_NS::GfVec3d n = d.GetNormalized();
    switch (format) {
    case eDomeTextureFormatAutomatic:
    case eDomeTextureFormatLatlong: {
        const double lat = std::asin(std::min(1., std::max(-1., n[1])));
        const double lon = std::atan2(n[0], n[2]);

        return PXR_NS::GfVec2d(0.5 * (1. - lon / M_PI), 0.5 - lat / M_PI);
    }
    case eDomeTextureFormatMirroredBall:
    case eDomeTextureFormatAngular: {
        const double theta = std::acos(std::min(1., std::max(-1., n[2])));
        const double r = (format == eDomeTextureFormatAngular) ? theta / M_PI : std::sin(theta / 2.);
        const double side = std::sqrt(n[0] * n[0] + n[1] * n[1]);
        const double s = (side > 0.) ? r * n[0] / side : r;
        const double t = (side > 0.) ? r * n[1] / side : 0.;

        return PXR_NS::GfVec2d(0.5 * (s + 1.), 0.5 * (1. - t));
    }
    case eDomeTextureFormatCubeMapVerticalCross: {
        const double ax = std::abs(n[0]);
        const double ay = std::abs(n[1]);
        const double az = std::abs(n[2]);
        int row = 0;
        int column = 0;
        double s = 0.;
        double t = 0.;
        if ((az >= ax) && (az >= ay)) {
            column = 1;
            if (n[2] > 0.) {
                row = 1;
                s = -n[0] / az;
                t = n[1] / az;
            } else {
                row = 3;
                s = -n[0] / az;
                t = -n[1] / az;
            }
        } else if (ax >= ay) {
            row = 1;
            if (n[0] > 0.) {
                column = 0;
                s = n[2] / ax;
                t = n[1] / ax;
            } else {
                column = 2;
                s = -n[2] / ax;
                t = n[1] / ax;
            }
        } else {
            column = 1;
            if (n[1] > 0.) {
                row = 0;
                s = -n[0] / ay;
                t = -n[2] / ay;
            } else {
                row = 2;
                s = -n[0] / ay;
                t = n[2] / ay;
            }
        }

        return PXR_NS::GfVec2d((column + 0.5 * (s + 1.)) / 3., (row + 0.5 * (1. - t)) / 4.);
    }
    }

    return PXR_NS::GfVec2d(0.);
}

// The red, green and blue texels of format holding the test environment, top row first. Texels
// off the map hold the colour toward -Z, so that filtering at a ball's rim stays on it.
inline std::vector<float>
environmentTexels(DomeTextureFormatEnum format)
{
    int width = 0;
    int height = 0;
    domeTextureSize(format, &width, &height);
    std::vector<float> texels(std::size_t(width) * height * 3, 0.f);
    const PXR_NS::GfVec3d away = environmentColour(PXR_NS::GfVec3d(0., 0., -1.));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            PXR_NS::GfVec3d direction;
            PXR_NS::GfVec3d colour = away;
            if (domeTexelDirection(format, (x + 0.5) / width, (y + 0.5) / height, &direction)) {
                colour = environmentColour(direction);
            } else if (format == eDomeTextureFormatCubeMapVerticalCross) {
                colour = PXR_NS::GfVec3d(0.);
            }
            float* texel = &texels[(std::size_t(y) * width + x) * 3];
            texel[0] = static_cast<float>(colour[0]);
            texel[1] = static_cast<float>(colour[1]);
            texel[2] = static_cast<float>(colour[2]);
        }
    }

    return texels;
}

// The test environment in each dome texture format, as half-float EXRs in a directory of their
// own, removed with it. The automatic one is a latlong, as UsdLux's automatic reads an EXR.
class EnvironmentTextures {
public:
    EnvironmentTextures()
        : _dir("light_features_dome")
    {
        const DomeTextureFormatEnum formats[] = { eDomeTextureFormatAutomatic, eDomeTextureFormatLatlong, eDomeTextureFormatMirroredBall, eDomeTextureFormatAngular, eDomeTextureFormatCubeMapVerticalCross };
        for (DomeTextureFormatEnum format : formats) {
            const std::string path = _dir.file(std::string(domeTextureFormatToken(format)) + ".exr");
            _paths[format] = path;
            int width = 0;
            int height = 0;
            domeTextureSize(format, &width, &height);
            const std::vector<float> texels = environmentTexels(format);
            std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
            if (!out) {
                ADD_FAILURE() << OIIO::geterror();
                continue;
            }
            const OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::HALF);
            EXPECT_TRUE(out->open(path, spec)) << out->geterror();
            EXPECT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, texels.data())) << out->geterror();
            EXPECT_TRUE(out->close()) << out->geterror();
        }
    }

    const std::string& path(DomeTextureFormatEnum format) const
    {
        return _paths.at(format);
    }

private:
    ScratchDirectory _dir;
    std::map<DomeTextureFormatEnum, std::string> _paths;
};

// The irradiance the test environment gives a surface facing +Z in light space, over pi: what a
// card of albedo 1 under it shows.
inline PXR_NS::GfVec3d
environmentCardLevel(int steps = 256)
{
    PXR_NS::GfVec3d sum(0.);
    for (int j = 0; j < steps; ++j) {
        const double theta = (j + 0.5) * 0.5 * M_PI / steps;
        for (int i = 0; i < 2 * steps; ++i) {
            const double phi = (i + 0.5) * M_PI / steps;
            const PXR_NS::GfVec3d d(std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta));
            sum += environmentColour(d) * (std::cos(theta) * std::sin(theta));
        }
    }

    return sum * (0.5 * M_PI / steps) * (M_PI / steps) / M_PI;
}
} // namespace LightLevelsTestUtils
