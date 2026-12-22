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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include <pxr/base/plug/registry.h>
#include <pxr/imaging/hd/tokens.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/VolumeFields.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "LightLevelsTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "ofxNatron.h"

NATRON_NAMESPACE_USING

// The test mains register Tests/fixtures/renderDelegates, a plugInfo.json declaring this renderer
// with a library that does not exist.
namespace {
const char* const kStubId = "NatronTestStubRendererPlugin";

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::printf("[  SKIPPED ] Storm: %s\n", error.c_str());

    return true;
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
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

// A request for stage's root layer, whose content sceneHash identifies, through /World/Cam, size x size,
// with renderer. False after a gtest failure.
bool
stageRequest(const PXR_NS::UsdStageRefPtr& stage,
             U64 sceneHash,
             const void* owner,
             const std::string& renderer,
             int size,
             HydraRender::Request* request)
{
    request->owner = owner;
    request->scene = SceneOps::appendLayer(ScenePayload(), stage->GetRootLayer(), sceneHash);
    request->time = PXR_NS::UsdTimeCode(1.);
    request->width = size;
    request->height = size;
    request->renderer = renderer;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request->time, 1., HydraRender::eFitModeFill, &request->frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }

    return true;
}

// A request for the reference scene through its camera, size x size, with renderer. False after a
// gtest failure.
bool
referenceRequest(const void* owner,
                 const std::string& renderer,
                 int size,
                 HydraRender::Request* request)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda");
    if (!stage) {
        ADD_FAILURE() << "the reference scene did not open";

        return false;
    }

    return stageRequest(stage, 1, owner, renderer, size, request);
}

/**
 * Renders request offline and aborts it once abortAtPass of its delegate's Render() calls have
 * begun. The render fault hook holds each pass up to passMs before the delegate's Render(), so
 * that the abort, polled every 20 ms, lands inside a pass; the hold ends as soon as the abort is
 * seen. What the measured time holds besides that is the delegate's own Render() of the pass in
 * flight, which nothing can stop, and the way back to the caller. Expects the render to be
 * cancelled within a second of the abort and prints the time it took.
 **/
void
expectAbortReturnsPromptly(const char* label,
                           HydraRender::Request request,
                           int abortAtPass,
                           int passMs)
{
    typedef std::chrono::steady_clock Clock;
    std::atomic<int> passes(0);
    std::atomic<bool> abortSeen(false);
    RenderDelegates::setRenderFaultHook([&passes, &abortSeen, passMs]() {
        ++passes;
        const Clock::time_point until = Clock::now() + std::chrono::milliseconds(passMs);
        while (!abortSeen.load() && (Clock::now() < until)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    Clock::time_point abortedAt;
    int passesAtAbort = 0;
    request.aborted = [&]() {
        if (!abortSeen.load() && (passes.load() >= abortAtPass)) {
            abortedAt = Clock::now();
            passesAtAbort = passes.load();
            abortSeen = true;
        }

        return abortSeen.load();
    };
    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);
    const Clock::time_point returnedAt = Clock::now();
    RenderDelegates::setRenderFaultHook(nullptr);

    EXPECT_FALSE(rendered) << label << " finished a render that was aborted";
    ASSERT_TRUE(abortSeen.load()) << label << " ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    const double seconds = std::chrono::duration<double>(returnedAt - abortedAt).count();
    std::printf("[ ABORT    ] %s: render() returned %.3f s after the abort\n", label, seconds);
    EXPECT_LT(seconds, 1.) << label;
    EXPECT_LE(passes.load(), passesAtAbort + 1) << label << " began passes after the abort";
}
} // anon namespace

TEST(RenderDelegates, StormIsListedFirstAndAvailable)
{
    const std::vector<RenderDelegates::Delegate> delegates = RenderDelegates::list();

    ASSERT_FALSE(delegates.empty());
    EXPECT_EQ(kRenderDelegateStormId, delegates.front().id);
    EXPECT_EQ("Storm", delegates.front().displayName);
    EXPECT_TRUE(delegates.front().available) << delegates.front().error;
    EXPECT_TRUE(RenderDelegates::isStorm(delegates.front().id));
    EXPECT_TRUE(RenderDelegates::unavailableMessage(kRenderDelegateStormId).empty());
}

TEST(RenderDelegates, ARendererWhoseLibraryIsMissingIsUnavailableWithTheLoadersError)
{
    RenderDelegates::Delegate stub;

    ASSERT_TRUE(RenderDelegates::find(kStubId, &stub));
    EXPECT_EQ("Natron Test Stub", stub.displayName);
    EXPECT_FALSE(stub.available);
    EXPECT_NE(std::string::npos, stub.error.find("libNatronTestStubRendererMissing.so")) << stub.error;
    const std::string message = RenderDelegates::unavailableMessage(kStubId);
    EXPECT_NE(std::string::npos, message.find("Natron Test Stub")) << message;
    EXPECT_NE(std::string::npos, message.find(kStubId)) << message;
}

TEST(RenderDelegates, AnUnknownRendererIsNotFoundAndItsMessageNamesIt)
{
    RenderDelegates::Delegate missing;

    EXPECT_FALSE(RenderDelegates::find("NoSuchRendererPlugin", &missing));
    const std::string message = RenderDelegates::unavailableMessage("NoSuchRendererPlugin");
    EXPECT_NE(std::string::npos, message.find("NoSuchRendererPlugin")) << message;
}

TEST(RenderDelegates, EveryBundledDelegateButStormHonoursLinks)
{
    const char* const honouring[] = { kRenderDelegateUtilityId, kRenderDelegateCyclesId, kMoonRayRendererId };
    for (const char* id : honouring) {
        EXPECT_TRUE(RenderDelegates::honoursLightLinks(id)) << id;
        EXPECT_TRUE(RenderDelegates::honoursShadowLinks(id)) << id;
    }
    const char* const ignoring[] = { kRenderDelegateStormId, "NoSuchRendererPlugin", "" };
    for (const char* id : ignoring) {
        EXPECT_FALSE(RenderDelegates::honoursLightLinks(id)) << id;
        EXPECT_FALSE(RenderDelegates::honoursShadowLinks(id)) << id;
    }
}

TEST(RenderDelegates, SceneDefaultHonoursTheLinksItsFallbackDoes)
{
    RenderDelegates::Delegate utility;
    ASSERT_TRUE(RenderDelegates::find(kRenderDelegateUtilityId, &utility));
    ASSERT_TRUE(utility.available) << utility.error;
    RenderDelegates::setUtilityUnavailableForFallback(false);
    EXPECT_TRUE(RenderDelegates::honoursLightLinks(kRenderDelegateSceneDefaultId));
    EXPECT_TRUE(RenderDelegates::honoursShadowLinks(kRenderDelegateSceneDefaultId));

    RenderDelegates::setUtilityUnavailableForFallback(true);
    EXPECT_FALSE(RenderDelegates::honoursLightLinks(kRenderDelegateSceneDefaultId));
    EXPECT_FALSE(RenderDelegates::honoursShadowLinks(kRenderDelegateSceneDefaultId));
    RenderDelegates::setUtilityUnavailableForFallback(false);
}

// An unavailable renderer fails before any engine or GL work: no fallback to Storm.
TEST(RenderDelegates, RenderingWithAnUnavailableRendererIsAnErrorAndMakesNoEngine)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda");
    ASSERT_TRUE(stage);
    const int owner = 0;
    HydraRender::Request request;
    request.owner = &owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), stage->GetRootLayer(), 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = 16;
    request.height = 16;
    request.renderer = kStubId;
    std::string error;
    ASSERT_TRUE(HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) << error;

    const std::size_t stormEngines = HydraRender::getEngineCount();
    const std::size_t cpuEngines = HydraRender::getCpuEngineCount();
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    HydraRender::Result result;
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    EXPECT_NE(std::string::npos, error.find(kStubId)) << error;
    EXPECT_EQ(stormEngines, HydraRender::getEngineCount());
    EXPECT_EQ(cpuEngines, HydraRender::getCpuEngineCount());
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());

    std::vector<float> pixels;
    HydraRender::PlaneWindow window;
    window.x2 = 16;
    window.y2 = 16;
    error.clear();
    EXPECT_FALSE(HydraRender::renderWindow(request, window, &pixels, nullptr, &error));
    EXPECT_NE(std::string::npos, error.find(kStubId)) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
}

// Storm renders up to several passes on its GL thread; an abort inside one stops it before the
// next. Its engine runs nothing between passes, so it survives the abort.
TEST(RenderDelegates, AbortingAStormRenderMidPassReturnsWithinASecond)
{
    if (skipWithoutGL()) {
        return;
    }
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(referenceRequest(&owner, kRenderDelegateStormId, 64, &request));
    // A new engine's first pass syncs the scene and has llvmpipe compile every shader, over a
    // second on a loaded runner, and no pass can be stopped once begun. A cancelled render is
    // usually one a later frame or edit replaces, on a warm engine, so the aborted pass is one.
    HydraRender::Result result;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    request.time = PXR_NS::UsdTimeCode(2.);
    expectAbortReturnsPromptly("Storm", request, 1, 400);
    request.aborted = std::function<bool()>();
    EXPECT_TRUE(HydraRender::render(request, &result, &error)) << error;
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "Storm's engine did not survive the abort";
    HydraRender::release(&owner);
}

// Cycles has no stop: the engine is destroyed on its render thread, which cancels the session and
// joins its threads, before render() returns.
TEST(RenderDelegates, AbortingACyclesRenderMidPassReturnsWithinASecond)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(1000000));
    static const int owner = 0;
    HydraRender::Request request;
    if (referenceRequest(&owner, kRenderDelegateCyclesId, 64, &request)) {
        expectAbortReturnsPromptly("Cycles", request, 2, 0);
    }
    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
}

// MoonRay has no stop either: destroying the engine ends its Arras session's render process.
TEST(RenderDelegates, AbortingAMoonRayRenderMidPassReturnsWithinASecond)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4096);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    static const int owner = 0;
    HydraRender::Request request;
    if (referenceRequest(&owner, kMoonRayRendererId, 64, &request)) {
        expectAbortReturnsPromptly("MoonRay", request, 2, 0);
    }
    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
}

// An aborted MoonRay render destroys its engine while frames still stream in over Arras. The
// client's message delivery thread must be stopped before the endpoints it reads through are
// freed, which only shows up as a crash some of the time, so the teardown is repeated.
TEST(RenderDelegates, AbortingMoonRayRendersMidPassRepeatedlyTearsDownCleanly)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4096);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    static const int owner = 0;
    HydraRender::Request request;
    if (referenceRequest(&owner, kMoonRayRendererId, 64, &request)) {
        static const int kRounds = 8;
        for (int round = 0; round < kRounds; ++round) {
            const std::uint64_t builds = HydraRender::getEngineBuildCount();
            expectAbortReturnsPromptly("MoonRay", request, 2, 0);
            EXPECT_LT(builds, HydraRender::getEngineBuildCount()) << "round " << round << " did not make a new MoonRay session";
        }
    }
    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
}

namespace {
PXR_NS::UsdStageRefPtr
stageOf(const std::string& body)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString("#usda 1.0\n" + body)) {
        ADD_FAILURE() << "the layer does not parse:\n"
                      << body;

        return PXR_NS::UsdStageRefPtr();
    }

    return PXR_NS::UsdStage::Open(layer);
}

// A delegate that renders meshes, volumes and materials, reading the cycles render context.
DelegateSupport::Support
cyclesLikeSupport()
{
    DelegateSupport::Support support;
    support.primTypes = { PXR_NS::TfToken("mesh"), PXR_NS::TfToken("volume"), PXR_NS::TfToken("material") };
    support.materialRenderContexts = { PXR_NS::TfToken("cycles") };

    return support;
}

// A card bound to /Looks/Mat, which has outputs.
std::string
boundCard(const std::string& outputs)
{
    return "def Mesh \"Card\" (\n"
           "    prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
           ")\n"
           "{\n"
           "    int[] faceVertexCounts = [4]\n"
           "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
           "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
           "    rel material:binding = </Looks/Mat>\n"
           "}\n"
           "def Scope \"Looks\"\n"
           "{\n"
           "    def Material \"Mat\"\n"
           "    {\n"
        + outputs + "        def Shader \"Volume\"\n"
                    "        {\n"
                    "            uniform token info:id = \"principled_volume\"\n"
                    "            token outputs:volume\n"
                    "        }\n"
                    "        def Shader \"Surface\"\n"
                    "        {\n"
                    "            uniform token info:id = \"PxrSurface\"\n"
                    "            token outputs:out\n"
                    "        }\n"
                    "    }\n"
                    "}\n";
}

const char* const kCyclesVolumeOutput = "        token outputs:cycles:volume.connect = </Looks/Mat/Volume.outputs:volume>\n";
const char* const kRiSurfaceOutput = "        token outputs:ri:surface.connect = </Looks/Mat/Surface.outputs:out>\n";
const char* const kRiVolumeOutput = "        token outputs:ri:volume.connect = </Looks/Mat/Volume.outputs:volume>\n";

std::string
supportWarning(const std::string& body)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf(body);

    return stage ? DelegateSupport::warningText(stage, cyclesLikeSupport(), "Test") : std::string("no stage");
}

struct Field {
    std::string name;
    std::string file;
    std::string grid;
    std::string type = "OpenVDBAsset";
};

std::string
volumeScene(const std::vector<Field>& fields)
{
    std::string body = "def Volume \"Vol\"\n{\n";
    for (const Field& field : fields) {
        body += "    rel field:" + field.name + " = </Vol/" + field.name + ">\n";
    }
    for (const Field& field : fields) {
        body += "    def " + field.type + " \"" + field.name + "\"\n    {\n";
        body += "        asset filePath = @" + field.file + "@\n";
        body += "        token fieldName = \"" + field.grid + "\"\n    }\n";
    }

    return body + "}\n";
}

std::string
volumeWarning(const std::string& body,
              const DelegateSupport::VolumeLimits& limits,
              double time = 1.)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf(body);
    if (!stage) {
        return "no stage";
    }
    const std::vector<PXR_NS::SdfPath> volumes = DelegateSupport::volumePrims(stage);
    EXPECT_EQ(1u, volumes.size());

    return DelegateSupport::volumeWarningText(stage, volumes, PXR_NS::UsdTimeCode(time), limits, "Test");
}

const std::string kFrame1Vdb = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const std::string kFrame2Vdb = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0002.vdb";

bool
has(const std::string& text,
    const std::string& part)
{
    return text.find(part) != std::string::npos;
}
} // anon namespace

TEST(DelegateSupportWarnings, AVolumeOnlyMaterialHasNoSurfaceWarning)
{
    EXPECT_EQ(std::string(), supportWarning(boundCard(kCyclesVolumeOutput)));
}

// The surface is for another renderer, but the volume is for this one.
TEST(DelegateSupportWarnings, AVolumeForTheRenderersContextsCountsAsItsShading)
{
    EXPECT_EQ(std::string(), supportWarning(boundCard(std::string(kRiSurfaceOutput) + kCyclesVolumeOutput)));
}

TEST(DelegateSupportWarnings, AMaterialWithNeitherForTheRenderersContextsStillWarns)
{
    const std::string warning = supportWarning(boundCard(kRiSurfaceOutput));
    EXPECT_TRUE(has(warning, "finds no surface")) << warning;
    EXPECT_TRUE(has(warning, "/Looks/Mat")) << warning;
}

TEST(DelegateSupportWarnings, AMaterialWithOnlyAnotherRenderersVolumeWarns)
{
    const std::string warning = supportWarning(boundCard(kRiVolumeOutput));
    EXPECT_TRUE(has(warning, "finds no surface or volume")) << warning;
    EXPECT_TRUE(has(warning, "/Looks/Mat")) << warning;
}

TEST(DelegateSupportWarnings, AValidVolumeRaisesNoWarning)
{
    const std::string body = volumeScene({ { "density", kFrame1Vdb, "density" }, { "velocity", kFrame1Vdb, "velocity" } });
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits()));
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits::moonRay()));
}

std::string
downsampleWarning(const std::string& body,
                  double limitMegabytes)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf(body);
    if (!stage) {
        return "no stage";
    }

    return DelegateSupport::downsampleText(stage, DelegateSupport::volumePrims(stage), PXR_NS::UsdTimeCode(1.), limitMegabytes, "Storm");
}

// The message names the prim, its field and the setting; raising the limit clears it.
TEST(DelegateSupportWarnings, StormSaysWhenAFieldIsOverItsTextureMemory)
{
    const std::string body = volumeScene({ { "density", kFrame1Vdb, "density" } });
    const std::string warning = downsampleWarning(body, 0.0001);
    EXPECT_TRUE(has(warning, "Storm shows these volume fields at a lower resolution")) << warning;
    EXPECT_TRUE(has(warning, "Volume Max Texture Memory Per Field")) << warning;
    EXPECT_TRUE(has(warning, "/Vol (density)")) << warning;
    EXPECT_EQ(std::string(), downsampleWarning(body, 1000000.));
}

// Storm's dense texture of a grid has one texel per voxel of its active box, at the size of the
// grid's value type; it loads no other type.
TEST(DelegateSupportWarnings, StormTexturesAGridAtItsActiveBoxAndValueSize)
{
    std::vector<VolumeFields::Grid> grids;
    std::string error;
    ASSERT_TRUE(VolumeFields::readGrids(NATRON_TESTS_FIXTURES_DIR "/volume-grids.vdb", &grids, &error)) << error;
    const VolumeFields::Grid* density = nullptr;
    const VolumeFields::Grid* cd = nullptr;
    for (const VolumeFields::Grid& grid : grids) {
        if ((grid.name == "density") && !density) {
            density = &grid;
        } else if (grid.name == "Cd") {
            cd = &grid;
        }
    }
    ASSERT_TRUE(density != nullptr);
    ASSERT_TRUE(cd != nullptr);
    // Each is a 2^3 block: 8 voxels.
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_EQ(2, density->indexSize[axis]) << axis;
    }
    EXPECT_DOUBLE_EQ(8. * 4., DelegateSupport::stormTextureBytes(*density));
    EXPECT_DOUBLE_EQ(8. * 12., DelegateSupport::stormTextureBytes(*cd));

    VolumeFields::Grid other = *density;
    other.valueType = "double";
    EXPECT_DOUBLE_EQ(8. * 8., DelegateSupport::stormTextureBytes(other));
    other.valueType = "vec3d";
    EXPECT_DOUBLE_EQ(8. * 24., DelegateSupport::stormTextureBytes(other));
    for (const char* unloaded : { "int32", "bool", "vec3i", "ptdataidx32" }) {
        other.valueType = unloaded;
        EXPECT_DOUBLE_EQ(0., DelegateSupport::stormTextureBytes(other)) << unloaded;
    }
    other = *density;
    other.hasBounds = false;
    EXPECT_DOUBLE_EQ(0., DelegateSupport::stormTextureBytes(other));
}

TEST(DelegateSupportWarnings, AMissingFileIsNamedByVolumeAndField)
{
    const std::string warning = volumeWarning(volumeScene({ { "density", NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb", "density" } }), DelegateSupport::VolumeLimits());
    EXPECT_TRUE(has(warning, "Test finds no file for volume fields: /Vol (density)")) << warning;
    EXPECT_TRUE(has(warning, "no-such-volume.vdb")) << warning;
}

TEST(DelegateSupportWarnings, AFileThatIsNotOpenVdbIsUnreadable)
{
    const std::string warning = volumeWarning(volumeScene({ { "density", NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda", "density" } }), DelegateSupport::VolumeLimits());
    EXPECT_TRUE(has(warning, "Test cannot read the OpenVDB files of volume fields: /Vol (density)")) << warning;
}

TEST(DelegateSupportWarnings, AGridNotInItsFileIsNamed)
{
    const std::string warning = volumeWarning(volumeScene({ { "density", kFrame1Vdb, "smoke" } }), DelegateSupport::VolumeLimits());
    EXPECT_TRUE(has(warning, "Test finds no grid of the given name for volume fields: /Vol (density): smoke in ")) << warning;
    EXPECT_TRUE(has(warning, "volume-sphere.0001.vdb")) << warning;
}

TEST(DelegateSupportWarnings, AFieldThatIsNotOpenVdbIsNamed)
{
    Field field = { "density", kFrame1Vdb, "density" };
    field.type = "Field3DAsset";
    const std::string warning = volumeWarning(volumeScene({ field }), DelegateSupport::VolumeLimits());
    EXPECT_TRUE(has(warning, "Test reads only OpenVDB volume fields, not: /Vol (density)")) << warning;
}

// Any field name is fine without limits; MoonRay renders only three.
TEST(DelegateSupportWarnings, FieldNamesOutsideTheLimitsAreNamed)
{
    const std::string body = volumeScene({ { "density", kFrame1Vdb, "density" }, { "temperature", kFrame1Vdb, "temperature" } });
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits()));
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits::moonRay());
    EXPECT_TRUE(has(warning, "Test renders only density, emission and velocity volume fields and skips: /Vol (temperature)")) << warning;
    EXPECT_FALSE(has(warning, "/Vol (density)")) << warning;
}

// MoonRay fails a whole volume over a float emission grid, so the field is left out and named.
TEST(DelegateSupportWarnings, AFieldWhoseGridTypeTheLimitsRuleOutIsNamed)
{
    const std::string body = volumeScene({ { "density", kFrame1Vdb, "density" }, { "emission", kFrame1Vdb, "temperature" } });
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits()));
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits::moonRay());
    EXPECT_TRUE(has(warning, "Test renders volumes without the fields whose grid type it cannot use (density needs float, emission needs vec3s): /Vol (emission): temperature is float")) << warning;
    EXPECT_TRUE(DelegateSupport::isVolumeWarningLine(warning)) << warning;
    EXPECT_EQ(std::string(), volumeWarning(volumeScene({ { "density", kFrame1Vdb, "density" }, { "emission", kFrame1Vdb, "velocity" } }), DelegateSupport::VolumeLimits::moonRay()));
}

// The field MoonRay is given as density in place of a missing one is not skipped.
TEST(DelegateSupportWarnings, TheFieldBoundAsAMissingDensityIsNotNamed)
{
    const std::string body = volumeScene({ { "smoke", kFrame1Vdb, "density" }, { "temperature", kFrame1Vdb, "temperature" } });
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits::moonRay());
    EXPECT_TRUE(has(warning, "skips: /Vol (temperature)")) << warning;
    EXPECT_FALSE(has(warning, "/Vol (smoke)")) << warning;
}

TEST(DelegateSupportWarnings, FieldsFromSeveralFilesWarnOnlyUnderASingleFileLimit)
{
    const std::string body = volumeScene({ { "density", kFrame1Vdb, "density" }, { "velocity", kFrame2Vdb, "velocity" } });
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits()));
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits::moonRay());
    EXPECT_TRUE(has(warning, "Test reads each volume's fields from one file and cannot render volumes whose fields span several: /Vol")) << warning;
}

// A field's file can change in time: the check is of the file at the time asked for.
TEST(DelegateSupportWarnings, ATimeSampledFileIsCheckedAtTheTimeAskedFor)
{
    const std::string body = "def Volume \"Vol\"\n"
                             "{\n"
                             "    rel field:density = </Vol/density>\n"
                             "    def OpenVDBAsset \"density\"\n"
                             "    {\n"
                             "        asset filePath.timeSamples = {\n"
                             "            1: @"
        + kFrame1Vdb + "@,\n"
                       "            2: @" NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb@,\n"
                       "        }\n"
                       "        token fieldName = \"density\"\n"
                       "    }\n"
                       "}\n";
    EXPECT_EQ(std::string(), volumeWarning(body, DelegateSupport::VolumeLimits(), 1.));
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits(), 2.);
    EXPECT_TRUE(has(warning, "finds no file for volume fields: /Vol (density)")) << warning;
}

TEST(DelegateSupportWarnings, AFieldWithNoPrimIsNamed)
{
    const std::string body = "def Volume \"Vol\"\n"
                             "{\n"
                             "    rel field:density = </Vol/missing>\n"
                             "}\n";
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits());
    EXPECT_TRUE(has(warning, "Test finds no field prim for volume fields: /Vol (density): /Vol/missing")) << warning;
}

// The prototype is walked once, and its volume is named by an instance, not by the prototype.
TEST(DelegateSupportWarnings, AnInstancedVolumeIsFoundOnceByAnInstance)
{
    const std::string body = "class Xform \"Proto\"\n"
                             "{\n"
                             "    def Volume \"Vol\"\n"
                             "    {\n"
                             "        rel field:density = </Proto/Vol/density>\n"
                             "        def OpenVDBAsset \"density\"\n"
                             "        {\n"
                             "            asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb@\n"
                             "            token fieldName = \"density\"\n"
                             "        }\n"
                             "    }\n"
                             "}\n"
                             "def Xform \"A\" (\n"
                             "    instanceable = true\n"
                             "    prepend references = </Proto>\n"
                             ")\n"
                             "{\n"
                             "}\n"
                             "def Xform \"B\" (\n"
                             "    instanceable = true\n"
                             "    prepend references = </Proto>\n"
                             ")\n"
                             "{\n"
                             "}\n";
    const PXR_NS::UsdStageRefPtr stage = stageOf(body);
    ASSERT_TRUE(bool(stage));
    ASSERT_EQ(1u, stage->GetPrototypes().size());
    const std::vector<PXR_NS::SdfPath> volumes = DelegateSupport::volumePrims(stage);
    ASSERT_EQ(1u, volumes.size());
    EXPECT_TRUE((volumes[0] == PXR_NS::SdfPath("/A/Vol")) || (volumes[0] == PXR_NS::SdfPath("/B/Vol"))) << volumes[0].GetString();
    const std::string warning = DelegateSupport::volumeWarningText(stage, volumes, PXR_NS::UsdTimeCode(1.), DelegateSupport::VolumeLimits(), "Test");
    EXPECT_TRUE(has(warning, "Test finds no file for volume fields: " + volumes[0].GetString() + " (density)")) << warning;
}

TEST(DelegateSupportWarnings, AVolumeInAVariantIsFound)
{
    const std::string body = "def Xform \"Root\" (\n"
                             "    variants = {\n"
                             "        string look = \"smoke\"\n"
                             "    }\n"
                             "    prepend variantSets = \"look\"\n"
                             ")\n"
                             "{\n"
                             "    variantSet \"look\" = {\n"
                             "        \"smoke\" {\n"
                             "            def Volume \"Vol\"\n"
                             "            {\n"
                             "            }\n"
                             "        }\n"
                             "    }\n"
                             "}\n";
    const PXR_NS::UsdStageRefPtr stage = stageOf(body);
    ASSERT_TRUE(bool(stage));
    const std::vector<PXR_NS::SdfPath> volumes = DelegateSupport::volumePrims(stage);
    ASSERT_EQ(1u, volumes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/Root/Vol"), volumes[0]);
}

TEST(DelegateSupportWarnings, ACancelledSearchIsDropped)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf(volumeScene({ { "density", NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb", "density" } }));
    ASSERT_TRUE(bool(stage));
    const std::vector<PXR_NS::SdfPath> volumes = DelegateSupport::volumePrims(stage);
    ASSERT_EQ(1u, volumes.size());
    const std::atomic<bool> cancel(true);
    EXPECT_TRUE(DelegateSupport::volumePrims(stage, &cancel).empty());
    EXPECT_EQ(std::string(), DelegateSupport::volumeWarningText(stage, volumes, PXR_NS::UsdTimeCode(1.), DelegateSupport::VolumeLimits(), "Test", &cancel));
}

// Every line a volume warning has is told apart from the other warnings a render carries.
TEST(DelegateSupportWarnings, EveryVolumeWarningLineIsRecognised)
{
    Field notOpenVdb = { "emission", kFrame1Vdb, "density" };
    notOpenVdb.type = "Field3DAsset";
    std::string body = volumeScene({ { "density", NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb", "density" },
                                     { "velocity", NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda", "velocity" },
                                     { "temperature", kFrame1Vdb, "smoke" },
                                     { "heat", kFrame2Vdb, "density" },
                                     notOpenVdb });
    body.insert(body.find("{\n") + 2, "    rel field:flame = </Vol/missing>\n");
    const std::string warning = volumeWarning(body, DelegateSupport::VolumeLimits::moonRay());
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < warning.size()) {
        const size_t end = std::min(warning.find('\n', start), warning.size());
        lines.push_back(warning.substr(start, end - start));
        start = end + 1;
    }
    EXPECT_EQ(7u, lines.size()) << warning;
    for (const std::string& line : lines) {
        EXPECT_TRUE(DelegateSupport::isVolumeWarningLine(line)) << line;
    }
    EXPECT_FALSE(DelegateSupport::isVolumeWarningLine("Test cannot render prims of type volume: /Vol"));
    EXPECT_FALSE(DelegateSupport::isVolumeWarningLine("Test finds no surface or volume for its render contexts in materials: /Looks/Mat"));
}

namespace {
const int kExposedSize = 32;
// A path tracer may add up a pixel's samples in another order in each render of one scene.
const float kRepeatTolerance = 1e-4f;
const float kMoonRayDeepZTolerance = 0.1f;
// MoonRay gives a deep sample the ray direction of whichever camera sample reached it first and the
// distance of the farthest it merged, which lie less than half the tolerance apart in depth. So Z moves
// by up to that much between two renders of one scene, even for a card square to the camera.
const float kMoonRayDeepZSpread = 0.5f * kMoonRayDeepZTolerance + kRepeatTolerance;
const char* const kUnexposed = "        float exposure = 0\n";
const char* const kOneStopDown = "        float exposure = -1\n";

// A card glowing (2, 1, 0.5) over the middle third of the frame of a camera at z = 10, with cameraLines
// in the camera, diffuse as the card's diffuse colour, world beside them and root beside /World.
std::string
glowingCard(const std::string& cameraLines,
            const std::string& world = std::string(),
            const std::string& diffuse = "(0, 0, 0)",
            const std::string& root = std::string())
{
    return "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\"\n{\n"
           "    def Mesh \"Card\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
           "        uniform token subdivisionScheme = \"none\"\n"
           "        int[] faceVertexCounts = [4]\n"
           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
           "        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
           "        rel material:binding = </World/Glow>\n"
           "    }\n"
           "    def Material \"Glow\"\n    {\n"
           "        token outputs:surface.connect = </World/Glow/Surface.outputs:surface>\n"
           "        def Shader \"Surface\"\n        {\n"
           "            uniform token info:id = \"UsdPreviewSurface\"\n"
           "            color3f inputs:diffuseColor = "
        + diffuse + "\n"
                    "            color3f inputs:emissiveColor = (2, 1, 0.5)\n"
                    "            float inputs:roughness = 1\n"
                    "            token outputs:surface\n"
                    "        }\n    }\n"
                    "    def Camera \"Cam\"\n    {\n"
                    "        float focalLength = 35\n"
                    "        float horizontalAperture = 20.955\n"
                    "        float verticalAperture = 20.955\n"
                    "        double3 xformOp:translate = (0, 0, 10)\n"
                    "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        + cameraLines + "    }\n" + world + "}\n" + root;
}

const char* const kEmissionAndAlbedoVars = R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = [</Render/product/emission>, </Render/product/albedo>]

        def RenderVar "emission"
        {
            uniform string sourceName = "cycles:emission"
            uniform token dataType = "color3f"
        }

        def RenderVar "albedo"
        {
            uniform string sourceName = "cycles:diffuse_color"
            uniform token dataType = "color3f"
        }
    }
}
)";

// Equal infinities are 0 apart: a depth plane holds them where nothing was hit.
float
apart(float a,
      float b)
{
    return (a == b) ? 0.f : std::fabs(a - b);
}

// The largest distance between a value of b and scale times a's, over components [first, last) of
// nComps per pixel; -1 when the sizes differ.
float
worstApart(const std::vector<float>& a,
           const std::vector<float>& b,
           int nComps,
           int first,
           int last,
           float scale)
{
    if (a.empty() || (a.size() != b.size())) {
        return -1.f;
    }
    float worst = 0.f;
    for (std::size_t i = 0; i < a.size(); i += (std::size_t)nComps) {
        for (int c = first; c < last; ++c) {
            const float d = apart(a[i + (std::size_t)c] * scale, b[i + (std::size_t)c]);
            // Written so that a NaN counts as the worst.
            if (!(d <= worst)) {
                worst = std::isnan(d) ? std::numeric_limits<float>::infinity() : d;
            }
        }
    }

    return worst;
}
} // anon namespace

/**
 * A USDRead of a scene into a USDRenderSettings into a USDRender, so that the scale takes the way
 * from the camera's attributes to the pixels it takes in a project.
 **/
class RenderDelegatesExposure
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        std::map<std::string, PXR_NS::VtValue> moonRay;
        moonRay["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
        moonRay[kMoonRayDeepZToleranceKey] = PXR_NS::VtValue(kMoonRayDeepZTolerance);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
        HydraRender::setRendererSettings(kMoonRayRendererId, moonRay);
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // A USDRender of scene with renderer, null after a gtest failure.
    NodePtr createRender(const std::string& renderer,
                         const std::string& scene)
    {
        const std::string path = _tmp.path().toStdString() + "/scene" + std::to_string(_scenes++) + ".usda";
        {
            std::ofstream file(path.c_str());
            file << scene;
            if (!file) {
                ADD_FAILURE() << "cannot write " << path;

                return NodePtr();
            }
        }
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* rendererKnob = dynamic_cast<KnobChoice*>(render->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !rendererKnob) {
            ADD_FAILURE() << "a 3D node lacks a knob";

            return NodePtr();
        }
        file->setValue(path);
        const std::vector<ChoiceOption> entries = rendererKnob->getEntries_mt_safe();
        std::size_t entry = 0;
        while ((entry < entries.size()) && (entries[entry].id != renderer)) {
            ++entry;
        }
        if (entry == entries.size()) {
            ADD_FAILURE() << "the Renderer menu has no " << renderer;

            return NodePtr();
        }
        rendererKnob->setValue((int)entry);
        connectNodes(read, settings, 0, true);
        connectNodes(settings, render, 0, true);

        return RenderSettingsTestUtils::configure(settings, "/World/Cam", kExposedSize, kExposedSize) ? render : NodePtr();
    }

    // The pixels of each of layers of node at time. False after a gtest failure.
    static bool renderLayers(const NodePtr& node,
                             double time,
                             const std::list<ImageLayerDesc>& layers,
                             std::vector<std::vector<float>>* pixels)
    {
        pixels->clear();
        if (!node) {
            return false;
        }
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(node, time, ViewIdx(0), 0, RectI(0, 0, kExposedSize, kExposedSize), layers, &planes, &error)) {
            ADD_FAILURE() << error;

            return false;
        }
        std::list<ImageLayerDesc>::const_iterator layer = layers.begin();
        for (const RenderedPlane& plane : planes) {
            if (plane.pixels.size() != (std::size_t)(kExposedSize * kExposedSize * layer->getNumComponents())) {
                ADD_FAILURE() << layer->getLayerID() << " is not the size of the format";

                return false;
            }
            ++layer;
            pixels->push_back(plane.pixels);
        }

        return pixels->size() == layers.size();
    }

    // rgba, depth and primId, in that order.
    bool renderFrame(const std::string& renderer,
                     const std::string& scene,
                     std::vector<std::vector<float>>* pixels,
                     double time = 1.)
    {
        const std::list<ImageLayerDesc> layers = { ImageLayerDesc::getRGBAComponents(), AovLayers::depthLayer(), AovLayers::primIdLayer() };

        return renderLayers(createRender(renderer, scene), time, layers, pixels);
    }

    static float centre(const std::vector<float>& pixels,
                        int nComps,
                        int c)
    {
        return pixels[(std::size_t)((kExposedSize / 2 * kExposedSize + kExposedSize / 2) * nComps + c)];
    }

    // The card rendered by a path tracer at -1 against at 0.
    void checkPathTracedCard(const std::string& renderer)
    {
        std::vector<std::vector<float>> full;
        std::vector<std::vector<float>> half;
        ASSERT_TRUE(renderFrame(renderer, glowingCard(kUnexposed), &full));
        ASSERT_TRUE(renderFrame(renderer, glowingCard(kOneStopDown), &half));
        EXPECT_NEAR(2.f, centre(full[0], 4, 0), 0.1f);
        EXPECT_NEAR(1.f, centre(full[0], 4, 1), 0.05f);
        const float worst = worstApart(full[0], half[0], 4, 0, 3, 0.5f);
        EXPECT_GE(worst, 0.f);
        EXPECT_LE(worst, 0.01f);
        EXPECT_NEAR(1.f, centre(half[0], 4, 3), 1e-3f);
        EXPECT_LE(worstApart(full[0], half[0], 4, 3, 4, 1.f), kRepeatTolerance) << "alpha";
        EXPECT_NEAR(10.f, centre(half[1], 1, 0), 0.05f);
        EXPECT_LE(worstApart(full[1], half[1], 1, 0, 1, 1.f), kRepeatTolerance) << "depth";
        EXPECT_NE(0.f, centre(half[2], 1, 0));
        EXPECT_EQ(full[2], half[2]) << "primId";
    }

    bool renderDeep(const std::string& renderer,
                    const std::string& scene,
                    DeepImagePtr* image)
    {
        const NodePtr node = createRender(renderer, scene);
        KnobChoice* outputKind = node ? dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamOutputKind).get()) : nullptr;
        if (!outputKind) {
            ADD_FAILURE() << "no USDRender with an Output knob";

            return false;
        }
        outputKind->setValueFromID("deep", 0);
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, node, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        const EffectInstance::RenderDeepRoIArgs args(1., RenderScale::identity, 0, ViewIdx(0), false, RectI(0, 0, kExposedSize, kExposedSize), RectD(), 0, 1.);
        const bool ok = node->getEffectInstance()->renderDeepRoI(args, image) == EffectInstance::eRenderRoIRetCodeOk;
        QString message;
        int messageType = 0;
        if (!ok && node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &messageType, false);
        }
        EXPECT_TRUE(ok) << message.toStdString();

        return ok && (*image != nullptr);
    }

    // The deep card at -1 against at 0, over every sample of the frame. Two renders of one scene by
    // renderer give depths up to depthSpread apart.
    void checkDeepCard(const std::string& renderer,
                       float depthSpread)
    {
        DeepImagePtr full;
        DeepImagePtr half;
        ASSERT_TRUE(renderDeep(renderer, glowingCard(kUnexposed), &full));
        ASSERT_TRUE(renderDeep(renderer, glowingCard(kOneStopDown), &half));
        const int middle = kExposedSize / 2 * kExposedSize + kExposedSize / 2;
        ASSERT_GE(full->getSampleTable().getCount(middle), 1u);
        // MoonRay may split a pixel of the card in one render only, but into pieces close enough in depth
        // for HydraRender's deep compaction to join them again.
        ASSERT_EQ(full->getSampleTable().getCounts(), half->getSampleTable().getCounts());
        std::size_t samples = 0;
        for (const auto count : full->getSampleTable().getCounts()) {
            samples += (std::size_t)count;
        }
        const std::size_t first = (std::size_t)full->getSampleTable().getOffset(middle);
        const struct {
            const char* name;
            float scale;
            float centre;
            float tolerance;
        } channels[] = { { "R", 0.5f, 2.f, 0.01f }, { "G", 0.5f, 1.f, 0.01f }, { "B", 0.5f, 0.5f, 0.01f }, { "A", 1.f, 1.f, kRepeatTolerance }, { "Z", 1.f, 10.f, depthSpread } };
        for (const auto& channel : channels) {
            const DeepChannelBuffer* fullValues = full->getChannel(channel.name);
            const DeepChannelBuffer* halfValues = half->getChannel(channel.name);
            ASSERT_TRUE((fullValues != nullptr) && (halfValues != nullptr)) << channel.name;
            ASSERT_TRUE((fullValues->data() != nullptr) && (halfValues->data() != nullptr)) << channel.name;
            const std::vector<float> a(fullValues->data(), fullValues->data() + samples);
            const std::vector<float> b(halfValues->data(), halfValues->data() + samples);
            EXPECT_NEAR(channel.centre, a[first], 0.05f * channel.centre) << channel.name;
            const float worst = worstApart(a, b, 1, 0, 1, channel.scale);
            EXPECT_GE(worst, 0.f) << channel.name;
            EXPECT_LE(worst, channel.tolerance) << channel.name;
        }
    }

private:
    QTemporaryDir _tmp;
    int _scenes = 0;
};

// Storm would expose the card itself but not the dome behind it, and twice were its own compensation left on.
TEST_F(RenderDelegatesExposure, StormHalvesTheCardAndTheVisibleDomeAlike)
{
    if (skipWithoutGL()) {
        return;
    }
    const LightLevelsTestUtils::WhiteEnvironment white;
    const std::string dome = "    def DomeLight \"Dome\"\n    {\n        asset inputs:texture:file = @" + white.path() + "@\n    }\n";
    std::vector<std::vector<float>> none;
    std::vector<std::vector<float>> full;
    std::vector<std::vector<float>> half;
    ASSERT_TRUE(renderFrame(kRenderDelegateStormId, glowingCard(std::string(), dome), &none));
    ASSERT_TRUE(renderFrame(kRenderDelegateStormId, glowingCard(kUnexposed, dome), &full));
    ASSERT_TRUE(renderFrame(kRenderDelegateStormId, glowingCard(kOneStopDown, dome), &half));
    for (std::size_t plane = 0; plane < 3; ++plane) {
        EXPECT_EQ(none[plane], full[plane]) << "plane " << plane << " of an exposure of 0 differs from no exposure's";
    }
    EXPECT_GT(centre(full[0], 4, 0), 1.9f);
    EXPECT_GT(full[0][0], 0.5f) << "the dome is not visible in the corner";
    EXPECT_EQ(0.f, worstApart(full[0], half[0], 4, 0, 3, 0.5f));
    EXPECT_EQ(0.f, worstApart(full[0], half[0], 4, 3, 4, 1.f)) << "alpha";
    EXPECT_NEAR(10.f, centre(half[1], 1, 0), 0.05f);
    EXPECT_EQ(full[1], half[1]) << "depth";
    EXPECT_NE(0.f, centre(half[2], 1, 0));
    EXPECT_EQ(full[2], half[2]) << "primId";
}

TEST_F(RenderDelegatesExposure, CyclesHalvesTheCard)
{
    if (CyclesTestUtils::cyclesOrSkip()) {
        checkPathTracedCard(kRenderDelegateCyclesId);
    }
}

TEST_F(RenderDelegatesExposure, MoonRayHalvesTheCard)
{
    if (moonRayOrSkip()) {
        checkPathTracedCard(kMoonRayRendererId);
    }
}

TEST_F(RenderDelegatesExposure, NatronUtilityIgnoresTheCamerasExposure)
{
    std::vector<std::vector<float>> full;
    std::vector<std::vector<float>> half;
    ASSERT_TRUE(renderFrame(kRenderDelegateUtilityId, glowingCard(kUnexposed), &full));
    ASSERT_TRUE(renderFrame(kRenderDelegateUtilityId, glowingCard(kOneStopDown), &half));
    EXPECT_GT(centre(full[0], 4, 0), 0.f);
    for (std::size_t plane = 0; plane < 3; ++plane) {
        EXPECT_EQ(full[plane], half[plane]) << "plane " << plane;
    }
}

TEST_F(RenderDelegatesExposure, OnlyTheLightAovsOfCyclesAreExposed)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::list<ImageLayerDesc> layers = {
        AovLayers::layer(kRenderDelegateCyclesId, "cycles:emission", "color3f", "", 0, nullptr),
        AovLayers::layer(kRenderDelegateCyclesId, "cycles:diffuse_color", "color3f", "", 0, nullptr)
    };
    std::vector<std::vector<float>> full;
    std::vector<std::vector<float>> half;
    ASSERT_TRUE(renderLayers(createRender(kRenderDelegateCyclesId, glowingCard(kUnexposed, "", "(0.4, 0.4, 0.4)", kEmissionAndAlbedoVars)), 1., layers, &full));
    ASSERT_TRUE(renderLayers(createRender(kRenderDelegateCyclesId, glowingCard(kOneStopDown, "", "(0.4, 0.4, 0.4)", kEmissionAndAlbedoVars)), 1., layers, &half));
    EXPECT_NEAR(2.f, centre(full[0], 3, 0), 0.1f);
    const float worst = worstApart(full[0], half[0], 3, 0, 3, 0.5f);
    EXPECT_GE(worst, 0.f);
    EXPECT_LE(worst, 0.01f);
    EXPECT_GT(centre(full[1], 3, 0), 0.1f);
    EXPECT_EQ(full[1], half[1]) << "the albedo";
}

TEST_F(RenderDelegatesExposure, CyclesDeepColourHalves)
{
    if (CyclesTestUtils::cyclesOrSkip()) {
        checkDeepCard(kRenderDelegateCyclesId, kRepeatTolerance);
    }
}

TEST_F(RenderDelegatesExposure, MoonRayDeepColourHalves)
{
    if (moonRayOrSkip()) {
        checkDeepCard(kMoonRayRendererId, kMoonRayDeepZSpread);
    }
}

TEST_F(RenderDelegatesExposure, AnAnimatedExposureFollowsTheFrame)
{
    if (skipWithoutGL()) {
        return;
    }
    const NodePtr node = createRender(kRenderDelegateStormId, glowingCard("        float exposure.timeSamples = { 1: 0, 2: -1 }\n"));
    const std::list<ImageLayerDesc> layers = { ImageLayerDesc::getRGBAComponents() };
    std::vector<std::vector<float>> first;
    std::vector<std::vector<float>> second;
    ASSERT_TRUE(renderLayers(node, 1., layers, &first));
    ASSERT_TRUE(renderLayers(node, 2., layers, &second));
    EXPECT_GT(centre(first[0], 4, 0), 1.9f);
    EXPECT_EQ(0.f, worstApart(first[0], second[0], 4, 0, 3, 0.5f));
    EXPECT_EQ(0.f, worstApart(first[0], second[0], 4, 3, 4, 1.f)) << "alpha";
}

// The scale is no part of what the delegate renders, so the owner's last frame is served again with it.
TEST(RenderDelegates, AChangedExposureScaleAloneChangesTheOwnersFrame)
{
    static const int owner = 0;
    std::vector<std::string> renderers;
    if (!skipWithoutGL()) {
        renderers.push_back(kRenderDelegateStormId);
    }
    if (CyclesTestUtils::cyclesOrSkip()) {
        renderers.push_back(kRenderDelegateCyclesId);
    }
    // The reference scene has no light, so its colour would be black at any exposure.
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(glowingCard(std::string())));
    for (const std::string& renderer : renderers) {
        HydraRender::Request request;
        ASSERT_TRUE(stageRequest(stage, 0x610, &owner, renderer, kExposedSize, &request));
        if (renderer == kRenderDelegateCyclesId) {
            request.settings = CyclesTestUtils::fixedSampling(4);
        } else {
            request.settings[PXR_NS::HdRenderSettingsTokens->enableExposureCompensation.GetString()] = PXR_NS::VtValue(false);
        }
        HydraRender::PlaneWindow window;
        window.plane = HydraRender::ePlaneColor;
        window.nComps = 4;
        window.x1 = 0;
        window.y1 = 0;
        window.x2 = request.width;
        window.y2 = request.height;
        std::string error;
        HydraRender::Result full;
        HydraRender::Result half;
        HydraRender::Result again;
        std::vector<float> halfWindow;
        ASSERT_TRUE(HydraRender::render(request, &full, &error)) << renderer << ": " << error;
        const std::uint64_t rendered = HydraRender::getEngineRenderCount();
        request.exposureScale = 0.5;
        ASSERT_TRUE(HydraRender::render(request, &half, &error)) << renderer << ": " << error;
        ASSERT_TRUE(HydraRender::renderWindow(request, window, &halfWindow, nullptr, &error)) << renderer << ": " << error;
        request.exposureScale = 1.;
        ASSERT_TRUE(HydraRender::render(request, &again, &error)) << renderer << ": " << error;
        EXPECT_EQ(rendered, HydraRender::getEngineRenderCount()) << renderer;
        HydraRender::release(&owner);

        ASSERT_EQ((std::size_t)kExposedSize * kExposedSize * 4, full.rgba.size()) << renderer;
        const std::size_t middle = (std::size_t)(kExposedSize / 2 * kExposedSize + kExposedSize / 2) * 4;
        EXPECT_NEAR(2.f, full.rgba[middle], 0.1f) << renderer;
        EXPECT_NEAR(1.f, full.rgba[middle + 1], 0.05f) << renderer;
        EXPECT_NEAR(0.5f, full.rgba[middle + 2], 0.025f) << renderer;
        EXPECT_EQ(0.f, worstApart(full.rgba, half.rgba, 4, 0, 3, 0.5f)) << renderer;
        EXPECT_EQ(0.f, worstApart(full.rgba, half.rgba, 4, 3, 4, 1.f)) << renderer << " alpha";
        EXPECT_EQ(half.rgba, halfWindow) << renderer;
        EXPECT_EQ(full.depth, half.depth) << renderer;
        EXPECT_EQ(full.primId, half.primId) << renderer;
        EXPECT_EQ(full.rgba, again.rgba) << renderer;
    }
    HydraRender::releaseAllCpuEngines();
}
