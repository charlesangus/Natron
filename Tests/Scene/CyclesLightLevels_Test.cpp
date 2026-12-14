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
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/ScenePayload.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
const char* const kMatchLightLevels = "natron:matchLightLevels";

std::map<std::string, PXR_NS::VtValue>
cyclesSettings(bool matchLightLevels)
{
    std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(64);
    settings[kMatchLightLevels] = PXR_NS::VtValue(matchLightLevels);

    return settings;
}
} // anon namespace

// With Match Light Levels on, Cycles lights the card as UsdLux says each light does, and as Storm
// and MoonRay do.
TEST(CyclesLightLevels, MatchedLevelsAgreeWithStormAndMoonRay)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const bool storm = stormOrSkip();
    const bool moonRay = moonRayOrSkip();
    const WhiteEnvironment environment;
    for (const LightCase& c : lightCases(environment.path())) {
        if (c.normalizedArea) {
            continue;
        }
        double cycles = 0.;
        if (!meanLevel(kRenderDelegateCyclesId, c.light, c.metersPerUnit, cyclesSettings(true), &cycles)) {
            continue;
        }
        std::printf("[          ] %s: Cycles %.4f, expected %.4f\n", c.name, cycles, c.expected);
        EXPECT_NEAR(c.expected, cycles, kTolerance * c.expected) << c.name;
        double level = 0.;
        if (storm && meanLevel(kRenderDelegateStormId, c.light, c.metersPerUnit, std::map<std::string, PXR_NS::VtValue>(), &level)) {
            std::printf("[          ] %s: Storm %.4f\n", c.name, level);
            EXPECT_NEAR(level, cycles, kTolerance * c.expected) << c.name << ": Cycles against Storm";
        }
        if (moonRay && c.moonRay && meanLevel(kMoonRayRendererId, c.light, c.metersPerUnit, moonRaySettings(), &level)) {
            std::printf("[          ] %s: MoonRay %.4f\n", c.name, level);
            EXPECT_NEAR(level, cycles, kTolerance * c.expected) << c.name << ": Cycles against MoonRay";
        }
    }
    HydraRender::releaseAllCpuEngines();
}

// With it off, the dome is pi brighter, as the delegate scales its radiance by the pi that turns the
// other lights' intensity into flux, and the distant light 4 times brighter, by the delegate's own
// factor, while the sphere, rect and disk lights, which already matched, are unchanged. A dome whose
// strength reached its direct light twice would show about 4.33 here, pi (1 + (pi - 1) ln(17) / 16):
// ln(17) / 16 is that direct light's share of the card's light under the power heuristic, for the
// cosine pdf of the BSDF against the uniform pdf of a white dome.
TEST(CyclesLightLevels, UnmatchedLevelsAreCyclesOwn)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const WhiteEnvironment environment;
    for (const LightCase& c : lightCases(environment.path())) {
        if (c.normalizedArea) {
            continue;
        }
        double matched = 0.;
        double unmatched = 0.;
        if (!meanLevel(kRenderDelegateCyclesId, c.light, c.metersPerUnit, cyclesSettings(true), &matched) || !meanLevel(kRenderDelegateCyclesId, c.light, c.metersPerUnit, cyclesSettings(false), &unmatched)) {
            continue;
        }
        ASSERT_GT(matched, 0.) << c.name;
        std::printf("[          ] %s: Cycles %.4f matched, %.4f unmatched\n", c.name, matched, unmatched);
        EXPECT_NEAR(c.unmatchedRatio, unmatched / matched, kTolerance * c.unmatchedRatio) << c.name;
    }
    HydraRender::releaseAllCpuEngines();
}
