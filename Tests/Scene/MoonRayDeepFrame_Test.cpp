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

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/half.h>
#include <pxr/base/plug/registry.h>

#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

/*
 * MoonRay's deep output carried over Arras: the computation sends the final frame's resolved deep
 * buffer as DeepFrame bands and hdMoonray assembles them into the HydraDeepBuffer its "deep" AOV's
 * render buffer serves, which HydraRender reads into Result::deep as it does any delegate's.
 *
 * The scene is three presence cards and an opaque card behind them, all covering the frame's
 * centre, seen from (0, 0, 8) down -Z: the near card's face is 6.5 away along the view, then 7.4,
 * 10.6 and 12. Presence, not UsdPreviewSurface opacity, makes MoonRay record a surface and go on
 * through it, so the cards carry a DwaBaseMaterial on outputs:moonray:surface.
 */

namespace {
const char* const kCamera = "/World/Cam";

const char* const kScene = R"(#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Near" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1.7, -0.6, 1.5), (0.3, -0.6, 1.5), (0.3, 1.4, 1.5), (-1.7, 1.4, 1.5)]
        uniform token subdivisionScheme = "none"
        uniform bool doubleSided = 1
        rel material:binding = </World/Looks/Near>
    }

    def Mesh "Mid" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-0.6, -1.5, 0.6), (1.6, -1.5, 0.6), (1.6, 0.7, 0.6), (-0.6, 0.7, 0.6)]
        uniform token subdivisionScheme = "none"
        uniform bool doubleSided = 1
        rel material:binding = </World/Looks/Mid>
    }

    def Mesh "Far" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1.8, -1.6, -2.6), (1.0, -1.6, -2.6), (1.0, 1.2, -2.6), (-1.8, 1.2, -2.6)]
        uniform token subdivisionScheme = "none"
        uniform bool doubleSided = 1
        rel material:binding = </World/Looks/Far>
    }

    def Mesh "Back" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-0.4, -0.6, -4), (2.0, -0.6, -4), (2.0, 1.8, -4), (-0.4, 1.8, -4)]
        uniform token subdivisionScheme = "none"
        uniform bool doubleSided = 1
        rel material:binding = </World/Looks/Back>
    }

    def Scope "Looks"
    {
        def Material "Near"
        {
            token outputs:moonray:surface.connect = </World/Looks/Near/Dwa.outputs:surface>

            def Shader "Dwa"
            {
                uniform token info:id = "DwaBaseMaterial"
                color3f inputs:albedo = (0.9, 0.15, 0.1)
                float inputs:roughness = 0.6
                float inputs:presence = 0.5
                token outputs:surface
            }
        }

        def Material "Mid"
        {
            token outputs:moonray:surface.connect = </World/Looks/Mid/Dwa.outputs:surface>

            def Shader "Dwa"
            {
                uniform token info:id = "DwaBaseMaterial"
                color3f inputs:albedo = (0.1, 0.3, 0.9)
                float inputs:roughness = 0.6
                float inputs:presence = 0.4
                token outputs:surface
            }
        }

        def Material "Far"
        {
            token outputs:moonray:surface.connect = </World/Looks/Far/Dwa.outputs:surface>

            def Shader "Dwa"
            {
                uniform token info:id = "DwaBaseMaterial"
                color3f inputs:albedo = (0.1, 0.8, 0.2)
                float inputs:roughness = 0.6
                float inputs:presence = 0.7
                token outputs:surface
            }
        }

        def Material "Back"
        {
            token outputs:moonray:surface.connect = </World/Looks/Back/Dwa.outputs:surface>

            def Shader "Dwa"
            {
                uniform token info:id = "DwaBaseMaterial"
                color3f inputs:albedo = (0.8, 0.8, 0.75)
                float inputs:roughness = 0.6
                token outputs:surface
            }
        }
    }

    def DistantLight "Sun"
    {
        float inputs:intensity = 3
        float3 xformOp:rotateXYZ = (-35, 25, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }

    def Camera "Cam"
    {
        float focalLength = 35
        float horizontalAperture = 20.955
        float verticalAperture = 20.955
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 8)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
)";

// The distances along the view of the four cards' faces, nearest first.
const float kCardDistances[] = { 6.5f, 7.4f, 10.6f, 12.f };

// The rows of a DeepFrame band, mcrt_computation's sDeepBandRows (RenderContextDriver).
const std::uint32_t kDeepFrameBandRows = 64;

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
bool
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

// MoonRay's sampling and deep Z tolerance while a test runs. MoonRay's own tolerance (2) merges
// surfaces less than about a unit apart; this is the Deep Z Tolerance knob's default.
class MoonRayDeepSettings {
public:
    explicit MoonRayDeepSettings(int pixelSamples)
    {
        std::map<std::string, PXR_NS::VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(pixelSamples);
        settings["moonray:sceneVariable:deep_z_tolerance"] = PXR_NS::VtValue(0.1f);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }

    ~MoonRayDeepSettings()
    {
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
    }
};

// kScene rendered by MoonRay through kCamera into width x height pixels with the deep AOV bound beside
// the colour. False after a gtest failure.
bool
renderDeep(int width,
           int height,
           unsigned int planes,
           HydraRender::Result* result,
           double* seconds)
{
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!root->ImportFromString(kScene)) {
        ADD_FAILURE() << "the scene does not parse";

        return false;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root);
    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }
    static const int owner = 0;
    HydraRender::Request request;
    request.owner = &owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), root, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = width;
    request.height = height;
    request.renderer = kMoonRayRendererId;
    request.planes = planes;
    HydraRender::Aov deep;
    deep.name = PXR_NS::TfToken("deep");
    request.aovs.push_back(deep);
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(kCamera), request.time, (double)width / height, HydraRender::eFitModeExpand, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    request.camera = PXR_NS::SdfPath(kCamera);
    request.fit = HydraRender::eFitModeExpand;
    request.pixelAspect = 1.;

    const auto start = std::chrono::steady_clock::now();
    const bool rendered = HydraRender::render(request, result, &error);
    *seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << error;

        return false;
    }
    if (!result->deep.valid()) {
        ADD_FAILURE() << "no valid deep frame: " << (result->deepFailure.empty() ? result->deep.invalidReason() : result->deepFailure);

        return false;
    }

    return true;
}

// The buffer's own consistency beyond HydraDeepBuffer::valid(): hdMoonray packs every pixel's samples
// right after the previous pixel's, so the offsets are the running sum of the counts and the channels
// hold exactly that many samples; each pixel's samples run front to back with ZBack not before Z.
::testing::AssertionResult
packedFrontToBack(const HydraDeepBuffer& deep)
{
    const int z = deep.channelIndex("Z");
    const int zBack = deep.channelIndex("ZBack");
    if ((z < 0) || (zBack < 0)) {
        return ::testing::AssertionFailure() << "no Z or ZBack channel";
    }
    std::uint64_t next = 0;
    for (std::uint32_t y = 0; y < deep.height; ++y) {
        for (std::uint32_t x = 0; x < deep.width; ++x) {
            if (deep.offset(x, y) != next) {
                return ::testing::AssertionFailure() << "pixel (" << x << ", " << y << ") starts at sample " << deep.offset(x, y) << ", not " << next;
            }
            const std::uint32_t count = deep.sampleCount(x, y);
            const float* front = deep.channel(z, x, y);
            const float* back = deep.channel(zBack, x, y);
            for (std::uint32_t s = 0; s < count; ++s) {
                if (!std::isfinite(front[s]) || (back[s] < front[s])) {
                    return ::testing::AssertionFailure() << "pixel (" << x << ", " << y << ") sample " << s << " spans Z " << front[s] << " to " << back[s];
                }
                if ((s > 0) && (front[s] < front[s - 1])) {
                    return ::testing::AssertionFailure() << "pixel (" << x << ", " << y << ") sample " << s << " at Z " << front[s] << " lies before sample " << (s - 1) << " at " << front[s - 1];
                }
            }
            next += count;
        }
    }
    for (std::size_t c = 0; c < deep.channelNames.size(); ++c) {
        if (deep.samples->channels[c].size() != next) {
            return ::testing::AssertionFailure() << "channel " << deep.channelNames[c] << " holds " << deep.samples->channels[c].size() << " samples for " << next << " counted";
        }
    }

    return ::testing::AssertionSuccess();
}

// The pixel's samples composited front to back over nothing, premultiplied RGBA.
void
flatten(const HydraDeepBuffer& deep,
        std::uint32_t x,
        std::uint32_t y,
        const int rgba[4],
        double out[4])
{
    for (int c = 0; c < 4; ++c) {
        out[c] = 0.;
    }
    for (std::uint32_t s = 0; s < deep.sampleCount(x, y); ++s) {
        const double remaining = 1. - out[3];
        for (int c = 0; c < 4; ++c) {
            out[c] += remaining * deep.channel(rgba[c], x, y)[s];
        }
    }
}

std::uint64_t
totalSamples(const HydraDeepBuffer& deep)
{
    std::uint64_t total = 0;
    for (std::uint32_t count : deep.samples->sampleCounts) {
        total += count;
    }

    return total;
}

// What the DeepFrame messages of deep take, as mcrt::DeepFrame::serializedLength() counts them and
// mcrt_computation adds them up for its log line: each band's header (frame id, size, aperture and
// region, channel names, band index and count, row range), its pixels' uint32 counts, and its samples'
// floats behind a uint64 length.
std::uint64_t
deepFrameBytes(const HydraDeepBuffer& deep,
               std::uint32_t bands)
{
    std::uint64_t header = 3 * 4 + 8 * 4 + 4 + 4 * 4 + 8;
    for (const std::string& name : deep.channelNames) {
        header += 4 + name.size();
    }

    return bands * header + 4ull * deep.width * deep.height + 4ull * totalSamples(deep) * deep.channelNames.size();
}

bool
halfExact(float value)
{
    return float(PXR_NS::GfHalf(value)) == value;
}
} // anon namespace

/*
 * The deep frame flattens to the colour MoonRay renders beside it.
 *
 * Both come from the same camera samples, so they differ only by float summation order and by the
 * precision the colour crosses Arras at: McrtFbSender sends the beauty's fine passes at the channel
 * format of the beauty render output, half by default, while the deep bands carry float32. A
 * Hydra-over-Arras probe of a similar scene measured RMSE 0.00006 between flattened float deep and
 * that colour, about what half rounding of the covered pixels gives. When
 * every colour value is a half, the flattened deep is rounded to half too before the 1e-4 RMSE bound,
 * so that bound measures the deep frame rather than how much of the frame the cards cover.
 */
TEST(MoonRayDeepFrame, FlattensToTheColourAndKeepsEverySurface)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int size = 128;
    const MoonRayDeepSettings settings(4);
    HydraRender::Result result;
    double seconds = 0.;
    ASSERT_TRUE(renderDeep(size, size, 1u << HydraRender::ePlaneColor, &result, &seconds));
    const HydraDeepBuffer& deep = result.deep;

    EXPECT_EQ(std::uint32_t(HydraDeepBuffer::kLayoutVersion), deep.layoutVersion);
    ASSERT_EQ((std::uint32_t)size, deep.width);
    ASSERT_EQ((std::uint32_t)size, deep.height);
    EXPECT_FALSE(deep.opacityOnly());
    const int rgba[4] = { deep.channelIndex("R"), deep.channelIndex("G"), deep.channelIndex("B"), deep.channelIndex("A") };
    std::string names;
    for (const std::string& name : deep.channelNames) {
        names += " " + name;
    }
    ASSERT_TRUE((rgba[0] >= 0) && (rgba[1] >= 0) && (rgba[2] >= 0) && (rgba[3] >= 0)) << "channels:" << names;
    EXPECT_TRUE(packedFrontToBack(deep));
    ASSERT_EQ((std::size_t)size * size * 4, result.rgba.size());

    bool colourIsHalf = true;
    for (float v : result.rgba) {
        colourIsHalf = colourIsHalf && halfExact(v);
    }
    double squares = 0.;
    double squaresUnrounded = 0.;
    double squaresFlipped = 0.;
    double worst = 0.;
    int worstX = 0;
    int worstY = 0;
    int lessAlpha = 0;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double flat[4];
            flatten(deep, (std::uint32_t)x, (std::uint32_t)y, rgba, flat);
            const float* colour = &result.rgba[((std::size_t)y * size + x) * 4];
            const float* flipped = &result.rgba[((std::size_t)(size - 1 - y) * size + x) * 4];
            for (int c = 0; c < 4; ++c) {
                const double value = colourIsHalf ? double(float(PXR_NS::GfHalf(float(flat[c])))) : flat[c];
                const double d = value - colour[c];
                squares += d * d;
                squaresUnrounded += (flat[c] - colour[c]) * (flat[c] - colour[c]);
                squaresFlipped += (flat[c] - flipped[c]) * (flat[c] - flipped[c]);
                if (std::fabs(d) > worst) {
                    worst = std::fabs(d);
                    worstX = x;
                    worstY = y;
                }
            }
            lessAlpha += (flat[3] < colour[3] - 1e-3) ? 1 : 0;
        }
    }
    const double values = 4. * size * size;
    const double rmse = std::sqrt(squares / values);
    const double rmseUnrounded = std::sqrt(squaresUnrounded / values);
    const double rmseFlipped = std::sqrt(squaresFlipped / values);
    std::printf("MoonRayDeepFrame: %dx%d in %.1f s, %llu samples, colour at %s precision; flattened deep vs colour RMSE %.6f "
                "(unrounded %.6f, rows flipped %.6f), worst %.6f at (%d, %d), %d pixels with less deep alpha\n",
                size, size, seconds, (unsigned long long)totalSamples(deep), colourIsHalf ? "half" : "float", rmse, rmseUnrounded,
                rmseFlipped, worst, worstX, worstY, lessAlpha);
    EXPECT_LE(rmse, 1e-4) << "rows flipped: " << rmseFlipped << "; worst " << worst << " at (" << worstX << ", " << worstY << ")";
    EXPECT_EQ(0, lessAlpha);

    // Every card covers the centre: three presence layers, then the opaque card ends the ray.
    const std::uint32_t centre = size / 2;
    const std::uint32_t count = deep.sampleCount(centre, centre);
    const float* z = deep.channel(deep.channelIndex("Z"), centre, centre);
    std::string depths;
    for (std::uint32_t s = 0; s < count; ++s) {
        depths += " " + std::to_string(z[s]);
    }
    std::printf("MoonRayDeepFrame: the centre pixel has %u samples at Z%s\n", count, depths.c_str());
    EXPECT_GT(count, 1u) << "Z" << depths;
    ASSERT_GE(count, 1u);
    EXPECT_NEAR(kCardDistances[0], z[0], 0.05f) << "Z" << depths;
    EXPECT_NEAR(kCardDistances[3], z[count - 1], 0.05f) << "Z" << depths;
}

/*
 * A 1080p deep frame arrives whole, and what its DeepFrame messages took is logged.
 *
 * The client never sees the bands; the computation logs "DeepFrame <id>: 1920x1080 in <n> bands,
 * <bytes> bytes, <seconds> s" at info level, which execComp prints only when the session's mcrt
 * logLevel (hdMoonray's sessions/hd_single.sessiondef, 1) is 3 or more. The count and bytes printed
 * here are worked out from the assembled frame the way the computation counts them.
 */
TEST(MoonRayDeepFrame, LogsTheBandsAndBytesOfA1080pFrame)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int width = 1920;
    const int height = 1080;
    const MoonRayDeepSettings settings(1);
    HydraRender::Result result;
    double seconds = 0.;
    ASSERT_TRUE(renderDeep(width, height, 1u << HydraRender::ePlaneColor, &result, &seconds));
    const HydraDeepBuffer& deep = result.deep;
    ASSERT_EQ((std::uint32_t)width, deep.width);
    ASSERT_EQ((std::uint32_t)height, deep.height);
    EXPECT_TRUE(packedFrontToBack(deep));

    const std::uint32_t bands = (deep.height + kDeepFrameBandRows - 1) / kDeepFrameBandRows;
    const std::uint64_t bytes = deepFrameBytes(deep, bands);
    const std::uint64_t samples = totalSamples(deep);
    std::uint32_t most = 0;
    for (std::uint32_t c : deep.samples->sampleCounts) {
        most = (c > most) ? c : most;
    }
    std::printf("MoonRayDeepFrame: %ux%u deep frame in %.1f s: %u bands of %u rows, %llu bytes (%.2f MiB, %.2f MiB a band), "
                "%llu samples of %zu channels, %.3f a pixel, at most %u\n",
                deep.width, deep.height, seconds, bands, kDeepFrameBandRows, (unsigned long long)bytes, bytes / 1048576.,
                bytes / 1048576. / bands, (unsigned long long)samples, deep.channelNames.size(), double(samples) / (double(width) * height), most);
    EXPECT_GT(samples, 0u);
}
