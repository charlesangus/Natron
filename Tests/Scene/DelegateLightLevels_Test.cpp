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

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
void
expectUsdLuxLevels(const char* delegate,
                   const std::string& renderer,
                   const std::map<std::string, PXR_NS::VtValue>& settings)
{
    const ConstantEnvironment environment;
    const double metersPerUnits[] = { 1., 0.01 };
    for (const double metersPerUnit : metersPerUnits) {
        for (const LightCase& c : lightCases(environment.path(), metersPerUnit)) {
            double level = 0.;
            if (!meanLevel(renderer, c.light, c.metersPerUnit, settings, &level)) {
                continue;
            }
            std::printf("[          ] %s, %s, metersPerUnit %g: level %.4f, expected %.4f, ratio %.4f\n", delegate, c.name, c.metersPerUnit, level, c.expected, level / c.expected);
            EXPECT_NEAR(c.expected, level, kTolerance * c.expected) << delegate << ", " << c.name << ", metersPerUnit " << c.metersPerUnit;
        }
    }
    HydraRender::releaseAllCpuEngines();
}

// For each light case named in ratios, expects renderer to light the card that many times brighter
// under off than under on.
void
expectParityOffRatios(const char* delegate,
                      const std::string& renderer,
                      const std::map<std::string, PXR_NS::VtValue>& on,
                      const std::map<std::string, PXR_NS::VtValue>& off,
                      const std::map<std::string, double>& ratios)
{
    const ConstantEnvironment environment;
    std::size_t checked = 0;
    for (const LightCase& c : lightCases(environment.path(), 1.)) {
        std::map<std::string, double>::const_iterator ratio = ratios.find(c.name);
        if (ratio == ratios.end()) {
            continue;
        }
        ++checked;
        double matched = 0.;
        double unmatched = 0.;
        if (!meanLevel(renderer, c.light, c.metersPerUnit, on, &matched) || !meanLevel(renderer, c.light, c.metersPerUnit, off, &unmatched)) {
            continue;
        }
        ASSERT_GT(matched, 0.) << delegate << ", " << c.name;
        std::printf("[          ] %s, %s: %.4f with parity, %.4f without, ratio %.4f, expected %.4f\n", delegate, c.name, matched, unmatched, unmatched / matched, ratio->second);
        EXPECT_NEAR(ratio->second, unmatched / matched, kTolerance * ratio->second) << delegate << ", " << c.name;
    }
    EXPECT_EQ(ratios.size(), checked) << delegate;
    HydraRender::releaseAllCpuEngines();
}

std::map<std::string, PXR_NS::VtValue>
parity(std::map<std::string, PXR_NS::VtValue> settings,
       bool on)
{
    settings["natron:matchLightLevels"] = PXR_NS::VtValue(on);

    return settings;
}

std::map<std::string, PXR_NS::VtValue>
utilitySettings()
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));

    return settings;
}

const LightCase&
domeCase(const std::vector<LightCase>& cases)
{
    for (const LightCase& c : cases) {
        if (std::strcmp(c.name, "dome") == 0) {
            return c;
        }
    }
    ADD_FAILURE() << "lightCases() has no \"dome\" case";

    return cases.front();
}

/*
 * Under the white dome, expects renderer to shade the unbound card as it shades the card bound to
 * a UsdPreviewSurface at the fallback grey, and, unless it is Natron Utility, as Natron Utility
 * shades the unbound card.
 */
void
expectUnboundLevels(const char* delegate,
                    const std::string& renderer,
                    const std::map<std::string, PXR_NS::VtValue>& settings)
{
    const ConstantEnvironment environment;
    const std::vector<LightCase> cases = lightCases(environment.path());
    const LightCase& dome = domeCase(cases);
    double unbound = 0.;
    double surface = 0.;
    if (!meanLevel(renderer, dome.light, dome.metersPerUnit, settings, &unbound, eCardMaterialNone)
        || !meanLevel(renderer, dome.light, dome.metersPerUnit, settings, &surface, eCardMaterialPreviewSurface)) {
        HydraRender::releaseAllCpuEngines();

        return;
    }
    ASSERT_GT(surface, 0.) << delegate;
    std::printf("[          ] %s, unbound card: level %.4f, preview surface %.4f, ratio %.4f\n", delegate, unbound, surface, unbound / surface);
    EXPECT_NEAR(surface, unbound, kTolerance * surface) << delegate;
    if (renderer != kRenderDelegateUtilityId) {
        double utility = 0.;
        if (meanLevel(kRenderDelegateUtilityId, dome.light, dome.metersPerUnit, utilitySettings(), &utility, eCardMaterialNone)) {
            ASSERT_GT(utility, 0.) << delegate;
            std::printf("[          ] %s, unbound card: level %.4f, Natron Utility %.4f, ratio %.4f\n", delegate, unbound, utility, unbound / utility);
            EXPECT_NEAR(utility, unbound, kTolerance * utility) << delegate;
        }
    }
    HydraRender::releaseAllCpuEngines();
}

// Under the white dome, expects renderer to shade the unbound implicit Plane card as it shades the
// mesh card bound to a UsdPreviewSurface at the fallback grey.
void
expectUnboundImplicitLevels(const char* delegate,
                            const std::string& renderer,
                            const std::map<std::string, PXR_NS::VtValue>& settings)
{
    const ConstantEnvironment environment;
    const std::vector<LightCase> cases = lightCases(environment.path());
    const LightCase& dome = domeCase(cases);
    double unbound = 0.;
    double surface = 0.;
    if (!meanLevel(renderer, dome.light, dome.metersPerUnit, settings, &unbound, eCardMaterialNone, std::string(), nullptr, eCardShapePlane)
        || !meanLevel(renderer, dome.light, dome.metersPerUnit, settings, &surface, eCardMaterialPreviewSurface)) {
        HydraRender::releaseAllCpuEngines();

        return;
    }
    ASSERT_GT(surface, 0.) << delegate;
    std::printf("[          ] %s, unbound implicit plane: level %.4f, preview surface %.4f, ratio %.4f\n", delegate, unbound, surface, unbound / surface);
    EXPECT_NEAR(surface, unbound, kTolerance * surface) << delegate;
    HydraRender::releaseAllCpuEngines();
}

// Under the white dome, expects renderer to shade the unbound card's constant displayColor channel
// by channel as Natron Utility does.
void
expectUnboundDisplayColor(const char* delegate,
                          const std::string& renderer,
                          const std::map<std::string, PXR_NS::VtValue>& settings)
{
    const ConstantEnvironment environment;
    const std::vector<LightCase> cases = lightCases(environment.path());
    const LightCase& dome = domeCase(cases);
    const std::string color("(0.5, 0.25, 0.1)");
    double level = 0.;
    double channels[3] = { 0., 0., 0. };
    double utilityLevel = 0.;
    double utility[3] = { 0., 0., 0. };
    if (!meanLevel(renderer, dome.light, dome.metersPerUnit, settings, &level, eCardMaterialNone, color, channels)
        || !meanLevel(kRenderDelegateUtilityId, dome.light, dome.metersPerUnit, utilitySettings(), &utilityLevel, eCardMaterialNone, color, utility)) {
        HydraRender::releaseAllCpuEngines();

        return;
    }
    const char* names[3] = { "red", "green", "blue" };
    for (int c = 0; c < 3; ++c) {
        ASSERT_GT(utility[c], 0.) << delegate << ", " << names[c];
        std::printf("[          ] %s, unbound card with displayColor %s: %s %.4f, Natron Utility %.4f, ratio %.4f\n", delegate, color.c_str(), names[c], channels[c], utility[c], channels[c] / utility[c]);
        EXPECT_NEAR(utility[c], channels[c], kTolerance * utility[c]) << delegate << ", " << names[c];
    }
    HydraRender::releaseAllCpuEngines();
}

// Renders the card under owner at frame 1 with settings into *mean and whether the engine was made
// for it into *freshEngine; false after a gtest failure.
bool
renderCard(const void* owner,
           const PXR_NS::SdfLayerRefPtr& layer,
           double* mean,
           bool* freshEngine,
           const std::map<std::string, PXR_NS::VtValue>& settings = std::map<std::string, PXR_NS::VtValue>())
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
    request.renderer = kRenderDelegateStormId;
    request.settings = settings;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    if (!HydraRender::render(request, &result, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kSize * kSize * 4)) {
        ADD_FAILURE() << "Storm gave " << result.rgba.size() << " values for " << kSize << " x " << kSize << " pixels";

        return false;
    }
    double sum = 0.;
    for (std::size_t i = 0; i < result.rgba.size(); i += 4) {
        sum += double(result.rgba[i]) + double(result.rgba[i + 1]) + double(result.rgba[i + 2]);
    }
    *mean = sum / (3. * kSize * kSize);
    *freshEngine = result.trace.freshEngine;

    return true;
}
} // anon namespace

TEST(DelegateLightLevels, StormMatchesUsdLux)
{
    if (!stormOrSkip()) {
        return;
    }
    expectUsdLuxLevels("Storm", kRenderDelegateStormId, std::map<std::string, PXR_NS::VtValue>());
}

TEST(DelegateLightLevels, CyclesMatchesUsdLux)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUsdLuxLevels("Cycles", kRenderDelegateCyclesId, cyclesSettings(true));
}

TEST(DelegateLightLevels, MoonRayMatchesUsdLux)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectUsdLuxLevels("MoonRay", kMoonRayRendererId, moonRaySettings());
}

TEST(DelegateLightLevels, StormNormalizeEditedOnTheLiveStageScalesTheLevelOnTheSameEngine)
{
    if (!stormOrSkip()) {
        return;
    }
    const ConstantEnvironment environment;
    const std::vector<LightCase> cases = lightCases(environment.path(), 1.);
    const LightCase* normalized = nullptr;
    for (const LightCase& c : cases) {
        if (std::strcmp(c.name, "normalized sphere") == 0) {
            normalized = &c;
        }
    }
    ASSERT_FALSE(normalized == nullptr);

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString(litCard(normalized->light, 1.)));
    static const int owner = 0;
    double before = 0.;
    double after = 0.;
    bool firstFresh = false;
    bool secondFresh = true;
    ASSERT_TRUE(renderCard(&owner, layer, &before, &firstFresh));
    std::string error;
    ASSERT_TRUE(SceneWriteBarrier::runExclusive([&]() {
        layer->SetField(PXR_NS::SdfPath("/World/Bulb.inputs:normalize"), PXR_NS::SdfFieldKeys->Default, PXR_NS::VtValue(false));
    },
                                                &error))
        << error;
    ASSERT_TRUE(renderCard(&owner, layer, &after, &secondFresh));
    HydraRender::release(&owner);
    HydraRender::releaseAllCpuEngines();

    EXPECT_TRUE(firstFresh);
    EXPECT_FALSE(secondFresh);
    EXPECT_NEAR(normalized->expected, before, kTolerance * normalized->expected);
    EXPECT_NEAR(normalized->expected * normalized->area, after, kTolerance * normalized->expected * normalized->area);
}

// Without Light Unit Parity, Storm lights a normalized sphere light by its intensity over the area
// of a disk of its radius, not of the sphere, so 4 times brighter; it lights the others as before.
TEST(DelegateLightLevels, StormParityOffPassesLightValuesUnchanged)
{
    if (!stormOrSkip()) {
        return;
    }
    const std::map<std::string, PXR_NS::VtValue> none;
    expectParityOffRatios("Storm", kRenderDelegateStormId, parity(none, true), parity(none, false),
                          { { "normalized sphere", 4. }, { "normalized sphere of radius 4", 4. }, { "sphere", 1. }, { "normalized rect", 1. }, { "normalized distant", 1. } });
}

// Without it, MoonRay lights a normalized distant light pi times brighter, and divides a normalized
// area light's intensity by pi and by its default scene_scale, 0.01, squared as well as by its area.
TEST(DelegateLightLevels, MoonRayParityOffPassesLightValuesUnchanged)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const double area = 1. / (M_PI * 0.01 * 0.01);
    expectParityOffRatios("MoonRay", kMoonRayRendererId, parity(moonRaySettings(), true), parity(moonRaySettings(), false),
                          { { "normalized distant", M_PI }, { "normalized sphere", area }, { "normalized rect", area }, { "normalized disk", area }, { "distant", 1. }, { "sphere", 1. } });
}

// Turned off on a live Storm engine, the normalized sphere light brightens on that engine.
TEST(DelegateLightLevels, StormParityOffOnTheSameEngineScalesTheNormalizedSphere)
{
    if (!stormOrSkip()) {
        return;
    }
    const ConstantEnvironment environment;
    const std::vector<LightCase> cases = lightCases(environment.path(), 1.);
    const LightCase* normalized = nullptr;
    for (const LightCase& c : cases) {
        if (std::strcmp(c.name, "normalized sphere") == 0) {
            normalized = &c;
        }
    }
    ASSERT_FALSE(normalized == nullptr);

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString(litCard(normalized->light, 1.)));
    const std::map<std::string, PXR_NS::VtValue> none;
    static const int owner = 0;
    double matched = 0.;
    double unmatched = 0.;
    double rematched = 0.;
    bool firstFresh = false;
    bool secondFresh = true;
    bool thirdFresh = true;
    ASSERT_TRUE(renderCard(&owner, layer, &matched, &firstFresh, parity(none, true)));
    ASSERT_TRUE(HydraRender::setEngineSetting(&owner, "natron:matchLightLevels", PXR_NS::VtValue(false)));
    ASSERT_TRUE(renderCard(&owner, layer, &unmatched, &secondFresh, parity(none, false)));
    ASSERT_TRUE(HydraRender::setEngineSetting(&owner, "natron:matchLightLevels", PXR_NS::VtValue(true)));
    ASSERT_TRUE(renderCard(&owner, layer, &rematched, &thirdFresh, parity(none, true)));
    HydraRender::release(&owner);
    HydraRender::releaseAllCpuEngines();

    EXPECT_TRUE(firstFresh);
    EXPECT_FALSE(secondFresh);
    EXPECT_FALSE(thirdFresh);
    EXPECT_NEAR(normalized->expected, matched, kTolerance * normalized->expected);
    EXPECT_NEAR(4. * normalized->expected, unmatched, kTolerance * 4. * normalized->expected);
    EXPECT_NEAR(normalized->expected, rematched, kTolerance * normalized->expected);
}

TEST(DelegateLightLevels, StormShadesUnboundGeometryAsTheFallbackSurface)
{
    if (!stormOrSkip()) {
        return;
    }
    expectUnboundLevels("Storm", kRenderDelegateStormId, std::map<std::string, PXR_NS::VtValue>());
}

TEST(DelegateLightLevels, CyclesShadesUnboundGeometryAsTheFallbackSurface)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUnboundLevels("Cycles", kRenderDelegateCyclesId, cyclesSettings(true));
}

TEST(DelegateLightLevels, MoonRayShadesUnboundGeometryAsTheFallbackSurface)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectUnboundLevels("MoonRay", kMoonRayRendererId, moonRaySettings());
}

TEST(DelegateLightLevels, StormShadesUnboundImplicitShapesAsTheFallbackSurface)
{
    if (!stormOrSkip()) {
        return;
    }
    expectUnboundImplicitLevels("Storm", kRenderDelegateStormId, std::map<std::string, PXR_NS::VtValue>());
}

TEST(DelegateLightLevels, CyclesShadesUnboundImplicitShapesAsTheFallbackSurface)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUnboundImplicitLevels("Cycles", kRenderDelegateCyclesId, cyclesSettings(true));
}

TEST(DelegateLightLevels, MoonRayShadesUnboundImplicitShapesAsTheFallbackSurface)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectUnboundImplicitLevels("MoonRay", kMoonRayRendererId, moonRaySettings());
}

TEST(DelegateLightLevels, NatronUtilityShadesUnboundGeometryAsTheFallbackSurface)
{
    expectUnboundLevels("Natron Utility", kRenderDelegateUtilityId, utilitySettings());
}

TEST(DelegateLightLevels, StormShadesUnboundDisplayColorAsNatronUtility)
{
    if (!stormOrSkip()) {
        return;
    }
    expectUnboundDisplayColor("Storm", kRenderDelegateStormId, std::map<std::string, PXR_NS::VtValue>());
}

TEST(DelegateLightLevels, CyclesShadesUnboundDisplayColorAsNatronUtility)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUnboundDisplayColor("Cycles", kRenderDelegateCyclesId, cyclesSettings(true));
}

TEST(DelegateLightLevels, MoonRayShadesUnboundDisplayColorAsNatronUtility)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectUnboundDisplayColor("MoonRay", kMoonRayRendererId, moonRaySettings());
}
