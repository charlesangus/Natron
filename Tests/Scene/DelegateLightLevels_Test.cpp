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
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
// The level over the expected one that Cycles gives a sphere light in a centimetre stage.
const double kCyclesCentimetreSphereFactor = 1.;

// A light whose level a delegate renders as a fixed multiple of UsdLux's. The test asserts the
// deviation is still there, so removing it means deleting its row.
struct KnownDeviation {
    const char* delegate;
    const char* lightCase;
    // 0 for a stage of any metersPerUnit.
    double metersPerUnit;
    double factor;
};

const KnownDeviation kKnownDeviations[] = {
    { "MoonRay", "normalized distant", 0., M_PI },
    { "Storm", "normalized sphere", 0., 4. },
    { "Storm", "normalized sphere of radius 4", 0., 4. },
    { "Cycles", "sphere", 0.01, kCyclesCentimetreSphereFactor },
};

double
knownFactor(const char* delegate, const LightCase& c)
{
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
