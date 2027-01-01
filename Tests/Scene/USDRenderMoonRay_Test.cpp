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
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <signal.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/usd/usdGeom/basisCurves.h>

#include "BaseTest.h"
#include "CancelLatencyTestUtils.h"
#include "CyclesTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepCompaction.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/MemoryGuard.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepFromImage.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/EngineReaper.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureSharedMemory.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/MoonRaySettings.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDEmissiveMaterial.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "ProjectionTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/Native/NativeGolden.h"
#include "Tests/Scene/MoonRayTestProcesses.h"
#include "Tests/TestWatchdog.h"
#include "ofxNatron.h"

NATRON_NAMESPACE_USING

using MoonRayTestProcesses::execCompChildren;
using MoonRayTestProcesses::RenderProcessStopper;
using MoonRayTestProcesses::ScopedEnv;

/*
 * Renders of Tests/fixtures/scene-moonray.usda through a USDRender set to MoonRay, headless,
 * 32x32 at 2 samples a pixel, frame 1 (MoonRay seeds its samplers from the frame number).
 *
 * The scene is checked against what it is built to give rather than a reference image: from the
 * camera at (6, 0, 0) looking down -X, both cubes' faces facing it lie at x = 0.75, 5.25 away
 * along the view, the Left cube (z = +1.2) in columns 6-13 and the Right one (z = -1.2) in columns
 * 19-26 of rows 12-19, and nothing at the centre column. MoonRay sends its fine passes at the
 * render outputs' default half precision, so depth is held to 0.01 (a half's step at 5.25 is
 * 0.004) and the face normal to 0.01 per component.
 *
 * MoonRay draws the same samples on every run, its samplers seeded from pixel and frame, but it
 * cannot add them up in the same order. Arras renders progressively (its render computation
 * offers no batch mode): each pixel takes its samples over several passes, nothing holds a
 * tile's next pass back until its last one is done, and every pass, and in vectorized execution
 * every ray bundle, atomically adds into the pixel. Float addition does not associate, so the
 * sums differ in their last bits from run to run, and the half-float fine passes round some of
 * them to the neighbouring half. A second render is held to one half step; prim ids, which are
 * not summed, are compared exactly.
 */

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray.usda";
// MoonRay's first pass includes the out-of-process Arras session start (spawning execComp and waiting
// for it to connect back), which CI load stretches to about 3 s and a cancel cannot interrupt.
const double kMoonRayAbortBoundSeconds = 5.;
// The fixture with a PortalLight, which hdMoonray has no Hydra prim type for.
const char* const kPortalFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-portal.usda";
const char* const kLooksPlane = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-plane.usda";
// A quad with the same image as a plain JPEG, as a plain PNG, and through maketx.
const char* const kTexturedJpg = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-textured.usda";
const char* const kTexturedPng = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-textured-png.usda";
const char* const kTexturedMaketx = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-textured-tx.usda";
// The fixture's cubes with materials: Left's has a green DwaBaseMaterial on outputs:moonray:surface
// and a red UsdPreviewSurface on outputs:surface, Right's only a blue UsdPreviewSurface.
const char* const kRenderContextFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-render-context.usda";
const char* const kCamera = "/World/Cam";

// Keeps the text of every coding error posted while it is attached.
class CodingErrorCollector : public PXR_NS::TfDiagnosticMgr::Delegate {
public:
    CodingErrorCollector() { PXR_NS::TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~CodingErrorCollector() override { PXR_NS::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    void IssueError(const PXR_NS::TfError& error) override
    {
        if (error.GetErrorCode() == PXR_NS::TF_DIAGNOSTIC_CODING_ERROR_TYPE) {
            std::lock_guard<std::mutex> lock(mutex);
            messages.push_back(error.GetCommentary());
        }
    }
    void IssueFatalError(const PXR_NS::TfCallContext&, const std::string&) override { }
    void IssueStatus(const PXR_NS::TfStatus&) override { }
    void IssueWarning(const PXR_NS::TfWarning&) override { }

    std::mutex mutex;
    std::vector<std::string> messages;
};
const int kSize = 32;
const int kRow = 16;
const int kLeftColumn = 10;
const int kRightColumn = 25;
const int kMissColumn = 16;
const float kFaceDistance = 5.25f;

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

// With NATRON_TEST_PROBE set, names the machine in the log: MoonRay's output can depend on its
// instruction set and core count.
class ProbeMachine : public ::testing::Environment {
public:
    virtual void SetUp() override
    {
        if (!utilityProfile::probeEnabled() || _printed) {
            return;
        }
        _printed = true;
        std::ifstream cpuinfo("/proc/cpuinfo");
        std::string line;
        std::string model;
        std::string flags;
        int cores = 0;
        while (std::getline(cpuinfo, line)) {
            const std::size_t colon = line.find(':');
            const std::string value = (colon == std::string::npos) ? std::string() : line.substr(std::min(colon + 2, line.size()));
            if (line.compare(0, 9, "processor") == 0) {
                ++cores;
            } else if (model.empty() && (line.compare(0, 10, "model name") == 0)) {
                model = value;
            } else if (flags.empty() && (line.compare(0, 5, "flags") == 0)) {
                flags = value;
            }
        }
        std::fprintf(stderr, "[  PROBE   ] machine: cpu \"%s\", avx512 %d, cores %d\n", model.c_str(), (int)(flags.find("avx512") != std::string::npos), cores);
    }

private:
    bool _printed = false;
};

::testing::Environment* const probeMachine = ::testing::AddGlobalTestEnvironment(new ProbeMachine);

std::uint32_t
bitsOf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    return bits;
}

bool
withinHalfStep(float a,
               float b)
{
    if (bitsOf(a) == bitsOf(b)) {
        return true;
    }
    if (!std::isfinite(a) || !std::isfinite(b)) {
        return false;
    }
    int exponent = 0;
    (void)std::frexp(std::max(std::fabs(a), std::fabs(b)), &exponent);
    // A half has 10 mantissa bits; its smallest step is 2^-24.
    const float step = std::ldexp(1.f, std::max(exponent - 11, -24));

    return std::fabs(a - b) <= step;
}

std::size_t
pixel(int row,
      int column)
{
    return (std::size_t)row * kSize + (std::size_t)column;
}

std::list<ImageLayerDesc>
allPlanes()
{
    static const char* const normalChannels[] = { "x", "y", "z" };
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(ImageLayerDesc("depth", std::vector<std::string>(1, "Z")));
    layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));
    layers.push_back(ImageLayerDesc("normal", std::vector<std::string>(normalChannels, normalChannels + 3)));

    return layers;
}

std::map<std::string, PXR_NS::VtValue>
pixelSamples(int samples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(samples);

    return settings;
}

int
threadCount(int pid)
{
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.compare(0, 8, "Threads:") == 0) {
            return std::atoi(line.c_str() + 8);
        }
    }

    return 0;
}

// Runs job while sampling the execComp children it starts: the most threads any of them had. A
// child alive before, such as one a replaced engine's session is still ending, is not counted.
int
peakRenderThreads(const std::function<bool()>& job)
{
    const std::vector<int> before = execCompChildren();
    std::atomic<bool> done(false);
    std::atomic<int> peak(0);
    std::thread sampler([&]() {
        while (!done.load()) {
            for (int pid : execCompChildren()) {
                if (std::find(before.begin(), before.end(), pid) == before.end()) {
                    peak = std::max(peak.load(), threadCount(pid));
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    const bool ok = job();
    done = true;
    sampler.join();

    return ok ? peak.load() : -1;
}
} // anon namespace

class USDRenderMoonRayTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(2));
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("teardown: renderer settings");
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::setRenderStatsForTests(kMoonRayRendererId, PXR_NS::VtDictionary());
        HydraRender::setMoonRayEngineNeverReadyForTests(false);
        TestWatchdog::setPhase("teardown: release cpu engines");
        HydraRender::releaseAllCpuEngines();
        TestWatchdog::setPhase("teardown: release scene queries");
        SceneQueryPool::instance().releaseIdle();
        TestWatchdog::setPhase("teardown: base");
        BaseTest::TearDown();
        _watchdog.stop();
    }

    TestWatchdog _watchdog;

    template <typename KNOB>
    static KNOB* knob(const NodePtr& node,
                      const char* name)
    {
        KNOB* k = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_TRUE(k != nullptr) << node->getPluginID() << " has no knob " << name;

        return k;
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
     * fixture read by a USDRead into a USDRenderSettings whose prim frames its camera at kSize x
     * kSize, into a USDRender whose Renderer knob picks MoonRay. Returns the USDRender, null after a gtest failure; *reader gets the USDRead.
     **/
    NodePtr createGraph(const char* fixture = kFixture,
                        NodePtr* reader = nullptr)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(read, kUSDReadParamFile);
        KnobChoice* renderer = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!file || !renderer) {
            return NodePtr();
        }
        file->setValue(std::string(fixture));
        if (!selectRenderer(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return NodePtr();
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return NodePtr();
        }
        if (reader) {
            *reader = read;
        }

        return render;
    }

    // Renders node's rgba, depth, primId and normal planes, in that order. Bypassing the cache
    // empties the caches after the render too, which releases the render engines, so with
    // keepEngine they are emptied before only, and the engine is there to ask for its settings.
    static bool renderAll(const NodePtr& node,
                          std::vector<RenderedPlane>* planes,
                          bool keepEngine = false)
    {
        std::string error;
        if (keepEngine) {
            appPTR->clearAllCaches();
        }
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), planes, &error, !keepEngine);
        TestWatchdog::setPhase("test body");
        EXPECT_TRUE(ok) << error;
        if (!ok) {
            return false;
        }
        const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
        EXPECT_EQ(4u, planes->size());
        if ((planes->size() != 4) || ((*planes)[0].pixels.size() != pixels * 4) || ((*planes)[1].pixels.size() != pixels) || ((*planes)[2].pixels.size() != pixels) || ((*planes)[3].pixels.size() != pixels * 3)) {
            ADD_FAILURE() << "the planes are not the size of the format";

            return false;
        }

        return true;
    }

    /**
     * A Request for the fixture's scene as reader gives it, through its camera, kSize x kSize,
     * with MoonRay. False after a gtest failure.
     **/
    static bool moonRayRequest(const NodePtr& reader,
                               const void* owner,
                               HydraRender::Request* request)
    {
        std::string error;
        if (reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &request->scene, &error) != EffectInstance::eRenderRoIRetCodeOk) {
            ADD_FAILURE() << error;

            return false;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(request->scene, SceneLoadSet::everything(), &error);
        if (!lease.getStage()) {
            ADD_FAILURE() << error;

            return false;
        }
        request->time = PXR_NS::UsdTimeCode(1.);
        if (!HydraRender::cameraFrustum(lease.getStage(), PXR_NS::SdfPath(kCamera), request->time, 1., HydraRender::eFitModeFill, &request->frustum, &error)) {
            ADD_FAILURE() << error;

            return false;
        }
        request->owner = owner;
        request->width = kSize;
        request->height = kSize;
        request->renderer = kMoonRayRendererId;

        return true;
    }
};

TEST_F(USDRenderMoonRayTest, BeautyAndDepth)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    EXPECT_FALSE(node->hasPersistentMessage());
    const std::vector<float>& rgba = planes[0].pixels;
    const std::vector<float>& depth = planes[1].pixels;

    const std::size_t left = pixel(kRow, kLeftColumn);
    EXPECT_GT(rgba[left * 4] + rgba[left * 4 + 1] + rgba[left * 4 + 2], 0.f);
    EXPECT_NEAR(1.f, rgba[left * 4 + 3], 1e-3f);
    // Read from cameraDepth: the distance along the view axis, not hdMoonray's window depth.
    EXPECT_NEAR(kFaceDistance, depth[left], 0.01f);
    EXPECT_NEAR(kFaceDistance, depth[pixel(kRow, kRightColumn)], 0.01f);

    const std::size_t miss = pixel(kRow, kMissColumn);
    EXPECT_TRUE(std::isinf(depth[miss]) && (depth[miss] > 0.f)) << depth[miss];
    EXPECT_EQ(0.f, rgba[miss * 4 + 3]);
}

TEST_F(USDRenderMoonRayTest, PrimIdAndNormal)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const std::vector<float>& primId = planes[2].pixels;
    const std::vector<float>& normal = planes[3].pixels;

    // hdMoonray writes Hydra's own prim and instance ids, which decode as Storm's do.
    const std::size_t left = pixel(kRow, kLeftColumn);
    const std::size_t right = pixel(kRow, kRightColumn);
    EXPECT_EQ(bitsOf(HydraRender::hashToFloat(HydraRender::primPathHash("/World/Left"))), bitsOf(primId[left]));
    EXPECT_EQ(bitsOf(HydraRender::hashToFloat(HydraRender::primPathHash("/World/Right"))), bitsOf(primId[right]));
    EXPECT_EQ(0u, bitsOf(primId[pixel(kRow, kMissColumn)]));
    std::set<std::uint32_t> ids;
    for (float value : primId) {
        if (bitsOf(value) != 0) {
            ids.insert(bitsOf(value));
        }
    }
    EXPECT_EQ(2u, ids.size());

    // The faces point down world +X, back at the camera: in its space, +Z. MoonRay writes the
    // normal in camera space already, so a second transform would turn it away.
    for (std::size_t at : { left, right }) {
        EXPECT_NEAR(0.f, normal[at * 3 + 0], 0.01f) << at;
        EXPECT_NEAR(0.f, normal[at * 3 + 1], 0.01f) << at;
        EXPECT_NEAR(1.f, normal[at * 3 + 2], 0.01f) << at;
    }
    const std::size_t miss = pixel(kRow, kMissColumn);
    EXPECT_EQ(0.f, normal[miss * 3]);
    EXPECT_EQ(0.f, normal[miss * 3 + 1]);
    EXPECT_EQ(0.f, normal[miss * 3 + 2]);
}

// A PortalLight has no hdMoonray prim type: Hydra would drop it silently, so the node warns of it
// by path and type, and renders the rest as before.
TEST_F(USDRenderMoonRayTest, WarnsOfAnUnsupportedLightAndStillRenders)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_FALSE(MoonRayAovs::supportedPrimTypes().empty());
    NodePtr node = createGraph(kPortalFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));

    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Portal (PortalLight)"))) << message.toStdString();

    const std::size_t left = pixel(kRow, kLeftColumn);
    EXPECT_GT(planes[0].pixels[left * 4] + planes[0].pixels[left * 4 + 1] + planes[0].pixels[left * 4 + 2], 0.f);

    // The warning goes with the light.
    NodePtr plain = createGraph();
    ASSERT_TRUE(bool(plain));
    ASSERT_TRUE(renderAll(plain, &planes));
    EXPECT_FALSE(plain->hasPersistentMessage());
}

// hdMoonray has no stop: an aborted render destroys the engine, whose Arras session ends its
// execComp as it goes. The execComp's polite SIGTERM shutdown takes 0.6 to 1.1 s on an idle
// machine and up to 1.5 s on a loaded CI runner; the bound leaves room above that and still fails a
// shutdown that has regressed to several seconds.
TEST_F(USDRenderMoonRayTest, AbortEndsTheRenderProcessPromptly)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // Enough samples that the frame is still rendering when it is aborted.
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    Clock::time_point abortedAt;
    bool abortSeen = false;
    request.aborted = [&]() {
        if (!abortSeen && (Clock::now() - start > std::chrono::milliseconds(500))) {
            abortSeen = true;
            abortedAt = Clock::now();
        }

        return abortSeen;
    };
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render until abort");
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    TestWatchdog::setPhase("abort shutdown");
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    const std::chrono::milliseconds kShutdownBound(2500);
    while (!execCompChildren().empty() && (Clock::now() - abortedAt < kShutdownBound)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - abortedAt).count();
    EXPECT_LT(seconds, std::chrono::duration<double>(kShutdownBound).count());
    EXPECT_TRUE(execCompChildren().empty());
    HydraRender::release(&owner);
}

// A fresh engine's large frame aborted 300 ms into its first pass returns within the abort bound, although
// the session takes longer than that to end its render process: the engine ends on the reaper,
// which takes the process with it. The next render of the same request makes a working engine.
TEST_F(USDRenderMoonRayTest, AbortOfALargeFrameReturnsPromptly)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int kLargeSize = 2048;
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.width = kLargeSize;
    request.height = kLargeSize;

    TestWatchdog::setPhase("render until abort");
    const std::size_t reaped = EngineReaper::instance().getReapedCount();
    const std::uint64_t abortBuilds = HydraRender::getEngineBuildCount();
    const CancelLatencyTestUtils::Aborted aborted = CancelLatencyTestUtils::renderAbortedIntoFirstPass(request, 300);
    EXPECT_FALSE(aborted.rendered);
    ASSERT_TRUE(aborted.abortSeen) << "the render ended before it was aborted: " << aborted.error;
    const HydraRender::StartupTiming startup = HydraRender::getStartupTiming();
    std::printf("[ ABORT    ] MoonRay %dx%d: render() returned %.3f s after the abort, %llu engines made; reaper wait %.3f s (cancelled %d), newEngine %.3f s (cancelled %d), first pass %.3f s (cancelled %d)\n",
                kLargeSize, kLargeSize, aborted.seconds, static_cast<unsigned long long>(HydraRender::getEngineBuildCount() - abortBuilds),
                startup.reaperSeconds, startup.cancelRequestedByReaperEnd, startup.engineSeconds, startup.cancelRequestedByEngineEnd,
                startup.firstPassSeconds, startup.cancelRequestedByFirstPassEnd);
    EXPECT_LT(aborted.seconds, kMoonRayAbortBoundSeconds) << aborted.error;
    EXPECT_NE(std::string::npos, aborted.error.find("cancelled")) << aborted.error;
    EXPECT_LT(reaped, EngineReaper::instance().getReapedCount()) << "the aborted engine was not handed to the reaper";

    TestWatchdog::setPhase("render after abort");
    typedef std::chrono::steady_clock Clock;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(2));
    HydraRender::Result result;
    std::string error;
    const Clock::time_point renderStart = Clock::now();
    EXPECT_TRUE(HydraRender::render(request, &result, &error)) << error;
    const double renderSeconds = std::chrono::duration<double>(Clock::now() - renderStart).count();
    const std::uint64_t madeAfter = HydraRender::getEngineBuildCount() - builds;
    std::printf("[ ABORT    ] MoonRay %dx%d: the next render took %.3f s, %d passes, %llu engines made (%d remade), load %.3f s, total %.3f s\n",
                kLargeSize,
                kLargeSize,
                renderSeconds,
                result.trace.passes,
                (unsigned long long)madeAfter,
                result.trace.remakes,
                result.trace.loadSeconds,
                result.trace.totalSeconds);
    // The next engine is made only once the reaped one is destroyed, so only the new session's render process is
    // left, given the time AbortEndsTheRenderProcessPromptly allows an ended session's process to exit.
    const std::chrono::milliseconds kShutdownBound(2500);
    const Clock::time_point renderedAt = Clock::now();
    while ((execCompChildren().size() > 1) && (Clock::now() - renderedAt < kShutdownBound)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_LE(execCompChildren().size(), 1u);
    // The request names no AOV, so the frame comes back in rgba and depth.
    const std::size_t pixels = (std::size_t)kLargeSize * (std::size_t)kLargeSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    ASSERT_EQ(pixels, result.depth.size());
    const int scale = kLargeSize / kSize;
    const std::size_t left = (std::size_t)(kRow * scale + scale / 2) * (std::size_t)kLargeSize + (std::size_t)(kLeftColumn * scale + scale / 2);
    EXPECT_NEAR(1.f, result.rgba[left * 4 + 3], 1e-3f);
    EXPECT_NEAR(kFaceDistance, result.depth[left], 0.01f);

    TestWatchdog::setPhase("release");
    // release() only queues the release on the render thread; this waits for it and for the reaper.
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
    // Arras reaps the render process on a thread of its own once the session has ended, so it may outlive the
    // engine briefly; the bound is Arras's own wait for a process to stop, then for its SIGTERM.
    const std::chrono::seconds kExitBound(10);
    const Clock::time_point releasedAt = Clock::now();
    while (!execCompChildren().empty() && (Clock::now() - releasedAt < kExitBound)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(execCompChildren().empty());
}

// A refining request gets MoonRay's frame back at each new image its session sends, not only once
// the samples it counts rise: on this small image the count, read off MoonRay's progress, reaches
// its last value under the cap while most of the shading is still to come. Light and material
// samples far over their defaults keep the frame from completing while its images go on, and a
// higher frame rate sends them often. A request of a sequence already answered gets that same
// pass again.
TEST_F(USDRenderMoonRayTest, ARefiningRequestReturnsEachNewImage)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings = pixelSamples(2);
    settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(16);
    settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(16);
    settings["maxFps"] = PXR_NS::VtValue(120.f);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.threads = 2;
    request.interactive = true;
    request.refine = true;
    request.refineKey = 1;

    const int kMaxRequests = 2000;
    std::vector<int> partialSamples;
    bool convergedSeen = false;
    bool repeatChecked = false;
    TestWatchdog::setPhase("refine until converged");
    for (int i = 0; (i < kMaxRequests) && !convergedSeen; ++i) {
        request.sequence = (std::uint64_t)i + 1;
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << "request " << request.sequence << ": " << error;
        EXPECT_FALSE(result.engineLost) << "request " << request.sequence;
        if (!result.partial) {
            convergedSeen = true;
            EXPECT_EQ(result.targetSamples, result.samples);
            break;
        }
        partialSamples.push_back(result.samples);
        if (!repeatChecked) {
            repeatChecked = true;
            HydraRender::Result repeated;
            ASSERT_TRUE(HydraRender::render(request, &repeated, &error)) << error;
            EXPECT_TRUE(repeated.partial);
            EXPECT_EQ(result.samples, repeated.samples);
            ASSERT_EQ(result.rgba.size(), repeated.rgba.size());
            EXPECT_TRUE(std::memcmp(result.rgba.data(), repeated.rgba.data(), result.rgba.size() * sizeof(float)) == 0) << "a repeated sequence got other pixels";
        }
    }
    TestWatchdog::setPhase("test body");
    std::printf("[   NOTE   ] samples per partial:");
    for (int samples : partialSamples) {
        std::printf(" %d", samples);
    }
    std::printf("\n");
    EXPECT_TRUE(convergedSeen) << "no converged frame in " << kMaxRequests << " requests";
    EXPECT_TRUE(repeatChecked) << "no partial frame to repeat";
    EXPECT_GE(partialSamples.size(), 3u);
    bool repeatedCount = false;
    for (std::size_t i = 1; i < partialSamples.size(); ++i) {
        repeatedCount = repeatedCount || (partialSamples[i] == partialSamples[i - 1]);
    }
    EXPECT_TRUE(repeatedCount) << "no two partial frames in a row at one sample count";
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
}

// Pixel samples left at MoonRay's default reach the delegate as no setting at all, and its engine
// then reports none: the count of a refining request still goes out of MoonRay's own 8, squared.
TEST_F(USDRenderMoonRayTest, ARefiningRequestAtTheDefaultPixelSamplesCountsItsSamples)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(4);
    settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(4);
    settings["maxFps"] = PXR_NS::VtValue(120.f);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.threads = 2;
    request.interactive = true;
    request.refine = true;
    request.refineKey = 1;

    const int kDefaultSamplesPerPixel = 64;
    const int kMaxRequests = 2000;
    int partials = 0;
    bool convergedSeen = false;
    TestWatchdog::setPhase("refine until converged");
    for (int i = 0; (i < kMaxRequests) && !convergedSeen; ++i) {
        request.sequence = (std::uint64_t)i + 1;
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << "request " << request.sequence << ": " << error;
        EXPECT_EQ(kDefaultSamplesPerPixel, result.targetSamples) << "request " << request.sequence;
        if (!result.partial) {
            convergedSeen = true;
            EXPECT_EQ(kDefaultSamplesPerPixel, result.samples);
            break;
        }
        ++partials;
        EXPECT_GE(result.samples, 1) << "a partial frame without a sample count";
        EXPECT_LT(result.samples, kDefaultSamplesPerPixel);
    }
    TestWatchdog::setPhase("test body");
    std::printf("[   NOTE   ] partial frames at the default pixel samples: %d\n", partials);
    EXPECT_TRUE(convergedSeen) << "no converged frame in " << kMaxRequests << " requests";
    EXPECT_GE(partials, 1);
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
}

// A refining request that changes only its size keeps the engine, whose session goes on reporting
// the progress and images of the frame of the old size until one of the new size arrives: no pass
// of that old frame comes back, nor an error that it is not the size asked for, and the frame
// refines to convergence at the new size.
TEST_F(USDRenderMoonRayTest, ARefiningRequestOfANewSizeReturnsOnlyFramesOfThatSize)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings = pixelSamples(2);
    settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(16);
    settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(16);
    settings["maxFps"] = PXR_NS::VtValue(120.f);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    const int kOldSize = 2 * kSize;
    request.width = kOldSize;
    request.height = kOldSize;
    request.threads = 2;
    request.interactive = true;
    request.refine = true;
    request.refineKey = 1;

    const int kMaxRequests = 2000;
    std::uint64_t sequence = 0;
    bool oldPartialSeen = false;
    TestWatchdog::setPhase("refine at the old size");
    for (int i = 0; (i < kMaxRequests) && !oldPartialSeen; ++i) {
        request.sequence = ++sequence;
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << "request " << request.sequence << ": " << error;
        ASSERT_EQ((std::size_t)kOldSize * (std::size_t)kOldSize * 4, result.rgba.size());
        if (!result.partial) {
            break;
        }
        oldPartialSeen = true;
    }
    EXPECT_TRUE(oldPartialSeen) << "the frame of the old size converged before any partial frame";

    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    request.width = kSize;
    request.height = kSize;
    const std::size_t newValues = (std::size_t)kSize * (std::size_t)kSize * 4;
    int partials = 0;
    bool convergedSeen = false;
    std::uint64_t buildsAfterFirst = 0;
    TestWatchdog::setPhase("refine at the new size until converged");
    for (int i = 0; (i < kMaxRequests) && !convergedSeen; ++i) {
        request.sequence = ++sequence;
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << "request " << request.sequence << ": " << error;
        if (i == 0) {
            buildsAfterFirst = HydraRender::getEngineBuildCount();
        }
        ASSERT_EQ(newValues, result.rgba.size()) << "request " << request.sequence << ", partial " << result.partial;
        if (!result.partial) {
            convergedSeen = true;
            EXPECT_EQ(result.targetSamples, result.samples);
            break;
        }
        ++partials;
    }
    TestWatchdog::setPhase("test body");
    // A stall watch firing later, on a slow runner, makes the engine again too: only the first
    // request of the new size tells whether the size change did.
    std::printf("[   NOTE   ] %d partial frames at the new size, %llu engines made, %llu after the first request\n", partials, (unsigned long long)(HydraRender::getEngineBuildCount() - builds), (unsigned long long)(HydraRender::getEngineBuildCount() - buildsAfterFirst));
    EXPECT_TRUE(convergedSeen) << "no converged frame in " << kMaxRequests << " requests";
    EXPECT_EQ(builds, buildsAfterFirst) << "the size change made the engine again, so the old frame was never in its buffers";
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
}

// Releasing one owner's engine does not block the render thread: the released engine ends its
// session on the reaper, for a second or more, rather than on the render thread ahead of every job
// queued behind the release. A render asked for straight after it and aborted while it waits for
// the reaper returns within a second. Should the reaper have ended the released session before that
// render waits, the abort comes 100 ms after it was asked for and may land in MoonRay's first pass,
// whose end it waits for, so its latency is only printed.
TEST_F(USDRenderMoonRayTest, AReleasedEngineDoesNotBlockTheRenderThread)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static int releasedOwner = 1;
    static int abortedOwner = 2;
    HydraRender::Request released;
    ASSERT_TRUE(moonRayRequest(reader, &releasedOwner, &released));
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &abortedOwner, &request));

    TestWatchdog::setPhase("render the released owner");
    {
        HydraRender::Result result;
        std::string error;
        ASSERT_TRUE(HydraRender::render(released, &result, &error)) << error;
    }
    ASSERT_TRUE(HydraRender::waitForReapedEngines(30000));

    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    typedef std::chrono::steady_clock Clock;
    const std::size_t reaped = EngineReaper::instance().getReapedCount();
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    bool abortSeen = false;
    bool reaperAwaited = false;
    Clock::time_point abortedAt;
    TestWatchdog::setPhase("render until abort after a release");
    // getCpuEngineCount() returns once the render thread has run every job queued before it, the
    // release included, so this times the release on the render thread. Ending the MoonRay session
    // there takes a second or more.
    const double kReleaseBound = 0.25;
    const Clock::time_point releaseStart = Clock::now();
    HydraRender::release(&releasedOwner);
    // Draining the render thread runs the release before the next render, so the reaped count it
    // leaves is the released engine's alone, whatever the aborted render's own engine does later.
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());
    const double releaseSeconds = std::chrono::duration<double>(Clock::now() - releaseStart).count();
    std::printf("[ RELEASE  ] MoonRay: the render thread ran the release in %.3f s\n", releaseSeconds);
    EXPECT_LT(releaseSeconds, kReleaseBound) << "the release ended the engine on the render thread";
    const std::size_t reapedByRelease = EngineReaper::instance().getReapedCount();
    EXPECT_LT(reaped, reapedByRelease) << "the released engine was not handed to the reaper";
    const Clock::time_point start = Clock::now();
    request.aborted = [&]() {
        if (!abortSeen) {
            reaperAwaited = HydraRender::getReaperWaiterCount() > 0;
            if (reaperAwaited || (Clock::now() - start > std::chrono::milliseconds(100))) {
                abortSeen = true;
                abortedAt = Clock::now();
            }
        }

        return abortSeen;
    };
    HydraRender::Result result;
    std::string error;
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    const Clock::time_point returnedAt = Clock::now();
    TestWatchdog::setPhase("test body");
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    const double seconds = std::chrono::duration<double>(returnedAt - abortedAt).count();
    std::printf("[ ABORT    ] MoonRay after a release: render() returned %.3f s after the abort (%s), %llu engines made, %llu reaped\n",
                seconds,
                reaperAwaited ? "waiting for the reaper" : "at 100 ms",
                (unsigned long long)(HydraRender::getEngineBuildCount() - builds),
                (unsigned long long)(EngineReaper::instance().getReapedCount() - reaped));
    if (reaperAwaited) {
        EXPECT_LT(seconds, 1.) << error;
    }
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;

    TestWatchdog::setPhase("release");
    HydraRender::release(&abortedOwner);
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
}

// A MoonRay session whose render process stops answering mid-render cannot hold the render: once
// its progress has held still for NATRON_DELEGATE_STALL_S the engine is made again, and when the
// next session's progress holds still as long, the render fails and says why. Each execComp the
// render starts is stopped once its session is rendering, and continued once the render has
// returned, so that its session's shutdown can end it. The startup bound stays long: a session
// slow to start on a loaded runner must not meet it before its process is stopped.
TEST_F(USDRenderMoonRayTest, ARenderProcessThatStopsAnsweringFailsTheRender)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int kStallSeconds = 3;
    // Two sessions' start and first frame on a loaded runner, and the engine's remaking.
    const std::chrono::seconds kSlack(60);
    const std::chrono::seconds kReapBound(15);
    const int kStartupStallSeconds = 120;
    const ScopedEnv stallBound("NATRON_DELEGATE_STALL_S", std::to_string(kStallSeconds).c_str());
    const ScopedEnv startupStallBound("NATRON_DELEGATE_STARTUP_STALL_S", std::to_string(kStartupStallSeconds).c_str());
    // Enough samples that the frame is still rendering when its process is stopped.
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    RenderProcessStopper stopper(kReapBound);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render until the stall bound");
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    const bool rendered = HydraRender::render(request, &result, &error);
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    const std::vector<int> wereStopped = stopper.stopNoMore();

    EXPECT_FALSE(rendered) << "the render finished before its render process was stopped";
    EXPECT_NE(std::string::npos, error.find("stopped answering")) << error;
    // The first session's process, then the one its engine was made again with.
    EXPECT_EQ(2u, wereStopped.size());
    EXPECT_LT(seconds, 2. * kStallSeconds + std::chrono::duration<double>(kSlack).count());

    TestWatchdog::setPhase("stopped render processes exit");
    EXPECT_TRUE(stopper.continueAndReap()) << "a stopped render process outlived its session";
    HydraRender::release(&owner);
}

// A MoonRay session whose engine never comes ready fails the render after NATRON_DELEGATE_ENGINE_STALL_S,
// once its engine was made again, and says so: a render process stuck before it could start sends
// nothing, so the render must not wait out the startup bound meant for heavy scenes.
TEST_F(USDRenderMoonRayTest, AnEngineThatNeverComesReadyFailsTheRenderFast)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int kEngineStallSeconds = 2;
    // Two sessions' start on a loaded runner, and the engine's remaking.
    const std::chrono::seconds kSlack(60);
    const ScopedEnv engineStallBound("NATRON_DELEGATE_ENGINE_STALL_S", std::to_string(kEngineStallSeconds).c_str());
    const ScopedEnv stallBound("NATRON_DELEGATE_STALL_S", "600");
    const ScopedEnv startupStallBound("NATRON_DELEGATE_STARTUP_STALL_S", "600");
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    HydraRender::setMoonRayEngineNeverReadyForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render until the engine stall bound");
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    const bool rendered = HydraRender::render(request, &result, &error);
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    HydraRender::setMoonRayEngineNeverReadyForTests(false);

    EXPECT_FALSE(rendered) << "the render finished although its engine never came ready";
    EXPECT_NE(std::string::npos, error.find("never came ready")) << error;
    EXPECT_GE(seconds, 2. * kEngineStallSeconds);
    EXPECT_LT(seconds, 2. * kEngineStallSeconds + std::chrono::duration<double>(kSlack).count());
    HydraRender::release(&owner);
}

// A render waiting for an engine that never comes ready still ends at once when it is aborted.
TEST_F(USDRenderMoonRayTest, AnAbortEndsARenderWaitingForItsEngine)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const ScopedEnv engineStallBound("NATRON_DELEGATE_ENGINE_STALL_S", "600");
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    Clock::time_point abortedAt;
    bool abortSeen = false;
    request.aborted = [&]() {
        if (!abortSeen && (Clock::now() - start > std::chrono::milliseconds(500))) {
            abortSeen = true;
            abortedAt = Clock::now();
        }

        return abortSeen;
    };
    HydraRender::setMoonRayEngineNeverReadyForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render waiting for its engine until abort");
    const bool rendered = HydraRender::render(request, &result, &error);
    const Clock::time_point returned = Clock::now();
    HydraRender::setMoonRayEngineNeverReadyForTests(false);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_LT(std::chrono::duration<double>(returned - abortedAt).count(), 2.5);
    HydraRender::release(&owner);
}

// A session whose engine came ready and whose render process is still loading the scene it was sent
// sends nothing until its render prep reports, for as long as the scene is heavy: neither the engine
// bound nor the startup bound ends that wait, and the render waits until it is aborted.
TEST_F(USDRenderMoonRayTest, ASessionLoadingItsSceneIsNotFailedByTheEngineBound)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int kBoundSeconds = 1;
    // Past the engine and startup bounds, each met twice, with the remaking between.
    const std::chrono::milliseconds kWait(6 * kBoundSeconds * 1000);
    const ScopedEnv engineStallBound("NATRON_DELEGATE_ENGINE_STALL_S", std::to_string(kBoundSeconds).c_str());
    const ScopedEnv startupStallBound("NATRON_DELEGATE_STARTUP_STALL_S", std::to_string(kBoundSeconds).c_str());
    const ScopedEnv stallBound("NATRON_DELEGATE_STALL_S", std::to_string(kBoundSeconds).c_str());
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    bool abortSeen = false;
    request.aborted = [&]() {
        abortSeen = abortSeen || (Clock::now() - start > kWait);

        return abortSeen;
    };
    HydraRender::setMoonRaySceneLoadingForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render loading its scene until abort");
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::setMoonRaySceneLoadingForTests(false);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_EQ(std::string::npos, error.find("never came ready")) << error;
    EXPECT_EQ(std::string::npos, error.find("stopped answering")) << error;
    HydraRender::release(&owner);
}

namespace {
class ScopedNoProgressLimit {
public:
    explicit ScopedNoProgressLimit(std::chrono::milliseconds limit)
        : _before(HydraRender::getNoProgressLimit())
    {
        HydraRender::setNoProgressLimit(limit);
    }

    ~ScopedNoProgressLimit()
    {
        HydraRender::setNoProgressLimit(_before);
    }

    ScopedNoProgressLimit(const ScopedNoProgressLimit&) = delete;
    ScopedNoProgressLimit& operator=(const ScopedNoProgressLimit&) = delete;

private:
    std::chrono::milliseconds _before;
};

// Whether error names any bound on a silent or stalled render rather than the abort.
bool
namesABound(const std::string& error)
{
    return (error.find("made no progress") != std::string::npos) || (error.find("never came ready") != std::string::npos) || (error.find("sent no frame") != std::string::npos) || (error.find("stopped answering") != std::string::npos);
}
} // anon namespace

// A viewer's render is its user's to cancel: a session that never sends a frame outlives every
// bound, the no-progress one included, and the render ends only when it is aborted.
TEST_F(USDRenderMoonRayTest, AnInteractiveRenderThatHoldsStillRunsUntilAborted)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int kBoundSeconds = 1;
    const std::chrono::milliseconds kWait(3 * kBoundSeconds * 1000 + 500);
    const std::string bound = std::to_string(kBoundSeconds);
    const ScopedEnv engineStallBound("NATRON_DELEGATE_ENGINE_STALL_S", bound.c_str());
    const ScopedEnv startupStallBound("NATRON_DELEGATE_STARTUP_STALL_S", bound.c_str());
    const ScopedEnv stallBound("NATRON_DELEGATE_STALL_S", bound.c_str());
    const ScopedNoProgressLimit noProgress(std::chrono::seconds(kBoundSeconds));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.interactive = true;

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    Clock::time_point abortedAt;
    bool abortSeen = false;
    request.aborted = [&]() {
        if (!abortSeen && (Clock::now() - start > kWait)) {
            abortSeen = true;
            abortedAt = Clock::now();
        }

        return abortSeen;
    };
    HydraRender::setMoonRaySessionSilentForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("interactive render of a silent session until abort");
    const bool rendered = HydraRender::render(request, &result, &error);
    const Clock::time_point returned = Clock::now();
    HydraRender::setMoonRaySessionSilentForTests(false);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_FALSE(namesABound(error)) << error;
    EXPECT_LT(std::chrono::duration<double>(returned - abortedAt).count(), 2.5);
    HydraRender::release(&owner);
}

// The state letter of process pid in /proc, or 0 when it is gone.
static char
processState(int pid)
{
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(stat, line)) {
        return 0;
    }
    const std::string::size_type close = line.rfind(')');
    if ((close == std::string::npos) || (close + 2 >= line.size())) {
        return 0;
    }

    return line[close + 2];
}

// A viewer's cancel of a refining render ends its session, where an ordinary cancel keeps the engine to go on
// from: the render process exits although the session never sent a frame.
TEST_F(USDRenderMoonRayTest, ACancelThatEndsTheSessionEndsTheRenderProcess)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.interactive = true;
    request.refine = true;
    request.refineKey = 1;
    request.sequence = 1;

    typedef std::chrono::steady_clock Clock;
    Clock::time_point sawProcess;
    bool processSeen = false;
    std::atomic<bool> abortSeen(false);
    Clock::time_point abortedAt;
    request.aborted = [&]() {
        if (!processSeen && !execCompChildren().empty()) {
            processSeen = true;
            sawProcess = Clock::now();
        }
        if (processSeen && !abortSeen && (Clock::now() - sawProcess > std::chrono::milliseconds(500))) {
            abortedAt = Clock::now();
            abortSeen = true;
        }

        return abortSeen.load();
    };
    request.endsSession = [&abortSeen]() { return abortSeen.load(); };
    HydraRender::setMoonRaySessionSilentForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("refining render of a silent session until its session is ended");
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    HydraRender::setMoonRaySessionSilentForTests(false);
    TestWatchdog::setPhase("session shutdown");
    ASSERT_TRUE(abortSeen) << "the render ended before it was cancelled: " << error;
    const std::chrono::milliseconds kShutdownBound(2500);
    while (!execCompChildren().empty() && (Clock::now() - abortedAt < kShutdownBound)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(execCompChildren().empty()) << "the render process outlived its session by "
                                            << std::chrono::duration<double>(Clock::now() - abortedAt).count() << " s";
    EXPECT_FALSE(HydraRender::enginePaused(&owner));
    HydraRender::release(&owner);
}

// A refining render held before its first frame stops its render process where it is, and keeps it through the
// cancel that ends the held request: the next request, no longer held, goes on in the same process, and its
// samples rise.
TEST_F(USDRenderMoonRayTest, AHeldRenderPausesItsProcessAndTheNextRequestContinuesIt)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(64));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.interactive = true;
    request.refine = true;
    request.refineKey = 1;
    request.sequence = 1;

    typedef std::chrono::steady_clock Clock;
    std::atomic<bool> hold(false);
    std::atomic<int> heldProcess(0);
    std::atomic<bool> stoppedSeen(false);
    Clock::time_point heldAt;
    request.holding = [&]() {
        if (!hold) {
            const std::vector<int> children = execCompChildren();
            if (!children.empty()) {
                heldProcess = children.front();
                heldAt = Clock::now();
                hold = true;
            }
        }

        return hold.load();
    };
    request.hold = false;
    request.aborted = [&]() {
        if (hold && !stoppedSeen && (processState(heldProcess) == 'T')) {
            stoppedSeen = true;
        }

        return hold && (stoppedSeen || (Clock::now() - heldAt > std::chrono::seconds(5)));
    };
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("refining render held once its process starts");
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    ASSERT_TRUE(hold) << "no render process appeared: " << error;
    EXPECT_TRUE(stoppedSeen) << "the held render process was not stopped";
    EXPECT_TRUE(HydraRender::enginePaused(&owner));
    ASSERT_NE(0, processState(heldProcess)) << "the held render process ended";

    request.holding = std::function<bool()>();
    request.aborted = std::function<bool()>();
    int lastSamples = -1;
    bool converged = false;
    const int kMaxRequests = 2000;
    TestWatchdog::setPhase("refine after the hold");
    for (int i = 0; (i < kMaxRequests) && !converged; ++i) {
        request.sequence = (std::uint64_t)i + 2;
        HydraRender::Result next;
        ASSERT_TRUE(HydraRender::render(request, &next, &error)) << "request " << request.sequence << ": " << error;
        const std::vector<int> children = execCompChildren();
        ASSERT_EQ(1u, children.size());
        EXPECT_EQ(heldProcess.load(), children.front()) << "the session was made again";
        EXPECT_NE('T', processState(children.front()));
        lastSamples = next.samples;
        converged = !next.partial;
    }
    TestWatchdog::setPhase("test body");
    EXPECT_FALSE(HydraRender::enginePaused(&owner));
    EXPECT_TRUE(converged);
    EXPECT_GT(lastSamples, 0);
    HydraRender::release(&owner);
}

// A render to disk still loading its scene is not stopped by the no-progress limit either: the
// render process sends nothing while it decodes a heavy scene.
TEST_F(USDRenderMoonRayTest, ASessionLoadingItsSceneOutlivesTheNoProgressLimit)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::chrono::seconds kLimit(2);
    const std::chrono::milliseconds kWait(3 * 2000);
    const ScopedNoProgressLimit noProgress(kLimit);
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    ASSERT_FALSE(request.interactive);

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    bool abortSeen = false;
    request.aborted = [&]() {
        abortSeen = abortSeen || (Clock::now() - start > kWait);

        return abortSeen;
    };
    HydraRender::setMoonRaySceneLoadingForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render loading its scene past the no-progress limit");
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::setMoonRaySceneLoadingForTests(false);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_FALSE(namesABound(error)) << error;
    HydraRender::release(&owner);
}

namespace {
const char* const kMemoryFloorVariable = "NATRON_RENDER_MEMORY_FLOOR_MB";
// More memory than any machine has, so that every read is under the floor.
const std::uint64_t kUnreachableFloor = std::numeric_limits<std::uint64_t>::max();

class ScopedMemoryFloor {
public:
    explicit ScopedMemoryFloor(std::uint64_t bytes)
    {
        MemoryGuard::setFloorForTests(bytes);
    }

    ~ScopedMemoryFloor()
    {
        MemoryGuard::setFloorForTests(0);
    }

    ScopedMemoryFloor(const ScopedMemoryFloor&) = delete;
    ScopedMemoryFloor& operator=(const ScopedMemoryFloor&) = delete;
};
} // anon namespace

// A render nobody watches is stopped, and its render process ended, once the machine's memory
// has stayed under the floor for the guard's confirmation, whatever its progress.
TEST_F(USDRenderMoonRayTest, ARenderLeftWithoutMemoryFailsAndEndsItsRenderProcess)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // The guard's confirmation, and the stop under a loaded runner. Whether the render answered its cancel
    // or was only ended by the termination after it is told by the termination count, not by this bound.
    const double kStopBound = 3.;
    const std::chrono::milliseconds kShutdownBound(5000);
    // Enough samples that the frame is still rendering when the guard trips.
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    ASSERT_FALSE(request.interactive);

    typedef std::chrono::steady_clock Clock;
    const std::vector<int> before = execCompChildren();
    std::atomic<bool> done(false);
    std::atomic<bool> childSeen(false);
    Clock::time_point childSeenAt;
    std::thread sampler([&]() {
        while (!done.load() && !childSeen.load()) {
            for (int pid : execCompChildren()) {
                if (std::find(before.begin(), before.end(), pid) == before.end()) {
                    childSeenAt = Clock::now();
                    childSeen = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    HydraRender::Result result;
    std::string error;
    bool rendered = false;
    const std::uint64_t terminations = HydraRender::getMemoryTerminationCount();
    {
        const ScopedMemoryFloor floor(kUnreachableFloor);
        TestWatchdog::setPhase("render under an unreachable memory floor");
        rendered = HydraRender::render(request, &result, &error);
    }
    const Clock::time_point returned = Clock::now();
    done = true;
    sampler.join();

    EXPECT_FALSE(rendered) << "the render finished although the machine read as out of memory";
    EXPECT_NE(std::string::npos, error.find("out of memory")) << error;
    EXPECT_NE(std::string::npos, error.find("Moonray")) << error;
    EXPECT_NE(std::string::npos, error.find(kMemoryFloorVariable)) << error;
    ASSERT_TRUE(childSeen.load()) << "no render process was started: " << error;
    EXPECT_LT(std::chrono::duration<double>(returned - childSeenAt).count(), kStopBound);
    EXPECT_EQ(terminations, HydraRender::getMemoryTerminationCount()) << "the render did not answer its cancel: its render process had to be terminated";

    TestWatchdog::setPhase("render process exits");
    while (!execCompChildren().empty() && (Clock::now() - returned < kShutdownBound)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(execCompChildren().empty()) << "the render process outlived the render stopped for memory";
    HydraRender::release(&owner);
}

// A viewer's render goes on while the machine is low on memory: its node is warned through the
// request's memoryWarning, and the warning is cleared once the machine has room again.
TEST_F(USDRenderMoonRayTest, AnInteractiveRenderLowOnMemoryWarnsAndGoesOn)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::chrono::seconds kGiveUp(60);
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.interactive = true;

    // The warning comes from the render's waiter and the abort is asked from the render thread.
    std::mutex warningsMutex;
    std::vector<std::string> warnings;
    std::atomic<bool> warned(false);
    std::atomic<bool> cleared(false);
    request.memoryWarning = [&](const std::string& warning) {
        const std::lock_guard<std::mutex> lock(warningsMutex);
        warnings.push_back(warning);
        if (!warning.empty() && !warned.load()) {
            warned = true;
            // A floor any machine clears.
            MemoryGuard::setFloorForTests(1);
        } else if (warning.empty() && warned.load()) {
            cleared = true;
        }
    };
    const ScopedMemoryFloor floor(kUnreachableFloor);
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    request.aborted = [&]() { return cleared.load() || (Clock::now() - start > kGiveUp); };
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("interactive render low on memory until the warning clears");
    const bool rendered = HydraRender::render(request, &result, &error);
    const std::lock_guard<std::mutex> lock(warningsMutex);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(warned.load()) << "the render was never warned about memory: " << error;
    EXPECT_TRUE(cleared.load()) << "the warning was not cleared once the machine had room: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_EQ(std::string::npos, error.find("out of memory")) << error;
    bool sawWarning = false;
    for (const std::string& warning : warnings) {
        if (!warning.empty()) {
            sawWarning = true;
            EXPECT_NE(std::string::npos, warning.find("Memory is low")) << warning;
        }
    }
    EXPECT_TRUE(sawWarning);
    HydraRender::release(&owner);
}

// While a session has sent no frame, its render reports where the session is, which a viewer
// shows in place of the sample count; MoonRay reports no memory of its own, and the status goes
// once the render returns.
TEST_F(USDRenderMoonRayTest, ARenderInFlightReportsTheSessionStatus)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::chrono::seconds kGiveUp(30);
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.interactive = true;
    request.refine = true;

    EXPECT_FALSE(HydraRender::liveStatus(&owner).has_value());
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    std::optional<HydraRender::LiveStatus> seen;
    request.aborted = [&]() {
        const std::optional<HydraRender::LiveStatus> live = HydraRender::liveStatus(&owner);
        if (live && (live->status != HydraRender::kLiveStatusStarting)) {
            seen = live;
        }

        return seen.has_value() || (Clock::now() - start > kGiveUp);
    };
    HydraRender::setMoonRaySessionSilentForTests(true);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render of a silent session until its status is read");
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::setMoonRaySessionSilentForTests(false);

    EXPECT_FALSE(rendered);
    ASSERT_TRUE(seen.has_value()) << "no status was read while the render ran: " << error;
    // The session's own status replaces the one shown while the engine is made, with no blank between.
    EXPECT_EQ("Connected", seen->status);
    EXPECT_NE("Shading", seen->status);
    EXPECT_EQ(-1, seen->samples);
    EXPECT_EQ(-1, seen->memoryBytes);
    EXPECT_FALSE(HydraRender::liveStatus(&owner).has_value());
    HydraRender::release(&owner);
}

// Cycles' own count of the memory it renders in reaches the live status while it renders.
TEST_F(USDRenderMoonRayTest, ACyclesRenderInFlightReportsItsMemory)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::chrono::seconds kGiveUp(60);
    // Enough samples that the frame is still rendering when the status is read.
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(1 << 16));
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.renderer = kRenderDelegateCyclesId;
    request.interactive = true;

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point start = Clock::now();
    std::int64_t memory = -1;
    request.aborted = [&]() {
        const std::optional<HydraRender::LiveStatus> live = HydraRender::liveStatus(&owner);
        if (live) {
            memory = std::max(memory, live->memoryBytes);
        }

        return (memory > 0) || (Clock::now() - start > kGiveUp);
    };
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("Cycles render until its memory is read");
    (void)HydraRender::render(request, &result, &error);
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());

    EXPECT_GT(memory, 0) << "no memory was read while Cycles rendered: " << error;
    EXPECT_FALSE(HydraRender::liveStatus(&owner).has_value());
    HydraRender::release(&owner);
}

// An error MoonRay's render process logs while it prepares the render, in another process, reaches
// the render's warning, which names the shader and MoonRay's reason. An ImageMap shader authored
// without a texture file is not a texture Natron can name, so only the forwarded line is the source.
TEST_F(USDRenderMoonRayTest, ARenderProcessErrorReachesTheRendersWarning)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString scenePath = tmp.path() + QString::fromUtf8("/empty-image-map.usda");
    std::string text = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n";
    text += std::string("    subLayers = [@") + kLooksPlane + "@]\n)\n";
    text += "over \"World\"\n{\n"
            "    over \"Plane\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
            "        rel material:binding = </World/Looks/EmptyMap>\n    }\n"
            "    def Scope \"Looks\"\n    {\n"
            "        def Material \"EmptyMap\"\n        {\n"
            "            token outputs:moonray:surface.connect = </World/Looks/EmptyMap/Dwa.outputs:out>\n"
            "            def Shader \"Dwa\"\n            {\n"
            "                uniform token info:id = \"DwaBaseMaterial\"\n"
            "                color3f inputs:albedo.connect = </World/Looks/EmptyMap/Image.outputs:out>\n"
            "                token outputs:out\n            }\n"
            "            def Shader \"Image\"\n            {\n"
            "                uniform token info:id = \"ImageMap\"\n"
            "                token outputs:out\n            }\n"
            "        }\n    }\n}\n";
    {
        QFile file(scenePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(text.c_str()), 0);
    }
    const std::string scene = scenePath.toStdString();
    NodePtr node = createGraph(scene.c_str());
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));

    ASSERT_TRUE(node->hasPersistentMessage()) << "no warning of the shader the render process could not prepare";
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("could not render these materials as authored"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Looks/EmptyMap/Image"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("failed to open texture file \"\""))) << message.toStdString();
}

// With the per-effect thread count at 2, USDRender's MoonRay session renders on 2 threads. Arras
// starts the render on hardware_concurrency() minus the reserved cores, so its render process has
// fewer threads than an unbudgeted render's, by about the cores the budget leaves out; the
// process's own service threads are the same in both.
TEST_F(USDRenderMoonRayTest, RendersWithinTheThreadBudget)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int hardware = (int)std::thread::hardware_concurrency();
    if (hardware < 6) {
        std::printf("[  SKIPPED ] %d hardware threads leave no room to tell a budget of 2 apart\n", hardware);

        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));

    int nThreadsToRender = 0;
    int nThreadsPerEffect = 0;
    appPTR->getNThreadsSettings(&nThreadsToRender, &nThreadsPerEffect);
    appPTR->setNThreadsPerEffect(2);
    std::vector<RenderedPlane> planes;
    const int budgeted = peakRenderThreads([&]() { return renderAll(node, &planes); });
    appPTR->setNThreadsPerEffect(nThreadsPerEffect);
    ASSERT_GT(budgeted, 0);

    // The thread count is taken when the engine is made.
    HydraRender::releaseAllCpuEngines();
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.threads = 0;
    std::string error;
    const int unbudgeted = peakRenderThreads([&]() {
        HydraRender::Result result;

        return HydraRender::render(request, &result, &error);
    });
    HydraRender::release(&owner);
    ASSERT_GT(unbudgeted, 0) << error;
    // The unbudgeted render reserves one core, the budgeted one hardware - 2.
    EXPECT_GE(unbudgeted - budgeted, (hardware - 3) / 2) << "budgeted " << budgeted << ", unbudgeted " << unbudgeted;
}

// One owner's engine follows a changed thread budget: the engine is made again, and its session
// renders on the new budget's threads, both when the budget grows and when it shrinks.
TEST_F(USDRenderMoonRayTest, FollowsAChangedThreadBudget)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const int hardware = (int)std::thread::hardware_concurrency();
    if (hardware < 6) {
        std::printf("[  SKIPPED ] %d hardware threads leave no room to tell a budget of 2 apart\n", hardware);

        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(kFixture, &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    std::string error;
    const auto renderPeak = [&](int threads) {
        request.threads = threads;

        return peakRenderThreads([&]() {
            HydraRender::Result result;

            return HydraRender::render(request, &result, &error);
        });
    };

    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    const int budgeted = renderPeak(2);
    ASSERT_GT(budgeted, 0) << error;
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());
    // The same budget again reuses the engine.
    request.threads = 2;
    {
        HydraRender::Result result;
        ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    }
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount());

    const int unbudgeted = renderPeak(0);
    ASSERT_GT(unbudgeted, 0) << error;
    EXPECT_EQ(builds + 2, HydraRender::getEngineBuildCount());
    EXPECT_GE(unbudgeted - budgeted, (hardware - 3) / 2) << "budgeted " << budgeted << ", unbudgeted " << unbudgeted;

    const int rebudgeted = renderPeak(2);
    ASSERT_GT(rebudgeted, 0) << error;
    EXPECT_EQ(builds + 3, HydraRender::getEngineBuildCount());
    EXPECT_GE(unbudgeted - rebudgeted, (hardware - 3) / 2) << "rebudgeted " << rebudgeted << ", unbudgeted " << unbudgeted;
    HydraRender::release(&owner);
}

// The fixture rendered twice, by engines made apart, gives the same image to within the order
// MoonRay sums its samples in.
TEST_F(USDRenderMoonRayTest, RerunIsIdentical)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> first;
    ASSERT_TRUE(renderAll(node, &first));
    HydraRender::releaseAllCpuEngines();
    ASSERT_EQ(0u, HydraRender::getCpuEngineCount());
    std::vector<RenderedPlane> second;
    ASSERT_TRUE(renderAll(node, &second));
    const std::size_t primIdPlane = 2;
    for (std::size_t plane = 0; plane < first.size(); ++plane) {
        std::size_t differing = 0;
        std::ostringstream values;
        values.precision(9);
        const std::size_t channels = first[plane].pixels.size() / ((std::size_t)kSize * (std::size_t)kSize);
        for (std::size_t i = 0; i < first[plane].pixels.size(); ++i) {
            const float a = first[plane].pixels[i];
            const float b = second[plane].pixels[i];
            const bool same = (plane == primIdPlane) ? (bitsOf(a) == bitsOf(b)) : withinHalfStep(a, b);
            if (!same && (differing < 32)) {
                const std::size_t at = i / channels;
                values << "\n  value " << i << " (pixel " << at << ", x " << (at % kSize) << ", y " << (at / kSize) << ", channel " << (i % channels) << "): " << a << " then " << b;
            }
            differing += same ? 0 : 1;
        }
        EXPECT_EQ(0u, differing) << "plane " << plane << " differs between two renders on this host" << values.str();
    }
}

// The quad shows about 9 texels a pixel, so these lookups come from MIP levels. OpenImageIO's
// on-demand levels and maketx's are the same box filter and can differ only in the rounding of an
// 8-bit texel, 1/255 before MoonRay's 2.2 gamma; 0.02 holds that under the scene's lighting, while
// a render reading only the top level aliases the fixture's two-texel checker far beyond it.
TEST_F(USDRenderMoonRayTest, PlainTexturesMatchTheirMaketxConversion)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const float tolerance = 0.02f;
    NodePtr maketxNode = createGraph(kTexturedMaketx);
    ASSERT_TRUE(bool(maketxNode));
    std::vector<RenderedPlane> maketx;
    ASSERT_TRUE(renderAll(maketxNode, &maketx));
    double sum = 0.;
    for (float value : maketx[0].pixels) {
        sum += value;
    }
    EXPECT_GT(sum / (double)maketx[0].pixels.size(), 0.05);

    for (const char* fixture : { kTexturedJpg, kTexturedPng }) {
        NodePtr node = createGraph(fixture);
        ASSERT_TRUE(bool(node));
        std::vector<RenderedPlane> plain;
        ASSERT_TRUE(renderAll(node, &plain));
        EXPECT_FALSE(node->hasPersistentMessage()) << fixture;
        std::size_t differing = 0;
        std::size_t notFinite = 0;
        for (std::size_t i = 0; i < plain[0].pixels.size(); ++i) {
            const float value = plain[0].pixels[i];
            notFinite += std::isfinite(value) ? 0 : 1;
            differing += (std::fabs(value - maketx[0].pixels[i]) <= tolerance) ? 0 : 1;
        }
        EXPECT_EQ(0u, notFinite) << fixture;
        EXPECT_EQ(0u, differing) << fixture;
    }
}

// hdMoonray reads the lightLink and shadowLink tokens of every light off a scene delegate that
// returns nothing for a light without links, and dirties the geometry through a change tracker that
// refuses it as emulation-only; both posted coding errors on every light.
TEST_F(USDRenderMoonRayTest, RendersWithoutCodingErrors)
{
    if (!moonRayOrSkip()) {
        return;
    }
    CodingErrorCollector collector;
    NodePtr node = createGraph(kTexturedPng);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    std::lock_guard<std::mutex> lock(collector.mutex);
    EXPECT_TRUE(collector.messages.empty()) << collector.messages.front();
}

// A material's outputs:moonray:surface wins over its universal outputs:surface, and a material with
// only universal outputs still renders through them.
TEST_F(USDRenderMoonRayTest, ReadsTheMoonRayRenderContext)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph(kRenderContextFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    EXPECT_FALSE(node->hasPersistentMessage());
    const std::vector<float>& rgba = planes[0].pixels;

    const std::size_t left = pixel(kRow, kLeftColumn);
    const float leftR = rgba[left * 4];
    const float leftG = rgba[left * 4 + 1];
    const float leftB = rgba[left * 4 + 2];
    EXPECT_GT(leftG, 2.f * leftR) << "Left renders (" << leftR << ", " << leftG << ", " << leftB << "), not its moonray green";
    EXPECT_GT(leftG, 2.f * leftB) << "Left renders (" << leftR << ", " << leftG << ", " << leftB << "), not its moonray green";

    const std::size_t right = pixel(kRow, kRightColumn);
    const float rightR = rgba[right * 4];
    const float rightG = rgba[right * 4 + 1];
    const float rightB = rgba[right * 4 + 2];
    EXPECT_GT(rightB, 2.f * rightR) << "Right renders (" << rightR << ", " << rightG << ", " << rightB << "), not its preview blue";
    EXPECT_GT(rightB, 2.f * rightG) << "Right renders (" << rightR << ", " << rightG << ", " << rightB << "), not its preview blue";
}

namespace {
// The MoonRay knobs of the USDRenderSettings node feeding the USDRender node.
const RenderSettingsKnobs*
moonRaySettingsOf(const NodePtr& node)
{
    USDRenderSettings* settings = RenderSettingsTestUtils::settingsOf(node);

    return settings ? settings->renderSettings() : nullptr;
}

// What MoonRay's engine for node reports for key; empty if node has no engine.
PXR_NS::VtValue
moonRayReported(const NodePtr& node,
                const std::string& key)
{
    PXR_NS::VtValue value;
    const void* owner = dynamic_cast<USDRender*>(node->getEffectInstance().get());

    if (!HydraRender::engineSetting(owner, key, &value)) {
        return PXR_NS::VtValue();
    }

    return value;
}

// Moves an enabled menu, int, float or bool knob off its default.
bool
nudgeMoonRayKnob(KnobI* k)
{
    if (KnobChoice* c = dynamic_cast<KnobChoice*>(k)) {
        if (c->getNumEntries() < 2) {
            return false;
        }
        c->setValue((c->getDefaultValue(0) + 1) % c->getNumEntries());
    } else if (KnobBool* b = dynamic_cast<KnobBool*>(k)) {
        b->setValue(!b->getDefaultValue(0));
    } else if (KnobInt* i = dynamic_cast<KnobInt*>(k)) {
        i->setValue(i->getDefaultValue(0) + 1);
    } else if (KnobDouble* d = dynamic_cast<KnobDouble*>(k)) {
        d->setValue(d->getDefaultValue(0) + 0.5);
    } else {
        return false;
    }

    return true;
}
// The deep compaction settings Natron applies to MoonRay's deep frame: hdMoonray neither declares
// nor reads them.
const std::set<std::string>&
moonRayHostDeepKeys()
{
    static const std::set<std::string> keys = { kHydraDeepMaxSamplesKey, kHydraDeepAlphaCullKey, kHydraDeepOcclusionCutoffKey };

    return keys;
}

// The script name of each declared key's knob. Saved projects and scripts name these knobs, so a
// layout must not rename one.
const std::map<std::string, std::string>&
moonRayScriptNames()
{
    static const std::map<std::string, std::string> names = {
        { "moonray:sceneVariable:pixel_samples", "moonrayPixelSamples" },
        { "moonray:sceneVariable:light_samples", "moonrayLightSamples" },
        { "moonray:sceneVariable:bsdf_samples", "moonrayBSDFSamples" },
        { "moonray:sceneVariable:bssrdf_samples", "moonrayBSSRDFSamples" },
        { "moonray:sceneVariable:max_depth", "moonrayMaxDepth" },
        { "moonray:sceneVariable:max_diffuse_depth", "moonrayMaxDiffuseDepth" },
        { "moonray:sceneVariable:max_glossy_depth", "moonrayMaxGlossyDepth" },
        { "moonray:sceneVariable:max_mirror_depth", "moonrayMaxMirrorDepth" },
        { "moonray:sceneVariable:max_volume_depth", "moonrayMaxVolumeDepth" },
        { "moonray:sceneVariable:pixel_filter", "moonrayPixelFilter" },
        { "moonray:sceneVariable:pixel_filter_width", "moonrayPixelFilterWidth" },
        { "enableDenoise", "moonrayEnableDenoise" },
        { "enableOIDN", "moonrayEnableOIDN" },
        { "denoiseAlbedoGuiding", "moonrayDenoiseAlbedoGuiding" },
        { "denoiseNormalGuiding", "moonrayDenoiseNormalGuiding" },
        { "moonray:sceneVariable:deep_z_tolerance", "moonrayDeepZTolerance" },
        { "moonray:sceneVariable:deep_vol_compression_res", "moonrayVolumeCompressionRes" },
        { kHydraDeepMaxSamplesKey, "moonrayDeepMaxSamples" },
        { kHydraDeepAlphaCullKey, "moonrayDeepAlphaCull" },
        { kHydraDeepOcclusionCutoffKey, "moonrayDeepOcclusionCutoff" },
        { "enableMotionBlur", "moonrayEnableMotionBlur" },
        { "disableLighting", "moonrayDisableLighting" },
        { "natron:matchLightLevels", "moonrayLightUnitParity" },
        { "cullBackfaces", "moonrayCullBackfaces" },
        { "decodeNormals", "moonrayDecodeNormals" },
        { "pruneWillow", "moonrayPruneWillow" },
        { "pruneFurDeform", "moonrayPruneFurDeform" },
        { "pruneVolume", "moonrayPruneVolume" },
        { "pruneWrapDeform", "moonrayPruneWrapDeform" },
        { "pruneCurveDeform", "moonrayPruneCurveDeform" },
        { "forcePolygon", "moonraySubdivisionSurfaces" },
        { "natron:meshResolution", "moonrayMeshResolution" },
        { "natron:adaptiveError", "moonrayAdaptiveError" },
        { "natron:dicingCamera", "moonrayDicingCamera" },
        { "executionMode", "moonrayExecutionMode" },
        { "maxFps", "moonrayMaxFPS" },
        { "useRemoteHosts", "moonrayUseRemoteHosts" },
        { "remoteHosts", "moonrayRemoteHosts" },
        { "logLevel", "moonrayLogLevel" },
        { "debug", "moonrayDebug" },
        { "info", "moonrayInfo" },
        { "rdlOutput", "moonrayRDLOutput" },
    };

    return names;
}

struct MoonRayGroupLayout {
    const char* group;
    const char* parent;
    bool open;
    std::vector<std::string> children;
};

const std::vector<MoonRayGroupLayout>&
moonRayLayout()
{
    static const std::vector<MoonRayGroupLayout> layout = {
        { "moonraySampling", "moonray", true, { "moonrayPixelSamples", "moonrayLightSamples", "moonrayBSDFSamples", "moonrayBSSRDFSamples" } },
        { "moonrayDepth", "moonray", true, { "moonrayMaxDepth", "moonrayMaxDiffuseDepth", "moonrayMaxGlossyDepth", "moonrayMaxMirrorDepth", "moonrayMaxVolumeDepth" } },
        { "moonrayFiltering", "moonray", true, { "moonrayPixelFilter", "moonrayPixelFilterWidth" } },
        { "moonrayDenoise", "moonray", true, { "moonrayEnableDenoise", "moonrayEnableOIDN", "moonrayDenoiseAlbedoGuiding", "moonrayDenoiseNormalGuiding" } },
        { "moonrayDeep", "moonray", false, { "moonrayDeepZTolerance", "moonrayVolumeCompressionRes", "moonrayDeepMaxSamples", "moonrayDeepAlphaCull", "moonrayDeepOcclusionCutoff" } },
        { "moonraySceneToggles", "moonray", false, { "moonrayEnableMotionBlur", "moonrayDisableLighting", "moonrayLightUnitParity", "moonrayCullBackfaces", "moonrayDecodeNormals", "moonrayPrune" } },
        { "moonrayPrune", "moonraySceneToggles", false, { "moonrayPruneWillow", "moonrayPruneFurDeform", "moonrayPruneVolume", "moonrayPruneWrapDeform", "moonrayPruneCurveDeform" } },
        { "moonraySubdivision", "moonray", false, { "moonraySubdivisionSurfaces", "moonrayMeshResolution", "moonrayAdaptiveError", "moonrayDicingCamera" } },
        { "moonrayPerformance", "moonray", false, { "moonrayExecutionMode", "moonrayMaxFPS" } },
        { "moonrayRemote", "moonray", false, { "moonrayUseRemoteHosts", "moonrayRemoteHosts" } },
        { "moonrayLogging", "moonray", false, { "moonrayLogLevel", "moonrayDebug", "moonrayInfo", "moonrayRDLOutput" } },
    };

    return layout;
}

std::vector<std::string>
knobNames(const std::vector<KnobIPtr>& knobs)
{
    std::vector<std::string> names;

    for (const KnobIPtr& k : knobs) {
        names.push_back(k->getName());
    }

    return names;
}

void
collectGroups(const std::vector<KnobIPtr>& knobs,
              std::map<std::string, KnobIPtr>* groups)
{
    for (const KnobIPtr& k : knobs) {
        if (KnobGroup* group = dynamic_cast<KnobGroup*>(k.get())) {
            (*groups)[k->getName()] = k;
            collectGroups(group->getChildren(), groups);
        }
    }
}
} // anon namespace

// The script names survive the table: no key is lost, gained or renamed, and the groups are valid.
TEST_F(USDRenderMoonRayTest, TableKeepsEveryScriptName)
{
    const RenderSettingsKnobs::Curated& curated = MoonRaySettings::curated();
    std::string error;

    EXPECT_TRUE(RenderSettingsKnobs::validateGroups(curated, &error)) << error;
    std::map<std::string, std::string> names;
    for (const RenderSettingsKnobs::CuratedSetting& c : curated.settings) {
        names[c.key] = "moonray" + RenderSettingsKnobs::scriptWord(c.name);
        EXPECT_FALSE(c.group.empty()) << c.key;
    }
    EXPECT_EQ(curated.settings.size(), names.size());
    EXPECT_EQ(moonRayScriptNames(), names);
    EXPECT_TRUE(curated.disabledKeys.empty());
    EXPECT_EQ(std::string("MoonRay"), curated.pageLabel);
}

// Every knob sits in its group, in order, and each group has its parent, open state and label.
TEST_F(USDRenderMoonRayTest, KnobsAreLaidOutInGroups)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobPagePtr page = settings->page(kMoonRayRendererId);
    ASSERT_TRUE(bool(page));
    EXPECT_EQ(std::string("MoonRay"), page->getLabel());

    std::vector<std::string> topLevel;
    for (const MoonRayGroupLayout& expected : moonRayLayout()) {
        if (std::string(expected.parent) == page->getName()) {
            topLevel.push_back(expected.group);
        }
    }
    EXPECT_EQ(topLevel, knobNames(page->getChildren()));

    std::map<std::string, KnobIPtr> groups;
    collectGroups(page->getChildren(), &groups);
    EXPECT_EQ(moonRayLayout().size(), groups.size());
    for (const MoonRayGroupLayout& expected : moonRayLayout()) {
        ASSERT_EQ(1u, groups.count(expected.group)) << expected.group;
        KnobIPtr k = groups[expected.group];
        KnobGroup* group = dynamic_cast<KnobGroup*>(k.get());
        ASSERT_TRUE(group != nullptr) << expected.group;
        ASSERT_TRUE(bool(k->getParentKnob())) << expected.group;
        EXPECT_EQ(std::string(expected.parent), k->getParentKnob()->getName()) << expected.group;
        EXPECT_EQ(expected.open, group->getValue()) << expected.group;
        EXPECT_EQ(expected.children, knobNames(group->getChildren())) << expected.group;
    }
}

// The table's types and defaults are the delegate's, Execution Mode is a menu that sends
// MoonRay's own strings, and the remote controls stay off with their reason.
TEST_F(USDRenderMoonRayTest, TableMatchesTheDelegate)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    std::map<std::string, PXR_NS::VtValue> declared;
    for (const RenderSettingsKnobs::Descriptor& d : RenderSettingsKnobs::descriptors(kMoonRayRendererId)) {
        declared[d.key] = d.defaultValue;
    }
    const DeepCompaction::Settings compactionDefaults;
    const std::map<std::string, PXR_NS::VtValue> hostDefaults = {
        { kHydraDeepMaxSamplesKey, PXR_NS::VtValue(compactionDefaults.maxSamples) },
        { kHydraDeepAlphaCullKey, PXR_NS::VtValue(compactionDefaults.alphaCull) },
        { kHydraDeepOcclusionCutoffKey, PXR_NS::VtValue(compactionDefaults.occlusionCutoff) },
    };

    for (const RenderSettingsKnobs::CuratedSetting& c : MoonRaySettings::curated().settings) {
        KnobIPtr k = settings->knob(kMoonRayRendererId, c.key);
        ASSERT_TRUE(bool(k)) << c.key;
        if (moonRayHostDeepKeys().count(c.key)) {
            EXPECT_EQ(0u, declared.count(c.key)) << c.key;
            ASSERT_EQ(1u, hostDefaults.count(c.key)) << c.key;
            EXPECT_EQ(hostDefaults.at(c.key), c.defaultValue) << c.key;
            continue;
        }
        if (declared.count(c.key) == 0) {
            // A scene variable, which hdMoonray takes without declaring.
            EXPECT_NE(c.key.find("moonray:sceneVariable:"), std::string::npos) << c.key;
            continue;
        }
        const PXR_NS::VtValue& declaredDefault = declared[c.key];
        EXPECT_EQ(declaredDefault.GetTypeName(), c.defaultValue.GetTypeName()) << c.key;
        if (c.engineDefault) {
            // Subdivision Surfaces, off, renders polygons, which hdMoonray does only when told to.
            EXPECT_EQ(std::string("forcePolygon"), c.key);
            EXPECT_EQ(PXR_NS::VtValue(false), declaredDefault);
            EXPECT_EQ(PXR_NS::VtValue(true), c.defaultValue);
            continue;
        }
        if (c.choices.empty()) {
            EXPECT_EQ(declaredDefault, c.defaultValue) << c.key;
            continue;
        }
        KnobChoice* choice = dynamic_cast<KnobChoice*>(k.get());
        ASSERT_TRUE(choice != nullptr) << c.key;
        ASSERT_EQ((int)c.choices.size(), choice->getNumEntries()) << c.key;
        EXPECT_EQ(std::string("executionMode"), c.key);
        const int index = choice->getDefaultValue(0);
        ASSERT_TRUE((index >= 0) && (index < (int)c.choices.size())) << c.key;
        EXPECT_EQ(index, choice->getValue()) << c.key;
        EXPECT_EQ(declaredDefault, c.choices[index].value) << c.key;
        std::vector<std::string> sent;
        for (const RenderSettingsKnobs::Choice& e : c.choices) {
            EXPECT_FALSE(e.label.empty()) << c.key;
            sent.push_back(e.value.Get<std::string>());
        }
        EXPECT_EQ((std::vector<std::string> { "auto", "vectorized", "xpu", "scalar" }), sent);
    }
    for (const char* key : { "useRemoteHosts", "remoteHosts" }) {
        KnobIPtr k = settings->knob(kMoonRayRendererId, key);
        ASSERT_TRUE(bool(k)) << key;
        EXPECT_FALSE(k->isEnabled(0)) << key;
    }
}

// MoonRay's pixel samples knob changes the node's hash, and the next render is made with the new
// count, as MoonRay's engine reports it.
TEST_F(USDRenderMoonRayTest, PixelSamplesKnobChangesTheHashAndTheRender)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kMoonRayRendererId, MoonRaySettings::samplesKey()).get());
    ASSERT_TRUE(samples != nullptr);
    EXPECT_EQ(std::string("moonrayPixelSamples"), samples->getName());
    EXPECT_FALSE(samples->getIsSecret());
    samples->setValue(2);
    const U64 hash = node->getHashValue();
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    EXPECT_EQ(PXR_NS::VtValue(2), moonRayReported(node, MoonRaySettings::samplesKey()));

    samples->setValue(3);
    EXPECT_NE(hash, node->getHashValue());
    planes.clear();
    ASSERT_TRUE(renderAll(node, &planes, true));
    EXPECT_EQ(PXR_NS::VtValue(3), moonRayReported(node, MoonRaySettings::samplesKey()));
}

// A prim in a file cannot reach what Natron keeps for itself: the reserved cores and retries an
// engine reports are Natron's, whatever the prim authors.
TEST_F(USDRenderMoonRayTest, APrimDoesNotOverrideReservedSettings)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString filePath = tmp.path() + QString::fromUtf8("/reserved.usda");
    const std::string size = std::to_string(kSize);
    std::string text = "#usda 1.0\n(\n    renderSettingsPrimPath = \"/Render/shot\"\n    upAxis = \"Y\"\n";
    text += std::string("    subLayers = [@") + kFixture + "@]\n)\n";
    text += "def Scope \"Render\"\n{\n    def RenderSettings \"shot\"\n    {\n";
    text += std::string("        rel camera = <") + kCamera + ">\n";
    text += "        uniform int2 resolution = (" + size + ", " + size + ")\n";
    text += "        int moonray:localReservedCores = 9999\n";
    text += "        int moonray:maxConnectRetries = 7\n";
    text += "    }\n}\n";
    {
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write(text.c_str()), 0);
    }
    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(read && node);
    KnobFile* file = knob<KnobFile>(read, kUSDReadParamFile);
    KnobChoice* renderer = knob<KnobChoice>(node, kUSDRenderParamRenderer);
    ASSERT_TRUE(file && renderer);
    file->setValue(filePath.toStdString());
    ASSERT_TRUE(selectRenderer(renderer, kMoonRayRendererId));
    connectNodes(read, node, 0, true);

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    const PXR_NS::VtValue reserved = moonRayReported(node, "localReservedCores");
    ASSERT_TRUE(reserved.IsHolding<int>());
    EXPECT_NE(9999, reserved.UncheckedGet<int>());
    EXPECT_EQ(PXR_NS::VtValue(0), moonRayReported(node, "maxConnectRetries"));
}

// Each knob of the MoonRay page sends its setting, which MoonRay's engine reports back.
TEST_F(USDRenderMoonRayTest, CuratedKnobsReachTheDelegate)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    const std::string denoise = "enableDenoise";
    std::vector<std::string> nudged;
    for (const RenderSettingsKnobs::CuratedSetting& c : MoonRaySettings::curated().settings) {
        KnobIPtr k = settings->knob(kMoonRayRendererId, c.key);
        ASSERT_TRUE(bool(k)) << c.key;
        if (!c.disabledReason.empty()) {
            EXPECT_FALSE(k->isEnabled(0)) << c.key;
            continue;
        }
        // Denoising is checked on its own: it needs OpenImageDenoise in MoonRay's build.
        // A text knob is not nudged, and a path set on rdlOutput would make MoonRay write a file.
        // Subdivision Surfaces sends its default, which is checked below.
        if ((c.key == denoise) || (c.key == MoonRaySettings::samplesKey()) || (c.key == "rdlOutput") || (c.key == "natron:dicingCamera") || c.inverted) {
            continue;
        }
        ASSERT_TRUE(nudgeMoonRayKnob(k.get())) << c.key;
        nudged.push_back(c.key);
    }
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kMoonRayRendererId, MoonRaySettings::samplesKey()).get());
    ASSERT_TRUE(samples != nullptr);
    samples->setValue(2);
    nudged.push_back(MoonRaySettings::samplesKey());
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    RenderSettingsKnobs::Values sent = settings->values(kMoonRayRendererId);
    for (const std::string& key : nudged) {
        ASSERT_EQ(1u, sent.count(key)) << key << " is not sent";
        if (moonRayHostDeepKeys().count(key)) {
            continue;
        }
        EXPECT_EQ(sent[key], moonRayReported(node, key)) << key << " sent " << RenderSettingsKnobs::valueText(sent[key]);
    }
    // The compaction settings reach the host's compaction of the deep frame instead.
    const DeepCompaction::Settings compaction = MoonRayAovs::deepCompaction(sent);
    EXPECT_EQ(PXR_NS::VtValue(compaction.maxSamples), sent[kHydraDeepMaxSamplesKey]);
    EXPECT_EQ(PXR_NS::VtValue(compaction.alphaCull), sent[kHydraDeepAlphaCullKey]);
    EXPECT_EQ(PXR_NS::VtValue(compaction.occlusionCutoff), sent[kHydraDeepOcclusionCutoffKey]);
    // Every engine is given it, so it is not sent.
    EXPECT_EQ(0u, sent.count("forcePolygon"));
    EXPECT_EQ(1u, std::count(nudged.begin(), nudged.end(), std::string("moonray:sceneVariable:deep_z_tolerance")));
    EXPECT_EQ(PXR_NS::VtValue(true), moonRayReported(node, "forcePolygon"));

    KnobBool* enableDenoise = dynamic_cast<KnobBool*>(settings->knob(kMoonRayRendererId, denoise).get());
    ASSERT_TRUE(enableDenoise != nullptr);
    enableDenoise->setValue(true);
    planes.clear();
    std::string error;
    // Without OpenImageDenoise the render may fail; the settings still reach the delegate.
    appPTR->clearAllCaches();
    (void)renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), &planes, &error, false);
    EXPECT_EQ(PXR_NS::VtValue(true), moonRayReported(node, denoise)) << error;
    EXPECT_EQ(PXR_NS::VtValue(true), moonRayReported(node, "enableOIDN")) << error;
}

namespace {
// The attributes RDLA text at path writes for the object named header, such as
// RenderOutput("/a"), keyed by attribute name with the value text as written. Attributes left at
// their default are not written. False if the object is not there.
bool
rdlaObjectAttributes(const std::string& path,
                     const std::string& header,
                     std::map<std::string, std::string>* attributes)
{
    std::ifstream file(path);
    std::string line;
    bool inObject = false;

    attributes->clear();
    while (std::getline(file, line)) {
        if (!inObject) {
            inObject = (line == header + " {");
        } else if (line.compare(0, 1, "}") == 0) {
            return true;
        } else {
            const std::size_t open = line.find("[\"");
            const std::size_t close = (open == std::string::npos) ? open : line.find("\"]", open + 2);
            const std::size_t equals = (close == std::string::npos) ? close : line.find(" = ", close);
            if (equals != std::string::npos) {
                std::string value = line.substr(equals + 3);
                if (!value.empty() && (value[value.size() - 1] == ',')) {
                    value.erase(value.size() - 1);
                }
                (*attributes)[line.substr(open + 2, close - open - 2)] = value;
            }
        }
    }

    return inObject;
}
} // anon namespace

// A card lit by the fixture's sun and dome at 2 samples a pixel is noisy; the finished frame of a
// denoised render is read, as the first image of a frame is never denoised. The card covers the
// frame's centre, so the flat region is its middle. The guided render asks for colour alone, so
// its guides come from the delegate's hidden outputs, which the scene MoonRay writes to rdlOutput
// shows active and flagged; the denoiser would quietly run unguided without them.
TEST_F(USDRenderMoonRayTest, DenoisingReducesTheNoiseOfAFlatRegion)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph(kLooksPlane);
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kMoonRayRendererId, MoonRaySettings::samplesKey()).get());
    KnobBool* enableDenoise = dynamic_cast<KnobBool*>(settings->knob(kMoonRayRendererId, "enableDenoise").get());
    KnobBool* albedo = dynamic_cast<KnobBool*>(settings->knob(kMoonRayRendererId, "denoiseAlbedoGuiding").get());
    KnobBool* normal = dynamic_cast<KnobBool*>(settings->knob(kMoonRayRendererId, "denoiseNormalGuiding").get());
    ASSERT_TRUE(samples != nullptr);
    ASSERT_TRUE(enableDenoise != nullptr);
    ASSERT_TRUE(albedo != nullptr);
    ASSERT_TRUE(normal != nullptr);
    KnobString* rdlOutput = dynamic_cast<KnobString*>(settings->knob(kMoonRayRendererId, "rdlOutput").get());
    ASSERT_NE(rdlOutput, nullptr);
    samples->setValue(2);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string guidedScene = tmp.path().toStdString() + "/denoise-guides.rdla";

    struct Setup {
        const char* name;
        bool denoise;
        bool guides;
    };
    const Setup setups[] = { { "denoise off", false, false }, { "denoise on", true, false }, { "denoise on with guides", true, true } };
    double variance[3] = { 0., 0., 0. };
    double mean[3] = { 0., 0., 0. };
    for (int i = 0; i < 3; ++i) {
        enableDenoise->setValue(setups[i].denoise);
        albedo->setValue(setups[i].guides);
        normal->setValue(setups[i].guides);
        std::vector<RenderedPlane> planes;
        if (setups[i].guides) {
            rdlOutput->setValue(guidedScene);
            appPTR->clearAllCaches();
            std::string error;
            std::list<ImageLayerDesc> colour;
            colour.push_back(ImageLayerDesc::getRGBAComponents());
            ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), colour, &planes, &error, false)) << setups[i].name << ": " << error;
            rdlOutput->setValue(std::string());
            ASSERT_EQ(1u, planes.size()) << setups[i].name;
            ASSERT_EQ((std::size_t)kSize * kSize * 4, planes[0].pixels.size()) << setups[i].name;
        } else {
            ASSERT_TRUE(renderAll(node, &planes, true)) << setups[i].name;
        }

        QString message;
        int type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &type, false);
        }
        EXPECT_FALSE(message.contains(QString::fromUtf8("optix"), Qt::CaseInsensitive)) << setups[i].name << ": " << message.toStdString();

        const std::vector<float>& rgba = planes[0].pixels;
        double sum = 0.;
        double sumSquares = 0.;
        int count = 0;
        for (int row = 12; row < 20; ++row) {
            for (int column = 12; column < 20; ++column) {
                const std::size_t p = pixel(row, column) * 4;
                const double luma = 0.2126 * rgba[p] + 0.7152 * rgba[p + 1] + 0.0722 * rgba[p + 2];
                sum += luma;
                sumSquares += luma * luma;
                ++count;
            }
        }
        mean[i] = sum / count;
        variance[i] = sumSquares / count - mean[i] * mean[i];
        std::printf("[ DENOISE  ] %s: mean %g, variance %g\n", setups[i].name, mean[i], variance[i]);
    }

    EXPECT_GT(mean[0], 0.) << "the card is black";
    ASSERT_GT(variance[0], 0.) << "the undenoised render has no noise to remove";
    EXPECT_LT(variance[1], variance[0] / 2.) << "denoise on: " << variance[1] << " against " << variance[0];
    EXPECT_LT(variance[2], variance[0] / 2.) << "denoise on with guides: " << variance[2] << " against " << variance[0];
    // The denoiser removes noise, not light.
    EXPECT_NEAR(mean[0], mean[1], 0.25 * mean[0]);
    EXPECT_NEAR(mean[0], mean[2], 0.25 * mean[0]);

    ASSERT_TRUE(QFileInfo::exists(QString::fromStdString(guidedScene))) << guidedScene;
    struct Guide {
        const char* header;
        const char* input;
    };
    const Guide guides[] = { { "RenderOutput(\"/_denoise/albedo\")", "\"as albedo\"" }, { "RenderOutput(\"/_denoise/normal\")", "\"as normal\"" } };
    for (const Guide& guide : guides) {
        std::map<std::string, std::string> attributes;
        ASSERT_TRUE(rdlaObjectAttributes(guidedScene, guide.header, &attributes)) << guide.header << " is not in " << guidedScene;
        EXPECT_EQ(std::string(guide.input), attributes["denoiser_input"]) << guide.header;
        EXPECT_EQ(0u, attributes.count("active")) << guide.header << " is inactive";
    }
}

namespace {
// The value of variable in the SceneVariables block of the RDLA text at path; NaN if it is not there.
double
rdlaSceneVariable(const std::string& path,
                  const std::string& variable)
{
    std::ifstream file(path);
    std::string line;
    bool inSceneVariables = false;
    const std::string key = "[\"" + variable + "\"]";

    while (std::getline(file, line)) {
        if (line.compare(0, 14, "SceneVariables") == 0) {
            inSceneVariables = true;
        } else if (inSceneVariables && (line.compare(0, 1, "}") == 0)) {
            break;
        } else if (inSceneVariables) {
            const std::size_t at = line.find(key);
            const std::size_t equals = (at == std::string::npos) ? at : line.find('=', at);
            if (equals != std::string::npos) {
                return std::strtod(line.c_str() + equals + 1, nullptr);
            }
        }
    }

    return std::nan("");
}
} // anon namespace

// Deep Z Tolerance reaches MoonRay's scene variables, as the scene MoonRay writes to rdlOutput
// shows: its default, below MoonRay's own, without being sent, and an edited value once sent.
TEST_F(USDRenderMoonRayTest, DeepZToleranceReachesTheSceneVariables)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_NE(settings, nullptr);
    const std::string key = "moonray:sceneVariable:deep_z_tolerance";
    KnobDouble* tolerance = dynamic_cast<KnobDouble*>(settings->knob(kMoonRayRendererId, key).get());
    ASSERT_NE(tolerance, nullptr);
    EXPECT_EQ(std::string("moonrayDeepZTolerance"), tolerance->getName());
    EXPECT_EQ(std::string("Deep Z Tolerance"), tolerance->getLabel());
    const double natronDefault = tolerance->getDefaultValue(0);
    EXPECT_NEAR(0.1, natronDefault, 1e-6);
    EXPECT_LT(natronDefault, 2.0);
    KnobString* rdlOutput = dynamic_cast<KnobString*>(settings->knob(kMoonRayRendererId, "rdlOutput").get());
    ASSERT_NE(rdlOutput, nullptr);
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kMoonRayRendererId, MoonRaySettings::samplesKey()).get());
    ASSERT_NE(samples, nullptr);
    samples->setValue(2);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    // MoonRay writes the file only when the path changes, so each render names a new one.
    const std::string atDefault = tmp.path().toStdString() + "/deep-z-tolerance-default.rdla";
    rdlOutput->setValue(atDefault);
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    EXPECT_EQ(0u, settings->values(kMoonRayRendererId).count(key));
    EXPECT_EQ(PXR_NS::VtValue(0.1f), moonRayReported(node, key));
    ASSERT_TRUE(QFileInfo::exists(QString::fromStdString(atDefault))) << atDefault;
    EXPECT_NEAR(natronDefault, rdlaSceneVariable(atDefault, "deep_z_tolerance"), 1e-6) << atDefault;

    tolerance->setValue(0.5);
    const std::string edited = tmp.path().toStdString() + "/deep-z-tolerance-edited.rdla";
    rdlOutput->setValue(edited);
    planes.clear();
    ASSERT_TRUE(renderAll(node, &planes, true));
    RenderSettingsKnobs::Values sent = settings->values(kMoonRayRendererId);
    ASSERT_EQ(1u, sent.count(key));
    EXPECT_EQ(sent[key], moonRayReported(node, key));
    ASSERT_TRUE(QFileInfo::exists(QString::fromStdString(edited))) << edited;
    EXPECT_NEAR(0.5, rdlaSceneVariable(edited, "deep_z_tolerance"), 1e-6) << edited;
    rdlOutput->setValue(std::string());
}

// A RenderVar of the fixture's settings prim for MoonRay's position AOV, with a render output parameter.
const char* const kPositionVar = R"(
def Scope "Render"
{
    def RenderSettings "rendersettings"
    {
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        rel orderedVars = </Render/product/position>

        def RenderVar "position"
        {
            uniform string sourceName = "P"
            int driver:parameters:aov:moonray:math_filter = 0
        }
    }
}
)";

TEST_F(USDRenderMoonRayTest, RenderVarSettingsReachTheDelegateAndItsStatsTheLayerMetadata)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QFile base(QString::fromUtf8(kFixture));
    ASSERT_TRUE(base.open(QIODevice::ReadOnly));
    const QByteArray scene = base.readAll() + QByteArray(kPositionVar);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString filePath = tmp.path() + QString::fromUtf8("/position-var.usda");
    {
        QFile file(filePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ((qint64)scene.size(), file.write(scene));
    }
    PXR_NS::VtDictionary manifest;
    manifest["manifest"] = PXR_NS::VtValue(std::string("{\"/World/Left\":\"3f800000\"}"));
    manifest["hash"] = PXR_NS::VtValue(std::string("MurmurHash3_32"));
    PXR_NS::VtDictionary stats;
    stats["aovMetadata:P"] = PXR_NS::VtValue(manifest);
    HydraRender::setRenderStatsForTests(kMoonRayRendererId, stats);

    const std::string path = filePath.toStdString();
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    // A USDRead's hash is a placeholder until an evaluation walks the file it now names. The
    // settings worker walks it off the main thread at a time of its own: one landing after the
    // render took its hash keys the render's metadata under a hash the node no longer has.
    auto settleReader = [&reader]() {
        ScenePayload scene;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &scene, &error)) << error;
    };
    settleReader();
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));

    PXR_NS::VtDictionary settings;
    const void* owner = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    ASSERT_TRUE(HydraRender::engineAovSettings(owner, "P", &settings));
    auto setting = [&settings](const char* key) {
        PXR_NS::VtDictionary::const_iterator found = settings.find(key);

        return (found == settings.end()) ? PXR_NS::VtValue() : found->second;
    };
    EXPECT_EQ(PXR_NS::VtValue(0), setting("driver:parameters:aov:moonray:math_filter"));
    // The key hdMoonray reads a render output's attributes from.
    EXPECT_EQ(PXR_NS::VtValue(0), setting("parameters:moonray:math_filter"));
    EXPECT_EQ(PXR_NS::VtValue(std::string("P")), setting("sourceName"));

    // The layers and metadata are refreshed on the main thread after the render.
    QCoreApplication::processEvents();
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect);
    const ImageMetadata metadata = effect->getOutputMetadata(1., ViewIdx(0));
    const std::optional<std::string> value = metadata.getString(kUSDRenderMetadataAovPrefix "P/manifest");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(std::string("{\"/World/Left\":\"3f800000\"}"), *value);
    EXPECT_EQ(std::optional<std::string>("MurmurHash3_32"), metadata.getString(kUSDRenderMetadataAovPrefix "P/hash"));

    const QString otherPath = tmp.path() + QString::fromUtf8("/position-var-other-filter.usda");
    {
        QByteArray other = scene;
        other.replace("math_filter = 0", "math_filter = 1");
        ASSERT_NE(other, scene);
        QFile otherFile(otherPath);
        ASSERT_TRUE(otherFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ((qint64)other.size(), otherFile.write(other));
    }
    const std::string otherFile = otherPath.toStdString();

    // Back on a hash whose frame is cached, the frame keeps its render's metadata.
    KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != nullptr);
    const U64 renderedHash = node->getHashValue();
    file->setValue(otherFile);
    settleReader();
    EXPECT_NE(renderedHash, node->getHashValue());
    EXPECT_FALSE(effect->getOutputMetadata(1., ViewIdx(0)).getString(kUSDRenderMetadataAovPrefix "P/manifest").has_value());
    file->setValue(path);
    settleReader();
    ASSERT_EQ(renderedHash, node->getHashValue());
    EXPECT_EQ(std::optional<std::string>("{\"/World/Left\":\"3f800000\"}"), effect->getOutputMetadata(1., ViewIdx(0)).getString(kUSDRenderMetadataAovPrefix "P/manifest"));

    // hdMoonray applies the setting: a math_filter other than average combines each pixel's two
    // samples into other P values.
    auto renderP = [](const NodePtr& render, std::vector<float>* pixels) {
        // Off the main thread, which is given a provisional answer while a worker reads the scene.
        const EffectInstancePtr renderEffect = render->getEffectInstance();
        const std::list<ImageLayerDesc> present = std::async(std::launch::async, [renderEffect]() {
            std::list<ImageLayerDesc> layers;
            renderEffect->getPresentLayers(1., ViewIdx(0), -1, &layers);

            return layers; }).get();
        std::list<ImageLayerDesc> layers;
        for (const ImageLayerDesc& layer : present) {
            if (layer.getLayerID() == "P") {
                layers.push_back(layer);
            }
        }
        if (layers.size() != 1) {
            ADD_FAILURE() << "the render has no P layer";

            return false;
        }
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error) || (planes.size() != 1)) {
            ADD_FAILURE() << error;

            return false;
        }
        *pixels = planes[0].pixels;

        return true;
    };
    std::vector<float> average;
    ASSERT_TRUE(renderP(node, &average));
    NodePtr otherNode = createGraph(otherFile.c_str());
    ASSERT_TRUE(bool(otherNode));
    std::vector<float> filtered;
    ASSERT_TRUE(renderP(otherNode, &filtered));
    ASSERT_EQ(average.size(), filtered.size());
    float largest = 0.f;
    for (std::size_t i = 0; i < average.size(); ++i) {
        if (std::isfinite(average[i]) && std::isfinite(filtered[i])) {
            largest = std::max(largest, std::fabs(average[i] - filtered[i]));
        }
    }
    // Over the half-float rounding of a P a few units from the origin.
    EXPECT_GT(largest, 0.01f) << "the P layer is the same whatever math_filter the RenderVar sets";
}

// Every setting MoonRay declares, but those Natron sets itself, is reached by a knob of the
// MoonRay group or of Other Settings, and none by two.
TEST_F(USDRenderMoonRayTest, EveryDeclaredSettingHasAKnob)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    const std::vector<std::pair<std::string, std::string>> audit = settings->audit(kMoonRayRendererId);
    EXPECT_FALSE(audit.empty());
    std::set<std::string> names;
    for (const std::pair<std::string, std::string>& reach : audit) {
        std::printf("[  AUDIT   ] MoonRay %s -> %s\n", reach.first.c_str(), reach.second.empty() ? "UNREACHABLE" : reach.second.c_str());
        EXPECT_FALSE(reach.second.empty()) << reach.first;
        if (reach.second != "(set by Natron)") {
            EXPECT_TRUE(names.insert(reach.second).second) << reach.second << " reaches two settings";
        }
        EXPECT_EQ(0u, moonRayHostDeepKeys().count(reach.first)) << reach.first << " is declared";
    }
    const std::map<std::string, std::string>& scriptNames = moonRayScriptNames();
    for (const std::string& key : moonRayHostDeepKeys()) {
        ASSERT_EQ(1u, scriptNames.count(key)) << key;
        KnobIPtr k = settings->knob(kMoonRayRendererId, key);
        ASSERT_TRUE(bool(k)) << key;
        EXPECT_EQ(scriptNames.at(key), k->getName()) << key;
        EXPECT_EQ(0u, names.count(k->getName())) << key;
    }
}

namespace {
// The cage of moonRaySubdivisionCube()'s front face, a quad two units wide nine units from the
// camera, covers columns and rows 8 to 23; (8, 8) is just inside its corner, which a Catmull-Clark
// limit surface pulls far inward.
const int kCageCorner = 8;

// Usda text for a mesh cube named name, two units wide times scale, at x on the x axis, of scheme,
// with extra text in its body.
std::string
moonRaySubdivisionCube(const char* name,
                       const char* scheme,
                       double scale = 1.,
                       double x = 0.,
                       const std::string& extra = std::string())
{
    const std::string s = std::to_string(scale);

    return std::string("    def Mesh \"") + name + "\"\n    {\n"
                                                   "        uniform token subdivisionScheme = \""
        + scheme + "\"\n"
                   "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                   "        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
                   "        point3f[] points = [(-"
        + s + ", -" + s + ", " + s + "), (" + s + ", -" + s + ", " + s + "), (-" + s + ", " + s + ", " + s + "), (" + s + ", " + s + ", " + s + "), (-" + s + ", " + s + ", -" + s + "), (" + s + ", " + s + ", -" + s + "), (-" + s + ", -" + s + ", -" + s + "), (" + s + ", -" + s + ", -" + s + ")]\n"
                                                                                                                                                                                                                                                                                                    "        color3f[] primvars:displayColor = [(0.8, 0.2, 0.1)]\n"
                                                                                                                                                                                                                                                                                                    "        double3 xformOp:translate = ("
        + std::to_string(x) + ", 0, 0)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        + extra + "    }\n";
}

// Writes a stage of meshes, usda text, under a dome light, seen by kCamera from ten units up +Z,
// with a second camera, AsideCam, as far to the side, which sees none of the meshes. MoonRay
// measures a face's size by its distance from the render camera whatever the dicing camera, so a
// dicing camera only changes the tessellation through its view and field of view.
bool
writeMoonRaySubdivisionStage(const QString& file,
                             const std::string& meshes)
{
    const std::string text = std::string("#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n)\n\n"
                                         "def Xform \"World\"\n{\n")
        + meshes + "    def Camera \"Cam\"\n    {\n        float focalLength = 50\n"
                   "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
                   "        float2 clippingRange = (0.1, 100)\n"
                   "        double3 xformOp:translate = (0, 0, 10)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                   "    def Camera \"AsideCam\"\n    {\n        float focalLength = 50\n"
                   "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
                   "        double3 xformOp:translate = (400, 0, 10)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                   "    def DomeLight \"Fill\"\n    {\n        float inputs:intensity = 1\n    }\n"
                   "}\n";
    std::FILE* f = std::fopen(file.toStdString().c_str(), "w");
    if (!f) {
        return false;
    }
    const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();

    return (std::fclose(f) == 0) && written;
}

// The sum of the alpha of the pixels of rgba, kSize x kSize, in columns [x0, x1).
double
moonRayCoverage(const std::vector<float>& rgba,
                int x0 = 0,
                int x1 = kSize)
{
    double sum = 0.;
    for (int row = 0; row < kSize; ++row) {
        for (int column = x0; column < x1; ++column) {
            sum += rgba[pixel(row, column) * 4 + 3];
        }
    }

    return sum;
}
// How many pixels of a and b differ in any channel.
std::size_t
moonRayDifferingPixels(const std::vector<float>& a,
                       const std::vector<float>& b)
{
    std::size_t differing = 0;
    const std::size_t pixels = std::min(a.size(), b.size()) / 4;
    for (std::size_t p = 0; p < pixels; ++p) {
        for (int k = 0; k < 4; ++k) {
            if (std::fabs(a[p * 4 + k] - b[p * 4 + k]) > 1e-4f) {
                ++differing;
                break;
            }
        }
    }

    return differing;
}
} // anon namespace

class USDRenderMoonRaySubdivisionTest
    : public USDRenderMoonRayTest {
protected:
    // The USDRender of a stage of meshes; null after a gtest failure. *reader gets the USDRead.
    NodePtr createStageGraph(const std::string& meshes,
                             NodePtr* reader = nullptr)
    {
        const QString file = _dir.path() + QString::fromUtf8("/subdivision") + QString::number(_files++) + QString::fromUtf8(".usda");
        if (!_dir.isValid() || !writeMoonRaySubdivisionStage(file, meshes)) {
            ADD_FAILURE() << "cannot write " << file.toStdString();

            return NodePtr();
        }

        return createGraph(file.toStdString().c_str(), reader);
    }

    // Renders the stage of meshes with pixelSamples(2) and settings on MoonRay's engine; false
    // after a gtest failure. *node gets the USDRender.
    bool renderStage(const std::string& meshes,
                     const std::map<std::string, PXR_NS::VtValue>& settings,
                     std::vector<float>* rgba,
                     NodePtr* node = nullptr)
    {
        std::map<std::string, PXR_NS::VtValue> all = pixelSamples(2);
        all.insert(settings.begin(), settings.end());
        HydraRender::setRendererSettings(kMoonRayRendererId, all);
        HydraRender::releaseAllCpuEngines();
        NodePtr render = createStageGraph(meshes);
        if (!render) {
            return false;
        }
        std::vector<RenderedPlane> planes;
        if (!renderAll(render, &planes)) {
            return false;
        }
        *rgba = planes[0].pixels;
        if (node) {
            *node = render;
        }

        return true;
    }

    static std::map<std::string, PXR_NS::VtValue> subdivided(std::map<std::string, PXR_NS::VtValue> settings = std::map<std::string, PXR_NS::VtValue>())
    {
        settings["forcePolygon"] = PXR_NS::VtValue(false);

        return settings;
    }

    QTemporaryDir _dir;
    int _files = 0;
};

// Without forcePolygon a Catmull-Clark cube renders as its rounded limit surface, whatever Hydra's
// refine level; with it, as its cage. A cube of scheme none renders its cage either way.
TEST_F(USDRenderMoonRaySubdivisionTest, ForcePolygonGatesTheScheme)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> polygons;
    polygons["forcePolygon"] = PXR_NS::VtValue(true);
    const std::string smooth = moonRaySubdivisionCube("Cube", "catmullClark");
    const std::string none = moonRaySubdivisionCube("Cube", "none");
    std::vector<float> smoothOff, smoothOn, noneOff, noneOn;
    ASSERT_TRUE(renderStage(smooth, polygons, &smoothOff));
    ASSERT_TRUE(renderStage(smooth, subdivided(), &smoothOn));
    ASSERT_TRUE(renderStage(none, polygons, &noneOff));
    ASSERT_TRUE(renderStage(none, subdivided(), &noneOn));

    const std::size_t corner = pixel(kCageCorner, kCageCorner);
    const std::size_t centre = pixel(kSize / 2, kSize / 2);
    EXPECT_NEAR(1.f, smoothOff[corner * 4 + 3], 1e-2f);
    EXPECT_LT(smoothOn[corner * 4 + 3], 0.5f);
    EXPECT_NEAR(1.f, smoothOn[centre * 4 + 3], 1e-2f);
    EXPECT_LT(moonRayCoverage(smoothOn), 0.95 * moonRayCoverage(smoothOff));
    EXPECT_NEAR(moonRayCoverage(noneOff), moonRayCoverage(noneOn), 0.5);
    EXPECT_NEAR(moonRayCoverage(smoothOff), moonRayCoverage(noneOff), 0.5);
}

// A render with no USDRenderSettings, so no settings from a prim, renders a Catmull-Clark cube as
// its cage.
TEST_F(USDRenderMoonRaySubdivisionTest, WithoutRenderSettingsTheCageRenders)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    ASSERT_TRUE(bool(createStageGraph(moonRaySubdivisionCube("Cube", "catmullClark"), &reader)));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    EXPECT_TRUE(request.settings.empty());
    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered) << error;
    ASSERT_EQ((std::size_t)kSize * (std::size_t)kSize * 4, result.rgba.size());

    EXPECT_NEAR(1.f, result.rgba[pixel(kCageCorner, kCageCorner) * 4 + 3], 1e-2f);
}

// With Adaptive Error above 0, a dicing camera that does not see the mesh leaves it at the
// coarsest tessellation where the render camera dices it finely. Coverage is no measure: a coarse
// tessellation of the limit surface covers about as much as a fine one, so the renders are compared
// pixel by pixel, with the render camera named as the dicing camera as the control that matches
// the default.
TEST_F(USDRenderMoonRaySubdivisionTest, ADicingCameraThatMissesTheMeshCoarsensIt)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const std::string cube = moonRaySubdivisionCube("Cube", "catmullClark");
    std::map<std::string, PXR_NS::VtValue> adaptive;
    adaptive["natron:adaptiveError"] = PXR_NS::VtValue(1.f);
    adaptive["natron:meshResolution"] = PXR_NS::VtValue(8.f);
    std::map<std::string, PXR_NS::VtValue> same = adaptive;
    same["natron:dicingCamera"] = PXR_NS::VtValue(std::string(kCamera));
    std::map<std::string, PXR_NS::VtValue> aside = adaptive;
    aside["natron:dicingCamera"] = PXR_NS::VtValue(std::string("/World/AsideCam"));
    std::vector<float> renderRgba, sameRgba, asideRgba;
    ASSERT_TRUE(renderStage(cube, subdivided(adaptive), &renderRgba));
    ASSERT_TRUE(renderStage(cube, subdivided(same), &sameRgba));
    ASSERT_TRUE(renderStage(cube, subdivided(aside), &asideRgba));

    EXPECT_EQ(0u, moonRayDifferingPixels(renderRgba, sameRgba));
    EXPECT_GT(moonRayDifferingPixels(renderRgba, asideRgba), 0u);
}

// A moonray:mesh_resolution primvar replaces the global Mesh Resolution for its own mesh only.
TEST_F(USDRenderMoonRaySubdivisionTest, MeshResolutionPrimvarOverridesOneMesh)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> coarse;
    coarse["natron:meshResolution"] = PXR_NS::VtValue(1.f);
    const std::string left = moonRaySubdivisionCube("Left", "catmullClark", 0.5, -1.2);
    const std::string right = moonRaySubdivisionCube("Right", "catmullClark", 0.5, 1.2);
    const std::string fine = moonRaySubdivisionCube("Right", "catmullClark", 0.5, 1.2, "        float primvars:moonray:mesh_resolution = 8 (\n            interpolation = \"constant\"\n        )\n");
    std::vector<float> both, overridden;
    ASSERT_TRUE(renderStage(left + right, subdivided(coarse), &both));
    ASSERT_TRUE(renderStage(left + fine, subdivided(coarse), &overridden));

    const int half = kSize / 2;
    EXPECT_NEAR(moonRayCoverage(both, 0, half), moonRayCoverage(overridden, 0, half), 0.5);
    EXPECT_GT(moonRayCoverage(overridden, half, kSize), moonRayCoverage(both, half, kSize) + 1.);
}

// A Loop mesh renders as Catmull-Clark, and the node's warning names it.
TEST_F(USDRenderMoonRaySubdivisionTest, LoopRendersAsCatmullClarkWithAWarning)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> smooth, loop;
    NodePtr smoothNode, loopNode;
    ASSERT_TRUE(renderStage(moonRaySubdivisionCube("Cube", "catmullClark"), subdivided(), &smooth, &smoothNode));
    ASSERT_TRUE(renderStage(moonRaySubdivisionCube("Cube", "loop"), subdivided(), &loop, &loopNode));

    EXPECT_FALSE(smoothNode->hasPersistentMessage());
    ASSERT_TRUE(loopNode->hasPersistentMessage());
    QString message;
    int type = 0;
    loopNode->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/Cube"))) << message.toStdString();
    EXPECT_LT(loop[pixel(kCageCorner, kCageCorner) * 4 + 3], 0.5f);
    EXPECT_NEAR(moonRayCoverage(smooth), moonRayCoverage(loop), 0.5);
}

// USDRender's Subdivision Surfaces knob, off by default, renders the cage off and subdivides on,
// and its Mesh Resolution knob changes the result.
TEST_F(USDRenderMoonRaySubdivisionTest, KnobsSubdivideAndSetTheResolution)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr node = createStageGraph(moonRaySubdivisionCube("Cube", "catmullClark"));
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobBool* subdivide = dynamic_cast<KnobBool*>(settings->knob(kMoonRayRendererId, "forcePolygon").get());
    KnobDouble* resolution = dynamic_cast<KnobDouble*>(settings->knob(kMoonRayRendererId, "natron:meshResolution").get());
    ASSERT_TRUE(subdivide != nullptr);
    ASSERT_TRUE(resolution != nullptr);
    EXPECT_EQ(std::string("moonraySubdivisionSurfaces"), subdivide->getName());
    EXPECT_FALSE(subdivide->getValue());
    EXPECT_FALSE(resolution->isEnabled(0));

    std::vector<RenderedPlane> cage, smooth, coarse;
    ASSERT_TRUE(renderAll(node, &cage));
    subdivide->setValue(true);
    EXPECT_TRUE(resolution->isEnabled(0));
    ASSERT_EQ(1u, settings->values(kMoonRayRendererId).count("forcePolygon"));
    EXPECT_EQ(PXR_NS::VtValue(false), settings->values(kMoonRayRendererId).at("forcePolygon"));
    ASSERT_TRUE(renderAll(node, &smooth));
    resolution->setValue(1.);
    ASSERT_TRUE(renderAll(node, &coarse));

    const std::size_t corner = pixel(kCageCorner, kCageCorner);
    EXPECT_NEAR(1.f, cage[0].pixels[corner * 4 + 3], 1e-2f);
    EXPECT_LT(smooth[0].pixels[corner * 4 + 3], 0.5f);
    EXPECT_GT(moonRayCoverage(smooth[0].pixels), moonRayCoverage(coarse[0].pixels) + 1.);
}

namespace {
const char* const kLiveTextureGoldenGroup = "USDRender";
const char* const kLiveTextureGoldenCase = "MoonRayLiveTexture";
// One half step of the fine passes at these levels, as the fixture's header explains, on a render of
// only 2 samples a pixel.
const float kLiveTextureChannelTolerance = 0.02f;

void
matchLiveTextureGolden(const RenderedPlane& rgba)
{
    const ImageLayerDesc layer = ImageLayerDesc::getRGBAComponents();
    const std::string recordDir = goldenRecordDir();
    std::string error;

    if (!recordDir.empty()) {
        ParityF32Image image;
        image.width = rgba.window.width();
        image.height = rgba.window.height();
        image.nComps = (int)rgba.channels.size();
        image.pixels = rgba.pixels;
        const std::string path = parityReferencePath(recordDir, kLiveTextureGoldenGroup, kLiveTextureGoldenCase, 0, layer);
        EXPECT_TRUE(writeParityF32(path, image, &error)) << "cannot record: " << error;

        return;
    }
    const std::string refDir = goldenReferenceDir();
    const std::string path = parityReferencePath(refDir, kLiveTextureGoldenGroup, kLiveTextureGoldenCase, 0, layer);
    ParityF32Image reference;
    if (!readParityF32(path, &reference, &error)) {
        ADD_FAILURE() << "no golden reference " << path << " (" << error << "). Record it in the published build image "
                      << "by running this test with NATRON_GOLDEN_RECORD_DIR=" << refDir << " and commit the file.";

        return;
    }
    ASSERT_EQ(rgba.pixels.size(), reference.pixels.size()) << path;
    std::size_t differing = 0;
    for (std::size_t i = 0; i < reference.pixels.size(); ++i) {
        differing += (std::fabs(rgba.pixels[i] - reference.pixels[i]) <= kLiveTextureChannelTolerance) ? 0 : 1;
    }
    EXPECT_LE(differing, reference.pixels.size() / 100) << path;
}

// The texture files of this process's session.
std::vector<std::string>
sessionFiles()
{
    std::vector<std::string> names;
    const std::string session = LiveTextureSharedMemory::sessionName();
    DIR* directory = session.empty() ? nullptr : ::opendir(LiveTextureSharedMemory::directory().c_str());

    if (!directory) {
        return names;
    }
    const std::string prefix = "natron-" + session + "-";
    while (const struct dirent* entry = ::readdir(directory)) {
        const std::string name = entry->d_name;
        if (name.compare(0, prefix.size(), prefix) == 0) {
            names.push_back(name);
        }
    }
    ::closedir(directory);

    return names;
}
} // anonymous namespace

/*
 * A Natron image on a card's material, through MoonRay. Rendered off the main thread, where renders
 * run outside the tests: LiveTextureStore::prepare refuses the main thread, which is what the case
 * for a missing texture relies on. The project format keeps each image far below Docker's 64 MB
 * /dev/shm.
 */
class USDRenderMoonRayLiveTextureTest
    : public USDRenderMoonRayTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderMoonRayTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "liveTexture", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        TestWatchdog::setPhase("teardown: live textures");
        LiveTextureStore::instance().clear();
        USDRenderMoonRayTest::TearDown();
    }

    struct Graph {
        NodePtr material;
        NodePtr card;
        NodePtr merge;
        NodePtr render;
    };

    static void setPrimPath(const NodePtr& node,
                            const char* path)
    {
        KnobString* k = knob<KnobString>(node, kSceneParamPrimPath);
        if (k) {
            k->setValue(std::string(path));
        }
    }

    Graph createLiveTextureGraph(const NodePtr& source,
                                 bool emissive)
    {
        Graph graph;
        NodePtr material = createNode(QString::fromUtf8(emissive ? PLUGINID_NATRON_USDEMISSIVEMATERIAL : PLUGINID_NATRON_USDPREVIEWSURFACE));
        NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!source || !material || !card || !camera || !light || !merge || !settings || !render) {
            ADD_FAILURE() << "a node is not registered";

            return graph;
        }
        setPrimPath(material, "/Live");
        setPrimPath(card, "/Card");
        setPrimPath(camera, "/Cam");
        setPrimPath(light, "/Key");
        KnobDouble* translate = knob<KnobDouble>(camera, kSceneParamTranslate);
        KnobChoice* renderer = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!translate || !renderer) {
            return graph;
        }
        translate->setValue(10., ViewSpec::all(), 2);
        if (!selectRenderer(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return graph;
        }
        connectNodes(source, material, emissive ? kUSDEmissiveMaterialInputEmissive : kUSDPreviewSurfaceInputDiffuseColor, true);
        connectNodes(material, card, 0, true);
        connectNodes(card, merge, 0, true);
        connectNodes(camera, merge, 1, true);
        connectNodes(light, merge, 2, true);
        connectNodes(merge, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, "/Cam", kSize, kSize)) {
            return graph;
        }
        graph.material = material;
        graph.card = card;
        graph.merge = merge;
        graph.render = render;

        return graph;
    }

    NodePtr createConstant(double r,
                           double g,
                           double b,
                           double a = 1.)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        KnobColor* color = constant ? knob<KnobColor>(constant, kConstantParamColor) : nullptr;
        if (color) {
            color->setValue(r, ViewSpec::all(), 0);
            color->setValue(g, ViewSpec::all(), 1);
            color->setValue(b, ViewSpec::all(), 2);
            color->setValue(a, ViewSpec::all(), 3);
        }

        return constant;
    }

    // Red at frame 1 and green at frame 10 over the whole image, with both of the ramp's colours keyed.
    NodePtr createAnimatedRamp()
    {
        NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
        if (!ramp) {
            ADD_FAILURE() << "Ramp is not registered";

            return ramp;
        }
        for (const char* name : { kRampParamColor0, kRampParamColor1 }) {
            KnobColor* color = knob<KnobColor>(ramp, name);
            if (!color) {
                return NodePtr();
            }
            color->setValueAtTime(1., 1., ViewSpec::all(), 0);
            color->setValueAtTime(10., 0., ViewSpec::all(), 0);
            color->setValueAtTime(1., 0., ViewSpec::all(), 1);
            color->setValueAtTime(10., 1., ViewSpec::all(), 1);
            color->setValue(0., ViewSpec::all(), 2);
            color->setValue(1., ViewSpec::all(), 3);
        }

        return ramp;
    }

    static std::list<ImageLayerDesc> colourPlane()
    {
        return std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents());
    }

    static bool renderOffMainThread(const NodePtr& render,
                                    double frame,
                                    std::vector<RenderedPlane>* planes)
    {
        bool rendered = false;
        std::string error;

        appPTR->clearAllCaches();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(render, frame, ViewIdx(0), 0, RectI(0, 0, kSize, kSize), colourPlane(), planes, &error, false);
        });
        worker.join();
        appPTR->clearAllCaches();
        EXPECT_TRUE(rendered) << error;

        return rendered && (planes->size() == 1u);
    }

    // The mean of the 5 by 5 pixels at the centre, which the card covers.
    static std::array<double, 4> centreOf(const RenderedPlane& plane)
    {
        std::array<double, 4> mean = { 0., 0., 0., 0. };

        for (int y = kSize / 2 - 2; y <= kSize / 2 + 2; ++y) {
            for (int x = kSize / 2 - 2; x <= kSize / 2 + 2; ++x) {
                const std::size_t i = std::size_t(y) * kSize + x;
                for (int k = 0; k < 4; ++k) {
                    mean[k] += plane.pixels[i * 4 + k] / 25.;
                }
            }
        }

        return mean;
    }

    static std::array<double, 4> centreAtFrame(const NodePtr& render,
                                               double frame)
    {
        std::vector<RenderedPlane> planes;

        if (!renderOffMainThread(render, frame, &planes)) {
            return std::array<double, 4>();
        }

        return centreOf(planes[0]);
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }
};

TEST_F(USDRenderMoonRayLiveTextureTest, AConstantOnACardRendersItsColour)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createLiveTextureGraph(createConstant(0., 1., 0.), false);
    ASSERT_TRUE(bool(graph.render));

    const std::array<double, 4> centre = centreAtFrame(graph.render, 1.);
    EXPECT_GT(centre[1], 0.02);
    EXPECT_GT(centre[1], 5. * centre[0]) << centre[0] << ", " << centre[1];
    EXPECT_GT(centre[1], 5. * centre[2]) << centre[1] << ", " << centre[2];
    EXPECT_FALSE(graph.render->hasPersistentMessage()) << messageOf(graph.render);
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

TEST_F(USDRenderMoonRayLiveTextureTest, AnAnimatedRampFollowsTheFrame)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createLiveTextureGraph(createAnimatedRamp(), false);
    ASSERT_TRUE(bool(graph.render));

    const std::array<double, 4> first = centreAtFrame(graph.render, 1.);
    const std::array<double, 4> tenth = centreAtFrame(graph.render, 10.);
    EXPECT_GT(first[0], 5. * first[1]) << first[0] << ", " << first[1];
    EXPECT_GT(tenth[1], 5. * tenth[0]) << tenth[0] << ", " << tenth[1];
}

// A source's texture is missing here because the main thread does not prepare it.
TEST_F(USDRenderMoonRayLiveTextureTest, AMissingTextureShowsMagentaAndWarnsOfItsSource)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, false);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(graph.render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), colourPlane(), &planes, &error, false)) << error;
    ASSERT_EQ(1u, planes.size());
    const std::array<double, 4> centre = centreOf(planes[0]);
    // Lit, so the hue is checked, not the value. hdMoonray's own handling would give 0.18 grey for
    // an empty path and white for a file it cannot open.
    EXPECT_GT(centre[0], 0.05) << centre[0] << ", " << centre[1] << ", " << centre[2];
    EXPECT_GT(centre[0], 5. * centre[1]);
    EXPECT_GT(centre[2], 5. * centre[1]);
    EXPECT_NEAR(centre[0], centre[2], 0.25 * std::max(centre[0], centre[2]));
    ASSERT_TRUE(graph.material->hasPersistentMessage());
    EXPECT_NE(std::string::npos, messageOf(graph.material).find(constant->getFullyQualifiedName())) << messageOf(graph.material);
}

TEST_F(USDRenderMoonRayLiveTextureTest, DeletingTheSourceShowsMagentaUntilUndone)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, false);
    ASSERT_TRUE(bool(graph.render));
    const std::string name = constant->getFullyQualifiedName();

    // What the delete commands' redo and undo do, with the same arguments.
    const NodesList outputs(1, graph.material);
    constant->deactivate(outputs, false, false, true, false);
    constant->notifyOutputsOfDeletion();
    const std::array<double, 4> missing = centreAtFrame(graph.render, 1.);
    // Lit, so the hue is checked, not the value.
    EXPECT_GT(missing[0], 0.05) << missing[0] << ", " << missing[1] << ", " << missing[2];
    EXPECT_GT(missing[0], 5. * missing[1]);
    EXPECT_GT(missing[2], 5. * missing[1]);
    EXPECT_NEAR(missing[0], missing[2], 0.25 * std::max(missing[0], missing[2]));
    ASSERT_TRUE(graph.material->hasPersistentMessage());
    EXPECT_NE(std::string::npos, messageOf(graph.material).find(name)) << messageOf(graph.material);

    constant->activate(outputs, false, false);
    const std::array<double, 4> restored = centreAtFrame(graph.render, 1.);
    EXPECT_GT(restored[1], 0.05) << restored[0] << ", " << restored[1] << ", " << restored[2];
    EXPECT_GT(restored[1], 5. * restored[0]);
    EXPECT_GT(restored[1], 5. * restored[2]);
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

/*
 * The store's entries and the filter's holds are all that keep a file. With the store emptied and the
 * engine alive, the filter holds the two latest of a texture node's files, lets go of a removed
 * material's at the next removal, and with the engine gone nothing is left in a filesystem made of RAM.
 */
TEST_F(USDRenderMoonRayLiveTextureTest, TheFilterHoldsTwoFilesPerTextureAndLetsGoOfRemovedOnes)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createLiveTextureGraph(createAnimatedRamp(), false);
    ASSERT_TRUE(bool(graph.render));
    LiveTextureStore& store = LiveTextureStore::instance();
    const auto renderFrame = [&](double frame) {
        std::vector<RenderedPlane> planes;

        return renderOffMainThread(graph.render, frame, &planes);
    };

    for (double frame : { 1., 2. }) {
        ASSERT_TRUE(renderFrame(frame));
    }
    store.clear();
    const std::vector<std::string> firstRange = sessionFiles();
    EXPECT_LE(firstRange.size(), 2u);

    for (double frame : { 3., 4. }) {
        ASSERT_TRUE(renderFrame(frame));
    }
    store.clear();
    const std::vector<std::string> secondRange = sessionFiles();
    EXPECT_LE(secondRange.size(), 2u);
    for (const std::string& name : firstRange) {
        EXPECT_EQ(secondRange.end(), std::find(secondRange.begin(), secondRange.end(), name)) << name << " outlived its frame range";
    }

    disconnectNodes(graph.material, graph.card, true);
    ASSERT_TRUE(renderFrame(4.));
    const std::vector<std::string> removed = sessionFiles();
    EXPECT_LE(removed.size(), 2u);

    disconnectNodes(graph.card, graph.merge, true);
    ASSERT_TRUE(renderFrame(4.));
    const std::vector<std::string> afterRemoval = sessionFiles();
    EXPECT_TRUE(afterRemoval.empty()) << afterRemoval.size() << " left with the engine alive, the first " << (afterRemoval.empty() ? std::string() : afterRemoval[0]);

    HydraRender::releaseAllCpuEngines();
    SceneQueryPool::instance().releaseIdle();
    const std::vector<std::string> files = sessionFiles();
    EXPECT_TRUE(files.empty()) << files.size() << " left, the first " << (files.empty() ? std::string() : files[0]);
}

TEST_F(USDRenderMoonRayLiveTextureTest, MatchesReferenceRender)
{
    if (!moonRayOrSkip()) {
        return;
    }
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP));
    ASSERT_TRUE(bool(ramp));
    KnobDouble* point0 = knob<KnobDouble>(ramp, kRampParamPoint0);
    KnobDouble* point1 = knob<KnobDouble>(ramp, kRampParamPoint1);
    KnobColor* color0 = knob<KnobColor>(ramp, kRampParamColor0);
    KnobColor* color1 = knob<KnobColor>(ramp, kRampParamColor1);
    ASSERT_TRUE(point0 && point1 && color0 && color1);
    point0->setValue(0., ViewSpec::all(), 0);
    point0->setValue(0., ViewSpec::all(), 1);
    point1->setValue(double(kSize), ViewSpec::all(), 0);
    point1->setValue(double(kSize), ViewSpec::all(), 1);
    color0->setValue(1., ViewSpec::all(), 0);
    color0->setValue(0., ViewSpec::all(), 1);
    color0->setValue(0., ViewSpec::all(), 2);
    color0->setValue(1., ViewSpec::all(), 3);
    color1->setValue(0., ViewSpec::all(), 0);
    color1->setValue(1., ViewSpec::all(), 1);
    color1->setValue(0., ViewSpec::all(), 2);
    color1->setValue(1., ViewSpec::all(), 3);
    const Graph graph = createLiveTextureGraph(ramp, false);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    matchLiveTextureGolden(planes[0]);
}

namespace {
const char* const kGoldenCaseMoonRayProject3D = "MoonRayProject3DReference";
} // anon namespace

using namespace ProjectionTestUtils;

class USDRenderMoonRayProjectionTest
    : public ProjectionFixture<USDRenderMoonRayTest> {
protected:
    virtual const char* rendererId() const OVERRIDE
    {
        return kMoonRayRendererId;
    }
};

// Projected from the render camera, the plate reappears on the card pixel for pixel.
TEST_F(USDRenderMoonRayProjectionTest, APlateFromTheRenderCameraReproducesThePlate)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));

    RenderedPlane rgba;
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));
    EXPECT_FALSE(graph.projector->hasPersistentMessage()) << messageOf(graph.projector);
    EXPECT_FALSE(graph.render->hasPersistentMessage()) << messageOf(graph.render);
    matchGoldenCrop(rgba, RectI(16, 8, 112, 56), kGoldenCaseMoonRayProject3D);
}

// A plate larger than the format, projected from half the distance: Crop leaves the card around
// the projector's frame transparent, and without it the plate's overscan covers that band.
TEST_F(USDRenderMoonRayProjectionTest, CropHidesThePlateBeyondTheFrame)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobChoice* extent = knob<KnobChoice>(graph.plate, kNativeGeneratorParamExtent);
    KnobDouble* bottomLeft = knob<KnobDouble>(graph.plate, kNativeGeneratorParamBottomLeft);
    KnobDouble* size = knob<KnobDouble>(graph.plate, kNativeGeneratorParamSize);
    KnobBool* crop = knob<KnobBool>(graph.projector, kUSDProject3DParamCrop);
    ASSERT_TRUE(extent && bottomLeft && size && crop);
    extent->setValue((int)ExtentKnobs::eExtentSize);
    bottomLeft->setValue(-kProjectionWidth / 4., ViewSpec::all(), 0);
    bottomLeft->setValue(-kProjectionHeight / 4., ViewSpec::all(), 1);
    size->setValue(kProjectionWidth * 1.5, ViewSpec::all(), 0);
    size->setValue(kProjectionHeight * 1.5, ViewSpec::all(), 1);
    ASSERT_TRUE(setTriple(graph.projectorCamera, kSceneParamTranslate, 0., 0., kProjectionCameraZ / 2.));

    // The frame covers render pixels 32..96 by 16..48 and the overscan 16..112 by 8..56.
    const RectI frame(36, 20, 92, 44);
    const RectI band(19, 20, 29, 44);
    RenderedPlane cropped;
    crop->setValue(true);
    ASSERT_TRUE(renderProjection(graph.render, 1., &cropped));
    EXPECT_PROJECTS(checkProjection(cropped, kProjectionPlaneWidth / 2., 0.));
    EXPECT_EQ(band.area(), countIn(cropped, band, eProjectedTransparent));

    RenderedPlane uncropped;
    crop->setValue(false);
    ASSERT_TRUE(renderProjection(graph.render, 1., &uncropped));
    EXPECT_EQ(0, countIn(uncropped, band, eProjectedTransparent));
    EXPECT_GT(countIn(uncropped, band, eProjectedRed) + countIn(uncropped, band, eProjectedBlue), band.area() / 2);
    EXPECT_GT(countIn(uncropped, frame, eProjectedRed) + countIn(uncropped, frame, eProjectedBlue), frame.area() / 2);
}

// The card faces the projector: Front keeps the plate and Back shows the outside mode instead.
TEST_F(USDRenderMoonRayProjectionTest, ProjectOnPicksTheFacesThatShowThePlate)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobChoice* projectOn = knob<KnobChoice>(graph.projector, kUSDProject3DParamProjectOn);
    KnobChoice* outside = knob<KnobChoice>(graph.projector, kUSDProject3DParamOutside);
    ASSERT_TRUE(projectOn && outside);

    RenderedPlane rgba;
    projectOn->setValue((int)USDProject3D::eProjectOnFront);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));

    projectOn->setValue((int)USDProject3D::eProjectOnBack);
    outside->setValue((int)USDProject3D::eOutsideBlack);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_EQ(kProjectionCardInterior.area(), countIn(rgba, kProjectionCardInterior, eProjectedBlack));

    outside->setValue((int)USDProject3D::eOutsideTransparent);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_EQ(kProjectionCardInterior.area(), countIn(rgba, kProjectionCardInterior, eProjectedTransparent));
}

// The projector moves 2 units along x from frame 1 to frame 10, and the plate with it.
TEST_F(USDRenderMoonRayProjectionTest, AnAnimatedProjectorFollowsTheFrame)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobDouble* translate = knob<KnobDouble>(graph.projectorCamera, kSceneParamTranslate);
    ASSERT_TRUE(translate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(10., 2., ViewSpec::all(), 0);

    RenderedPlane first, tenth;
    ASSERT_TRUE(renderProjection(graph.render, 1., &first));
    ASSERT_TRUE(renderProjection(graph.render, 10., &tenth));
    EXPECT_PROJECTS(checkProjection(first, kProjectionPlaneWidth, 0.));
    EXPECT_PROJECTS(checkProjection(tenth, kProjectionPlaneWidth, 2.));
    int differing = 0;
    for (int y = kProjectionCardInterior.y1; y < kProjectionCardInterior.y2; ++y) {
        for (int x = kProjectionCardInterior.x1; x < kProjectionCardInterior.x2; ++x) {
            differing += (classify(first, x, y) != classify(tenth, x, y)) ? 1 : 0;
        }
    }
    EXPECT_GT(differing, kProjectionCardInterior.area() / 4);
}

// An orthographic projector's aperture sets the frame whatever its distance. The knob is in
// millimetres and the stage in metres, so 20000 x 10000 spans the render camera's 20 x 10 units of
// the card's plane from 10 units and from 40.
TEST_F(USDRenderMoonRayProjectionTest, AnOrthographicProjectorIgnoresItsDistance)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobChoice* projection = knob<KnobChoice>(graph.projectorCamera, kUSDCameraParamProjection);
    ASSERT_TRUE(projection);
    ASSERT_TRUE(selectRenderer(projection, "orthographic"));
    ASSERT_TRUE(setLens(graph.projectorCamera, 20000., 10000.));

    RenderedPlane rgba;
    for (double z : { kProjectionCameraZ, 4. * kProjectionCameraZ }) {
        SCOPED_TRACE(z);
        ASSERT_TRUE(setTriple(graph.projectorCamera, kSceneParamTranslate, 0., 0., z));
        ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
        EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));
    }
}

// The card is 10 units from the projector: a far clip of 5 or a near clip of 12 puts it outside.
TEST_F(USDRenderMoonRayProjectionTest, ClipNearFarPutsTheCardOutside)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobBool* clip = knob<KnobBool>(graph.projector, kUSDProject3DParamClipNearFar);
    KnobChoice* outside = knob<KnobChoice>(graph.projector, kUSDProject3DParamOutside);
    KnobDouble* nearClip = knob<KnobDouble>(graph.projectorCamera, kUSDCameraParamNear);
    KnobDouble* farClip = knob<KnobDouble>(graph.projectorCamera, kUSDCameraParamFar);
    ASSERT_TRUE(clip && outside && nearClip && farClip);
    outside->setValue((int)USDProject3D::eOutsideBlack);
    nearClip->setValue(1.);
    farClip->setValue(5.);

    RenderedPlane rgba;
    clip->setValue(false);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));

    clip->setValue(true);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_EQ(kProjectionCardInterior.area(), countIn(rgba, kProjectionCardInterior, eProjectedBlack));

    farClip->setValue(100.);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));

    nearClip->setValue(12.);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_EQ(kProjectionCardInterior.area(), countIn(rgba, kProjectionCardInterior, eProjectedBlack));
}

// In Geometry space held at frame 1 the plate sticks to the card as it moves 2 units by frame 11;
// in World space it stays where the projector puts it.
TEST_F(USDRenderMoonRayProjectionTest, GeometrySpaceHeldSticksToTheMovingCard)
{
    if (!moonRayOrSkip()) {
        return;
    }
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobChoice* space = knob<KnobChoice>(graph.projector, kUSDProject3DParamProjectionSpace);
    KnobBool* useHold = knob<KnobBool>(graph.projector, kUSDProject3DParamUseFrameHold);
    KnobDouble* hold = knob<KnobDouble>(graph.projector, kUSDProject3DParamFrameHold);
    KnobDouble* translate = knob<KnobDouble>(graph.card, kSceneParamTranslate);
    ASSERT_TRUE(space && useHold && hold && translate);
    const double shift = 2.;
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(11., shift, ViewSpec::all(), 0);

    RenderedPlane rgba;
    ASSERT_TRUE(renderProjection(graph.render, 11., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0., shift, 0.));

    space->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    useHold->setValue(true);
    hold->setValue(1.);
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));
    ASSERT_TRUE(renderProjection(graph.render, 11., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0., shift, shift));
}

// Linear curves, not a mesh: held in Geometry space, the plate rides on the projection's frame
// alone as the curves' transform carries them.
TEST_F(USDRenderMoonRayProjectionTest, GeometrySpaceHeldSticksToMovingCurvesWithoutReferencePoints)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectHeldCurvesCarryThePlate();
}

// A transform after the card carries the plate along in Geometry space, and a mirror there
// mirrors it.
TEST_F(USDRenderMoonRayProjectionTest, GeometrySpaceFollowsATransformAfterTheCard)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectATransformAfterTheCardCarriesThePlate();
}

// Where the plate's colour is flat the card shows what Storm shows, in World space, held in
// Geometry space and from a plate with overscan.
TEST_F(USDRenderMoonRayProjectionTest, Project3DMatchesStormsPlate)
{
    if (!moonRayOrSkip()) {
        return;
    }
    {
        SCOPED_TRACE("World");
        expectStormsWorldPlate(kStormMaxToleranceMoonRay);
    }
    {
        SCOPED_TRACE("GeometryHeld");
        expectStormsHeldPlate(kStormMaxToleranceMoonRay);
    }
    {
        SCOPED_TRACE("Overscan");
        expectStormsOverscanPlate(kStormMaxToleranceMoonRay);
    }
}

// Through a barrel lens the card shows the plate LensDistortion undistorts, as Storm does.
TEST_F(USDRenderMoonRayProjectionTest, Project3DUndoesTheLens)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectALensUndoesTheDistortion(kStormMaxToleranceMoonRay);
}

// The plate's alpha is the card's opacity over what is behind it, its colour straight.
TEST_F(USDRenderMoonRayProjectionTest, AHalfAlphaPlateBlendsOverTheBackground)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectAHalfAlphaPlateOverTheBackground();
}

// A frame-held projection bound to two cards through one assign renders the plate on both.
TEST_F(USDRenderMoonRayProjectionTest, AHeldProjectionOnTwoCardsRendersThePlateOnBoth)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    KnobBool* useHold = knob<KnobBool>(graph.projector, kUSDProject3DParamUseFrameHold);
    KnobDouble* hold = knob<KnobDouble>(graph.projector, kUSDProject3DParamFrameHold);
    KnobChoice* space = knob<KnobChoice>(graph.projector, kUSDProject3DParamProjectionSpace);
    ASSERT_TRUE(useHold && hold && space);
    space->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    useHold->setValue(true);
    hold->setValue(1.);

    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr cards = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    ASSERT_TRUE(second && cards && assign);
    ASSERT_TRUE(setString(second, kSceneParamPrimPath, "/Card2"));
    ASSERT_TRUE(setString(assign, kUSDAssignMaterialParamPrimPattern, "/Card*"));
    // Each card covers half of the frame, side by side.
    ASSERT_TRUE(setTriple(graph.card, kSceneParamScale, kProjectionCardWidth / 2., kProjectionCardHeight, 1.));
    ASSERT_TRUE(setTriple(graph.card, kSceneParamTranslate, -kProjectionCardWidth / 4., 0., 0.));
    ASSERT_TRUE(setTriple(second, kSceneParamScale, kProjectionCardWidth / 2., kProjectionCardHeight, 1.));
    ASSERT_TRUE(setTriple(second, kSceneParamTranslate, kProjectionCardWidth / 4., 0., 0.));

    graph.card->disconnectInput(0);
    graph.merge->disconnectInput(0);
    connectNodes(graph.card, cards, 0, true);
    connectNodes(second, cards, 1, true);
    connectNodes(cards, assign, kUSDAssignMaterialInputScene, true);
    connectNodes(graph.projector, assign, kUSDAssignMaterialInputMaterial, true);
    connectNodes(assign, graph.merge, 0, true);

    RenderedPlane rgba;
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_FALSE(graph.render->hasPersistentMessage()) << messageOf(graph.render);
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));
}

namespace {
/*
 * Scenes for MoonRay's deep output, seen through /World/Cam from (0, 0, 8) down -Z with a 35 mm lens
 * over a 20.955 mm square aperture. The Veil, a card of presence 0.5 at z = 1.5 (6.5 along the
 * view), covers the frame right of x = -1, about column 8 onwards; the columns left of it see
 * through. Presence, not UsdPreviewSurface opacity, makes MoonRay record a surface and go on
 * through it, so the cards carry a DwaBaseMaterial on outputs:moonray:surface.
 */
const double kVeilPresence = 0.5;
const double kVeilDistance = 6.5;
const double kBackDistance = 12.;
// The fog's front face, z = -1, and its extinction per unit: emission-only, so no light reaches it
// but its own.
const double kFogFront = 9.;
const double kFogExtinction = 0.25;

std::string
cardMesh(const char* name,
         const char* points,
         const char* look)
{
    return std::string("    def Mesh \"") + name + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                                   "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                   "        point3f[] points = ["
        + points + "]\n"
                   "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                   "        rel material:binding = </World/Looks/"
        + look + ">\n    }\n";
}

std::string
dwaLook(const char* name,
        const char* albedo,
        double presence)
{
    return std::string("        def Material \"") + name + "\"\n        {\n"
                                                           "            token outputs:moonray:surface.connect = </World/Looks/"
        + name + "/Dwa.outputs:surface>\n"
                 "            def Shader \"Dwa\"\n            {\n"
                 "                uniform token info:id = \"DwaBaseMaterial\"\n"
                 "                color3f inputs:albedo = "
        + albedo + "\n"
                   "                float inputs:roughness = 0.6\n"
                   "                float inputs:presence = "
        + std::to_string(presence) + "\n"
                                     "                token outputs:surface\n            }\n        }\n";
}

/**
 * The Veil, with a Back card of presence backPresence at z = -4 (12 along the view) left of
 * x = 0.5 when back is set, and when fogBack is below -1 a homogeneous fog box filling the view
 * from z = -1 back to z = fogBack: a closed mesh whose material has only a MoonRay BaseVolume.
 **/
std::string
deepScene(bool back,
          double fogBack,
          double backPresence = 1.)
{
    std::string text = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n";
    text += cardMesh("Veil", "(-1, -3, 1.5), (3, -3, 1.5), (3, 3, 1.5), (-1, 3, 1.5)", "Veil");
    if (back) {
        text += cardMesh("Back", "(-3, -3, -4), (0.5, -3, -4), (0.5, 3, -4), (-3, 3, -4)", "Back");
    }
    if (fogBack < -1.) {
        const std::string zb = std::to_string(fogBack);
        text += "    def Mesh \"Fog\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                "        int[] faceVertexIndices = [0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5]\n"
                "        point3f[] points = [(-6, -6, "
            + zb + "), (6, -6, " + zb + "), (6, 6, " + zb + "), (-6, 6, " + zb + "), "
                                                                                 "(-6, -6, -1), (6, -6, -1), (6, 6, -1), (-6, 6, -1)]\n"
                                                                                 "        uniform token subdivisionScheme = \"none\"\n"
                                                                                 "        rel material:binding = </World/Looks/Fog>\n    }\n";
    }
    text += "    def Scope \"Looks\"\n    {\n";
    text += dwaLook("Veil", "(0.8, 0.3, 0.2)", kVeilPresence);
    text += dwaLook("Back", "(0.2, 0.7, 0.3)", backPresence);
    text += "        def Material \"Fog\"\n        {\n"
            "            token outputs:moonray:volume.connect = </World/Looks/Fog/Volume.outputs:volume>\n"
            "            def Shader \"Volume\"\n            {\n"
            "                uniform token info:id = \"BaseVolume\"\n"
            "                color3f inputs:diffuse_color = (0, 0, 0)\n"
            "                float inputs:attenuation_intensity = "
        + std::to_string(kFogExtinction) + "\n"
                                           "                color3f inputs:emission_color = (1, 0.5, 0.25)\n"
                                           "                float inputs:emission_intensity = 1\n"
                                           "                token outputs:volume\n            }\n        }\n";
    text += "    }\n";
    text += "    def DistantLight \"Sun\"\n    {\n        float inputs:intensity = 3\n"
            "        float3 xformOp:rotateXYZ = (-35, 25, 0)\n        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n    }\n";
    text += "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n"
            "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
            "        float2 clippingRange = (0.1, 100)\n        double3 xformOp:translate = (0, 0, 8)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}

// deepScene(false, 0.) with a VDB fog sphere of radius 1 at the origin behind the Veil. There is no
// opaque card behind the fog, so its density decides the alpha. Its density
// is 1 inside and falls smoothly to 0 over the outer fifth of the radius, so sigmaT varies along a
// ray, which MoonRay's volume compression needs in order to have anything to merge or keep apart.
std::string
deepVdbFogScene()
{
    std::string text = deepScene(false, 0.);
    const std::string volume = "    def Volume \"Smoke\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                               "        rel material:binding = </World/VdbFog>\n"
                               "        rel field:density = </World/Smoke/density>\n"
                               "        def OpenVDBAsset \"density\"\n        {\n"
                               "            asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/m417-fog-sphere.vdb@\n"
                               "            token fieldName = \"density\"\n        }\n    }\n"
                               "    def Material \"VdbFog\"\n    {\n"
                               "        token outputs:moonray:volume.connect = </World/VdbFog/Volume.outputs:volume>\n"
                               "        def Shader \"Volume\"\n        {\n"
                               "            uniform token info:id = \"BaseVolume\"\n"
                               "            color3f inputs:diffuse_color = (0, 0, 0)\n"
                               "            float inputs:attenuation_intensity = 2\n"
                               "            color3f inputs:emission_color = (1, 0.5, 0.25)\n"
                               "            float inputs:emission_intensity = 1\n"
                               "            token outputs:volume\n        }\n    }\n";
    const std::string sun = "    def DistantLight \"Sun\"";
    const size_t at = text.find(sun);
    if (at == std::string::npos) {
        ADD_FAILURE() << "deepScene has no Sun";

        return text;
    }
    text.insert(at, volume);

    return text;
}

std::string
writeDeepScene(const QTemporaryDir& dir,
               const char* name,
               const std::string& text)
{
    const std::string path = dir.path().toStdString() + "/" + name;
    std::ofstream out(path.c_str());
    out << text;
    out.close();
    if (!out) {
        ADD_FAILURE() << "cannot write " << path;

        return std::string();
    }

    return path;
}
} // anon namespace

class USDRenderMoonRayDeepTest
    : public USDRenderMoonRayTest {
protected:
    // fixture through a MoonRay USDRender whose Output is deep. Null after a gtest failure; *reader
    // gets the USDRead.
    NodePtr createDeepGraph(const std::string& fixture,
                            NodePtr* reader = nullptr)
    {
        NodePtr node = createGraph(fixture.c_str(), reader);
        if (!node || !setOutput(node, true)) {
            return NodePtr();
        }

        return node;
    }

    static bool setOutput(const NodePtr& node,
                          bool deep)
    {
        KnobChoice* outputKind = knob<KnobChoice>(node, kUSDRenderParamOutputKind);
        if (!outputKind) {
            return false;
        }
        outputKind->setValueFromID(deep ? "deep" : "image", 0);
        EXPECT_EQ(deep ? eDataKindDeep : eDataKindImage, node->getEffectiveOutputDataKind());

        return true;
    }

    NodePtr createAfter(const char* pluginID,
                        const NodePtr& input,
                        int inputNb = 0)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        if (!node) {
            ADD_FAILURE() << pluginID << " is not registered";

            return NodePtr();
        }
        connectNodes(input, node, inputNb, true);

        return node;
    }

    // An opaque card of colour (r, g, b) at depth, from a Constant through a DeepFromImage.
    NodePtr createDeepCard(double r,
                           double g,
                           double b,
                           double depth)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        KnobColor* color = constant ? knob<KnobColor>(constant, kConstantParamColor) : nullptr;
        if (!color) {
            ADD_FAILURE() << "no Constant";

            return NodePtr();
        }
        color->setValue(r, ViewSpec::all(), 0);
        color->setValue(g, ViewSpec::all(), 1);
        color->setValue(b, ViewSpec::all(), 2);
        color->setValue(1., ViewSpec::all(), 3);
        NodePtr card = createAfter(PLUGINID_NATRON_DEEPFROMIMAGE, constant);
        KnobDouble* depthKnob = card ? knob<KnobDouble>(card, "depth") : nullptr;
        if (!depthKnob) {
            return NodePtr();
        }
        depthKnob->setValue(depth);

        return card;
    }

    // DeepMerge's Holdout of held by holder, flattened by a DeepToImage.
    NodePtr createHoldout(const NodePtr& held,
                          const NodePtr& holder)
    {
        NodePtr merge = createAfter(PLUGINID_NATRON_DEEPMERGE, held, 0);
        if (!merge) {
            return NodePtr();
        }
        connectNodes(holder, merge, 1, true);
        KnobChoice* operation = knob<KnobChoice>(merge, "operation");
        if (!operation) {
            return NodePtr();
        }
        operation->setValueFromID("holdout", 0);

        return createAfter(PLUGINID_NATRON_DEEPTOIMAGE, merge);
    }

    static bool renderRgba(const NodePtr& node,
                           RenderedPlane* plane)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error);
        TestWatchdog::setPhase("test body");
        EXPECT_TRUE(ok) << error;
        if (!ok || planes.empty() || (planes[0].channels.size() != 4) || (planes[0].pixels.size() != (std::size_t)kSize * kSize * 4)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }

    // node's deep data over the frame, rendered as the scheduler does.
    bool renderDeepImage(const NodePtr& node,
                         DeepImagePtr* image)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, node, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(1., RenderScale::identity, 0, ViewIdx(0), false, RectI(0, 0, kSize, kSize), RectD(), 0, 1.);
        TestWatchdog::setPhase("render deep");
        const bool ok = node->getEffectInstance()->renderDeepRoI(args, image) == EffectInstance::eRenderRoIRetCodeOk;
        TestWatchdog::setPhase("test body");
        QString message;
        int messageType = 0;
        if (!ok && node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &messageType, false);
        }
        EXPECT_TRUE(ok) << message.toStdString();

        return ok && (*image != nullptr);
    }

    static std::set<std::string> channelNames(const DeepImage& image)
    {
        std::set<std::string> names;
        for (const std::pair<const std::string, DeepChannelBuffer>& channel : image.getChannels()) {
            names.insert(channel.first);
        }

        return names;
    }

    // The coverage of pixel (x, y) of image: its samples' alphas composited.
    static double flattenedAlpha(const DeepImage& image,
                                 int x,
                                 int y)
    {
        std::vector<std::string> names;
        std::vector<DeepSample> samples;
        if (!DeepFlatten::getSamplesAtPixel(image, x, y, &names, &samples)) {
            return 0.;
        }
        const std::size_t alphaIndex = std::find(names.begin(), names.end(), "A") - names.begin();
        if (alphaIndex >= names.size()) {
            return 0.;
        }
        double transparency = 1.;
        for (const DeepSample& sample : samples) {
            transparency *= 1. - sample.channels[alphaIndex];
        }

        return 1. - transparency;
    }
};

// MoonRay's deep output holds colour, alpha and both depths, a sample for each card a pixel sees.
TEST_F(USDRenderMoonRayDeepTest, DeepOutputHasColourAlphaAndDepths)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back.usda", deepScene(true, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr node = createDeepGraph(path);
    ASSERT_TRUE(bool(node));
    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(node, &image));

    EXPECT_EQ((std::set<std::string> { "R", "G", "B", "A", "Z", "ZBack" }), channelNames(*image));
    // Column 12 sees the Veil and the Back card behind it.
    std::vector<std::string> names;
    std::vector<DeepSample> samples;
    ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, 12, kSize / 2, &names, &samples));
    ASSERT_GE(samples.size(), (std::size_t)2);
    float nearest = samples[0].z;
    float farthest = samples[0].z;
    for (const DeepSample& sample : samples) {
        nearest = std::min(nearest, sample.z);
        farthest = std::max(farthest, sample.z);
    }
    EXPECT_NEAR(kVeilDistance, nearest, 0.05);
    EXPECT_NEAR(12., farthest, 0.05);
    EXPECT_NEAR(1., flattenedAlpha(*image, 12, kSize / 2), 1e-3);
}

// Deep Max Samples 1 leaves no pixel with more than one sample, where the same render without it
// has the Veil and the Back card behind it, and the merged sample keeps the pixel's coverage.
TEST_F(USDRenderMoonRayDeepTest, DeepMaxSamplesCapsEveryPixel)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back.usda", deepScene(true, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr node = createDeepGraph(path);
    ASSERT_TRUE(bool(node));
    DeepImagePtr uncapped;
    ASSERT_TRUE(renderDeepImage(node, &uncapped));
    const int x = 12;
    const int y = kSize / 2;
    const std::vector<U32>& uncappedCounts = uncapped->getSampleTable().getCounts();
    ASSERT_EQ((std::size_t)kSize * (std::size_t)kSize, uncappedCounts.size());
    EXPECT_GE(uncappedCounts[(std::size_t)y * kSize + x], 2u);

    const RenderSettingsKnobs* settings = moonRaySettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobInt* maxSamples = dynamic_cast<KnobInt*>(settings->knob(kMoonRayRendererId, kHydraDeepMaxSamplesKey).get());
    ASSERT_TRUE(maxSamples != nullptr);
    EXPECT_EQ(std::string("moonrayDeepMaxSamples"), maxSamples->getName());
    EXPECT_EQ(std::string("Deep Max Samples"), maxSamples->getLabel());
    EXPECT_EQ(0, maxSamples->getDefaultValue(0));
    maxSamples->setValue(1);
    appPTR->clearAllCaches();
    DeepImagePtr capped;
    ASSERT_TRUE(renderDeepImage(node, &capped));

    const std::vector<U32>& counts = capped->getSampleTable().getCounts();
    ASSERT_EQ((std::size_t)kSize * (std::size_t)kSize, counts.size());
    for (std::size_t i = 0; i < counts.size(); ++i) {
        EXPECT_LE(counts[i], 1u) << "pixel " << (i % kSize) << "," << (i / kSize);
    }
    EXPECT_EQ(1u, counts[(std::size_t)y * kSize + x]);
    EXPECT_NEAR(flattenedAlpha(*uncapped, x, y), flattenedAlpha(*capped, x, y), 1e-3);
}

// Opacity Only gives exactly A, Z and ZBack, and the coverage Full gives.
TEST_F(USDRenderMoonRayDeepTest, OpacityOnlyHasOnlyAlphaAndDepthsAndTheCoverageOfFull)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back.usda", deepScene(true, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr node = createDeepGraph(path);
    ASSERT_TRUE(bool(node));
    DeepImagePtr full;
    ASSERT_TRUE(renderDeepImage(node, &full));
    // The same node, so the engine is made again rather than a second one beside it.
    KnobChoice* content = knob<KnobChoice>(node, kUSDRenderParamDeepContent);
    ASSERT_TRUE(content != nullptr);
    content->setValueFromID("opacity", 0);
    DeepImagePtr opacity;
    ASSERT_TRUE(renderDeepImage(node, &opacity));

    EXPECT_EQ((std::set<std::string> { "A", "Z", "ZBack" }), channelNames(*opacity));
    int covered = 0;
    double worst = 0.;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const double fullAlpha = flattenedAlpha(*full, x, y);
            covered += (fullAlpha > 0.) ? 1 : 0;
            worst = std::max(worst, std::abs(flattenedAlpha(*opacity, x, y) - fullAlpha));
        }
    }
    EXPECT_GT(covered, kSize * kSize / 2);
    EXPECT_LE(worst, 1e-4);
}

/**
 * The deep AOV of request's scene and its flat colour, from one render as USDRender's deep output
 * asks for them: no flat pixel read, and with opacityOnly only the opacity set. The caller
 * releases request's owner. False after a gtest failure.
 **/
bool
renderDeepAndColour(HydraRender::Request request,
                    bool opacityOnly,
                    HydraRender::Result* result)
{
    request.aovs.clear();
    request.planes = 1u << HydraRender::ePlaneColor;
    HydraRender::Aov deepAov;
    deepAov.name = PXR_NS::TfToken("deep");
    deepAov.settings[kHydraDeepAovSettingFlatUnread] = PXR_NS::VtValue(true);
    if (opacityOnly) {
        deepAov.settings[kHydraDeepAovSettingContent] = PXR_NS::VtValue(std::string(kHydraDeepAovContentOpacity));
    }
    request.aovs.push_back(deepAov);
    std::string error;
    TestWatchdog::setPhase(opacityOnly ? "render opacity only" : "render full");
    const bool rendered = HydraRender::render(request, result, &error);
    TestWatchdog::setPhase("test body");
    EXPECT_TRUE(rendered) << error;
    if (!rendered) {
        return false;
    }
    EXPECT_TRUE(result->deep.valid()) << (result->deepFailure.empty() ? result->deep.invalidReason() : result->deepFailure);
    EXPECT_EQ((std::size_t)kSize * kSize * 4, result->rgba.size());

    return result->deep.valid() && (result->rgba.size() == (std::size_t)kSize * kSize * 4);
}

// Pixel (x, y) of deep, its samples composited front to back, in the order of names; a channel
// deep lacks is 0.
std::vector<double>
flattenedChannels(const HydraDeepBuffer& deep,
                  int x,
                  int y,
                  const std::vector<std::string>& names)
{
    std::vector<double> flat(names.size(), 0.);
    const int alpha = deep.channelIndex("A");
    if (alpha < 0) {
        return flat;
    }
    const std::uint32_t count = deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
    const float* alphas = deep.channel(alpha, (std::uint32_t)x, (std::uint32_t)y);
    double remaining = 1.;
    for (std::uint32_t s = 0; s < count; ++s) {
        for (std::size_t c = 0; c < names.size(); ++c) {
            const int index = deep.channelIndex(names[c]);
            if (index >= 0) {
                flat[c] += remaining * deep.channel(index, (std::uint32_t)x, (std::uint32_t)y)[s];
            }
        }
        remaining *= 1. - alphas[s];
    }

    return flat;
}

std::string
describePixel(const HydraRender::Result& result,
              int x,
              int y)
{
    std::ostringstream text;
    text << "flat rgba";
    for (std::size_t i = pixel(y, x) * 4; i < std::min(pixel(y, x) * 4 + 4, result.rgba.size()); ++i) {
        text << " " << result.rgba[i];
    }
    text << ", deep samples (";
    for (std::size_t c = 0; c < result.deep.channelNames.size(); ++c) {
        text << (c ? " " : "") << result.deep.channelNames[c];
    }
    text << "):";
    const std::uint32_t count = result.deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
    for (std::uint32_t s = 0; s < count; ++s) {
        text << " [";
        for (std::size_t c = 0; c < result.deep.channelNames.size(); ++c) {
            text << (c ? " " : "") << result.deep.channel((int)c, (std::uint32_t)x, (std::uint32_t)y)[s];
        }
        text << "]";
    }

    return text.str();
}

struct WorstDifference {
    double value = 0.;
    int x = 0;
    int y = 0;

    void add(double difference,
             int atX,
             int atY)
    {
        if (difference > value) {
            value = difference;
            x = atX;
            y = atY;
        }
    }

    std::string describe(const char* nameA,
                         const HydraRender::Result& a,
                         const char* nameB,
                         const HydraRender::Result& b) const
    {
        std::ostringstream text;
        text << "worst at pixel " << x << "," << y << "; " << nameA << ": " << describePixel(a, x, y) << "; " << nameB << ": " << describePixel(b, x, y);

        return text.str();
    }
};

// How far a render's deep frame may flatten from the flat colour of that same render. Both come from the same camera
// samples, so noise between renders does not count: only the half-float rounding of the flat colour and the merging of
// volume segments do, under 5e-4 in the renders measured. A camera sample missing from either moves a pixel far more.
const double kOwnFlatBound = 0.01;

WorstDifference
worstAgainstOwnFlat(const HydraRender::Result& result,
                    const std::vector<std::string>& names)
{
    const std::vector<std::string> rgba = { "R", "G", "B", "A" };
    WorstDifference worst;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::vector<double> flat = flattenedChannels(result.deep, x, y, names);
            for (std::size_t c = 0; c < names.size(); ++c) {
                if (result.deep.channelIndex(names[c]) < 0) {
                    continue;
                }
                const std::size_t channel = std::find(rgba.begin(), rgba.end(), names[c]) - rgba.begin();
                worst.add(std::abs(flat[c] - result.rgba[pixel(y, x) * 4 + channel]), x, y);
            }
        }
    }

    return worst;
}

void
expectDeepMatchesOwnFlat(const char* name,
                         const HydraRender::Result& result,
                         const std::vector<std::string>& names)
{
    const WorstDifference worst = worstAgainstOwnFlat(result, names);
    EXPECT_LE(worst.value, kOwnFlatBound) << name << ": the flattened deep frame against the flat colour of the same render, worst at pixel "
                                          << worst.x << "," << worst.y << "; " << describePixel(result, worst.x, worst.y);
}

// Pixels of deepScene(true, ...) that every camera sample of a pixel sees alike, the pixel filter's reach included.
struct CardRegion {
    const char* name;
    // Columns [x1, x2) of rows [6, 26).
    int x1;
    int x2;
    bool veil;
    bool back;
};

const int kRegionRow1 = 6;
const int kRegionRow2 = 26;
const CardRegion kCardRegions[] = {
    { "the Back card alone", 4, 6, false, true },
    { "the Veil over the Back card", 10, 16, true, true },
    { "the Veil alone", 21, 29, true, false },
};

std::vector<double>
regionMean(const HydraRender::Result& result,
           const CardRegion& region)
{
    std::vector<double> mean(4, 0.);
    for (int y = kRegionRow1; y < kRegionRow2; ++y) {
        for (int x = region.x1; x < region.x2; ++x) {
            for (std::size_t c = 0; c < 4; ++c) {
                mean[c] += result.rgba[pixel(y, x) * 4 + c];
            }
        }
    }
    for (double& value : mean) {
        value /= (double)(kRegionRow2 - kRegionRow1) * (region.x2 - region.x1);
    }

    return mean;
}

// Opacity Only draws no light, even in the flat colour rendered beside it, and the delegate it
// rendered with gives a Full render after it the light, colour and alpha of the ones before it.
TEST_F(USDRenderMoonRayDeepTest, OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // deepScene's Sun is radiance 3 over a disc of half a degree, which leaves the Veil near black:
    // here it gives an irradiance near 3, so a render without light differs from a lit one.
    std::string scene = deepScene(true, 0.);
    const std::string dimSun = "float inputs:intensity = 3\n";
    const std::size_t sun = scene.find(dimSun);
    ASSERT_NE(std::string::npos, sun);
    scene.replace(sun, dimSun.size(), "float inputs:intensity = 48000\n        float inputs:angle = 0.5\n");
    const std::string path = writeDeepScene(tmp, "veil-back-lit.usda", scene);
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    HydraRender::Result before;
    HydraRender::Result repeat;
    HydraRender::Result third;
    HydraRender::Result opacity;
    HydraRender::Result after;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    bool rendered = renderDeepAndColour(request, false, &before);
    HydraRender::release(&owner);
    rendered = rendered && renderDeepAndColour(request, false, &repeat);
    HydraRender::release(&owner);
    rendered = rendered && renderDeepAndColour(request, false, &third) && renderDeepAndColour(request, true, &opacity);
    const std::uint64_t buildsBeforeAfter = HydraRender::getEngineBuildCount();
    rendered = rendered && renderDeepAndColour(request, false, &after);
    const std::uint64_t buildsAfter = HydraRender::getEngineBuildCount();
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered);
    EXPECT_EQ(builds + 4, buildsBeforeAfter) << "an engine for each of the first four renders";
    EXPECT_EQ(buildsBeforeAfter + 1, buildsAfter) << "the Full render after Opacity Only has an engine of its own";

    EXPECT_LT(opacity.deep.channelIndex("R"), 0);
    // Column 12 of the middle row sees the lit Veil.
    const std::size_t veil = pixel(kSize / 2, 12) * 4;
    EXPECT_GT(before.rgba[veil], 0.02f) << "the Veil's red, lit";
    EXPECT_GT(after.rgba[veil], 0.02f) << "the Veil's red, lit after Opacity Only";
    for (int c = 0; c < 3; ++c) {
        EXPECT_LE(std::abs(opacity.rgba[veil + c]), 1e-4f) << "channel " << c << " of the Veil under Opacity Only";
    }

    const std::vector<std::string> rgba = { "R", "G", "B", "A" };
    const std::vector<std::string> fullChannels = before.deep.channelNames;
    EXPECT_EQ((std::set<std::string> { "R", "G", "B", "A", "Z", "ZBack" }), std::set<std::string>(fullChannels.begin(), fullChannels.end()));
    EXPECT_EQ(fullChannels, after.deep.channelNames) << "the deep channels of the Full render after Opacity Only";
    expectDeepMatchesOwnFlat("before", before, rgba);
    expectDeepMatchesOwnFlat("repeat", repeat, rgba);
    expectDeepMatchesOwnFlat("third", third, rgba);
    expectDeepMatchesOwnFlat("opacity only", opacity, rgba);
    expectDeepMatchesOwnFlat("after", after, rgba);

    // The lit colour of identical renders differs by up to 0.025 at a few of the 1024 pixels, which are not the same
    // ones each time, so renders are compared by the means of regions. The smallest region has 40 pixels: its mean
    // moves by this bound only if a fifth of them move by that much and the same way. Without the light it falls to
    // 0, and each region is asked to be lit by ten times the bound, so that losing over a tenth of the light fails too.
    const double kRegionBound = 0.005;
    const struct {
        const char* name;
        const HydraRender::Result* result;
    } others[] = { { "repeat", &repeat }, { "third", &third }, { "after Opacity Only", &after } };
    for (const CardRegion& region : kCardRegions) {
        const std::vector<double> expected = regionMean(before, region);
        EXPECT_GE(std::max(std::max(expected[0], expected[1]), expected[2]), 10. * kRegionBound) << region.name << " is not lit";
        for (const auto& other : others) {
            const std::vector<double> mean = regionMean(*other.result, region);
            for (std::size_t c = 0; c < rgba.size(); ++c) {
                EXPECT_NEAR(expected[c], mean[c], kRegionBound) << "the mean " << rgba[c] << " of " << region.name << ", " << other.name;
            }
        }
    }
}

// A card that faces the camera has one depth, though the camera rays to it differ in length, so a pixel it covers holds
// one deep sample of it, at that depth. Depth taken as the distance along one of the pixel's rays, scaled by another's
// direction, is off by up to 0.04 here; the bound leaves room only for float rounding, about 1e-6 of the depth.
TEST_F(USDRenderMoonRayDeepTest, ACardFacingTheCameraIsOneSampleAtItsDepth)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back.usda", deepScene(true, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    HydraRender::Result result;
    const bool rendered = renderDeepAndColour(request, false, &result);
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered);

    const int zIndex = result.deep.channelIndex("Z");
    const int zBackIndex = result.deep.channelIndex("ZBack");
    ASSERT_GE(zIndex, 0);
    ASSERT_GE(zBackIndex, 0);
    const double kDepthBound = 1e-3;
    for (const CardRegion& region : kCardRegions) {
        std::vector<double> cards;
        if (region.veil) {
            cards.push_back(kVeilDistance);
        }
        if (region.back) {
            cards.push_back(kBackDistance);
        }
        int wrongCount = 0;
        WorstDifference worst;
        for (int y = kRegionRow1; y < kRegionRow2; ++y) {
            for (int x = region.x1; x < region.x2; ++x) {
                const std::uint32_t count = result.deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
                if (count != cards.size()) {
                    EXPECT_EQ(cards.size(), (std::size_t)count) << region.name << ", pixel " << x << "," << y << "; " << describePixel(result, x, y);
                    ++wrongCount;
                    if (wrongCount == 4) {
                        FAIL() << "too many pixels with other than a sample for each card";
                    }
                    continue;
                }
                const float* z = result.deep.channel(zIndex, (std::uint32_t)x, (std::uint32_t)y);
                const float* zback = result.deep.channel(zBackIndex, (std::uint32_t)x, (std::uint32_t)y);
                for (std::uint32_t i = 0; i < count; ++i) {
                    worst.add(std::max(std::abs(z[i] - cards[i]), std::abs(zback[i] - cards[i])), x, y);
                }
            }
        }
        EXPECT_LE(worst.value, kDepthBound) << region.name << ", worst at pixel " << worst.x << "," << worst.y << "; " << describePixel(result, worst.x, worst.y);
    }
}

// Opacity Only gives fog with a card inside it the coverage Full gives: tracing camera rays alone
// keeps the volume's transmittance.
TEST_F(USDRenderMoonRayDeepTest, OpacityOnlyGivesFogTheCoverageOfFull)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back-fog.usda", deepScene(true, -5.));
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    HydraRender::Result full;
    HydraRender::Result opacity;
    const bool rendered = renderDeepAndColour(request, false, &full) && renderDeepAndColour(request, true, &opacity);
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered);

    // In front of the opaque Back card a sample missing from the Veil leaves the alpha at 1 and shows in the colour only.
    expectDeepMatchesOwnFlat("full", full, { "R", "G", "B", "A" });
    expectDeepMatchesOwnFlat("opacity only", opacity, { "A" });
    const std::vector<std::string> alpha = { "A" };
    WorstDifference worst;
    double least = 1.;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const double fullAlpha = flattenedChannels(full.deep, x, y, alpha)[0];
            least = std::min(least, fullAlpha);
            worst.add(std::abs(flattenedChannels(opacity.deep, x, y, alpha)[0] - fullAlpha), x, y);
        }
    }
    EXPECT_GT(least, 0.) << "a pixel the fog does not cover";
    EXPECT_LE(worst.value, 0.01) << worst.describe("full", full, "opacity only", opacity);
}

// A low Volume Compression Res merges a VDB fog's volume samples into fewer than a high one keeps,
// and the fog's coverage stays what it was. The fog is a VDB because a homogeneous one has equal
// sigmaT in every segment and merges completely at any resolution.
TEST_F(USDRenderMoonRayDeepTest, VolumeCompressionResMergesFogSamples)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back-vdb-fog.usda", deepVdbFogScene());
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));

    HydraRender::Result low;
    HydraRender::Result high;
    std::string key;
    for (const RenderSettingsKnobs::CuratedSetting& c : MoonRaySettings::curated().settings) {
        if (c.name == "volumeCompressionRes") {
            key = c.key;
        }
    }
    ASSERT_FALSE(key.empty());
    std::map<std::string, PXR_NS::VtValue> settings = pixelSamples(2);
    settings[key] = PXR_NS::VtValue(1);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    bool rendered = renderDeepAndColour(request, false, &low);
    HydraRender::release(&owner);
    settings[key] = PXR_NS::VtValue(100);
    HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    rendered = rendered && renderDeepAndColour(request, false, &high);
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered);

    std::uint64_t lowSamples = 0;
    std::uint64_t highSamples = 0;
    WorstDifference worst;
    WorstDifference worstFlat;
    int partial = 0;
    const std::vector<std::string> alpha = { "A" };
    expectDeepMatchesOwnFlat("low", low, alpha);
    expectDeepMatchesOwnFlat("high", high, alpha);
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            lowSamples += low.deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
            highSamples += high.deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
            const double flatLow = flattenedChannels(low.deep, x, y, alpha)[0];
            worst.add(std::abs(flatLow - flattenedChannels(high.deep, x, y, alpha)[0]), x, y);
            worstFlat.add(std::abs(low.rgba[pixel(y, x) * 4 + 3] - high.rgba[pixel(y, x) * 4 + 3]), x, y);
            if (flatLow > 0.05 && flatLow < 0.99) {
                ++partial;
            }
        }
    }
    EXPECT_LT(lowSamples, highSamples);
    EXPECT_LE(worst.value, 0.01) << worst.describe("low", low, "high", high);
    EXPECT_LE(worstFlat.value, 0.01) << "the flat render's alpha; " << worstFlat.describe("low", low, "high", high);
    EXPECT_GT(partial, 20) << "pixels where the fog, not an opaque card, decides the alpha";
}

// An opaque card behind the Veil, held out by MoonRay's deep render, keeps what the Veil lets
// through: the card times one minus the flat render's alpha.
TEST_F(USDRenderMoonRayDeepTest, ACardBehindAHalfPresenceCardIsHeldOutAsTheFlatRenderSays)
{
    if (!moonRayOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil.usda", deepScene(false, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr node = createGraph(path.c_str());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setOutput(node, false));
    RenderedPlane flat;
    ASSERT_TRUE(renderRgba(node, &flat));

    // The flat render's engine went with the caches; the deep one is the test's only one now.
    ASSERT_TRUE(setOutput(node, true));
    const double card[3] = { 0.2, 0.6, 0.9 };
    NodePtr cardNode = createDeepCard(card[0], card[1], card[2], 10.);
    ASSERT_TRUE(bool(cardNode));
    NodePtr held = createHoldout(cardNode, node);
    ASSERT_TRUE(bool(held));
    RenderedPlane result;
    ASSERT_TRUE(renderRgba(held, &result));

    int veiled = 0;
    int clear = 0;
    double worst = 0.;
    for (std::size_t p = 0; p < (std::size_t)kSize * kSize; ++p) {
        const double alpha = flat.pixels[p * 4 + 3];
        const double expected[4] = { card[0] * (1. - alpha), card[1] * (1. - alpha), card[2] * (1. - alpha), 1. - alpha };
        for (int c = 0; c < 4; ++c) {
            worst = std::max(worst, std::abs(expected[c] - (double)result.pixels[p * 4 + c]));
        }
        veiled += (std::abs(alpha - kVeilPresence) < 0.01) ? 1 : 0;
        clear += (alpha < 1e-3) ? 1 : 0;
    }
    EXPECT_GT(veiled, kSize * kSize / 2) << "the Veil does not show at presence " << kVeilPresence;
    EXPECT_GT(clear, kSize * 4) << "the Veil covers the whole frame";
    EXPECT_LE(worst, 2e-3);
}

// Aborting a render with the deep AOV bound returns within the abort bound. The deep frame is sent once
// the final pass is done, so the abort lands while it is awaited, not mid-band; the wait and the
// host's compaction both poll the cancel.
TEST_F(USDRenderMoonRayDeepTest, AnAbortedDeepRenderReturnsWithinASecond)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4096));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-back.usda", deepScene(true, 0.));
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    HydraRender::Aov deep;
    deep.name = PXR_NS::TfToken("deep");
    request.aovs.push_back(deep);

    typedef std::chrono::steady_clock Clock;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    const Clock::time_point start = Clock::now();
    Clock::time_point abortedAt;
    bool abortSeen = false;
    request.aborted = [&]() {
        if (!abortSeen && (Clock::now() - start > std::chrono::milliseconds(500))) {
            abortSeen = true;
            abortedAt = Clock::now();
        }

        return abortSeen;
    };
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render until abort");
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    const Clock::time_point returnedAt = Clock::now();
    TestWatchdog::setPhase("test body");
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    const double seconds = std::chrono::duration<double>(returnedAt - abortedAt).count();
    const HydraRender::StartupTiming startup = HydraRender::getStartupTiming();
    std::printf("[ ABORT    ] MoonRay deep: render() returned %.3f s after the abort, %llu engines made; reaper wait %.3f s (cancel requested %d), newEngine %.3f s (cancel requested %d), first pass %.3f s (cancel requested %d)\n",
                seconds,
                (unsigned long long)(HydraRender::getEngineBuildCount() - builds),
                startup.reaperSeconds, startup.cancelRequestedByReaperEnd, startup.engineSeconds, startup.cancelRequestedByEngineEnd,
                startup.firstPassSeconds, startup.cancelRequestedByFirstPassEnd);
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_LT(seconds, kMoonRayAbortBoundSeconds);
    HydraRender::release(&owner);
}

// A fog box behind the Veil is a run of segments, each ZBack behind its Z, within the box. Held
// out by an opaque deep card inside the fog, it flattens to the flat render of the same scene
// with the box cut at the card.
TEST_F(USDRenderMoonRayDeepTest, FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const double fogBack = -5.;
    const double cardDepth = 11.;
    const std::string whole = writeDeepScene(tmp, "veil-fog.usda", deepScene(false, fogBack));
    const std::string cut = writeDeepScene(tmp, "veil-fog-cut.usda", deepScene(false, 8. - cardDepth));
    ASSERT_FALSE(whole.empty() || cut.empty());
    NodePtr reader;
    NodePtr node = createDeepGraph(whole, &reader);
    ASSERT_TRUE(bool(node));

    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(node, &image));
    // The box's faces are planes of constant depth, so every camera ray enters it at depth 9 and
    // leaves at 13 whatever its slant. The corner pixels, whose 3 px filter spans the widest range
    // of ray directions, hold their segments to those depths as tightly as the centre does.
    const double halfTangent = 20.955 / (2. * 35.);
    const double fogEnd = 8. - fogBack;
    const double kRelativeDepth = 1e-4;
    int withSegments = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            std::vector<std::string> names;
            std::vector<DeepSample> samples;
            ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, x, y, &names, &samples));
            bool segment = false;
            double nearest = std::numeric_limits<double>::infinity();
            double farthest = -std::numeric_limits<double>::infinity();
            for (const DeepSample& sample : samples) {
                if (sample.zback > sample.z + 1e-3f) {
                    segment = true;
                    nearest = std::min(nearest, (double)sample.z);
                    farthest = std::max(farthest, (double)sample.zback);
                }
            }
            if (segment) {
                EXPECT_NEAR(kFogFront, nearest, kFogFront * kRelativeDepth) << "the fog's front at pixel " << x << "," << y;
                EXPECT_NEAR(fogEnd, farthest, fogEnd * kRelativeDepth) << "the fog's back at pixel " << x << "," << y;
            }
            withSegments += segment ? 1 : 0;
        }
    }
    EXPECT_EQ(kSize * kSize, withSegments) << "pixels the fog fills without a segment";

    const double card[3] = { 0.1, 0.1, 0.1 };
    NodePtr cardNode = createDeepCard(card[0], card[1], card[2], cardDepth);
    ASSERT_TRUE(bool(cardNode));
    NodePtr held = createHoldout(node, cardNode);
    ASSERT_TRUE(bool(held));
    RenderedPlane result;
    ASSERT_TRUE(renderRgba(held, &result));

    // The same node again, so one engine serves the whole test.
    KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != nullptr);
    file->setValue(cut);
    ASSERT_TRUE(setOutput(node, false));
    RenderedPlane flat;
    ASSERT_TRUE(renderRgba(node, &flat));

    double worst = 0.;
    std::size_t worstAt = 0;
    double sum = 0.;
    for (std::size_t i = 0; i < flat.pixels.size(); ++i) {
        const double d = std::abs((double)flat.pixels[i] - (double)result.pixels[i]);
        if (d > worst) {
            worst = d;
            worstAt = i;
        }
        sum += d;
    }
    const int worstX = (int)((worstAt / 4) % kSize);
    const int worstY = (int)((worstAt / 4) / kSize);
    // The worst pixel's deep samples, to tell a bin split from a coverage or depth error.
    std::ostringstream worstReport;
    worstReport << "worst at pixel " << worstX << "," << worstY << " channel " << "RGBA"[worstAt % 4]
                << ": flat " << flat.pixels[worstAt] << ", held out " << result.pixels[worstAt]
                << "; flat rgba";
    for (int c = 0; c < 4; ++c) {
        worstReport << " " << flat.pixels[worstAt - worstAt % 4 + c];
    }
    worstReport << ", held out rgba";
    for (int c = 0; c < 4; ++c) {
        worstReport << " " << result.pixels[worstAt - worstAt % 4 + c];
    }
    {
        std::vector<std::string> names;
        std::vector<DeepSample> samples;
        if (DeepFlatten::getSamplesAtPixel(*image, worstX, worstY, &names, &samples)) {
            worstReport << "; deep samples (z zback";
            for (const std::string& name : names) {
                worstReport << " " << name;
            }
            worstReport << "):";
            for (const DeepSample& sample : samples) {
                worstReport << " [" << sample.z << " " << sample.zback;
                for (float value : sample.channels) {
                    worstReport << " " << value;
                }
                worstReport << "]";
            }
        }
    }
    // Column 4 of the middle row, left of the Veil, sees the cut fog alone, crossing its depth at a
    // slant: the 20.955 mm aperture over the 35 mm lens spans the square frame.
    const int column = 4;
    const double tx = (((double)column + 0.5) / kSize * 2. - 1.) * halfTangent;
    const double ty = (((double)(kSize / 2) + 0.5) / kSize * 2. - 1.) * halfTangent;
    const double fogAlpha = 1. - std::exp(-kFogExtinction * (cardDepth - kFogFront) * std::sqrt(1. + tx * tx + ty * ty));
    EXPECT_NEAR(fogAlpha, flat.pixels[pixel(kSize / 2, column) * 4 + 3], 0.02) << "the cut fog's alpha left of the Veil";
    EXPECT_LE(worst, 2e-2) << worstReport.str();
    EXPECT_LE(sum / (double)flat.pixels.size(), 5e-3) << worstReport.str();
}

// The fog box behind the Veil, its deep frame composited front to back, gives the colour and alpha
// of the same render.
TEST_F(USDRenderMoonRayDeepTest, FogBehindAPresenceCardFlattensToTheColourOfTheSameRender)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeDeepScene(tmp, "veil-fog.usda", deepScene(false, -5.));
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(path.c_str(), &reader);
    ASSERT_TRUE(node && reader);
    // Deep and colour from one render: two MoonRay renders of the fog differ by more than the bound.
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(moonRayRequest(reader, &owner, &request));
    request.planes = 1u << HydraRender::ePlaneColor;
    HydraRender::Aov deepAov;
    deepAov.name = PXR_NS::TfToken("deep");
    request.aovs.push_back(deepAov);
    HydraRender::Result result;
    std::string error;
    TestWatchdog::setPhase("render");
    const bool rendered = HydraRender::render(request, &result, &error);
    TestWatchdog::setPhase("test body");
    HydraRender::release(&owner);
    ASSERT_TRUE(rendered) << error;
    const HydraDeepBuffer& deep = result.deep;
    ASSERT_TRUE(deep.valid()) << (result.deepFailure.empty() ? deep.invalidReason() : result.deepFailure);
    ASSERT_EQ((std::uint32_t)kSize, deep.width);
    ASSERT_EQ((std::uint32_t)kSize, deep.height);
    ASSERT_EQ((std::size_t)kSize * kSize * 4, result.rgba.size());
    const int rgba[4] = { deep.channelIndex("R"), deep.channelIndex("G"), deep.channelIndex("B"), deep.channelIndex("A") };
    ASSERT_TRUE((rgba[0] >= 0) && (rgba[1] >= 0) && (rgba[2] >= 0) && (rgba[3] >= 0));
    const int zIndex = deep.channelIndex("Z");
    ASSERT_GE(zIndex, 0);

    // The colour crosses Arras at the beauty output's half precision and the deep samples at float,
    // so when every colour value is a half the flattened deep is rounded to half as well, and the
    // bound measures the deep frame rather than the rounding of the fog's colour.
    bool colourIsHalf = true;
    for (float v : result.rgba) {
        colourIsHalf = colourIsHalf && (float(PXR_NS::GfHalf(v)) == v);
    }
    double squares = 0.;
    double worst = 0.;
    int worstX = 0;
    int worstY = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::uint32_t count = deep.sampleCount((std::uint32_t)x, (std::uint32_t)y);
            const float* z = deep.channel(zIndex, (std::uint32_t)x, (std::uint32_t)y);
            for (std::uint32_t s = 1; s < count; ++s) {
                ASSERT_GE(z[s], z[s - 1]) << "pixel " << x << "," << y << " is not front to back";
            }
            double flat[4] = { 0., 0., 0., 0. };
            for (std::uint32_t s = 0; s < count; ++s) {
                const double remaining = 1. - flat[3];
                for (int c = 0; c < 4; ++c) {
                    flat[c] += remaining * deep.channel(rgba[c], (std::uint32_t)x, (std::uint32_t)y)[s];
                }
            }
            const float* colour = &result.rgba[pixel(y, x) * 4];
            for (int c = 0; c < 4; ++c) {
                const double value = colourIsHalf ? double(float(PXR_NS::GfHalf(float(flat[c])))) : flat[c];
                const double d = value - colour[c];
                squares += d * d;
                if (std::abs(d) > worst) {
                    worst = std::abs(d);
                    worstX = x;
                    worstY = y;
                }
            }
        }
    }
    const double rmse = std::sqrt(squares / (4. * kSize * kSize));
    EXPECT_LE(rmse, 6e-4) << "colour at " << (colourIsHalf ? "half" : "float") << " precision; worst " << worst
                          << " at pixel " << worstX << "," << worstY << "; " << describePixel(result, worstX, worstY);
}

// A half-presence card inside the fog box lies inside one of MoonRay's volume segments. Held out
// by an opaque deep card behind it, still inside the box, the render flattens to its own deep
// samples cut at the holder: the samples in front kept, those behind dropped, and the segment
// across the holder split by optical depth.
TEST_F(USDRenderMoonRayDeepTest, ACardInsideFogHeldOutBehindItMatchesItsOwnDeepSamplesCutAtTheHolder)
{
    if (!moonRayOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(4));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const double backPresence = 0.5;
    const double holderDepth = 13.;
    const double fogBack = -9.;
    const std::string whole = writeDeepScene(tmp, "back-in-fog.usda", deepScene(true, fogBack, backPresence));
    const std::string cut = writeDeepScene(tmp, "back-in-fog-cut.usda", deepScene(true, 8. - holderDepth, backPresence));
    ASSERT_FALSE(whole.empty() || cut.empty());
    NodePtr reader;
    NodePtr node = createDeepGraph(whole, &reader);
    ASSERT_TRUE(node && reader);
    // A USDRead's hash is a placeholder until an evaluation walks the file it names, which the
    // settings worker does off the main thread at a time of its own. A walk during the deep render
    // below refuses its store, and one after it moves the hash off the key it was stored under:
    // either way the held render would render the scene again. Walking here and letting the
    // workers finish leaves the hash final before the deep render takes it.
    {
        ScenePayload scene;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &scene, &error)) << error;
    }
    ASSERT_TRUE(SceneWorker::waitAllIdle(30000)) << "the scene workers were still busy after 30 s";
    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(node, &image));
    NodePtr holder = createDeepCard(0.1, 0.1, 0.1, holderDepth);
    ASSERT_TRUE(bool(holder));
    NodePtr held = createHoldout(node, holder);
    ASSERT_TRUE(bool(held));
    // Two MoonRay renders of the fog differ by more than the comparison below allows, so the held
    // render must read `image` from the cache: it is rendered over the whole frame first, and the
    // held render, which needs no more of it, keeps the cache.
    node->takeExecutionCount(Node::eExecutionDeviceCpu);
    node->takeExecutionCount(Node::eExecutionDeviceGpu);
    RenderedPlane result;
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(held, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error, false);
        TestWatchdog::setPhase("test body");
        ASSERT_TRUE(ok) << error;
        ASSERT_EQ(1u, planes.size());
        ASSERT_EQ(4u, planes[0].channels.size());
        ASSERT_EQ((std::size_t)kSize * kSize * 4, planes[0].pixels.size());
        result = planes[0];
    }
    const int executions = node->takeExecutionCount(Node::eExecutionDeviceCpu) + node->takeExecutionCount(Node::eExecutionDeviceGpu);
    DeepImagePtr again;
    ASSERT_TRUE(renderDeepImage(node, &again));
    ASSERT_TRUE(executions == 0 && again.get() == image.get())
        << "the held render did not reuse the deep render; the comparison would be across two MoonRay renders ("
        << executions << " renders of the scene during the held render)";

    const auto describeSamples = [](const DeepImage& deep,
                                    int x,
                                    int y) {
        std::ostringstream text;
        std::vector<std::string> names;
        std::vector<DeepSample> samples;
        if (!DeepFlatten::getSamplesAtPixel(deep, x, y, &names, &samples)) {
            return std::string(" none");
        }
        text << " (z zback";
        for (const std::string& name : names) {
            text << " " << name;
        }
        text << "):";
        for (const DeepSample& sample : samples) {
            text << " [" << sample.z << " " << sample.zback;
            for (float value : sample.channels) {
                text << " " << value;
            }
            text << "]";
        }

        return text.str();
    };

    // Column 4 of the middle row, left of the Veil, sees the fog with the Back card at 12 inside
    // it. The fog is emission (1, 0.5, 0.25) over extinction; only the card's lit colour, its
    // deep surface sample, is not analytic.
    const double halfTangent = 20.955 / (2. * 35.);
    const int column = 4;
    const int row = kSize / 2;
    const double tx = (((double)column + 0.5) / kSize * 2. - 1.) * halfTangent;
    const double ty = (((double)row + 0.5) / kSize * 2. - 1.) * halfTangent;
    const double slant = std::sqrt(1. + tx * tx + ty * ty);
    const double backDepth = 12.;
    const double frontTransmittance = std::exp(-kFogExtinction * (backDepth - kFogFront) * slant);
    const double behindTransmittance = std::exp(-kFogExtinction * (holderDepth - backDepth) * slant);
    const double emission[3] = { 1., 0.5, 0.25 };
    double cardColour[3] = { 0., 0., 0. };
    {
        std::vector<std::string> names;
        std::vector<DeepSample> samples;
        ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, column, row, &names, &samples));
        const char* const channelName[3] = { "R", "G", "B" };
        std::size_t index[3];
        for (int c = 0; c < 3; ++c) {
            index[c] = std::find(names.begin(), names.end(), channelName[c]) - names.begin();
            ASSERT_LT(index[c], names.size()) << "no " << channelName[c] << " in the deep render";
        }
        std::vector<const DeepSample*> surfaces;
        for (const DeepSample& sample : samples) {
            if (sample.zback - sample.z < 1e-3f) {
                surfaces.push_back(&sample);
            }
        }
        ASSERT_EQ(1u, surfaces.size()) << "surfaces at the probe, deep" << describeSamples(*image, column, row);
        for (int c = 0; c < 3; ++c) {
            cardColour[c] = surfaces[0]->channels[index[c]];
        }
        const std::size_t at = pixel(row, column) * 4;
        for (int c = 0; c < 3; ++c) {
            const double front = emission[c] / kFogExtinction * (1. - frontTransmittance);
            const double behind = emission[c] / kFogExtinction * (1. - behindTransmittance);
            const double expected = front + frontTransmittance * (surfaces[0]->channels[index[c]] + (1. - backPresence) * behind);
            EXPECT_NEAR(expected, result.pixels[at + c], 0.02) << "the held out " << channelName[c]
                                                               << " of the fog with the Back card inside it, left of the Veil; deep"
                                                               << describeSamples(*image, column, row);
        }
        EXPECT_NEAR(1. - frontTransmittance * (1. - backPresence) * behindTransmittance, result.pixels[at + 3], 0.02)
            << "the held out alpha of the fog with the Back card inside it, left of the Veil";
    }

    // Each fog segment's optical depth per unit of depth is the fog's extinction times the slant of
    // the pixel's rays, on both sides of the Back card and in the segments that end or start at it.
    // Pixel 15,12 sees the card through the Veil; the probe above sees it alone.
    {
        const int probes[2][2] = { { 15, 12 }, { column, row } };
        for (const auto& probe : probes) {
            const int x = probe[0];
            const int y = probe[1];
            const double px = (((double)x + 0.5) / kSize * 2. - 1.) * halfTangent;
            const double py = (((double)y + 0.5) / kSize * 2. - 1.) * halfTangent;
            const double expected = kFogExtinction * std::sqrt(1. + px * px + py * py);
            std::vector<std::string> names;
            std::vector<DeepSample> samples;
            ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, x, y, &names, &samples));
            const std::size_t alphaIndex = std::find(names.begin(), names.end(), "A") - names.begin();
            ASSERT_LT(alphaIndex, names.size()) << "no A in the deep render";
            // The card's own deep sample gives its depth at this pixel; the fog segments either side
            // of it must reach it, or a bin skipped as too thin or merged away goes unmeasured.
            double cardZ = std::numeric_limits<double>::max();
            for (const DeepSample& sample : samples) {
                if ((sample.zback - sample.z < 1e-3f) && (std::abs(sample.z - backDepth) < std::abs(cardZ - backDepth))) {
                    cardZ = sample.z;
                }
            }
            ASSERT_LT(std::abs(cardZ - backDepth), 0.1) << "no Back card sample at pixel " << x << "," << y << "; deep"
                                                        << describeSamples(*image, x, y);
            const double cardTolerance = 1e-3;
            bool endsAtCard = false;
            bool startsAtCard = false;
            int inFront = 0;
            int behind = 0;
            for (const DeepSample& sample : samples) {
                const double length = (double)sample.zback - sample.z;
                const double alpha = sample.channels[alphaIndex];
                // Depths near 12 round at about 1e-6 in float, 0.1% of a 1e-3 segment, and a float
                // sum of the rays' alphas keeps about 1e-7 of error, 1% of an alpha of 1e-5; thinner
                // or fainter segments measure rounding rather than the fog.
                if ((length < 1e-3) || (alpha < 1e-5) || (alpha >= 1.)) {
                    continue;
                }
                const double extinction = -std::log1p(-alpha) / length;
                EXPECT_NEAR(expected, extinction, 0.02 * expected)
                    << "the extinction of the fog segment " << sample.z << " to " << sample.zback << " at pixel " << x << "," << y
                    << "; deep" << describeSamples(*image, x, y);
                if (0.5 * ((double)sample.z + sample.zback) < backDepth) {
                    ++inFront;
                } else {
                    ++behind;
                }
                endsAtCard = endsAtCard || (std::abs(sample.zback - cardZ) < cardTolerance);
                startsAtCard = startsAtCard || (std::abs(sample.z - cardZ) < cardTolerance);
            }
            EXPECT_TRUE(endsAtCard) << "no measured fog segment ends at the Back card, depth " << cardZ << ", at pixel " << x << "," << y
                                    << "; deep" << describeSamples(*image, x, y);
            EXPECT_TRUE(startsAtCard) << "no measured fog segment starts at the Back card, depth " << cardZ << ", at pixel " << x << "," << y
                                      << "; deep" << describeSamples(*image, x, y);
            EXPECT_GT(inFront, 0) << "no fog segment in front of the Back card at pixel " << x << "," << y << "; deep" << describeSamples(*image, x, y);
            EXPECT_GT(behind, 0) << "no fog segment behind the Back card at pixel " << x << "," << y << "; deep" << describeSamples(*image, x, y);
        }
    }

    // The reference is the holdout's own deep input rather than a render of the scene cut at the
    // holder: MoonRay bins a volume differently when it ends elsewhere, most of all around a
    // part-present card. A point sample at the holder's depth keeps half, as in the holdout.
    const float holderZ = (float)holderDepth;
    const auto cutAtHolder = [holderZ](std::vector<DeepSample> samples,
                                       const std::size_t index[4],
                                       double rgba[4]) {
        std::stable_sort(samples.begin(), samples.end(), [](const DeepSample& a, const DeepSample& b) {
            if (a.z != b.z) {
                return a.z < b.z;
            }

            return (a.zback <= a.z) && (b.zback > b.z);
        });
        bool overlaps = false;
        double transmittance = 1.;
        for (int c = 0; c < 4; ++c) {
            rgba[c] = 0.;
        }
        for (std::size_t s = 0; s < samples.size(); ++s) {
            const DeepSample& sample = samples[s];
            overlaps = overlaps || ((s > 0) && (sample.z < samples[s - 1].zback));
            const double alpha = sample.channels[index[3]];
            double scale = 0.;
            if (sample.zback <= sample.z) {
                scale = (sample.z < holderZ) ? 1. : ((sample.z == holderZ) ? 0.5 : 0.);
            } else if (sample.zback <= holderZ) {
                scale = 1.;
            } else if ((sample.z < holderZ) && (alpha > 0.)) {
                const double fraction = ((double)holderZ - sample.z) / ((double)sample.zback - sample.z);
                scale = (1. - std::pow(1. - alpha, fraction)) / alpha;
            }
            for (int c = 0; c < 4; ++c) {
                rgba[c] += transmittance * scale * sample.channels[index[c]];
            }
            transmittance *= 1. - scale * alpha;
        }

        return !overlaps;
    };

    const char* const rgbaName[4] = { "R", "G", "B", "A" };
    double worst = 0.;
    std::size_t worstAt = 0;
    double worstReference = 0.;
    double sum = 0.;
    int overlapping = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            std::vector<std::string> names;
            std::vector<DeepSample> samples;
            ASSERT_TRUE(DeepFlatten::getSamplesAtPixel(*image, x, y, &names, &samples));
            double expected[4] = { 0., 0., 0., 0. };
            if (!samples.empty()) {
                std::size_t index[4];
                for (int c = 0; c < 4; ++c) {
                    index[c] = std::find(names.begin(), names.end(), rgbaName[c]) - names.begin();
                    ASSERT_LT(index[c], names.size()) << "no " << rgbaName[c] << " in the deep render";
                }
                overlapping += cutAtHolder(samples, index, expected) ? 0 : 1;
            }
            for (int c = 0; c < 4; ++c) {
                const std::size_t i = pixel(y, x) * 4 + c;
                const double d = std::abs(expected[c] - (double)result.pixels[i]);
                sum += d;
                if (d > worst) {
                    worst = d;
                    worstAt = i;
                    worstReference = expected[c];
                }
            }
        }
    }
    const int worstX = (int)((worstAt / 4) % kSize);
    const int worstY = (int)((worstAt / 4) / kSize);
    std::ostringstream worstReport;
    worstReport << "worst at pixel " << worstX << "," << worstY << " channel " << rgbaName[worstAt % 4]
                << ": deep cut at the holder " << worstReference << ", held out " << result.pixels[worstAt]
                << "; deep" << describeSamples(*image, worstX, worstY);
    EXPECT_EQ(0, overlapping) << "pixels whose deep samples overlap, which the reference does not tidy";
    // Both sides read the samples of the one cached deep render, so only the float rounding of the
    // holdout's split and flatten, near 1e-5 at these colours, separates them.
    EXPECT_LE(worst, 2e-3) << worstReport.str();
    EXPECT_LE(sum / (double)result.pixels.size(), 2e-4) << worstReport.str();

    // MoonRay's flat render of the fog with the Back card inside it, ending at fogEnd, at the probe:
    // the fog in front, then through it the card and, through the card's missing presence, the fog
    // behind. The flat renders come last so the held render above still reads the cached deep one.
    const auto checkFlat = [&](double fogEnd,
                               const char* scene) {
        RenderedPlane flat;
        ASSERT_TRUE(renderRgba(node, &flat));
        const double fogBehind = std::exp(-kFogExtinction * (fogEnd - backDepth) * slant);
        const std::size_t at = pixel(row, column) * 4;
        const double front = emission[0] / kFogExtinction * (1. - frontTransmittance);
        const double behind = emission[0] / kFogExtinction * (1. - fogBehind);
        EXPECT_NEAR(front + frontTransmittance * (cardColour[0] + (1. - backPresence) * behind), flat.pixels[at], 0.02)
            << "the flat R of " << scene << " left of the Veil";
        EXPECT_NEAR(1. - frontTransmittance * (1. - backPresence) * fogBehind, flat.pixels[at + 3], 0.02)
            << "the flat alpha of " << scene << " left of the Veil";
    };
    ASSERT_TRUE(setOutput(node, false));
    checkFlat(8. - fogBack, "the whole fog");
    // The same node again, so one engine serves the whole test.
    KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != nullptr);
    file->setValue(cut);
    checkFlat(holderDepth, "the fog cut at the holder");
}

namespace {
// A camera 20 units up +Z looking down -Z, a green ground quad at z = 0, a red card at z = 2 over
// x in [-1.2, 0], and a distant light travelling down -Z and toward +X at 45 degrees with no fill, so
// the card's shadow lands on the ground at x in [0.8, 2] and the unlit ground is black. Both quads are
// double sided so winding cannot hide either. The light's intensity is radiance over its half-degree
// disc, so 48000 gives an irradiance near 3; an intensity of 3 leaves the ground near black.
std::string
cameraInvisibleCardScene(const std::string& cardExtra)
{
    return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n)\n\n"
           "def Xform \"World\"\n{\n"
           "    def Mesh \"Ground\"\n    {\n"
           "        int[] faceVertexCounts = [4]\n"
           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
           "        point3f[] points = [(-10, -10, 0), (10, -10, 0), (10, 10, 0), (-10, 10, 0)]\n"
           "        uniform token subdivisionScheme = \"none\"\n"
           "        uniform bool doubleSided = true\n"
           "        color3f[] primvars:displayColor = [(0.1, 0.7, 0.1)]\n"
           "    }\n"
           "    def Mesh \"Card\"\n    {\n"
           "        int[] faceVertexCounts = [4]\n"
           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
           "        point3f[] points = [(-1.2, -1, 2), (0, -1, 2), (0, 1, 2), (-1.2, 1, 2)]\n"
           "        uniform token subdivisionScheme = \"none\"\n"
           "        uniform bool doubleSided = true\n"
           "        color3f[] primvars:displayColor = [(0.9, 0.1, 0.1)]\n"
        + cardExtra
        + "    }\n"
          "    def DistantLight \"Sun\"\n    {\n        float inputs:intensity = 48000\n"
          "        float inputs:angle = 0.5\n"
          "        float3 xformOp:rotateXYZ = (0, -45, 0)\n        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n    }\n"
          "    def Camera \"Cam\"\n    {\n        float focalLength = 50\n"
          "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
          "        float2 clippingRange = (0.1, 100)\n        double3 xformOp:translate = (0, 0, 20)\n"
          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
}

std::string
visibleInCameraPrimvar(const char* typeAndValue)
{
    return std::string("        ") + typeAndValue + " (\n            interpolation = \"constant\"\n        )\n";
}

// The camera sees the card in columns 11 to 16 and its shadow falls on columns 19 to 24, both in row 16.
const int kCardColumn = 13;
const int kShadowColumn = 21;
const int kLitGroundColumn = 28;
} // anon namespace

class USDRenderMoonRayVisibilityTest
    : public USDRenderMoonRayTest {
protected:
    bool renderCard(const std::string& cardExtra,
                    std::vector<float>* rgba)
    {
        const std::string path = writeDeepScene(_dir, "visibility.usda", cameraInvisibleCardScene(cardExtra));
        if (path.empty()) {
            return false;
        }
        NodePtr render = createGraph(path.c_str());
        if (!render) {
            return false;
        }
        std::vector<RenderedPlane> planes;
        if (!renderAll(render, &planes)) {
            return false;
        }
        *rgba = planes[0].pixels;

        return true;
    }

    static float channel(const std::vector<float>& rgba,
                         int column,
                         int c)
    {
        return rgba[pixel(kRow, column) * 4 + c];
    }

    static float luma(const std::vector<float>& rgba,
                      int column)
    {
        return 0.3f * channel(rgba, column, 0) + 0.6f * channel(rgba, column, 1) + 0.1f * channel(rgba, column, 2);
    }

    void expectCardHiddenWithShadow(const std::string& cardExtra)
    {
        if (!moonRayOrSkip()) {
            return;
        }
        std::vector<float> rgba;
        ASSERT_TRUE(renderCard(cardExtra, &rgba));

        const float ground = luma(rgba, kLitGroundColumn);
        ASSERT_GT(ground, 0.05f) << "the unshadowed ground is not lit";
        EXPECT_GT(channel(rgba, kLitGroundColumn, 1), channel(rgba, kLitGroundColumn, 0));
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(channel(rgba, kLitGroundColumn, c), channel(rgba, kCardColumn, c), 0.15f * ground)
                << "channel " << c << " where the card projects is not the ground's";
        }
        EXPECT_LT(luma(rgba, kShadowColumn), 0.5f * ground) << "the hidden card casts no shadow";
    }

    QTemporaryDir _dir;
};

// With no primvar the card is seen: red where it projects, and its shadow is there, which
// proves the sampled pixels.
TEST_F(USDRenderMoonRayVisibilityTest, ACardWithoutThePrimvarIsSeenAndCastsItsShadow)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderCard(std::string(), &rgba));

    const float ground = luma(rgba, kLitGroundColumn);
    ASSERT_GT(ground, 0.05f) << "the unshadowed ground is not lit";
    EXPECT_GT(channel(rgba, kCardColumn, 0), channel(rgba, kCardColumn, 1));
    EXPECT_GT(std::fabs(channel(rgba, kCardColumn, 1) - channel(rgba, kLitGroundColumn, 1)), 0.15f * ground);
    EXPECT_LT(luma(rgba, kShadowColumn), 0.5f * ground);
}

TEST_F(USDRenderMoonRayVisibilityTest, ACameraInvisibleCardStillCastsItsShadowWithAScalarBool)
{
    expectCardHiddenWithShadow(visibleInCameraPrimvar("bool primvars:moonray:visible_in_camera = 0"));
}

TEST_F(USDRenderMoonRayVisibilityTest, ACameraInvisibleCardStillCastsItsShadowWithAScalarInt)
{
    expectCardHiddenWithShadow(visibleInCameraPrimvar("int primvars:moonray:visible_in_camera = 0"));
}

TEST_F(USDRenderMoonRayVisibilityTest, ACameraInvisibleCardStillCastsItsShadowWithAOneElementBoolArray)
{
    expectCardHiddenWithShadow(visibleInCameraPrimvar("bool[] primvars:moonray:visible_in_camera = [0]"));
}
