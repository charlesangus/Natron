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

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Tests/Scene/CyclesTestUtils.h"

NATRON_NAMESPACE_USING

/*
 * Cycles and MoonRay asked to refine return a frame each time their sample count passes the count
 * they last returned, on the engine kept between the calls, until the last call returns the
 * settings' samples, not partial.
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
    def Cube "Left"
    {
        double size = 1.5
        double3 xformOp:translate = (0, 0, 1.2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        color3f[] primvars:displayColor = [(0.8, 0.2, 0.1)]
    }

    def Cube "Right"
    {
        double size = 1.5
        double3 xformOp:translate = (0, 0, -1.2)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        color3f[] primvars:displayColor = [(0.1, 0.3, 0.8)]
    }

    def Camera "Cam"
    {
        float focalLength = 18
        float horizontalAperture = 20.955
        float verticalAperture = 20.955
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (6, 0, 0)
        float xformOp:rotateY = 90
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY"]
    }

    def DistantLight "Key"
    {
        float inputs:intensity = 3
        float xformOp:rotateY = 90
        uniform token[] xformOpOrder = ["xformOp:rotateY"]
    }

    def DomeLight "Fill"
    {
        float inputs:intensity = 0.3
    }
}
)";

const int kSize = 64;
const int kMaxRequests = 100000;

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

// Made once, as a node's output is: a payload made again would be a stage edit to the engine.
PXR_NS::SdfLayerRefPtr
sceneLayer()
{
    static const PXR_NS::SdfLayerRefPtr* const layer = []() {
        PXR_NS::SdfLayerRefPtr made = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        if (!made->ImportFromString(kScene)) {
            made = PXR_NS::SdfLayerRefPtr();
        }

        return new PXR_NS::SdfLayerRefPtr(made);
    }();

    return *layer;
}

std::map<std::string, PXR_NS::VtValue>
cyclesSamples(int samples,
              int seed = 7)
{
    std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(samples);
    settings["cycles:integrator:seed"] = PXR_NS::VtValue(seed);

    return settings;
}

// MoonRay's pixel samples count along a side of the pixel: it renders their square.
std::map<std::string, PXR_NS::VtValue>
moonRaySamples(int samplesPerSide)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(samplesPerSide);

    return settings;
}

bool
refineRequest(const void* owner,
              const std::string& renderer,
              const std::map<std::string, PXR_NS::VtValue>& settings,
              std::uint64_t key,
              int size,
              HydraRender::Request* request)
{
    const PXR_NS::SdfLayerRefPtr layer = sceneLayer();
    if (!layer) {
        ADD_FAILURE() << "the scene does not parse";

        return false;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }
    request->owner = owner;
    request->scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request->time = PXR_NS::UsdTimeCode(1.);
    request->width = size;
    request->height = size;
    request->renderer = renderer;
    request->threads = 2;
    request->settings = settings;
    request->camera = PXR_NS::SdfPath(kCamera);
    request->fit = HydraRender::eFitModeExpand;
    request->pixelAspect = 1.;
    request->interactive = true;
    request->refine = true;
    request->refineKey = key;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(kCamera), request->time, 1., HydraRender::eFitModeExpand, &request->frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }

    return true;
}

// Asks with a new sequence each time until a result is final: every partial one must count more
// samples than the one before, or as many when repeats, and fewer than the target, the final one
// the target. MoonRay repeats: it returns a partial at each new image, while the samples it counts,
// read off its progress, can hold still.
void
expectRisingToTheTarget(HydraRender::Request request,
                        int target,
                        std::uint64_t* sequence,
                        bool repeats = false)
{
    int previous = 0;
    int partials = 0;
    for (int i = 0; i < kMaxRequests; ++i) {
        request.sequence = ++*sequence;
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
        EXPECT_EQ(target, result.targetSamples);
        EXPECT_FALSE(result.engineLost) << "request " << i;
        if (!result.partial) {
            EXPECT_EQ(target, result.samples);
            EXPECT_GT(partials, 0) << "the first request already returned the final frame";

            return;
        }
        ++partials;
        if (repeats) {
            EXPECT_GT(result.samples, 0) << "request " << i;
            EXPECT_GE(result.samples, previous) << "request " << i;
        } else {
            EXPECT_GT(result.samples, previous) << "request " << i;
        }
        EXPECT_LT(result.samples, target) << "request " << i;
        previous = result.samples;
    }
    ADD_FAILURE() << "the frame did not converge in " << kMaxRequests << " requests";
}

// Refines until a partial result counts at least atLeast samples; that count, -1 after a failure.
int
refineTo(HydraRender::Request request,
         int atLeast,
         std::uint64_t* sequence)
{
    for (int i = 0; i < kMaxRequests; ++i) {
        request.sequence = ++*sequence;
        HydraRender::Result result;
        std::string error;
        if (!HydraRender::render(request, &result, &error)) {
            ADD_FAILURE() << error;

            return -1;
        }
        if (!result.partial) {
            ADD_FAILURE() << "the frame converged before " << atLeast << " samples";

            return -1;
        }
        if (result.samples >= atLeast) {
            return result.samples;
        }
    }
    ADD_FAILURE() << "no partial result reached " << atLeast << " samples";

    return -1;
}

class USDRenderRefineTest
    : public ::testing::Test {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::forget(this);
        HydraRender::releaseAllCpuEngines();
    }
};
} // anon namespace

TEST_F(USDRenderRefineTest, CyclesRefinesUpToTheSettingsSamples)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const int target = 512;
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(target), 1, kSize, &request));
    std::uint64_t sequence = 0;
    expectRisingToTheTarget(request, target, &sequence);

    // The final frame is the frame for any later request of the key.
    request.sequence = ++sequence;
    HydraRender::Result again;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &again, &error)) << error;
    EXPECT_FALSE(again.partial);
    EXPECT_EQ(target, again.samples);
}

TEST_F(USDRenderRefineTest, CyclesChangedSettingsBeginAtTheFirstPass)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const int target = 4096;
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(target), 1, kSize, &request));
    std::uint64_t sequence = 0;
    const int reached = refineTo(request, target / 2, &sequence);
    ASSERT_GT(reached, 0);

    HydraRender::Request changed;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(target, 8), 2, kSize, &changed));
    changed.sequence = ++sequence;
    HydraRender::Result result;
    std::string error;
    ASSERT_TRUE(HydraRender::render(changed, &result, &error)) << error;
    EXPECT_TRUE(result.trace.freshEngine);
    EXPECT_FALSE(result.engineLost);
    EXPECT_TRUE(result.partial);
    EXPECT_LT(result.samples, reached);
}

TEST_F(USDRenderRefineTest, CyclesLostEngineIsReportedOnce)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(4096), 1, kSize, &request));
    std::uint64_t sequence = 0;
    ASSERT_GT(refineTo(request, 1, &sequence), 0);

    HydraRender::release(this);
    request.sequence = ++sequence;
    HydraRender::Result lost;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &lost, &error)) << error;
    EXPECT_TRUE(lost.engineLost);
    EXPECT_TRUE(lost.partial);

    request.sequence = ++sequence;
    HydraRender::Result next;
    ASSERT_TRUE(HydraRender::render(request, &next, &error)) << error;
    EXPECT_FALSE(next.engineLost);
    EXPECT_TRUE(next.partial);
    EXPECT_GT(next.samples, lost.samples);
}

// An owner gone mid-refine and a new one allocated at its address: the new one's first request
// of the same key must not read as a lost engine. A static owner pins the address.
TEST_F(USDRenderRefineTest, CyclesForgottenOwnerAddressStartsClean)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    static const char owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(&owner, kRenderDelegateCyclesId, cyclesSamples(4096), 1, kSize, &request));
    std::uint64_t sequence = 0;
    ASSERT_GT(refineTo(request, 1, &sequence), 0);

    HydraRender::forget(&owner);
    HydraRender::releaseAllCpuEngines();
    request.sequence = ++sequence;
    HydraRender::Result reused;
    std::string error;
    const bool rendered = HydraRender::render(request, &reused, &error);
    HydraRender::forget(&owner);
    ASSERT_TRUE(rendered) << error;
    EXPECT_FALSE(reused.engineLost);
    EXPECT_TRUE(reused.trace.freshEngine);
}

// A viewer cancels the frame it refines at every pan: the next request goes on from the samples
// the engine kept drawing.
TEST_F(USDRenderRefineTest, CyclesCancelledRequestKeepsTheRefiningEngine)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(1000000), 1, kSize, &request));
    std::uint64_t sequence = 0;
    const int reached = refineTo(request, 1, &sequence);
    ASSERT_GT(reached, 0);

    HydraRender::Request cancelled = request;
    cancelled.sequence = ++sequence;
    cancelled.aborted = []() { return true; };
    HydraRender::Result dropped;
    std::string error;
    EXPECT_FALSE(HydraRender::render(cancelled, &dropped, &error));

    request.sequence = ++sequence;
    HydraRender::Result next;
    ASSERT_TRUE(HydraRender::render(request, &next, &error)) << error;
    EXPECT_FALSE(next.engineLost);
    EXPECT_FALSE(next.trace.freshEngine);
    EXPECT_TRUE(next.partial);
    EXPECT_GT(next.samples, reached);
}

// A viewer cancels the frame it refines on a warm engine. The render fault hook holds the continuing
// request's first pass until the abort, polled every 20 ms, is seen, so that the abort lands inside it.
TEST_F(USDRenderRefineTest, CyclesCancelDuringAPassReturnsPromptly)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kRenderDelegateCyclesId, cyclesSamples(1000000), 1, kSize, &request));
    std::uint64_t sequence = 0;
    ASSERT_GT(refineTo(request, 1, &sequence), 0);
    const std::uint64_t builds = HydraRender::getEngineBuildCount();

    typedef std::chrono::steady_clock Clock;
    std::atomic<int> passes(0);
    std::atomic<bool> abortSeen(false);
    RenderDelegates::setRenderFaultHook([&passes, &abortSeen]() {
        ++passes;
        const Clock::time_point until = Clock::now() + std::chrono::seconds(5);
        while (!abortSeen.load() && (Clock::now() < until)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    Clock::time_point abortedAt;
    request.sequence = ++sequence;
    request.aborted = [&]() {
        if (!abortSeen.load() && (passes.load() >= 1)) {
            abortedAt = Clock::now();
            abortSeen = true;
        }

        return abortSeen.load();
    };
    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);
    const Clock::time_point returnedAt = Clock::now();
    RenderDelegates::setRenderFaultHook(nullptr);

    ASSERT_TRUE(abortSeen.load()) << "the request returned before it was cancelled, partial " << result.partial;
    EXPECT_FALSE(rendered);
    const double seconds = std::chrono::duration<double>(returnedAt - abortedAt).count();
    std::printf("[ ABORT    ] Cycles refining: render() returned %.3f s after the abort\n", seconds);
    EXPECT_LT(seconds, 1.);
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "the refining engine did not survive the cancel";
}

TEST_F(USDRenderRefineTest, MoonRayRefinesUpToTheSettingsSamples)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int samplesPerSide = 32;
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kMoonRayRendererId, moonRaySamples(samplesPerSide), 1, kSize, &request));
    std::uint64_t sequence = 0;
    expectRisingToTheTarget(request, samplesPerSide * samplesPerSide, &sequence, true);
}

TEST_F(USDRenderRefineTest, MoonRayChangedSettingsBeginAtTheFirstPass)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int samplesPerSide = 64;
    HydraRender::Request request;
    ASSERT_TRUE(refineRequest(this, kMoonRayRendererId, moonRaySamples(samplesPerSide), 1, kSize, &request));
    std::uint64_t sequence = 0;
    const int reached = refineTo(request, samplesPerSide * samplesPerSide / 2, &sequence);
    ASSERT_GT(reached, 0);

    HydraRender::Request changed;
    ASSERT_TRUE(refineRequest(this, kMoonRayRendererId, moonRaySamples(samplesPerSide - 1), 2, kSize, &changed));
    changed.sequence = ++sequence;
    HydraRender::Result result;
    std::string error;
    ASSERT_TRUE(HydraRender::render(changed, &result, &error)) << error;
    EXPECT_TRUE(result.trace.freshEngine);
    EXPECT_FALSE(result.engineLost);
    EXPECT_TRUE(result.partial);
    EXPECT_LT(result.samples, reached);
}
