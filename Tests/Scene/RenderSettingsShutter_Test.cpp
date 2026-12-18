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

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/plug/registry.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ScenePayload.h"
#include "ShutterTestRender.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
// The cube is about ten pixels a world unit across at this size, and moves one unit within the
// override's half-frame shutter.
constexpr int kWidth = 64;
constexpr int kHeight = 48;
constexpr double kSpeed = 2.;
// How far apart, in partly covered pixels, two delegates' blur of the same motion may be over their
// still renders: their sampling differs, which moves where each trail's faint tail crosses 5%.
constexpr int kDelegateTolerance = 6;

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
bool
moonRayOrSkip()
{
    if (PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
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

// Fixed sampling for every engine of renderer while a test runs.
class FixedRendererSettings {
public:
    FixedRendererSettings(const std::string& renderer,
                          const std::map<std::string, VtValue>& settings)
        : _renderer(renderer)
    {
        HydraRender::setRendererSettings(_renderer, settings);
    }

    ~FixedRendererSettings()
    {
        HydraRender::setRendererSettings(_renderer, std::map<std::string, VtValue>());
        HydraRender::releaseAllCpuEngines();
    }

private:
    std::string _renderer;
};

// The partly covered pixels along the motion of one delegate's render.
struct Widths {
    // The camera's closed shutter alone.
    int still;
    // The render settings' open override on that camera.
    int overridden;
    // The override with Disable Motion Blur on too.
    int disabled;
};
} // anon namespace

class RenderSettingsShutterTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        HydraRender::releaseAllCpuEngines();
        BaseTest::TearDown();
    }

    // A camera node with a closed shutter feeding a render settings node that chooses it as its
    // Camera, whose override opens it from -0.25 to 0.25; renderer renders the moving cube through it.
    // False after a gtest failure.
    bool measure(const std::string& renderer,
                 const std::map<std::string, VtValue>& settings,
                 Widths* widths)
    {
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        NodePtr renderSettings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        if (!camera || !renderSettings) {
            ADD_FAILURE() << "the camera or render settings node is not registered";

            return false;
        }
        if (!ShutterTestRender::setUpCamera(camera, 0., 0.)) {
            return false;
        }
        if (!renderSettings->connectInput(camera, 0)) {
            ADD_FAILURE() << "the render settings node does not take the camera";

            return false;
        }
        KnobChoice* cameraKnob = dynamic_cast<KnobChoice*>(renderSettings->getKnobByName(kUSDRenderSettingsParamCamera).get());
        KnobBool* overrideShutter = dynamic_cast<KnobBool*>(renderSettings->getKnobByName(kUSDRenderSettingsParamOverrideShutter).get());
        KnobDouble* shutterOpen = ShutterTestRender::doubleKnob(renderSettings, kUSDRenderSettingsParamShutterOpen);
        KnobDouble* shutterClose = ShutterTestRender::doubleKnob(renderSettings, kUSDRenderSettingsParamShutterClose);
        KnobBool* disableMotionBlur = dynamic_cast<KnobBool*>(renderSettings->getKnobByName(kUSDRenderSettingsParamDisableMotionBlur).get());
        if (!cameraKnob || !overrideShutter || !shutterOpen || !shutterClose || !disableMotionBlur) {
            ADD_FAILURE() << "the render settings node lacks a camera or shutter knob";

            return false;
        }
        cameraKnob->setActiveEntry(ChoiceOption(ShutterTestRender::kCamera, ShutterTestRender::kCamera, ""));
        const std::string body = ShutterTestRender::movingCube(kSpeed);
        const auto renderWidth = [&](int* width) {
            ScenePayload scene;
            if (!ShutterTestRender::evaluateNode(renderSettings, &scene)) {
                return false;
            }
            std::vector<float> rgba;
            if (!ShutterTestRender::renderThroughCamera(scene, body, renderer, settings, kWidth, kHeight, &rgba)) {
                return false;
            }
            *width = ShutterTestRender::partlyCoveredAlongX(rgba, kWidth, kHeight);

            return true;
        };

        if (!renderWidth(&widths->still)) {
            return false;
        }
        overrideShutter->setValue(true);
        shutterOpen->setValue(-0.25);
        shutterClose->setValue(0.25);
        if (!renderWidth(&widths->overridden)) {
            return false;
        }
        disableMotionBlur->setValue(true);
        if (!renderWidth(&widths->disabled)) {
            return false;
        }
        std::printf("[  WIDTHS  ] %s still %d, overridden %d, disabled %d\n", renderer.c_str(), widths->still, widths->overridden, widths->disabled);

        return true;
    }
};

// One shutter override on the render settings widens a moving cube's blur over its still render by
// about the same width in Cycles, MoonRay and Natron Utility though the camera's own shutter is
// closed, and Disable Motion Blur makes each sharp again. A delegate that is not installed is
// skipped.
TEST_F(RenderSettingsShutterTest, OneOverrideBlursEveryDelegateTheSameWay)
{
    std::map<std::string, int> blurred;
    {
        Widths widths;
        ASSERT_TRUE(measure(kRenderDelegateUtilityId, ShutterTestRender::utilitySettings(16), &widths));
        EXPECT_LE(widths.still, 2) << "Natron Utility blurs through the closed camera";
        EXPECT_GE(widths.overridden, widths.still + 4) << "Natron Utility does not follow the override";
        EXPECT_LE(widths.disabled, widths.still + 1) << "Natron Utility blurs with Disable Motion Blur on";
        blurred[kRenderDelegateUtilityId] = widths.overridden - widths.still;
    }
    if (CyclesTestUtils::cyclesOrSkip()) {
        const FixedRendererSettings sampling(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
        Widths widths;
        ASSERT_TRUE(measure(kRenderDelegateCyclesId, std::map<std::string, VtValue>(), &widths));
        EXPECT_LE(widths.still, 2) << "Cycles blurs through the closed camera";
        EXPECT_GE(widths.overridden, widths.still + 4) << "Cycles does not follow the override";
        EXPECT_LE(widths.disabled, widths.still + 1) << "Cycles blurs with Disable Motion Blur on";
        blurred[kRenderDelegateCyclesId] = widths.overridden - widths.still;
    }
    if (moonRayOrSkip()) {
        std::map<std::string, VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = VtValue(16);
        // MoonRay's default cubic B-spline, three pixels wide, would spread each sharp edge of the
        // still render over three pixels of partial alpha.
        settings["moonray:sceneVariable:pixel_filter"] = VtValue(TfToken("box"));
        settings["moonray:sceneVariable:pixel_filter_width"] = VtValue(1.f);
        const FixedRendererSettings sampling(kMoonRayRendererId, settings);
        Widths widths;
        ASSERT_TRUE(measure(kMoonRayRendererId, std::map<std::string, VtValue>(), &widths));
        EXPECT_LE(widths.still, 2) << "MoonRay blurs through the closed camera";
        EXPECT_GE(widths.overridden, widths.still + 4) << "MoonRay does not follow the override";
        EXPECT_LE(widths.disabled, widths.still + 1) << "MoonRay blurs with Disable Motion Blur on";
        blurred[kMoonRayRendererId] = widths.overridden - widths.still;
    }

    for (std::map<std::string, int>::const_iterator a = blurred.begin(); a != blurred.end(); ++a) {
        for (std::map<std::string, int>::const_iterator b = a; b != blurred.end(); ++b) {
            EXPECT_LE(std::abs(a->second - b->second), kDelegateTolerance) << a->first << " widens its blur by " << a->second << " pixels, " << b->first << " by " << b->second;
        }
    }
}
