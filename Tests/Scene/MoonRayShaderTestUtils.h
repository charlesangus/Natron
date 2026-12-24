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

#ifndef NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H
#define NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H

// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/plug/registry.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>

#include "Scene/ShaderRenderTestUtils.h"
#include "Tests/TestWatchdog.h"

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"

NATRON_NAMESPACE_ENTER

namespace MoonRayShaderTestUtils {
// A tilted grid of 48 x 48 quads, 4 x 4 units, with st running 0..1 along x and y, seen from /Cam
// at (0, 0, 10) under a distant light and a dim dome; the grid spans pixels 8..40 across a 48
// pixel frame.
const char* const kPlaneFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-shaders.usda";
// A closed 3 x 3 x 3 box at the origin, turned to show three faces, under the same camera and lights.
const char* const kBoxFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-shaders-box.usda";
using ShaderRenderTestUtils::DelegateWarnings;
using ShaderRenderTestUtils::kBox;
using ShaderRenderTestUtils::kCamera;
using ShaderRenderTestUtils::kMaterialPath;
using ShaderRenderTestUtils::kPlane;
using ShaderRenderTestUtils::kSamples;
using ShaderRenderTestUtils::kSize;
using ShaderRenderTestUtils::meanDifference;
using ShaderRenderTestUtils::pixelAt;

typedef ShaderRenderTestUtils::ShaderRender MoonRayRender;

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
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

// Renders with samples pixel samples, so that a render is quick and repeats exactly.
inline std::map<std::string, PXR_NS::VtValue>
pixelSamples(int samples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(samples);

    return settings;
}

// Prints the last messages MoonRay logged. Its render processes are Arras children, so one killed
// by a signal leaves only what Arras logged about it.
inline void
printMoonRayNotices(const std::vector<MoonRayAovs::Notice>& notices)
{
    const std::size_t kTail = 200;
    const std::size_t first = (notices.size() > kTail) ? (notices.size() - kTail) : 0;
    std::fprintf(stderr, "MoonRay log, last %zu of %zu messages:\n", notices.size() - first, notices.size());
    for (std::size_t i = first; i < notices.size(); ++i) {
        std::fprintf(stderr, "  [%d] %s\n", (int)notices[i].level, notices[i].text.c_str());
    }
    std::fflush(stderr);
}

class MoonRayShaderTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    MoonRayShaderTest()
        : ShaderRenderTest(kMoonRayRendererId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return pixelSamples(kSamples);
    }

    virtual void resetRenderer() OVERRIDE
    {
        ShaderRenderTest::resetRenderer();
        HydraRender::setRenderStatsForTests(_rendererId, PXR_NS::VtDictionary());
    }

    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        _log.reset(new MoonRayAovs::LogCapture);
        ShaderRenderTest::SetUp();
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("teardown");
        ShaderRenderTest::TearDown();
        reportMoonRayLog();
        _log.reset();
        _watchdog.stop();
    }

    // With the log captured, MoonRay prints nothing itself: a failed test, or a render process that
    // died of a signal, gets the log here.
    void reportMoonRayLog()
    {
        if (!_log) {
            return;
        }
        const std::vector<MoonRayAovs::Notice> notices = _log->notices();
        bool crashed = false;
        for (std::size_t i = 0; i < notices.size() && !crashed; ++i) {
            crashed = (notices[i].text.find("exited due to signal") != std::string::npos);
        }
        if (crashed || HasFailure()) {
            printMoonRayNotices(notices);
        }
    }

    std::unique_ptr<MoonRayAovs::LogCapture> _log;

    TestWatchdog _watchdog;
};
} // namespace MoonRayShaderTestUtils

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_MOONRAYSHADERTESTUTILS_H
