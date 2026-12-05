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

#include "Global/Macros.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/OverlayWarpBench.h"

NATRON_NAMESPACE_USING

// Runs the overlay warp bench over each chain as a correctness check: every approach once over a
// single shape. NATRON_OVERLAY_WARP_BENCH=1 times it in full instead, and NATRON_TEST_REQUIRE_GL=1
// fails a case that falls back to c_emulated.

namespace {

bool
envIsOn(const char* name)
{
    const char* v = std::getenv(name);

    return v && *v && (std::strcmp(v, "0") != 0);
}

OverlayWarpBench::Options
testOptions()
{
    OverlayWarpBench::Options options;

    options.full = envIsOn("NATRON_OVERLAY_WARP_BENCH");
    options.forceGLRendering = true;
    options.requireGL = envIsOn("NATRON_TEST_REQUIRE_GL");

    return options;
}
} // namespace

class OverlayWarpBenchTest
    : public BaseTest {
protected:
    void runCase(const std::string& chain)
    {
        static bool hostReported = false;
        const OverlayWarpBench::Options options = testOptions();

        if (!hostReported) {
            hostReported = true;
            OverlayWarpBench::reportHost(options);
        }
        const std::vector<std::string> failures = OverlayWarpBench::runChain(getApp(), chain, options);
        for (const std::string& f : failures) {
            ADD_FAILURE() << f;
        }
    }
};

TEST_F(OverlayWarpBenchTest, LensDistortion)
{
    runCase("lens");
}

TEST_F(OverlayWarpBenchTest, SplineWarp)
{
    runCase("spline");
}

TEST_F(OverlayWarpBenchTest, STMap)
{
    runCase("stmap");
}

TEST_F(OverlayWarpBenchTest, AllThreeChained)
{
    runCase("all");
}
