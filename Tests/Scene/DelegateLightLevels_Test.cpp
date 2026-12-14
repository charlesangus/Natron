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
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
// A light whose level a delegate renders as a fixed multiple of UsdLux's. The test asserts the
// deviation is still there, so removing it means deleting its row.
struct KnownDeviation {
    const char* delegate;
    const char* lightCase;
    // 0 for a stage of any metersPerUnit.
    double metersPerUnit;
    double factor;
};

// MoonRay ignores normalize on area lights; this is the measured, shape-independent deviation, to be removed when fixed.
constexpr double kMoonRayNormalizedAreaFactor = 3170.5;

const KnownDeviation kKnownDeviations[] = {
    { "MoonRay", "normalized distant", 0., M_PI },
};

double
knownFactor(const char* delegate, const LightCase& c)
{
    if ((std::strcmp(delegate, "MoonRay") == 0) && c.normalizedArea) {
        return kMoonRayNormalizedAreaFactor;
    }
    for (const KnownDeviation& d : kKnownDeviations) {
        if ((std::strcmp(d.delegate, delegate) == 0) && (std::strcmp(d.lightCase, c.name) == 0) && ((d.metersPerUnit == 0.) || (d.metersPerUnit == c.metersPerUnit))) {
            return d.factor;
        }
    }

    return 1.;
}

void
expectUsdLuxLevels(const char* delegate,
                   const std::string& renderer,
                   const std::map<std::string, PXR_NS::VtValue>& settings)
{
    const WhiteEnvironment environment;
    const double metersPerUnits[] = { 1., 0.01 };
    for (const double metersPerUnit : metersPerUnits) {
        for (const LightCase& c : lightCases(environment.path(), metersPerUnit)) {
            double level = 0.;
            if (!meanLevel(renderer, c.light, c.metersPerUnit, settings, &level)) {
                continue;
            }
            const double factor = knownFactor(delegate, c);
            std::printf("[          ] %s, %s, metersPerUnit %g: level %.4f, expected %.4f, ratio %.4f, pinned factor %.4f\n", delegate, c.name, c.metersPerUnit, level, c.expected, level / c.expected, factor);
            EXPECT_NEAR(c.expected * factor, level, kTolerance * c.expected * factor) << delegate << ", " << c.name << ", metersPerUnit " << c.metersPerUnit;
        }
    }
    HydraRender::releaseAllCpuEngines();
}
// Renders the card under owner at frame 1 into *mean and whether the engine was made for it into
// *freshEngine; false after a gtest failure.
bool
renderCard(const void* owner,
           const PXR_NS::SdfLayerRefPtr& layer,
           double* mean,
           bool* freshEngine)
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
    const WhiteEnvironment environment;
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
