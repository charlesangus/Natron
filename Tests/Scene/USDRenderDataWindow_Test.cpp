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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/base/plug/registry.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const char* const kCamera = "/World/Cam";
const int kWidth = 96;
const int kHeight = 64;

// Every edge falls inside a pixel at kWidth x kHeight (25.92, 12.8, 76.8, 51.2), so each rounds
// outward. The window holds part of the box, part of the ball and background.
const double kWindow[4] = { 0.27, 0.2, 0.8, 0.8 };
const RectI kWindowPixels(25, 12, 77, 52);
// Overscan past the left and right edges, where the reference scene has no geometry.
const double kOverscan[4] = { -0.1, 0., 1.1, 1. };
const RectI kOverscanPixels(-10, 0, 106, kHeight);

/**
 * Storm is held to its golden tolerance: GL rasterises the cropped camera framing's edges with its own
 * rounding, so a pixel differs when a channel is off by more than kStormChannelTolerance, at most
 * kStormDifferingFraction of them may, and the mean colour difference stays below
 * kStormMeanTolerance.
 **/
const float kStormChannelTolerance = 0.02f;
const float kStormDepthTolerance = 0.01f;
const double kStormDifferingFraction = 0.005;
const double kStormMeanTolerance = 0.002;

/**
 * The path tracers seed their samples from a pixel's place in the buffer they render, which the
 * window moves, so the noise and the subpixel jitter differ pixel by pixel even with a fixed seed.
 * They are compared per prim instead: how many pixels each covers, where their centroid lies and
 * their mean colour. A window that renders a shifted view moves the centroids by its shift; the
 * jitter moves them by a small fraction of a pixel.
 **/
const double kTracerCountFraction = 0.05;
const int kTracerCountSlack = 4;
const int kTracerMinCountForShape = 20;
const double kTracerCentroidTolerance = 0.35;
const double kTracerMeanTolerance = 0.05;

const int kCyclesSamples = 16;
const int kMoonRaySamples = 4;

enum DelegateEnum {
    eDelegateStorm,
    eDelegateCycles,
    eDelegateMoonRay
};

const char*
rendererIdOf(DelegateEnum delegate)
{
    switch (delegate) {
    case eDelegateStorm:
        return kRenderDelegateStormId;
    case eDelegateCycles:
        return kRenderDelegateCyclesId;
    case eDelegateMoonRay:
        return kMoonRayRendererId;
    }

    return "";
}

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_GL=1 turns that skip into a failure.
bool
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

// NATRON_TEST_REQUIRE_MOONRAY=1 turns the skip into a failure.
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

bool
delegateOrSkip(DelegateEnum delegate)
{
    switch (delegate) {
    case eDelegateStorm:
        return stormOrSkip();
    case eDelegateCycles:
        return CyclesTestUtils::cyclesOrSkip();
    case eDelegateMoonRay:
        return moonRayOrSkip();
    }

    return false;
}

std::map<std::string, PXR_NS::VtValue>
fixedSettings(DelegateEnum delegate)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    if (delegate == eDelegateCycles) {
        settings = CyclesTestUtils::fixedSampling(kCyclesSamples);
    } else if (delegate == eDelegateMoonRay) {
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(kMoonRaySamples);
    }

    return settings;
}

std::uint32_t
bitsOf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    return bits;
}

std::list<ImageLayerDesc>
colourDepthAndIds()
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(ImageLayerDesc("depth", std::vector<std::string>(1, "Z")));
    layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));

    return layers;
}

// Channel c of plane at pixel (x, y), in the bottom-up pixels of the format.
float
valueAt(const RenderedPlane& plane,
        int x,
        int y,
        int c)
{
    const std::size_t channels = plane.channels.size();
    const std::size_t index = ((std::size_t)(y - plane.window.y1) * (std::size_t)plane.window.width() + (std::size_t)(x - plane.window.x1)) * channels + (std::size_t)c;

    return plane.pixels[index];
}

bool
sameDepth(float a,
          float b)
{
    if (std::isinf(a) || std::isinf(b)) {
        return std::isinf(a) && std::isinf(b) && ((a > 0.f) == (b > 0.f));
    }

    return std::fabs(a - b) <= kStormDepthTolerance;
}

void
expectStormPixelsMatch(const std::vector<RenderedPlane>& full,
                       const std::vector<RenderedPlane>& windowed,
                       const RectI& region)
{
    int differing = 0;
    double sum = 0.;
    for (int y = region.y1; y < region.y2; ++y) {
        for (int x = region.x1; x < region.x2; ++x) {
            bool differs = false;
            for (int c = 0; c < 4; ++c) {
                const float d = std::fabs(valueAt(full[0], x, y, c) - valueAt(windowed[0], x, y, c));
                sum += d;
                differs = differs || (d > kStormChannelTolerance);
            }
            differs = differs || !sameDepth(valueAt(full[1], x, y, 0), valueAt(windowed[1], x, y, 0));
            differs = differs || (bitsOf(valueAt(full[2], x, y, 0)) != bitsOf(valueAt(windowed[2], x, y, 0)));
            if (differs) {
                ++differing;
            }
        }
    }
    const double pixels = (double)region.width() * (double)region.height();
    EXPECT_LE((double)differing, kStormDifferingFraction * pixels) << differing << " of " << pixels << " pixels differ from the full render";
    EXPECT_LE(sum / (pixels * 4.), kStormMeanTolerance) << "mean difference from the full render";
}

struct PrimCoverage {
    int count = 0;
    double sumX = 0.;
    double sumY = 0.;
    double sumRGB[3] = { 0., 0., 0. };
};

std::map<std::uint32_t, PrimCoverage>
coverageByPrim(const std::vector<RenderedPlane>& planes,
               const RectI& region)
{
    std::map<std::uint32_t, PrimCoverage> prims;
    for (int y = region.y1; y < region.y2; ++y) {
        for (int x = region.x1; x < region.x2; ++x) {
            PrimCoverage& prim = prims[bitsOf(valueAt(planes[2], x, y, 0))];
            ++prim.count;
            prim.sumX += x;
            prim.sumY += y;
            for (int c = 0; c < 3; ++c) {
                prim.sumRGB[c] += valueAt(planes[0], x, y, c);
            }
        }
    }

    return prims;
}

void
expectTracerPrimsMatch(const std::vector<RenderedPlane>& full,
                       const std::vector<RenderedPlane>& windowed,
                       const RectI& region)
{
    const std::map<std::uint32_t, PrimCoverage> expected = coverageByPrim(full, region);
    const std::map<std::uint32_t, PrimCoverage> actual = coverageByPrim(windowed, region);
    EXPECT_GE(expected.size(), 2u) << "the compared region shows no prim, so it tests nothing";
    for (std::map<std::uint32_t, PrimCoverage>::const_iterator it = expected.begin(); it != expected.end(); ++it) {
        const PrimCoverage& want = it->second;
        std::map<std::uint32_t, PrimCoverage>::const_iterator found = actual.find(it->first);
        const int got = (found == actual.end()) ? 0 : found->second.count;
        EXPECT_LE(std::abs(got - want.count), std::max(kTracerCountSlack, (int)(kTracerCountFraction * want.count))) << "prim id " << it->first << " covers " << got << " pixels, " << want.count << " in the full render";
        if ((found == actual.end()) || (want.count < kTracerMinCountForShape) || (got < kTracerMinCountForShape)) {
            continue;
        }
        const PrimCoverage& have = found->second;
        EXPECT_NEAR(want.sumX / want.count, have.sumX / have.count, kTracerCentroidTolerance) << "prim id " << it->first << " centroid x";
        EXPECT_NEAR(want.sumY / want.count, have.sumY / have.count, kTracerCentroidTolerance) << "prim id " << it->first << " centroid y";
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(want.sumRGB[c] / want.count, have.sumRGB[c] / have.count, kTracerMeanTolerance) << "prim id " << it->first << " mean channel " << c;
        }
    }
    for (std::map<std::uint32_t, PrimCoverage>::const_iterator it = actual.begin(); it != actual.end(); ++it) {
        if (expected.find(it->first) == expected.end()) {
            EXPECT_LE(it->second.count, kTracerCountSlack) << "prim id " << it->first << " is not in the full render's region";
        }
    }
}
} // anon namespace

class USDRenderDataWindowTest
    : public BaseTest,
      public ::testing::WithParamInterface<DelegateEnum> {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        if (GetParam() != eDelegateStorm) {
            HydraRender::setRendererSettings(rendererIdOf(GetParam()), fixedSettings(GetParam()));
        }
    }

    virtual void TearDown() OVERRIDE
    {
        if (GetParam() != eDelegateStorm) {
            HydraRender::setRendererSettings(rendererIdOf(GetParam()), std::map<std::string, PXR_NS::VtValue>());
        }
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    static bool selectRenderer(KnobChoice* knob,
                               const std::string& id)
    {
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                knob->setValue((int)i);

                return true;
            }
        }

        return false;
    }

    /**
     * The fixture read by a USDRead into a USDRenderSettings framing its camera at kWidth x kHeight
     * with window as its Data Window, into a USDRender set to the delegate under test. Returns the
     * USDRender once its settings have been read, null after a gtest failure.
     **/
    NodePtr createGraph(const double window[4])
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!reader || !settings || !node) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamRenderer).get());
        KnobDouble* dataWindow = dynamic_cast<KnobDouble*>(settings->getKnobByName(kUSDRenderSettingsParamDataWindow).get());
        if (!file || !renderer || !dataWindow) {
            ADD_FAILURE() << "USDRead, USDRender or USDRenderSettings lacks a knob";

            return NodePtr();
        }
        file->setValue(std::string(kFixture));
        if (!selectRenderer(renderer, rendererIdOf(GetParam()))) {
            ADD_FAILURE() << "the Renderer menu has no " << rendererIdOf(GetParam());

            return NodePtr();
        }
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kWidth, kHeight)) {
            return NodePtr();
        }
        for (int i = 0; i < 4; ++i) {
            dataWindow->setValue(window[i], ViewSpec::all(), i);
        }
        connectNodes(reader, settings, 0, true);
        connectNodes(settings, node, 0, true);

        USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
        if (!render) {
            ADD_FAILURE() << "the USDRender node has no USDRender effect";

            return NodePtr();
        }
        // The settings are read off the main thread, which is given a provisional summary, the full
        // format, until a worker has read them.
        std::string error;
        const bool known = std::async(std::launch::async, [render, &error]() {
            std::string id;

            return render->activeRenderer(1., ViewIdx(0), &id, &error); }).get();
        if (!known) {
            ADD_FAILURE() << error;

            return NodePtr();
        }
        if (!render->waitForSettingsReads(10000)) {
            ADD_FAILURE() << "the render settings were not read within 10 s";

            return NodePtr();
        }

        return node;
    }

    // Renders node's colour, depth and primId planes over roi. False after a gtest failure.
    static bool renderPlanes(const NodePtr& node,
                             const RectI& roi,
                             std::vector<RenderedPlane>* planes)
    {
        std::string error;
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, roi, colourDepthAndIds(), planes, &error);
        EXPECT_TRUE(ok) << error;
        EXPECT_FALSE(node->hasPersistentMessage());
        if (!ok) {
            return false;
        }
        const std::size_t pixels = (std::size_t)roi.width() * (std::size_t)roi.height();
        if ((planes->size() != 3) || ((*planes)[0].pixels.size() != pixels * 4) || ((*planes)[1].pixels.size() != pixels) || ((*planes)[2].pixels.size() != pixels)) {
            ADD_FAILURE() << "the planes do not cover the region rendered";

            return false;
        }
        for (const RenderedPlane& plane : *planes) {
            if ((plane.window.x1 != roi.x1) || (plane.window.y1 != roi.y1) || (plane.window.x2 != roi.x2) || (plane.window.y2 != roi.y2)) {
                ADD_FAILURE() << "a plane's window is not the region rendered";

                return false;
            }
        }

        return true;
    }

    void expectMatchesFullRender(const std::vector<RenderedPlane>& full,
                                 const std::vector<RenderedPlane>& windowed,
                                 const RectI& region) const
    {
        if (GetParam() == eDelegateStorm) {
            expectStormPixelsMatch(full, windowed, region);
        } else {
            expectTracerPrimsMatch(full, windowed, region);
        }
    }

    static void expectRegionOfDefinition(const NodePtr& node,
                                         const RectI& expected)
    {
        USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
        ASSERT_NE(render, nullptr);
        RectD rod;
        ASSERT_EQ(eStatusOK, render->getRegionOfDefinition(node->getHashValue(), 1., RenderScale::identity, ViewIdx(0), &rod));
        EXPECT_DOUBLE_EQ((double)expected.x1, rod.x1);
        EXPECT_DOUBLE_EQ((double)expected.y1, rod.y1);
        EXPECT_DOUBLE_EQ((double)expected.x2, rod.x2);
        EXPECT_DOUBLE_EQ((double)expected.y2, rod.y2);
    }
};

TEST_P(USDRenderDataWindowTest, AWindowWithFractionalEdgesRendersACropOfTheFullRender)
{
    if (!delegateOrSkip(GetParam())) {
        return;
    }
    const double fullWindow[4] = { 0., 0., 1., 1. };
    NodePtr fullNode = createGraph(fullWindow);
    ASSERT_NE(fullNode, nullptr);
    std::vector<RenderedPlane> full;
    ASSERT_TRUE(renderPlanes(fullNode, RectI(0, 0, kWidth, kHeight), &full));

    NodePtr windowNode = createGraph(kWindow);
    ASSERT_NE(windowNode, nullptr);
    expectRegionOfDefinition(windowNode, kWindowPixels);
    std::vector<RenderedPlane> windowed;
    ASSERT_TRUE(renderPlanes(windowNode, kWindowPixels, &windowed));

    expectMatchesFullRender(full, windowed, kWindowPixels);
}

TEST_P(USDRenderDataWindowTest, AnOverscanWindowIsEmptyPastTheFormatAndACropInsideIt)
{
    if (!delegateOrSkip(GetParam())) {
        return;
    }
    const double fullWindow[4] = { 0., 0., 1., 1. };
    NodePtr fullNode = createGraph(fullWindow);
    ASSERT_NE(fullNode, nullptr);
    std::vector<RenderedPlane> full;
    ASSERT_TRUE(renderPlanes(fullNode, RectI(0, 0, kWidth, kHeight), &full));

    NodePtr overscanNode = createGraph(kOverscan);
    ASSERT_NE(overscanNode, nullptr);
    expectRegionOfDefinition(overscanNode, kOverscanPixels);
    std::vector<RenderedPlane> overscan;
    ASSERT_TRUE(renderPlanes(overscanNode, kOverscanPixels, &overscan));

    int covered = 0;
    for (int y = kOverscanPixels.y1; y < kOverscanPixels.y2; ++y) {
        for (int x = kOverscanPixels.x1; x < kOverscanPixels.x2; ++x) {
            if ((x >= 0) && (x < kWidth)) {
                continue;
            }
            const bool empty = (valueAt(overscan[0], x, y, 3) == 0.f) && (bitsOf(valueAt(overscan[2], x, y, 0)) == 0u);
            covered += empty ? 0 : 1;
        }
    }
    EXPECT_EQ(0, covered) << "pixels past the format are covered";

    expectMatchesFullRender(full, overscan, RectI(0, 0, kWidth, kHeight));
}

INSTANTIATE_TEST_CASE_P(Delegates, USDRenderDataWindowTest, ::testing::Values(eDelegateStorm, eDelegateCycles, eDelegateMoonRay));
