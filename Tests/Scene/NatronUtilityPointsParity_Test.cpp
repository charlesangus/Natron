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

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/timeCode.h>

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"

#include "Engine/Nodes/Particles/ParticleRender.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/RectI.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::map<std::string, PXR_NS::VtValue> RenderSettingsMap;

const double kPi = 3.14159265358979;

RenderSettingsMap
utilitySettings(const char* shape,
                const char* blend)
{
    RenderSettingsMap settings;

    settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
    settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(8);
    settings[kUtilitySettingPixelFilter] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityFilterBox));
    settings[kUtilitySettingFilterWidth] = PXR_NS::VtValue(1.f);
    settings[kUtilitySettingPointShape] = PXR_NS::VtValue(PXR_NS::TfToken(shape));
    settings[kUtilitySettingPointBlend] = PXR_NS::VtValue(PXR_NS::TfToken(blend));

    return settings;
}

// What the points prims of usda show with renderer through frustum, size pixels square, rows bottom to top.
std::vector<float>
renderStage(const std::string& usda,
            const PXR_NS::GfFrustum& frustum,
            int size,
            const std::string& renderer,
            const RenderSettingsMap& settings)
{
    const PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("pointsParity");

    if (!layer || !layer->ImportFromString(usda)) {
        ADD_FAILURE() << "the stage does not parse";

        return std::vector<float>();
    }

    HydraRender::Request request;
    const void* const owner = &request;

    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 0x852501ull);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.frustum = frustum;
    request.width = size;
    request.height = size;
    request.renderer = renderer;
    request.settings = settings;

    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);

    EXPECT_TRUE(rendered) << renderer << ": " << error;
    EXPECT_TRUE(renderer != kRenderDelegateUtilityId || result.warning.empty()) << result.warning;
    HydraRender::release(owner);
    if (!rendered || result.rgba.size() != static_cast<std::size_t>(size) * size * 4) {
        ADD_FAILURE() << renderer << " gave " << result.rgba.size() << " values";

        return std::vector<float>();
    }

    return result.rgba;
}

// The sums of the four channels of a size-square image over the pixels from (x, y) up to window pixels on.
std::array<double, 4>
sumOver(const std::vector<float>& rgba,
        int size,
        int x,
        int y,
        int window)
{
    std::array<double, 4> sums {};

    for (int row = y; row < y + window; ++row) {
        for (int column = x; column < x + window; ++column) {
            for (std::size_t c = 0; c < 4; ++c) {
                sums[c] += rgba[(static_cast<std::size_t>(row) * size + column) * 4 + c];
            }
        }
    }

    return sums;
}

class NatronUtilityPointsParity : public BaseTest {
protected:
    void TearDown() OVERRIDE
    {
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }
};

// A material that shows the prim's displayColor as emission, so that colour reaches the image without any light.
const char* const kEmitDisplayColorMaterial = R"(
def Material "EmitDisplayColor" {
    token outputs:surface.connect = </EmitDisplayColor/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor = (0, 0, 0)
        color3f inputs:emissiveColor.connect = </EmitDisplayColor/Color.outputs:result>
        token outputs:surface
    }
    def Shader "Color" {
        uniform token info:id = "UsdPrimvarReader_float3"
        string inputs:varname = "displayColor"
        float3 outputs:result
    }
}
)";

// Ordered as the points of sphereStage().
const double kSphereColors[4][3] = { { 1., 0.1, 0.1 }, { 0.1, 1., 0.1 }, { 0.1, 0.1, 1. }, { 1., 0.8, 0.1 } };

// The four spheres of different widths SpheresCoverAsInCycles compares, each of its own vertex displayColor,
// under a material that emits it.
std::string
sphereStage(const std::string& extraPrims = std::string())
{
    std::string colors;

    for (const double* color : kSphereColors) {
        colors += std::string(colors.empty() ? "" : ", ") + "(" + std::to_string(color[0]) + ", " + std::to_string(color[1]) + ", " + std::to_string(color[2]) + ")";
    }

    return std::string(R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(-16, -16, 0), (16, -16, 0), (-16, 16, 0), (16, 16, 0)]
    float[] widths = [20, 16, 12, 8] (interpolation = "vertex")
    color3f[] primvars:displayColor = [)")
        + colors + R"(] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)" + kEmitDisplayColorMaterial
        + extraPrims;
}

// Two more prims for the stage: a sphere of one constant displayColor, which the delegate takes by a path of its
// own, and a prim whose displayColor is one entry short of its points, which it has to drop rather than overrun.
std::string
constantAndShortPrims()
{
    return R"(
def Points "Constant" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0, 0, 0)]
    float[] widths = [6] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(0.9, 0.2, 0.9)] (interpolation = "constant")
    rel material:binding = </EmitDisplayColor>
}
def Points "Short" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0, 28, 0), (0, -28, 0), (-28, 0, 0)]
    float[] widths = [4, 4, 4] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(0.2, 0.9, 0.9), (0.9, 0.9, 0.2)] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)";
}

// Renders usda in Cycles as SpheresCoverAsInCycles does, then waits for its stage and engine to be gone,
// so that whatever their teardown trips on fails this case rather than the next render.
std::vector<float>
expectCyclesRendersAndReleases(const std::string& usda)
{
    const int size = 64;
    PXR_NS::GfFrustum frustum;

    frustum.SetOrthographic(-32., 32., -32., 32., 1., 100.);
    frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 50.));

    RenderSettingsMap settings = CyclesTestUtils::fixedSampling(64);

    settings["cycles:background:use_shader"] = PXR_NS::VtValue(false);
    settings["cycles:background:transparent"] = PXR_NS::VtValue(true);

    const std::vector<float> cycles = renderStage(usda, frustum, size, kRenderDelegateCyclesId, settings);

    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(60000));
    EXPECT_FALSE(cycles.empty());
    if (!cycles.empty()) {
        EXPECT_GT(sumOver(cycles, size, 0, 0, size)[3], 0.);
    }

    return cycles;
}

} // anon namespace

TEST_F(NatronUtilityPointsParity, ColouredPointsRenderInCyclesAndReleaseCleanly)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string usda = sphereStage(constantAndShortPrims());

    for (int pass = 0; pass < 5; ++pass) {
        SCOPED_TRACE("pass " + std::to_string(pass));
        const std::vector<float> cycles = expectCyclesRendersAndReleases(usda);

        if (cycles.empty()) {
            continue;
        }
        EXPECT_GT(sumOver(cycles, 64, 0, 0, 64)[0] + sumOver(cycles, 64, 0, 0, 64)[1] + sumOver(cycles, 64, 0, 0, 64)[2], 0.);

        // Row 0 is the bottom of the frame, so the Constant sphere sits on the centre pixels.
        const std::array<double, 4> constant = sumOver(cycles, 64, 30, 30, 4);

        ASSERT_GT(constant[3], 0.);
        EXPECT_NEAR(0.9, constant[0] / constant[3], 0.1);
        EXPECT_NEAR(0.2, constant[1] / constant[3], 0.1);
        EXPECT_NEAR(0.9, constant[2] / constant[3], 0.1);
        EXPECT_GT(sumOver(cycles, 64, 28, 0, 8)[3], 0.);
        EXPECT_GT(sumOver(cycles, 64, 28, 56, 8)[3], 0.);
        EXPECT_GT(sumOver(cycles, 64, 0, 28, 8)[3], 0.);
    }
}

// Each renderer gives its own pixel filter to an edge, so spheres are compared over the quarter of the frame each
// has to itself.
TEST_F(NatronUtilityPointsParity, SpheresCoverAsInCycles)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // One scene unit is one pixel.
    const int size = 64;
    const std::string usda = sphereStage();
    const double radii[4] = { 10., 8., 6., 4. };
    PXR_NS::GfFrustum frustum;

    frustum.SetOrthographic(-32., 32., -32., 32., 1., 100.);
    frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 50.));

    RenderSettingsMap cyclesSettings = CyclesTestUtils::fixedSampling(64);

    // Cycles lights a stage with no light by a grey world, which the spheres' gloss would reflect.
    cyclesSettings["cycles:background:use_shader"] = PXR_NS::VtValue(false);
    cyclesSettings["cycles:background:transparent"] = PXR_NS::VtValue(true);

    const std::vector<float> cycles = renderStage(usda, frustum, size, kRenderDelegateCyclesId, cyclesSettings);
    const std::vector<float> utility = renderStage(usda, frustum, size, kRenderDelegateUtilityId, utilitySettings(kUtilityPointShapeSphere, kUtilityPointBlendOpaque));

    ASSERT_FALSE(cycles.empty());
    ASSERT_FALSE(utility.empty());
    for (int sphere = 0; sphere < 4; ++sphere) {
        SCOPED_TRACE("sphere " + std::to_string(sphere));

        const int x = (sphere % 2) * size / 2;
        const int y = (sphere / 2) * size / 2;
        const std::array<double, 4> a = sumOver(cycles, size, x, y, size / 2);
        const std::array<double, 4> b = sumOver(utility, size, x, y, size / 2);
        const double area = kPi * radii[sphere] * radii[sphere];

        std::printf("[   NOTE   ] sphere of radius %g: coverage Cycles %.2f, Utility %.2f, circle %.2f\n", radii[sphere], a[3], b[3], area);
        EXPECT_NEAR(area, a[3], 0.05 * area);
        EXPECT_NEAR(area, b[3], 0.03 * area);
        EXPECT_NEAR(a[3], b[3], 0.05 * area);
        ASSERT_GT(a[3], 0.);
        ASSERT_GT(b[3], 0.);
        for (std::size_t c = 0; c < 3; ++c) {
            // Per unit of coverage so edge pixels weigh as they cover; 0.05 allows for edge filters and emission noise.
            EXPECT_NEAR(a[c] / a[3], b[c] / b[3], 0.05) << "channel " << c;
            EXPECT_NEAR(kSphereColors[sphere][c], a[c] / a[3], 0.05) << "Cycles channel " << c;
        }
    }
}

// ParticleRender smooths a disc's edge by its distance from the pixel's centre and lays every disc parallel to the
// frame, where Utility samples the edge and turns the disc to the camera, which makes one off the axis wider by the
// inverse of the cosine of its angle: up to 2 % here. So only pixels clear of every edge must match one by one.
TEST_F(NatronUtilityPointsParity, AdditiveDiscsDrawAsParticleRendersDo)
{
    struct Dot {
        double x, y, z;
        float radius;
        float color[3];
        float alpha;
    };
    // The first two overlap.
    const std::vector<Dot> dots = {
        { 0., 0., 0., 1.f, { 1.f, 0.5f, 0.25f }, 0.5f },
        { 1., 0.5, -2., 1.2f, { 0.2f, 0.4f, 0.9f }, 0.8f },
        { -1.2, -1., 2., 0.8f, { 0.3f, 2.f, 0.1f }, 0.9f },
        { -1.5, 1.5, 0., 0.5f, { 0.6f, 0.6f, 0.6f }, 0.75f },
    };
    const int size = 100;
    const double distance = 10.;

    std::string points;
    std::string widths;
    std::string colors;
    std::string opacities;
    std::vector<ParticleRenderParticle> particles;

    for (const Dot& dot : dots) {
        const std::string comma = particles.empty() ? "" : ", ";
        ParticleRenderParticle particle;

        points += comma + "(" + std::to_string(dot.x) + ", " + std::to_string(dot.y) + ", " + std::to_string(dot.z) + ")";
        widths += comma + std::to_string(2.f * dot.radius);
        colors += comma + "(" + std::to_string(dot.color[0]) + ", " + std::to_string(dot.color[1]) + ", " + std::to_string(dot.color[2]) + ")";
        opacities += comma + std::to_string(dot.alpha);

        particle.x = dot.x;
        particle.y = dot.y;
        particle.z = dot.z;
        particle.radius = dot.radius;
        std::copy(dot.color, dot.color + 3, particle.colour);
        particle.alpha = dot.alpha;
        particle.id = static_cast<std::int64_t>(particles.size());
        particles.push_back(particle);
    }

    const std::string usda = "#usda 1.0\ndef Points \"Dots\" {\n    point3f[] points = [" + points + "]\n    float[] widths = [" + widths
        + "] (interpolation = \"vertex\")\n    color3f[] primvars:displayColor = [" + colors
        + "] (interpolation = \"vertex\")\n    float[] primvars:displayOpacity = [" + opacities + "] (interpolation = \"vertex\")\n}\n";

    // The frame spans half the depth to each side of the axis, in both cameras.
    PXR_NS::GfFrustum frustum;

    frustum.SetPerspective(2. * std::atan(0.5) * 180. / kPi, 1., 1., 100.);
    frustum.SetPosition(PXR_NS::GfVec3d(0., 0., distance));

    const std::vector<float> utility = renderStage(usda, frustum, size, kRenderDelegateUtilityId, utilitySettings(kUtilityPointShapeDisc, kUtilityPointBlendAdditive));

    ASSERT_FALSE(utility.empty());

    const std::array<double, 16> cameraToWorld = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., distance, 1. };
    const std::array<double, 16> cameraToFrame = { 1., 0., 0., 0., 0., 1., 0., 0., -0.5, -0.5, 0., -1., 0., 0., 1., 0. };
    ParticleRenderParams params;

    params.shape = eParticleRenderShapeDisc;
    params.blend = eParticleRenderBlendAdditive;
    params.sizeMode = eParticleRenderSizePscale;
    params.useCamera = true;
    ASSERT_TRUE(particleRenderCamera(cameraToWorld, cameraToFrame, size, size, &params.camera));

    std::vector<float> splatted(static_cast<std::size_t>(size) * size * 4, 0.f);
    ParticleRenderTarget target;
    RenderCancellation cancel([] { return false; });

    target.pixels = splatted.data();
    target.bounds = RectI(0, 0, size, size);
    target.nComps = 4;
    ASSERT_TRUE(particleRenderSplat(particles, nullptr, params, target.bounds, target, cancel, 4));
    // ParticleRender lets additive alpha grow past 1 where discs overlap; Utility stops it at 1.
    for (std::size_t i = 3; i < splatted.size(); i += 4) {
        splatted[i] = std::min(splatted[i], 1.f);
    }

    double edgeLargest = 0.;
    double largest = 0.;
    std::size_t interior = 0;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            bool onEdge = false;
            bool inside = false;

            for (const Dot& dot : dots) {
                const double depth = distance - dot.z;
                const double scale = size / depth;
                const double fromCentre = std::hypot(x + 0.5 - (0.5 * size + dot.x * scale), y + 0.5 - (0.5 * size + dot.y * scale));
                const double radius = dot.radius * scale;

                onEdge = onEdge || std::abs(fromCentre - radius) < 1.5;
                inside = inside || fromCentre < radius;
            }
            for (std::size_t c = 0; c < 4; ++c) {
                const std::size_t i = (static_cast<std::size_t>(y) * size + x) * 4 + c;
                const double difference = std::abs(double(utility[i]) - splatted[i]);

                if (onEdge) {
                    edgeLargest = std::max(edgeLargest, difference);
                } else {
                    largest = std::max(largest, difference);
                    EXPECT_NEAR(splatted[i], utility[i], 1e-3) << "pixel " << x << ", " << y << " channel " << c;
                }
            }
            interior += inside && !onEdge ? 1 : 0;
        }
    }
    std::printf("[   NOTE   ] largest difference %g, at an edge %g\n", largest, edgeLargest);
    EXPECT_GT(interior, 300u);

    const std::array<double, 4> a = sumOver(splatted, size, 0, 0, size);
    const std::array<double, 4> b = sumOver(utility, size, 0, 0, size);

    for (std::size_t c = 0; c < 4; ++c) {
        ASSERT_GT(a[c], 0.) << "channel " << c;
        std::printf("[   NOTE   ] channel %d: ParticleRender sums to %.3f, Utility to %.3f (%+.2f %%)\n", int(c), a[c], b[c], 100. * (b[c] / a[c] - 1.));
        EXPECT_NEAR(a[c], b[c], 0.03 * a[c]) << "channel " << c;
    }
}
