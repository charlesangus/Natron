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
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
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
#include <sys/resource.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QDir>
#include <QFileInfo>
#include <QSemaphore>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/usd/usdGeom/points.h>

#include "BaseTest.h"
#include "CancelLatencyTestUtils.h"
#include "CyclesTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepFromImage.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Metadata/MetadataModify.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/CyclesSettings.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/EngineReaper.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureSharedMemory.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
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
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "ProjectionTestUtils.h"
#include "QtWarningCollector.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/Native/NativeGolden.h"
#include "Tests/Scene/LiveViewerRender.h"
#include "UdimTilesTestEffect.h"
#include "ofxNatron.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles.usda";
// A mesh card filling the centre, ten units from the camera, beside two cylinder lights, which
// Cycles 5.2's delegate does not make.
const char* const kUnsupportedFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-unsupported.usda";
const char* const kMdlOnlyFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-mdl-only.usda";
// The cubes of kFixture under a blue dome light without a texture.
const char* const kDomeFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-dome.usda";
const float kCardDistance = 10.f;
const char* const kCamera = "/World/Cam";
const int kSize = 64;
// Pixels on each cube: the near one's front face fills the centre, at z = 1 nine units from the
// camera; the far one's, at z = -0.5, holds (57, 32).
const int kNearX = 32;
const int kNearY = 32;
const int kFarX = 57;
const int kFarY = 32;
const float kNearDistance = 9.f;
const float kFarDistance = 10.5f;

// A card lit by a distant light, bound to a UsdPreviewSurface whose normal is a bump texture
// authored with scale (2, 2, 2, 1) and bias (-1, -1, -1, 0).
const char* const kNormalMapFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-normalmap.usda";
const char* const kNormalMapGoldenCase = "CyclesNormalMapReference";
const float kNormalMapContrast = 0.02f;

// A black card whose only light is its emissiveColor (2, 0.5, 0), in a scene without lights.
const char* const kEmissionFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-emission.usda";
const char* const kEmissionGoldenCase = "CyclesEmissionReference";
// Two cards of opacity 0.3 (left, centred on pixel 16) and 0.7 (right, on 48) under an
// opacityThreshold of 0.5.
const char* const kCutoutFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-cutout.usda";
const char* const kCutoutGoldenCase = "CyclesCutoutReference";
const int kCutoutLeftX = 16;
const int kCutoutRightX = 48;
// Two black spheres, at pixels 16 and 48 on the middle row, the right one with a clearcoat.
const char* const kClearcoatFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-clearcoat.usda";
const char* const kClearcoatGoldenCase = "CyclesClearcoatReference";
const int kClearcoatPlainX = 16;
const int kClearcoatCoatedX = 48;
const int kClearcoatHalfWidth = 8;
const float kClearcoatGain = 0.005f;

const char* const kGoldenGroup = "USDRender";
const char* const kGoldenCase = "CyclesReference";

/**
 * Cycles is not bit-exact across machines even with a fixed seed and sample count: its CPU kernels
 * are built for several instruction sets and the one the host supports is picked at run time, and
 * they are built with fast math, so the same path's arithmetic differs in its last bits, and at
 * 16 samples a bounce that goes the other way moves a pixel by about a sixteenth of what it
 * carries. A pixel differs when a channel is off by more than kChannelTolerance; up to
 * kDifferingFraction of them may, and the mean difference stays under kMeanTolerance. A change
 * in what is rendered (a lost face, a light, a colour transform) is far past these. On one host,
 * a render repeated is identical.
 **/
const float kChannelTolerance = 0.08f;
const double kDifferingFraction = 0.01;
const double kMeanTolerance = 0.005;

// The Cycles delegate comes from the build image (tools/ci/local/build-cycles.sh), not from this
// tree, so a build in an older image has none. The bundled gtest has no GTEST_SKIP, so the test
// returns early on false; NATRON_TEST_REQUIRE_CYCLES=1 turns that skip into a failure.
bool
cyclesOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hdCycles")) {
        return true;
    }
    const char* reason = "OpenUSD has no hdCycles plug-in registered; this build image predates the "
                         "Cycles render delegate (tools/ci/local/build-cycles.sh)";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_CYCLES");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_CYCLES=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

std::uint32_t
bitsOf(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    return bits;
}

std::size_t
pixelIndex(int x,
           int y)
{
    return (std::size_t)y * (std::size_t)kSize + (std::size_t)x;
}

// The threads of this process.
int
threadCount()
{
    DIR* dir = ::opendir("/proc/self/task");
    if (!dir) {
        return -1;
    }
    int count = 0;
    while (const struct dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] != '.') {
            ++count;
        }
    }
    ::closedir(dir);

    return count;
}

// The CPU time every thread of this process has used, in seconds.
double
processCpuSeconds()
{
    struct rusage usage;
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0.;
    }

    return (double)usage.ru_utime.tv_sec + usage.ru_utime.tv_usec * 1e-6 + (double)usage.ru_stime.tv_sec + usage.ru_stime.tv_usec * 1e-6;
}

ImageLayerDesc
normalLayer()
{
    static const char* const channels[] = { "x", "y", "z" };

    return ImageLayerDesc("normal", std::vector<std::string>(channels, channels + 3));
}

std::list<ImageLayerDesc>
allPlanes()
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(ImageLayerDesc("depth", std::vector<std::string>(1, "Z")));
    layers.push_back(ImageLayerDesc("primId", std::vector<std::string>(1, "id")));
    layers.push_back(normalLayer());

    return layers;
}

// A sample count and seed fixed for every Cycles engine the tests make, and the adaptive sampler,
// which stops pixels at a noise level rather than a count, off.
std::map<std::string, PXR_NS::VtValue>
fixedSampling(int samples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["cycles:samples"] = PXR_NS::VtValue(samples);
    settings["cycles:integrator:seed"] = PXR_NS::VtValue(7);
    settings["cycles:integrator:use_adaptive_sampling"] = PXR_NS::VtValue(false);

    return settings;
}
} // anon namespace

class USDRenderCyclesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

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
     * The fixture read by a USDRead into a USDRenderSettings whose prim frames the fixture's
     * camera at kSize x kSize, into a USDRender whose Renderer knob picks Cycles. Returns the
     * USDRender, null after a gtest failure; *reader gets the USDRead.
     **/
    NodePtr createGraph(NodePtr* reader = nullptr,
                        const char* fixture = kFixture)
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
        if (!selectRenderer(renderer, kRenderDelegateCyclesId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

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
    // Emptying them before releases the engine of the render before too, so with liveEngine only
    // the node cache is emptied, and the engine of the render before makes this one.
    static bool renderAll(const NodePtr& node,
                          std::vector<RenderedPlane>* planes,
                          bool keepEngine = false,
                          bool liveEngine = false)
    {
        std::string error;
        if (liveEngine) {
            appPTR->clearNodeCache();
        } else if (keepEngine) {
            appPTR->clearAllCaches();
        }
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), planes, &error, !keepEngine && !liveEngine);
        EXPECT_TRUE(ok) << error;
        EXPECT_FALSE(node->hasPersistentMessage());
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
     * with Cycles. False after a gtest failure.
     **/
    static bool cyclesRequest(const NodePtr& reader,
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
        request->renderer = kRenderDelegateCyclesId;

        return true;
    }

    /**
     * Renders sceneText through its /World/Cam, kSize x kSize, with Cycles' denoiser off and the
     * AOVs named besides the ones every render has. False after a gtest failure.
     **/
    bool renderAovs(const char* sceneText,
                    const std::vector<std::string>& aovs,
                    HydraRender::Result* result)
    {
        QTemporaryDir tmp;
        if (!tmp.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        const std::string path = (tmp.path() + QString::fromUtf8("/aovs.usda")).toStdString();
        {
            std::ofstream file(path.c_str());
            file << sceneText;
            if (!file) {
                ADD_FAILURE() << "cannot write " << path;

                return false;
            }
        }
        std::map<std::string, PXR_NS::VtValue> settings = fixedSampling(16);
        settings["cycles:integrator:use_denoise"] = PXR_NS::VtValue(false);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
        NodePtr reader;
        NodePtr node = createGraph(&reader, path.c_str());
        if (!node) {
            return false;
        }
        static const int owner = 0;
        HydraRender::Request request;
        if (!cyclesRequest(reader, &owner, &request)) {
            return false;
        }
        for (const std::string& name : aovs) {
            HydraRender::Aov aov;
            aov.name = PXR_NS::TfToken(name);
            request.aovs.push_back(aov);
        }
        std::string error;
        const bool ok = HydraRender::render(request, result, &error);
        EXPECT_TRUE(ok) << error;
        HydraRender::release(&owner);

        return ok;
    }
};

// Cycles lights a stage with no light by a grey world of its own, and Natron adds no headlight.
TEST_F(USDRenderCyclesTest, BeautyAndDepth)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const std::vector<float>& rgba = planes[0].pixels;
    const std::vector<float>& depth = planes[1].pixels;

    const std::size_t centre = pixelIndex(kNearX, kNearY);
    EXPECT_GT(rgba[centre * 4] + rgba[centre * 4 + 1] + rgba[centre * 4 + 2], 0.05f);
    EXPECT_NEAR(1.f, rgba[centre * 4 + 3], 1e-3f);
    // The stage's metersPerUnit of 0.01 scales nothing: depth is in scene units, as Storm's.
    EXPECT_NEAR(kNearDistance, depth[centre], 1e-3f);
    EXPECT_NEAR(kFarDistance, depth[pixelIndex(kFarX, kFarY)], 1e-3f);

    const std::size_t corner = pixelIndex(0, 0);
    EXPECT_TRUE(std::isinf(depth[corner]) && (depth[corner] > 0.f)) << depth[corner];
    EXPECT_EQ(0.f, rgba[corner * 4 + 3]);
}

// Until hdCycles publishes an aovNames stat, the checklist offers the AOVs Natron maps for it; a
// published stat replaces them.
TEST_F(USDRenderCyclesTest, AvailableAovs)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::vector<std::string> aovs = DelegateSupport::availableAovs(kRenderDelegateCyclesId);
    const std::vector<std::string>& published = CyclesAovs::support().publishedAovs;
    if (!published.empty()) {
        EXPECT_EQ(published, aovs);
        for (const char* name : { "cycles:diffuse_direct", "cycles:ao", "cycles:mist" }) {
            EXPECT_NE(aovs.end(), std::find(aovs.begin(), aovs.end(), name)) << name;
            EXPECT_EQ(std::string(name), RenderSettingsPrim::delegateAovName(name, kRenderDelegateCyclesId));
        }
        EXPECT_EQ(aovs.end(), std::find(aovs.begin(), aovs.end(), "elementId"));
        EXPECT_EQ(aovs.end(), std::find(aovs.begin(), aovs.end(), "cycles:elementId"));
        EXPECT_EQ(std::string("moonray:normal"), RenderSettingsPrim::delegateAovName("moonray:normal", kRenderDelegateCyclesId));
        EXPECT_EQ(std::string("primvars:st"), RenderSettingsPrim::delegateAovName("primvars:st", kRenderDelegateCyclesId));

        return;
    }
    EXPECT_EQ(std::vector<std::string>({ "color", "depth", "primId", "instanceId", "normal" }), aovs);
    EXPECT_EQ(std::string("normal"), RenderSettingsPrim::delegateAovName("cycles:normal", kRenderDelegateCyclesId));
    EXPECT_EQ(std::string("cycles:ao"), RenderSettingsPrim::delegateAovName("cycles:ao", kRenderDelegateCyclesId));
    EXPECT_EQ(std::string("moonray:normal"), RenderSettingsPrim::delegateAovName("moonray:normal", kRenderDelegateCyclesId));
    EXPECT_EQ(std::string("primvars:st"), RenderSettingsPrim::delegateAovName("primvars:st", kRenderDelegateCyclesId));
}

namespace {
// A card past the frame on every side, its st running from 0 at its left and bottom edges to 1 at
// its right and top ones, lit by two sphere lights in the light groups "key" (left) and "fill"
// (right). With lights in the scene and no dome, the world is black.
const char* const kAovScene = R"(#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "Card"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-3, -3, 0), (3, -3, 0), (3, 3, 0), (-3, 3, 0)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
    }

    def SphereLight "Key"
    {
        float inputs:intensity = 40
        float inputs:radius = 0.5
        string inputs:cycles:lightgroup = "key"
        double3 xformOp:translate = (-4, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def SphereLight "Fill"
    {
        float inputs:intensity = 15
        float inputs:radius = 0.5
        string inputs:cycles:lightgroup = "fill"
        double3 xformOp:translate = (4, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
)";

// Whether hdCycles renders Cycles' own passes, which a build image before them does not.
bool
cyclesPassesOrSkip()
{
    if (!cyclesOrSkip()) {
        return false;
    }
    const std::vector<std::string>& published = CyclesAovs::support().publishedAovs;
    if (std::find(published.begin(), published.end(), "cycles:diffuse_direct") != published.end()) {
        return true;
    }
    const char* reason = "hdCycles publishes no Cycles passes; this build image predates them (tools/ci/local/Dockerfile)";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_CYCLES");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_CYCLES=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

const HydraRender::AovPlane*
aovPlane(const HydraRender::Result& result,
         const std::string& name)
{
    for (const HydraRender::AovPlane& plane : result.aovs) {
        if (plane.name.GetString() == name) {
            EXPECT_EQ((std::size_t)kSize * kSize * plane.channels, plane.pixels.size()) << name;

            return &plane;
        }
    }
    ADD_FAILURE() << "Cycles rendered no " << name;

    return nullptr;
}

// The sum over the planes of the lighting colour * light pairs named, 3 per pixel.
std::vector<float>
litSum(const HydraRender::Result& result,
       const std::vector<std::pair<std::string, std::string>>& colourAndLight)
{
    std::vector<float> sum((std::size_t)kSize * kSize * 3, 0.f);
    for (const std::pair<std::string, std::string>& pair : colourAndLight) {
        const HydraRender::AovPlane* colour = pair.first.empty() ? nullptr : aovPlane(result, pair.first);
        const HydraRender::AovPlane* light = aovPlane(result, pair.second);
        if ((!pair.first.empty() && (!colour || (colour->channels != 3))) || !light || (light->channels != 3)) {
            ADD_FAILURE() << pair.first << " * " << pair.second << " is not two RGB planes";

            return std::vector<float>();
        }
        for (std::size_t i = 0; i < sum.size(); ++i) {
            sum[i] += (colour ? colour->pixels[i] : 1.f) * light->pixels[i];
        }
    }

    return sum;
}

// The pixels of a whose channels differ from b's by more than an absolute and relative 1e-3.
std::size_t
mismatches(const std::vector<float>& a,
           const std::vector<float>& b,
           int aChannels,
           std::string* first)
{
    std::size_t count = 0;
    const std::size_t pixels = (std::size_t)kSize * kSize;
    for (std::size_t p = 0; p < pixels; ++p) {
        for (int c = 0; c < 3; ++c) {
            const float x = a[p * aChannels + c];
            const float y = b[p * 3 + c];
            if (std::fabs(x - y) > 1e-3f + 1e-3f * std::fabs(x)) {
                if (count == 0) {
                    *first = "pixel " + std::to_string(p) + " channel " + std::to_string(c) + ": " + std::to_string(x) + " against " + std::to_string(y);
                }
                ++count;
                break;
            }
        }
    }

    return count;
}
} // anon namespace

TEST_F(USDRenderCyclesTest, CyclesPassesHaveTheirKinds)
{
    AovLayers::Layout layout;
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:diffuse_direct", &layout));
    EXPECT_EQ(AovLayers::eKindColor, layout.kind);
    EXPECT_EQ(std::vector<std::string>({ "R", "G", "B" }), AovLayers::channelNames("cycles:diffuse_direct", layout));
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:uv", &layout));
    EXPECT_EQ(AovLayers::eKindUv, layout.kind);
    EXPECT_EQ(std::vector<std::string>({ "U", "V", "W" }), AovLayers::channelNames("cycles:uv", layout));
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:mist", &layout));
    EXPECT_EQ(AovLayers::eKindScalar, layout.kind);
    EXPECT_EQ(std::vector<std::string>({ "Y" }), AovLayers::channelNames("cycles:mist", layout));
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:position", &layout));
    EXPECT_EQ(AovLayers::eKindVector, layout.kind);
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:lightgroup:key", &layout));
    EXPECT_EQ(AovLayers::eKindColor, layout.kind);
    EXPECT_EQ(3, layout.channels);
    ASSERT_TRUE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:shadow_catcher", &layout));
    EXPECT_EQ(AovLayers::eKindColor, layout.kind);
    EXPECT_EQ(3, layout.channels);
    EXPECT_FALSE(AovLayers::layoutFromName(kRenderDelegateCyclesId, "cycles:not_a_pass", &layout));
    EXPECT_FALSE(AovLayers::layoutFromName("NatronTestAovRenderer", "cycles:diffuse_direct", &layout));
}

// Each pass renders in a buffer of its own channels, and the elementId USD asks for with colour
// is neither rendered nor warned of.
TEST_F(USDRenderCyclesTest, RendersCyclesPasses)
{
    if (!cyclesPassesOrSkip()) {
        return;
    }
    const std::vector<std::string>& published = CyclesAovs::support().publishedAovs;
    for (const char* name : { "cycles:ao", "cycles:mist", "cycles:uv", "cycles:glossy_indirect" }) {
        EXPECT_NE(published.end(), std::find(published.begin(), published.end(), name)) << name;
    }
    EXPECT_EQ(published.end(), std::find(published.begin(), published.end(), "elementId"));
    HydraRender::Result result;
    ASSERT_TRUE(renderAovs(kAovScene, { "cycles:diffuse_direct", "cycles:ao", "cycles:mist", "cycles:uv" }, &result));
    EXPECT_TRUE(result.rejectedAovs.empty());
    EXPECT_EQ(std::string::npos, result.errors.find("elementId")) << result.errors;
    const HydraRender::AovPlane* diffuse = aovPlane(result, "cycles:diffuse_direct");
    const HydraRender::AovPlane* ao = aovPlane(result, "cycles:ao");
    const HydraRender::AovPlane* mist = aovPlane(result, "cycles:mist");
    const HydraRender::AovPlane* uv = aovPlane(result, "cycles:uv");
    ASSERT_TRUE(diffuse && ao && mist && uv);
    EXPECT_EQ(3, diffuse->channels);
    EXPECT_EQ(3, ao->channels);
    EXPECT_EQ(1, mist->channels);
    EXPECT_EQ(3, uv->channels);
    const std::size_t centre = pixelIndex(kNearX, kNearY);
    EXPECT_GT(diffuse->pixels[centre * 3], 0.f);
    EXPECT_GT(ao->pixels[centre * 3], 0.f);
    EXPECT_GT(mist->pixels[centre], 0.f);
    EXPECT_LE(mist->pixels[centre], 1.f);
}

// With the denoiser off, the colour of each kind of surface lighting times its direct and
// indirect light, the emission and the background add up to the beauty.
TEST_F(USDRenderCyclesTest, LightPassesSumToTheBeauty)
{
    if (!cyclesPassesOrSkip()) {
        return;
    }
    const std::vector<std::pair<std::string, std::string>> terms = {
        { "cycles:diffuse_color", "cycles:diffuse_direct" },
        { "cycles:diffuse_color", "cycles:diffuse_indirect" },
        { "cycles:glossy_color", "cycles:glossy_direct" },
        { "cycles:glossy_color", "cycles:glossy_indirect" },
        { "cycles:transmission_color", "cycles:transmission_direct" },
        { "cycles:transmission_color", "cycles:transmission_indirect" },
        { "", "cycles:volume_direct" },
        { "", "cycles:volume_indirect" },
        { "", "cycles:emission" },
        { "", "cycles:background" },
    };
    std::vector<std::string> aovs;
    for (const std::pair<std::string, std::string>& term : terms) {
        for (const std::string& name : { term.first, term.second }) {
            if (!name.empty() && (std::find(aovs.begin(), aovs.end(), name) == aovs.end())) {
                aovs.push_back(name);
            }
        }
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderAovs(kAovScene, aovs, &result));
    const std::vector<float> sum = litSum(result, terms);
    ASSERT_EQ((std::size_t)kSize * kSize * 3, sum.size());
    ASSERT_EQ((std::size_t)kSize * kSize * 4, result.rgba.size());
    const std::size_t centre = pixelIndex(kNearX, kNearY);
    EXPECT_GT(result.rgba[centre * 4], 0.01f);
    std::string first;
    EXPECT_EQ(0u, mismatches(result.rgba, sum, 4, &first)) << first;
}

// Each light's group holds its light alone, and the groups add up to the direct lighting, all
// the lighting a lone card gets.
TEST_F(USDRenderCyclesTest, LightGroupsSumToTheDirectLighting)
{
    if (!cyclesPassesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderAovs(kAovScene,
                           { "cycles:lightgroup:key", "cycles:lightgroup:fill", "cycles:diffuse_color", "cycles:diffuse_direct", "cycles:glossy_color", "cycles:glossy_direct", "cycles:transmission_color", "cycles:transmission_direct" },
                           &result));
    const std::vector<float> groups = litSum(result, { { "", "cycles:lightgroup:key" }, { "", "cycles:lightgroup:fill" } });
    const std::vector<float> direct = litSum(result, { { "cycles:diffuse_color", "cycles:diffuse_direct" }, { "cycles:glossy_color", "cycles:glossy_direct" }, { "cycles:transmission_color", "cycles:transmission_direct" } });
    ASSERT_EQ((std::size_t)kSize * kSize * 3, groups.size());
    ASSERT_EQ(groups.size(), direct.size());
    std::string first;
    EXPECT_EQ(0u, mismatches(groups, direct, 3, &first)) << first;

    // The key light, on the left, lights the card's left edge more than the fill on the right.
    const HydraRender::AovPlane* key = aovPlane(result, "cycles:lightgroup:key");
    const HydraRender::AovPlane* fill = aovPlane(result, "cycles:lightgroup:fill");
    ASSERT_TRUE(key && fill);
    const std::size_t left = pixelIndex(4, kSize / 2);
    const std::size_t right = pixelIndex(kSize - 5, kSize / 2);
    EXPECT_GT(key->pixels[left * 3], key->pixels[right * 3]);
    EXPECT_GT(fill->pixels[right * 3], fill->pixels[left * 3]);
    EXPECT_GT(key->pixels[left * 3], 0.f);
    EXPECT_GT(fill->pixels[right * 3], 0.f);
}

// A primvar AOV renders the card's st as authored: a ramp from 0 to 1 across the card, the same
// distance below 0.5 on one side of the frame's centre as above it on the other.
TEST_F(USDRenderCyclesTest, APrimvarAovMatchesTheAuthoredRamp)
{
    if (!cyclesPassesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderAovs(kAovScene, { "primvars:st" }, &result));
    const HydraRender::AovPlane* st = aovPlane(result, "primvars:st");
    ASSERT_TRUE(st);
    ASSERT_EQ(3, st->channels);
    const float tolerance = 0.01f;
    for (int k = 0; k < kSize / 2; k += 5) {
        for (int other = 0; other < kSize; other += 9) {
            const float uLow = st->pixels[pixelIndex(kSize / 2 - 1 - k, other) * 3];
            const float uHigh = st->pixels[pixelIndex(kSize / 2 + k, other) * 3];
            EXPECT_NEAR(1.f, uLow + uHigh, tolerance) << "columns at " << k << " from the centre, row " << other;
            const float vLow = st->pixels[pixelIndex(other, kSize / 2 - 1 - k) * 3 + 1];
            const float vHigh = st->pixels[pixelIndex(other, kSize / 2 + k) * 3 + 1];
            EXPECT_NEAR(1.f, vLow + vHigh, tolerance) << "rows at " << k << " from the centre, column " << other;
            EXPECT_NEAR(0.f, st->pixels[pixelIndex(other, k) * 3 + 2], tolerance);
        }
    }
    const float u0 = st->pixels[pixelIndex(0, kSize / 2) * 3];
    const float u1 = st->pixels[pixelIndex(kSize - 1, kSize / 2) * 3];
    EXPECT_GT(u0, 0.f);
    EXPECT_LT(u1, 1.f);
    EXPECT_GT(u1 - u0, 0.3f);
    const float v0 = st->pixels[pixelIndex(kSize / 2, 0) * 3 + 1];
    const float v1 = st->pixels[pixelIndex(kSize / 2, kSize - 1) * 3 + 1];
    EXPECT_GT(v1 - v0, 0.3f);
}

TEST_F(USDRenderCyclesTest, PrimIdAndNormal)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const std::vector<float>& primId = planes[2].pixels;
    const std::vector<float>& normal = planes[3].pixels;

    const std::uint32_t nearId = bitsOf(HydraRender::hashToFloat(HydraRender::primPathHash("/World/Near")));
    const std::uint32_t farId = bitsOf(HydraRender::hashToFloat(HydraRender::primPathHash("/World/Far")));
    EXPECT_EQ(nearId, bitsOf(primId[pixelIndex(kNearX, kNearY)]));
    EXPECT_EQ(farId, bitsOf(primId[pixelIndex(kFarX, kFarY)]));
    EXPECT_EQ(0u, bitsOf(primId[pixelIndex(0, 0)]));
    std::set<std::uint32_t> ids;
    for (float value : primId) {
        if (bitsOf(value) != 0) {
            ids.insert(bitsOf(value));
        }
    }
    EXPECT_EQ(2u, ids.size());

    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    ASSERT_TRUE(bool(effect));
    const ImageMetadata metadata = effect->getOutputMetadata(1., ViewIdx(0));
    for (std::uint32_t id : ids) {
        char key[32];
        std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", id);
        const std::optional<std::string> path = metadata.getString(key);
        ASSERT_TRUE(path.has_value()) << key;
        EXPECT_EQ((id == nearId) ? std::string("/World/Near") : std::string("/World/Far"), *path) << key;
    }

    // Both front faces face the camera, which looks down -Z unrotated: +Z in camera space.
    const std::size_t pixels[] = { pixelIndex(kNearX, kNearY), pixelIndex(kFarX, kFarY) };
    for (std::size_t i : pixels) {
        EXPECT_NEAR(0.f, normal[i * 3], 0.05f) << i;
        EXPECT_NEAR(0.f, normal[i * 3 + 1], 0.05f) << i;
        EXPECT_NEAR(1.f, normal[i * 3 + 2], 0.05f) << i;
    }
    const std::size_t corner = pixelIndex(0, 0);
    EXPECT_EQ(0.f, normal[corner * 3]);
    EXPECT_EQ(0.f, normal[corner * 3 + 1]);
    EXPECT_EQ(0.f, normal[corner * 3 + 2]);
}

// Two prims of a type Cycles does not make give one warning line naming the type, the rest still
// renders, and a render of a stage without them clears it.
TEST_F(USDRenderCyclesTest, WarnsOncePerUnsupportedPrimType)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(&reader, kUnsupportedFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), &planes, &error)) << error;
    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    ASSERT_EQ(4u, planes.size());
    ASSERT_EQ(pixels * 4, planes[0].pixels.size());
    ASSERT_EQ(pixels, planes[1].pixels.size());
    ASSERT_EQ(pixels, planes[2].pixels.size());

    const std::size_t centre = pixelIndex(kNearX, kNearY);
    EXPECT_NEAR(1.f, planes[0].pixels[centre * 4 + 3], 1e-3f);
    EXPECT_NEAR(kCardDistance, planes[1].pixels[centre], 1e-3f);
    EXPECT_EQ(bitsOf(HydraRender::hashToFloat(HydraRender::primPathHash("/World/Card"))), bitsOf(planes[2].pixels[centre]));

    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    const std::string text = message.toStdString();
    EXPECT_EQ(std::string::npos, text.find('\n')) << text;
    std::size_t mentions = 0;
    for (std::size_t at = text.find("cylinderLight"); at != std::string::npos; at = text.find("cylinderLight", at + 1)) {
        ++mentions;
    }
    EXPECT_EQ(1u, mentions) << text;
    EXPECT_NE(std::string::npos, text.find("/World/LampA")) << text;
    EXPECT_NE(std::string::npos, text.find("/World/LampB")) << text;
    EXPECT_EQ(std::string::npos, text.find("/World/Card")) << text;

    KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != nullptr);
    file->setValue(std::string(kFixture));
    ASSERT_TRUE(renderAll(node, &planes));
}

// A material authored only for another render context gets Cycles' fallback shader, and the
// node's warning names it.
TEST_F(USDRenderCyclesTest, WarnsOfAMaterialWithNoSurfaceForCycles)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kMdlOnlyFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), &planes, &error)) << error;

    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_NE(std::string::npos, message.toStdString().find("/World/MdlOnly")) << message.toStdString();
}

// A render that would take minutes is aborted: render() returns within a second, and once the
// engine is gone the process keeps no thread per abort. Cycles and TBB threads carry no name that
// tells them from other pools' (they all show the process name), so the whole process is counted:
// the first two runs warm the lazily grown pools up and set the reference, and the test fails if
// the count after the last run is more than 2 above it (a thread leaked per abort adds 3 over the
// three measured runs) or if it rose at every measured run. A single unrelated thread starting
// meanwhile does neither.
TEST_F(USDRenderCyclesTest, AbortStopsTheRenderPromptly)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(1000000));
    NodePtr reader;
    NodePtr node = createGraph(&reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &owner, &request));

    typedef std::chrono::steady_clock Clock;
    const int kRuns = 5;
    const int kWarmUpRuns = 2;
    const int kAllowance = 2;
    int reference = -1;
    int previous = -1;
    bool roseEveryRun = true;
    for (int run = 0; run < kRuns; ++run) {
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
        EXPECT_FALSE(HydraRender::render(request, &result, &error));
        ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
        const double seconds = std::chrono::duration<double>(Clock::now() - abortedAt).count();
        EXPECT_LT(seconds, 1.) << "run " << run << ": " << error;
        EXPECT_NE(std::string::npos, error.find("cancelled")) << error;

        HydraRender::release(&owner);
        EXPECT_EQ(0u, HydraRender::getCpuEngineCount());
        // The aborted engine ends on the reaper, whose thread and the session's would count otherwise.
        EXPECT_TRUE(HydraRender::waitForReapedEngines(30000)) << "run " << run;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        int threads = threadCount();
        if (run < kWarmUpRuns - 1) {
            continue;
        }
        if (run == kWarmUpRuns - 1) {
            reference = threads;
            previous = threads;
            continue;
        }
        if (run == kRuns - 1) {
            const Clock::time_point deadline = Clock::now() + std::chrono::seconds(2);
            while (threads > reference + kAllowance && Clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                threads = threadCount();
            }
            EXPECT_LE(threads, reference + kAllowance) << "reference " << reference;
        }
        roseEveryRun = roseEveryRun && threads > previous;
        previous = threads;
    }
    EXPECT_FALSE(roseEveryRun) << "the thread count rose at every measured run from " << reference;
}

// A fresh engine's large frame aborted 300 ms into its first pass returns within a second, refining
// or not, although its session takes longer than that to end: the engine ends on the reaper. The
// next render of the same frame, at a few samples, makes a working engine and finishes.
TEST_F(USDRenderCyclesTest, AbortOfALargeFrameReturnsPromptly)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const int kLargeSize = 2048;
    NodePtr reader;
    NodePtr node = createGraph(&reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    for (int refine = 0; refine < 2; ++refine) {
        const char* const mode = refine ? "refining" : "not refining";
        // release() only queues the release on the render thread; this waits for it and for the reaper.
        EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000)) << mode;
        EXPECT_EQ(0u, HydraRender::getCpuEngineCount()) << mode;
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(1000000));
        HydraRender::Request request;
        ASSERT_TRUE(cyclesRequest(reader, &owner, &request));
        request.width = kLargeSize;
        request.height = kLargeSize;
        if (refine) {
            request.interactive = true;
            request.refine = true;
            request.refineKey = 1;
            request.sequence = 1;
        }

        const std::size_t reaped = EngineReaper::instance().getReapedCount();
        const CancelLatencyTestUtils::Aborted aborted = CancelLatencyTestUtils::renderAbortedIntoFirstPass(request, 300);
        EXPECT_FALSE(aborted.rendered) << mode;
        ASSERT_TRUE(aborted.abortSeen) << mode << ": the render ended before it was aborted: " << aborted.error;
        std::printf("[ ABORT    ] Cycles %dx%d, %s: render() returned %.3f s after the abort\n", kLargeSize, kLargeSize, mode, aborted.seconds);
        EXPECT_LT(aborted.seconds, 1.) << mode << ": " << aborted.error;
        EXPECT_NE(std::string::npos, aborted.error.find("cancelled")) << mode << ": " << aborted.error;
        EXPECT_LT(reaped, EngineReaper::instance().getReapedCount()) << mode << ": the aborted engine was not handed to the reaper";

        HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(2));
        if (refine) {
            request.sequence = 2;
        }
        HydraRender::Result result;
        std::string error;
        EXPECT_TRUE(HydraRender::render(request, &result, &error)) << mode << ": " << error;
        // The request names no AOV, so the frame comes back in rgba and depth. The near cube at the centre shows
        // the new engine rendered the request's scene, not the empty stage the reaped engine was handed with.
        const std::size_t pixels = (std::size_t)kLargeSize * (std::size_t)kLargeSize;
        ASSERT_EQ(pixels * 4, result.rgba.size()) << mode;
        ASSERT_EQ(pixels, result.depth.size()) << mode;
        const std::size_t centre = (std::size_t)(kLargeSize / 2) * (std::size_t)kLargeSize + (std::size_t)(kLargeSize / 2);
        EXPECT_NEAR(1.f, result.rgba[centre * 4 + 3], 1e-3f) << mode;
        EXPECT_NEAR(kNearDistance, result.depth[centre], 1e-2f) << mode;
    }
    EXPECT_TRUE(HydraRender::releaseAllCpuEnginesAndWait(30000));
}

// With the per-effect thread count at 2, Cycles renders on 2 threads: the process uses no more
// than about 2 cores' time over the render, which all cores would far exceed.
TEST_F(USDRenderCyclesTest, RendersWithinTheThreadBudget)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const int budget = 2;
    const unsigned cores = std::thread::hardware_concurrency();
    if (cores <= (unsigned)budget + 1) {
        std::printf("[  SKIPPED ] %u cores cannot tell a budget of %d from all of them\n", cores, budget);

        return;
    }
    // Cycles sizes its device from the first session alive, so none may be.
    HydraRender::releaseAllCpuEngines();
    ASSERT_EQ(0u, HydraRender::getCpuEngineCount());
    int nThreadsToRender = 0;
    int nThreadsPerEffect = 0;
    appPTR->getNThreadsSettings(&nThreadsToRender, &nThreadsPerEffect);
    appPTR->setNThreadsPerEffect(budget);
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(2000));

    NodePtr node = createGraph();
    std::vector<RenderedPlane> planes;
    const double cpuBefore = processCpuSeconds();
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const bool ok = node && renderAll(node, &planes);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double cpu = processCpuSeconds() - cpuBefore;
    appPTR->setNThreadsPerEffect(nThreadsPerEffect);
    ASSERT_TRUE(ok);
    ASSERT_GT(wall, 0.);
    EXPECT_LE(cpu / wall, budget + 0.75) << cpu << " s of CPU over " << wall << " s on " << cores << " cores";
}

// A render under a budget of 2 renders on 2 threads although another owner's Cycles engine, made
// under all the cores, is alive: Cycles would size the new session's device from that one's.
TEST_F(USDRenderCyclesTest, LaterEngineFollowsASmallerThreadBudget)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const int budget = 2;
    const unsigned cores = std::thread::hardware_concurrency();
    if (cores <= (unsigned)budget + 1) {
        std::printf("[  SKIPPED ] %u cores cannot tell a budget of %d from all of them\n", cores, budget);

        return;
    }
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    NodePtr node = createGraph(&reader);
    ASSERT_TRUE(bool(node));
    static const int wide = 0;
    static const int narrow = 1;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &wide, &request));
    request.threads = (int)cores;
    HydraRender::Result result;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;

    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(2000));
    request.owner = &narrow;
    request.threads = budget;
    const double cpuBefore = processCpuSeconds();
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ASSERT_TRUE(HydraRender::render(request, &result, &error)) << error;
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double cpu = processCpuSeconds() - cpuBefore;
    ASSERT_GT(wall, 0.);
    EXPECT_LE(cpu / wall, budget + 0.75) << cpu << " s of CPU over " << wall << " s on " << cores << " cores";
}

// The pixels of a and b, kSize x kSize rgba, that differ by more than kChannelTolerance in a channel.
static std::size_t
differingPixels(const std::vector<float>& a,
                const std::vector<float>& b)
{
    std::size_t differing = 0;
    const std::size_t pixels = std::min(a.size(), b.size()) / 4;
    for (std::size_t p = 0; p < pixels; ++p) {
        bool differs = false;
        for (int k = 0; k < 4; ++k) {
            differs = differs || !(std::fabs(a[p * 4 + k] - b[p * 4 + k]) <= kChannelTolerance);
        }
        differing += differs ? 1 : 0;
    }

    return differing;
}

// An engine that rendered the stage renders it again after an edit as a new engine does: Cycles
// marks its buffers converged when the edit's reset cuts its render short, before it has rendered
// a sample of the edited stage.
TEST_F(USDRenderCyclesTest, EditedStageRendersAsWithAFreshEngine)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    NodePtr node = createGraph(&reader);
    ASSERT_TRUE(bool(node));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(bool(transform));
    connectNodes(reader, transform, 0, true);
    KnobString* pattern = knob<KnobString>(transform, kUSDEditTransformParamPrimPattern);
    KnobDouble* translate = knob<KnobDouble>(transform, kSceneParamTranslate);
    ASSERT_TRUE(pattern && translate);
    pattern->setValue(std::string("/World/Near"));

    static const int reused = 0;
    static const int fresh = 1;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(transform, &reused, &request));
    HydraRender::Result before;
    std::string error;
    const std::chrono::steady_clock::time_point firstStart = std::chrono::steady_clock::now();
    ASSERT_TRUE(HydraRender::render(request, &before, &error)) << error;
    const double firstWall = std::chrono::duration<double>(std::chrono::steady_clock::now() - firstStart).count();

    // The near cube's front face, two units wide and nine from the camera, moves from the centre
    // to centre on x = -1: (16, 32) was off it and is now on it, (40, 32) the other way round.
    translate->setValue(-1., ViewSpec::all(), 0);
    ASSERT_TRUE(cyclesRequest(transform, &reused, &request));
    HydraRender::Result edited;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    const std::chrono::steady_clock::time_point editedStart = std::chrono::steady_clock::now();
    ASSERT_TRUE(HydraRender::render(request, &edited, &error)) << error;
    const double editedWall = std::chrono::duration<double>(std::chrono::steady_clock::now() - editedStart).count();
    // A restart that went unseen would have waited two seconds and made the engine again.
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_LT(editedWall, firstWall + 1.) << "the edited render took " << editedWall << " s, the first " << firstWall << " s";
    request.owner = &fresh;
    HydraRender::Result reference;
    ASSERT_TRUE(HydraRender::render(request, &reference, &error)) << error;

    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    ASSERT_EQ(pixels * 4, before.rgba.size());
    ASSERT_EQ(pixels * 4, edited.rgba.size());
    ASSERT_EQ(pixels * 4, reference.rgba.size());
    const std::size_t movedOn = pixelIndex(16, kNearY);
    const std::size_t movedOff = pixelIndex(40, kNearY);
    EXPECT_EQ(0.f, before.rgba[movedOn * 4 + 3]);
    EXPECT_NEAR(1.f, before.rgba[movedOff * 4 + 3], 1e-3f);

    EXPECT_GT(edited.rgba[movedOn * 4] + edited.rgba[movedOn * 4 + 1] + edited.rgba[movedOn * 4 + 2], 0.05f);
    EXPECT_NEAR(1.f, edited.rgba[movedOn * 4 + 3], 1e-3f);
    EXPECT_EQ(0.f, edited.rgba[movedOff * 4 + 3]);
    const std::size_t differing = differingPixels(edited.rgba, reference.rgba);
    EXPECT_LE((double)differing, kDifferingFraction * (double)pixels) << differing << " of " << pixels << " pixels differ from a fresh engine's render";
}

// A stage with nothing authored in time, rendered again at another time and then as it was, shows
// the delegate nothing new: the engine renders on, with no wait for a restart that never comes.
TEST_F(USDRenderCyclesTest, UnchangedStageRendersAgainWithoutARestartWait)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    NodePtr node = createGraph(&reader);
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &owner, &request));
    HydraRender::Result first;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &first, &error)) << error;
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    ASSERT_EQ(pixels * 4, first.rgba.size());

    request.time = PXR_NS::UsdTimeCode(2.);
    HydraRender::Result later;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ASSERT_TRUE(HydraRender::render(request, &later, &error)) << error;
    const double laterWall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_LT(laterWall, 1.) << "the render at another time took " << laterWall << " s";
    ASSERT_EQ(pixels * 4, later.rgba.size());
    EXPECT_EQ(0u, differingPixels(first.rgba, later.rgba));

    HydraRender::Result again;
    start = std::chrono::steady_clock::now();
    ASSERT_TRUE(HydraRender::render(request, &again, &error)) << error;
    const double againWall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_LT(againWall, 1.) << "the unchanged render took " << againWall << " s";
    ASSERT_EQ(pixels * 4, again.rgba.size());
    EXPECT_EQ(0u, differingPixels(later.rgba, again.rgba));
}

namespace {
// Keeps count tasks waiting on the global pool for its lifetime, so they count as busy threads.
class ParkedPoolTasks {
public:
    explicit ParkedPoolTasks(int count)
        : _count(count)
    {
        for (int i = 0; i < _count; ++i) {
            QThreadPool::globalInstance()->start([this]() {
                _arrived.release();
                _release.acquire();
                _finished.release();
            });
        }
        _arrived.acquire(_count);
    }

    ~ParkedPoolTasks()
    {
        _release.release(_count);
        _finished.acquire(_count);
    }

    ParkedPoolTasks(const ParkedPoolTasks&) = delete;
    ParkedPoolTasks& operator=(const ParkedPoolTasks&) = delete;

private:
    int _count;
    QSemaphore _arrived;
    QSemaphore _release;
    QSemaphore _finished;
};

class PerEffectThreadsGuard {
public:
    PerEffectThreadsGuard()
        : _saved(0)
    {
        int nThreadsToRender = 0;
        appPTR->getNThreadsSettings(&nThreadsToRender, &_saved);
    }

    ~PerEffectThreadsGuard()
    {
        appPTR->setNThreadsPerEffect(_saved);
    }

    PerEffectThreadsGuard(const PerEffectThreadsGuard&) = delete;
    PerEffectThreadsGuard& operator=(const PerEffectThreadsGuard&) = delete;

private:
    int _saved;
};
} // anon namespace

// USDRender asks Cycles for the thread count the preferences give, so the pool's load at the time of
// a render, or the scheduler's budget for it, does not make its engine again: only a change of the
// thread preferences does, once. The stage has nothing authored in time, so each time renders anew
// on the same engine.
TEST_F(USDRenderCyclesTest, NodeRendersKeepTheirEngineAsThePoolLoadChanges)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::releaseAllCpuEngines();
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const auto renderAt = [&node](double time) {
        std::vector<RenderedPlane> planes;
        std::string error;
        appPTR->clearNodeCache();
        const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), &planes, &error, false);
        EXPECT_TRUE(ok) << "at " << time << ": " << error;
        EXPECT_FALSE(node->hasPersistentMessage()) << "at " << time;

        return ok;
    };
    // At least one pool thread stays free for the render's own pool work.
    const int poolMax = QThreadPool::globalInstance()->maxThreadCount();
    const int someParked = std::min(2, std::max(0, poolMax - 1));
    const int mostParked = std::max(0, poolMax - 1);

    const int stable = appPTR->getStableNCPUsForEffect();
    ASSERT_TRUE(renderAt(1.));
    EXPECT_EQ(stable, HydraRender::getCyclesThreads());
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    std::uint64_t renders = HydraRender::getEngineRenderCount();

    {
        ParkedPoolTasks parked(someParked);
        ASSERT_TRUE(renderAt(2.));
    }
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "with " << someParked << " pool threads busy";
    EXPECT_GT(HydraRender::getEngineRenderCount(), renders);
    renders = HydraRender::getEngineRenderCount();

    {
        ParkedPoolTasks parked(mostParked);
        AppTLS::ThreadBudgetScope budget(1);
        ASSERT_TRUE(renderAt(3.));
    }
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "with " << mostParked << " pool threads busy and a budget of one thread";
    EXPECT_GT(HydraRender::getEngineRenderCount(), renders);
    EXPECT_EQ(stable, HydraRender::getCyclesThreads());

    PerEffectThreadsGuard restore;
    appPTR->setNThreadsPerEffect((stable > 1) ? (stable - 1) : 2);
    const int changed = appPTR->getStableNCPUsForEffect();
    ASSERT_NE(stable, changed);
    ASSERT_TRUE(renderAt(4.));
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount()) << "the preference change makes the engine again once";
    EXPECT_EQ(changed, HydraRender::getCyclesThreads());
    {
        ParkedPoolTasks parked(someParked);
        ASSERT_TRUE(renderAt(5.));
    }
    EXPECT_EQ(builds + 1, HydraRender::getEngineBuildCount()) << "the engine was made again after the preference change settled";
}

// Records rgba as the golden case when NATRON_GOLDEN_RECORD_DIR is set, otherwise compares it to the
// recorded one within the tolerances above.
static void
matchGolden(const RenderedPlane& rgba,
            const char* goldenCase)
{
    const ImageLayerDesc layer = ImageLayerDesc::getRGBAComponents();
    const std::string recordDir = goldenRecordDir();
    if (!recordDir.empty()) {
        ParityF32Image image;
        image.width = rgba.window.width();
        image.height = rgba.window.height();
        image.nComps = (int)rgba.channels.size();
        image.pixels = rgba.pixels;
        const std::string path = parityReferencePath(recordDir, kGoldenGroup, goldenCase, 0, layer);
        std::string error;
        EXPECT_TRUE(writeParityF32(path, image, &error)) << "cannot record: " << error;
        std::cout << "[ golden ] recorded " << path << std::endl;

        return;
    }
    const std::string refDir = goldenReferenceDir();
    const std::string path = parityReferencePath(refDir, kGoldenGroup, goldenCase, 0, layer);
    ParityF32Image reference;
    std::string error;
    if (!readParityF32(path, &reference, &error)) {
        ADD_FAILURE() << "no golden reference " << path << " (" << error << "). Record it in the published build image "
                      << "by running this test with NATRON_GOLDEN_RECORD_DIR=" << refDir << " and commit the file.";

        return;
    }
    ASSERT_EQ(rgba.window.width(), reference.width) << path;
    ASSERT_EQ(rgba.window.height(), reference.height) << path;
    ASSERT_EQ((int)rgba.channels.size(), reference.nComps) << path;
    ASSERT_EQ(rgba.pixels.size(), reference.pixels.size()) << path;

    const int nComps = reference.nComps;
    const std::size_t pixels = reference.pixels.size() / (std::size_t)nComps;
    std::size_t differing = 0;
    double sum = 0.;
    float worst = 0.f;
    for (std::size_t p = 0; p < pixels; ++p) {
        bool differs = false;
        for (int k = 0; k < nComps; ++k) {
            const float d = std::fabs(rgba.pixels[p * nComps + k] - reference.pixels[p * nComps + k]);
            sum += d;
            differs = differs || !(d <= kChannelTolerance);
            worst = std::max(worst, d);
        }
        differing += differs ? 1 : 0;
    }
    const double mean = sum / (double)reference.pixels.size();
    EXPECT_LE((double)differing, kDifferingFraction * (double)pixels) << differing << " of " << pixels << " pixels differ from " << path << "; worst " << worst;
    EXPECT_LE(mean, kMeanTolerance) << "mean difference from " << path << "; worst " << worst;
}

// The fixture's rgba against the reference, within the tolerances above, and a second render on
// this host bit for bit equal to the first.
TEST_F(USDRenderCyclesTest, MatchesReferenceRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const RenderedPlane& rgba = planes[0];

    // An engine made again renders the same samples.
    HydraRender::releaseAllCpuEngines();
    ASSERT_EQ(0u, HydraRender::getCpuEngineCount());
    std::vector<RenderedPlane> again;
    ASSERT_TRUE(renderAll(node, &again));
    std::size_t repeatDiffers = 0;
    for (std::size_t i = 0; i < rgba.pixels.size(); ++i) {
        repeatDiffers += (bitsOf(rgba.pixels[i]) != bitsOf(again[0].pixels[i])) ? 1 : 0;
    }
    EXPECT_EQ(0u, repeatDiffers) << "values differ between two renders on this host";

    matchGolden(rgba, kGoldenCase);
}

// A normal map on UsdPreviewSurface.normal, stored 0..1 and decoded by the texture's scale and bias,
// shades the card the way the recorded render does, and the card is not flat.
TEST_F(USDRenderCyclesTest, NormalMapMatchesReferenceRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kNormalMapFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const RenderedPlane& rgba = planes[0];

    // The bump leans its normals both ways across the card; an undecoded map (0..1 read as a
    // vector) or an ignored one gives a card as even as a flat one.
    float lowest = 1e30f;
    float highest = -1e30f;
    for (int y = kSize / 4; y < kSize - kSize / 4; ++y) {
        for (int x = kSize / 4; x < kSize - kSize / 4; ++x) {
            const float v = rgba.pixels[pixelIndex(x, y) * 4];
            lowest = std::min(lowest, v);
            highest = std::max(highest, v);
        }
    }
    EXPECT_GT(highest - lowest, kNormalMapContrast);

    matchGolden(rgba, kNormalMapGoldenCase);
}

// The emissiveColor of a black card is what it renders: red well above green, both near the
// authored (2, 0.5), which only the emission can supply.
TEST_F(USDRenderCyclesTest, EmissionMatchesReferenceRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kEmissionFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const RenderedPlane& rgba = planes[0];

    const std::size_t centre = pixelIndex(kNearX, kNearY) * 4;
    EXPECT_NEAR(2.f, rgba.pixels[centre], 0.2f);
    EXPECT_NEAR(0.5f, rgba.pixels[centre + 1], 0.1f);

    matchGolden(rgba, kEmissionGoldenCase);
}

// An opacity under the opacityThreshold leaves nothing of the card, one over it is solid.
TEST_F(USDRenderCyclesTest, OpacityThresholdCutsOut)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kCutoutFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const RenderedPlane& rgba = planes[0];

    EXPECT_NEAR(0.f, rgba.pixels[pixelIndex(kCutoutLeftX, kNearY) * 4 + 3], 1e-3f);
    EXPECT_NEAR(1.f, rgba.pixels[pixelIndex(kCutoutRightX, kNearY) * 4 + 3], 1e-3f);

    matchGolden(rgba, kCutoutGoldenCase);
}

// The coated sphere reflects the environment in a second layer, so it is brighter than the same
// sphere without a clearcoat.
TEST_F(USDRenderCyclesTest, ClearcoatMatchesReferenceRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kClearcoatFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const RenderedPlane& rgba = planes[0];

    const auto mean = [&rgba](int centreX) {
        double sum = 0.;
        int count = 0;
        for (int y = kNearY - kClearcoatHalfWidth; y <= kNearY + kClearcoatHalfWidth; ++y) {
            for (int x = centreX - kClearcoatHalfWidth; x <= centreX + kClearcoatHalfWidth; ++x) {
                sum += rgba.pixels[pixelIndex(x, y) * 4];
                ++count;
            }
        }

        return (float)(sum / count);
    };
    EXPECT_GT(mean(kClearcoatCoatedX), mean(kClearcoatPlainX) + kClearcoatGain);

    matchGolden(rgba, kClearcoatGoldenCase);
}

namespace {
// The Cycles knobs of the USDRenderSettings node feeding the USDRender node.
const RenderSettingsKnobs*
cyclesSettingsOf(const NodePtr& node)
{
    USDRenderSettings* settings = RenderSettingsTestUtils::settingsOf(node);

    return settings ? settings->renderSettings() : nullptr;
}

// What Cycles' engine for node reports for key; empty if node has no engine.
PXR_NS::VtValue
cyclesReported(const NodePtr& node,
               const std::string& key)
{
    PXR_NS::VtValue value;
    const void* owner = dynamic_cast<USDRender*>(node->getEffectInstance().get());

    if (!HydraRender::engineSetting(owner, key, &value)) {
        return PXR_NS::VtValue();
    }

    return value;
}

// Moves an enabled int, float, bool, menu or string knob off its default.
bool
nudgeCyclesKnob(KnobI* k)
{
    if (KnobBool* b = dynamic_cast<KnobBool*>(k)) {
        b->setValue(!b->getDefaultValue(0));
    } else if (KnobChoice* c = dynamic_cast<KnobChoice*>(k)) {
        c->setValue((c->getDefaultValue(0) + 1) % c->getNumEntries());
    } else if (KnobInt* i = dynamic_cast<KnobInt*>(k)) {
        i->setValue(i->getDefaultValue(0) + 1);
    } else if (KnobDouble* d = dynamic_cast<KnobDouble*>(k)) {
        d->setValue(d->getDefaultValue(0) + 0.5);
    } else if (KnobString* s = dynamic_cast<KnobString*>(k)) {
        s->setValue(s->getDefaultValue(0) + "nudged");
    } else {
        return false;
    }

    return true;
}

// The deep compaction settings Natron applies to what Cycles' deep AOV hands out: Cycles neither
// declares nor reports them.
const std::set<std::string>&
cyclesHostDeepKeys()
{
    static const std::set<std::string> keys = { kHydraDeepMaxSamplesKey, kHydraDeepAlphaCullKey, kHydraDeepOcclusionCutoffKey };

    return keys;
}

// The script name of each curated key's knob. Saved projects and scripts name these knobs, so a
// layout must not rename one.
const std::map<std::string, std::string>&
cyclesScriptNames()
{
    static const std::map<std::string, std::string> names = {
        { "cycles:integrator:aa_samples", "cyclesAASamples" },
        { "cycles:integrator:adaptive_min_samples", "cyclesAdaptiveMinSamples" },
        { "cycles:integrator:adaptive_threshold", "cyclesAdaptiveThreshold" },
        { "cycles:integrator:ao_additive_factor", "cyclesAOAdditiveFactor" },
        { "cycles:integrator:ao_bounces", "cyclesAOBounces" },
        { "cycles:integrator:ao_distance", "cyclesAODistance" },
        { "cycles:integrator:ao_factor", "cyclesAOFactor" },
        { "cycles:integrator:caustics_reflective", "cyclesCausticsReflective" },
        { "cycles:integrator:caustics_refractive", "cyclesCausticsRefractive" },
        { "cycles:integrator:custom_pixel_jitter_sample", "cyclesCustomPixelJitterSample" },
        { "cycles:integrator:denoise_start_sample", "cyclesDenoiseStartSample" },
        { "cycles:integrator:denoise_use_gpu", "cyclesDenoiseUseGPU" },
        { "cycles:integrator:denoiser_passes", "cyclesDenoiserPasses" },
        { "cycles:integrator:denoiser_prefilter", "cyclesDenoiserPrefilter" },
        { "cycles:integrator:denoiser_quality", "cyclesDenoiserQuality" },
        { "cycles:integrator:denoiser_type", "cyclesDenoiserType" },
        { "cycles:integrator:denoiser_upscale_factor", "cyclesDenoiserUpscaleFactor" },
        { "cycles:integrator:deterministic_guiding", "cyclesDeterministicGuiding" },
        { "cycles:integrator:filter_glossy", "cyclesFilterGlossy" },
        { "cycles:integrator:guiding_directional_sampling_type", "cyclesGuidingDirectionalSamplingType" },
        { "cycles:integrator:guiding_distribution_type", "cyclesGuidingDistributionType" },
        { "cycles:integrator:guiding_roughness_threshold", "cyclesGuidingRoughnessThreshold" },
        { "cycles:integrator:guiding_training_samples", "cyclesGuidingTrainingSamples" },
        { "cycles:integrator:light_sampling_threshold", "cyclesLightSamplingThreshold" },
        { "cycles:integrator:max_bounce", "cyclesMaxBounce" },
        { "cycles:integrator:max_diffuse_bounce", "cyclesMaxDiffuseBounce" },
        { "cycles:integrator:max_glossy_bounce", "cyclesMaxGlossyBounce" },
        { "cycles:integrator:max_transmission_bounce", "cyclesMaxTransmissionBounce" },
        { "cycles:integrator:max_volume_bounce", "cyclesMaxVolumeBounce" },
        { "cycles:integrator:min_bounce", "cyclesMinBounce" },
        { "cycles:integrator:sample_clamp_direct", "cyclesSampleClampDirect" },
        { "cycles:integrator:sample_clamp_indirect", "cyclesSampleClampIndirect" },
        { "cycles:integrator:sample_subset_length", "cyclesSampleSubsetLength" },
        { "cycles:integrator:sample_subset_offset", "cyclesSampleSubsetOffset" },
        { "cycles:integrator:sampling_pattern", "cyclesSamplingPattern" },
        { "cycles:integrator:scrambling_distance", "cyclesScramblingDistance" },
        { "cycles:integrator:seed", "cyclesSeed" },
        { "cycles:integrator:surface_guiding_probability", "cyclesSurfaceGuidingProbability" },
        { "cycles:integrator:transparent_max_bounce", "cyclesTransparentMaxBounce" },
        { "cycles:integrator:transparent_min_bounce", "cyclesTransparentMinBounce" },
        { "cycles:integrator:use_adaptive_sampling", "cyclesUseAdaptiveSampling" },
        { "cycles:integrator:use_custom_pixel_jitter_sample", "cyclesUseCustomPixelJitterSample" },
        { "cycles:integrator:use_denoise", "cyclesUseDenoise" },
        { "cycles:integrator:use_diffuse", "cyclesUseDiffuse" },
        { "cycles:integrator:use_direct_light", "cyclesUseDirectLight" },
        { "cycles:integrator:use_emission", "cyclesUseEmission" },
        { "cycles:integrator:use_glossy", "cyclesUseGlossy" },
        { "cycles:integrator:use_guiding", "cyclesUseGuiding" },
        { "cycles:integrator:use_guiding_direct_light", "cyclesUseGuidingDirectLight" },
        { "cycles:integrator:use_guiding_mis_weights", "cyclesUseGuidingMISWeights" },
        { "cycles:integrator:use_indirect_light", "cyclesUseIndirectLight" },
        { "cycles:integrator:use_light_tree", "cyclesUseLightTree" },
        { "cycles:integrator:use_pixel_jitter", "cyclesUsePixelJitter" },
        { "cycles:integrator:use_sample_subset", "cyclesUseSampleSubset" },
        { "cycles:integrator:use_surface_guiding", "cyclesUseSurfaceGuiding" },
        { "cycles:integrator:use_transmission", "cyclesUseTransmission" },
        { "cycles:integrator:use_volume_guiding", "cyclesUseVolumeGuiding" },
        { "cycles:integrator:volume_guiding_probability", "cyclesVolumeGuidingProbability" },
        { "cycles:integrator:volume_max_steps", "cyclesVolumeMaxSteps" },
        { "cycles:integrator:volume_ray_marching", "cyclesVolumeRayMarching" },
        { "cycles:integrator:volume_step_rate", "cyclesVolumeStepRate" },
        { "cycles:background:lightgroup", "cyclesLightgroup" },
        { "natron:subdivisionSurfaces", "cyclesSubdivisionSurfaces" },
        { "natron:dicingRate", "cyclesDicingRate" },
        { "natron:maxSubdivisionLevel", "cyclesMaxSubdivisionLevel" },
        { "natron:adaptiveSpace", "cyclesAdaptiveSpace" },
        { "natron:dicingCamera", "cyclesDicingCamera" },
        { "natron:matchLightLevels", "cyclesLightUnitParity" },
        { "cycles:background:transparent", "cyclesTransparent" },
        { "cycles:background:transparent_glass", "cyclesTransparentGlass" },
        { "cycles:background:transparent_roughness_threshold", "cyclesTransparentRoughnessThreshold" },
        { "cycles:background:use_shader", "cyclesUseShader" },
        { "cycles:background:visibility", "cyclesVisibility" },
        { "cycles:film:cryptomatte_depth", "cyclesCryptomatteDepth" },
        { "cycles:film:cryptomatte_passes", "cyclesCryptomattePasses" },
        { "cycles:film:denoising_pass_follow_reflections", "cyclesDenoisingPassFollowReflections" },
        { "cycles:film:denoising_pass_use_albedo_roughness_weighting", "cyclesDenoisingPassUseAlbedoRoughnessWeighting" },
        { "cycles:film:exposure", "cyclesExposure" },
        { "cycles:film:filter_type", "cyclesFilterType" },
        { "cycles:film:filter_width", "cyclesFilterWidth" },
        { "cycles:film:mist_depth", "cyclesMistDepth" },
        { "cycles:film:mist_falloff", "cyclesMistFalloff" },
        { "cycles:film:mist_start", "cyclesMistStart" },
        { "cycles:film:pass_alpha_threshold", "cyclesPassAlphaThreshold" },
        { "cycles:film:deep_merge_threshold", "cyclesDeepMergeDistance" },
        { "cycles:film:deep_volume_compression", "cyclesVolumeCompression" },
        { "natron:deepMaxSamples", "cyclesDeepMaxSamples" },
        { "natron:deepAlphaCull", "cyclesDeepAlphaCull" },
        { "natron:deepOcclusionCutoff", "cyclesDeepOcclusionCutoff" },
        { "cycles:film:deep_max_samples", "cyclesDeepWorkingSamples" },
        { "cycles:film:deep_peel", "cyclesDeepPeel" },
        { "cycles:film:use_approximate_shadow_catcher", "cyclesUseApproximateShadowCatcher" },
        { "cycles:sample_offset", "cyclesSampleOffset" },
        { "cycles:samples", "cyclesSamples" },
        { "cycles:time_limit", "cyclesTimeLimit" },
    };

    return names;
}

struct CyclesGroupLayout {
    const char* group;
    const char* parent;
    bool open;
    std::vector<std::string> children;
};

const std::vector<CyclesGroupLayout>&
cyclesLayout()
{
    static const std::vector<CyclesGroupLayout> layout = {
        { "cyclesSampling", "cycles", true, { "cyclesSamples", "cyclesUseAdaptiveSampling", "cyclesAdaptiveThreshold", "cyclesAdaptiveMinSamples", "cyclesTimeLimit", "cyclesSeed" } },
        { "cyclesDenoise", "cycles", false, { "cyclesUseDenoise", "cyclesDenoiserType", "cyclesDenoiserQuality", "cyclesDenoiserPrefilter", "cyclesDenoiserPasses", "cyclesDenoiseStartSample", "cyclesDenoiserUpscaleFactor", "cyclesDenoiseUseGPU", "cyclesDenoisingPassFollowReflections", "cyclesDenoisingPassUseAlbedoRoughnessWeighting" } },
        { "cyclesLightPaths", "cycles", true, { "cyclesBounces", "cyclesClamping", "cyclesCaustics", "cyclesFastGI" } },
        { "cyclesBounces", "cyclesLightPaths", false, { "cyclesMaxBounce", "cyclesMaxDiffuseBounce", "cyclesMaxGlossyBounce", "cyclesMaxTransmissionBounce", "cyclesMaxVolumeBounce", "cyclesTransparentMaxBounce" } },
        { "cyclesClamping", "cyclesLightPaths", false, { "cyclesSampleClampDirect", "cyclesSampleClampIndirect" } },
        { "cyclesCaustics", "cyclesLightPaths", false, { "cyclesCausticsReflective", "cyclesCausticsRefractive", "cyclesFilterGlossy" } },
        { "cyclesFastGI", "cyclesLightPaths", false, { "cyclesAOBounces", "cyclesAOFactor", "cyclesAODistance", "cyclesAOAdditiveFactor" } },
        { "cyclesLights", "cycles", false, { "cyclesLightUnitParity", "cyclesUseLightTree", "cyclesLightSamplingThreshold" } },
        { "cyclesVolumes", "cycles", false, { "cyclesVolumeRayMarching", "cyclesVolumeMaxSteps", "cyclesVolumeStepRate" } },
        { "cyclesSubdivision", "cycles", false, { "cyclesSubdivisionSurfaces", "cyclesDicingRate", "cyclesMaxSubdivisionLevel", "cyclesAdaptiveSpace", "cyclesDicingCamera" } },
        { "cyclesPathGuiding", "cycles", false, { "cyclesUseGuiding", "cyclesDeterministicGuiding", "cyclesUseSurfaceGuiding", "cyclesSurfaceGuidingProbability", "cyclesUseVolumeGuiding", "cyclesVolumeGuidingProbability", "cyclesGuidingTrainingSamples", "cyclesUseGuidingDirectLight", "cyclesUseGuidingMISWeights", "cyclesGuidingDistributionType", "cyclesGuidingDirectionalSamplingType", "cyclesGuidingRoughnessThreshold" } },
        { "cyclesLightContributions", "cycles", false, { "cyclesUseDirectLight", "cyclesUseIndirectLight", "cyclesUseDiffuse", "cyclesUseGlossy", "cyclesUseTransmission", "cyclesUseEmission" } },
        { "cyclesFilm", "cycles", false, { "cyclesExposure", "cyclesFilterType", "cyclesFilterWidth", "cyclesTransparent", "cyclesTransparentGlass", "cyclesTransparentRoughnessThreshold", "cyclesUseApproximateShadowCatcher" } },
        { "cyclesPasses", "cycles", false, { "cyclesMistStart", "cyclesMistDepth", "cyclesMistFalloff", "cyclesCryptomattePasses", "cyclesCryptomatteDepth", "cyclesPassAlphaThreshold" } },
        { "cyclesDeep", "cycles", false, { "cyclesDeepMergeDistance", "cyclesVolumeCompression", "cyclesDeepMaxSamples", "cyclesDeepAlphaCull", "cyclesDeepOcclusionCutoff", "cyclesDeepWorkingSamples", "cyclesDeepPeel" } },
        { "cyclesWorld", "cycles", false, { "cyclesUseShader", "cyclesVisibility", "cyclesLightgroup" } },
        { "cyclesAdvanced", "cycles", false, { "cyclesSamplingPattern", "cyclesScramblingDistance", "cyclesAASamples", "cyclesMinBounce", "cyclesTransparentMinBounce", "cyclesUsePixelJitter", "cyclesUseCustomPixelJitterSample", "cyclesCustomPixelJitterSample", "cyclesSampleSubset" } },
        { "cyclesSampleSubset", "cyclesAdvanced", false, { "cyclesSampleOffset", "cyclesUseSampleSubset", "cyclesSampleSubsetOffset", "cyclesSampleSubsetLength" } },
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
TEST_F(USDRenderCyclesTest, TableKeepsEveryScriptName)
{
    const RenderSettingsKnobs::Curated& curated = CyclesSettings::curated();
    std::string error;

    EXPECT_TRUE(RenderSettingsKnobs::validateGroups(curated, &error)) << error;
    std::map<std::string, std::string> names;
    for (const RenderSettingsKnobs::CuratedSetting& c : curated.settings) {
        names[c.key] = "cycles" + RenderSettingsKnobs::scriptWord(c.name);
        EXPECT_FALSE(c.group.empty()) << c.key;
    }
    EXPECT_EQ(curated.settings.size(), names.size());
    EXPECT_EQ(cyclesScriptNames(), names);
}

// Every knob sits in its group, in order, and each group has its parent, open state and label.
TEST_F(USDRenderCyclesTest, KnobsAreLaidOutInGroups)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobPagePtr page = settings->page(kRenderDelegateCyclesId);
    ASSERT_TRUE(bool(page));

    std::vector<std::string> topLevel;
    for (const CyclesGroupLayout& expected : cyclesLayout()) {
        if (std::string(expected.parent) == page->getName()) {
            topLevel.push_back(expected.group);
        }
    }
    EXPECT_EQ(topLevel, knobNames(page->getChildren()));

    std::map<std::string, KnobIPtr> groups;
    collectGroups(page->getChildren(), &groups);
    EXPECT_EQ(cyclesLayout().size(), groups.size());
    for (const CyclesGroupLayout& expected : cyclesLayout()) {
        ASSERT_EQ(1u, groups.count(expected.group)) << expected.group;
        KnobIPtr k = groups[expected.group];
        KnobGroup* group = dynamic_cast<KnobGroup*>(k.get());
        ASSERT_TRUE(group != nullptr) << expected.group;
        ASSERT_TRUE(bool(k->getParentKnob())) << expected.group;
        EXPECT_EQ(std::string(expected.parent), k->getParentKnob()->getName()) << expected.group;
        EXPECT_EQ(expected.open, group->getValue()) << expected.group;
        EXPECT_EQ(expected.children, knobNames(group->getChildren())) << expected.group;
    }
    EXPECT_EQ(std::string("Fast GI"), groups["cyclesFastGI"]->getLabel());
}

// The table's types and defaults are the delegate's, and each menu sends Cycles' own enum values
// and starts on the entry of the declared default.
TEST_F(USDRenderCyclesTest, MenusStartOnTheDeclaredDefault)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    std::map<std::string, PXR_NS::VtValue> declared;
    for (const RenderSettingsKnobs::Descriptor& d : RenderSettingsKnobs::descriptors(kRenderDelegateCyclesId)) {
        declared[d.key] = d.defaultValue;
    }
    const std::map<std::string, std::vector<int>> menus = {
        { "cycles:integrator:denoiser_quality", { 1, 2, 3 } },
        { "cycles:integrator:denoiser_prefilter", { 1, 2, 3 } },
        { "cycles:integrator:sampling_pattern", { 0, 1, 2, 4, 3 } },
        { "cycles:integrator:guiding_distribution_type", { 0, 1, 2 } },
        { "cycles:integrator:guiding_directional_sampling_type", { 0, 1, 2 } },
        { "cycles:film:filter_type", { 0, 1, 2 } },
    };

    const std::map<std::string, std::vector<std::string>> tokenMenus = {
        { "natron:adaptiveSpace", { "pixel", "object" } },
    };

    const DeepCompaction::Settings compactionDefaults;
    const std::map<std::string, PXR_NS::VtValue> hostDefaults = {
        { kHydraDeepMaxSamplesKey, PXR_NS::VtValue(compactionDefaults.maxSamples) },
        { kHydraDeepAlphaCullKey, PXR_NS::VtValue(compactionDefaults.alphaCull) },
        { kHydraDeepOcclusionCutoffKey, PXR_NS::VtValue(compactionDefaults.occlusionCutoff) },
    };

    for (const RenderSettingsKnobs::CuratedSetting& c : CyclesSettings::curated().settings) {
        KnobIPtr k = settings->knob(kRenderDelegateCyclesId, c.key);
        ASSERT_TRUE(bool(k)) << c.key;
        if (cyclesHostDeepKeys().count(c.key)) {
            EXPECT_EQ(0u, declared.count(c.key)) << c.key;
            ASSERT_EQ(1u, hostDefaults.count(c.key)) << c.key;
            EXPECT_EQ(hostDefaults.at(c.key), c.defaultValue) << c.key;
            continue;
        }
        ASSERT_EQ(1u, declared.count(c.key)) << c.key;
        const PXR_NS::VtValue& declaredDefault = declared[c.key];
        EXPECT_EQ(declaredDefault.GetTypeName(), c.defaultValue.GetTypeName()) << c.key;
        if (c.engineDefault) {
            if (c.key == kCyclesDeepMergeDistanceKey) {
                // Cycles' own merge threshold, 0.001, splits a curved surface into several samples a
                // pixel, so Natron sends the compaction's Merge Distance to every engine.
                EXPECT_EQ(PXR_NS::VtValue(0.001f), declaredDefault);
                EXPECT_EQ(PXR_NS::VtValue(compactionDefaults.mergeDistance), c.defaultValue);
            } else {
                // Cycles clamps indirect light at 10 of its own accord, which dims a bright dome seen
                // through glass, so Natron turns the clamp off on every engine.
                EXPECT_EQ(std::string("cycles:integrator:sample_clamp_indirect"), c.key);
                EXPECT_EQ(PXR_NS::VtValue(10.f), declaredDefault);
                EXPECT_EQ(PXR_NS::VtValue(0.f), c.defaultValue);
            }
            continue;
        }
        if (c.choices.empty()) {
            if (!c.overrideDefault) {
                EXPECT_EQ(declaredDefault, c.defaultValue) << c.key;
            }
            EXPECT_EQ(0u, menus.count(c.key)) << c.key;
            continue;
        }
        KnobChoice* choice = dynamic_cast<KnobChoice*>(k.get());
        ASSERT_TRUE(choice != nullptr) << c.key;
        ASSERT_EQ((int)c.choices.size(), choice->getNumEntries()) << c.key;
        const int index = choice->getDefaultValue(0);
        ASSERT_TRUE((index >= 0) && (index < (int)c.choices.size())) << c.key;
        EXPECT_EQ(index, choice->getValue()) << c.key;
        const PXR_NS::VtValue& entry = c.choices[index].value;
        EXPECT_EQ(declaredDefault, entry.IsEmpty() ? declaredDefault : entry) << c.key;
        const std::map<std::string, std::vector<std::string>>::const_iterator tokens = tokenMenus.find(c.key);
        if (tokens != tokenMenus.end()) {
            std::vector<std::string> sent;
            for (const RenderSettingsKnobs::Choice& e : c.choices) {
                EXPECT_FALSE(e.label.empty()) << c.key;
                sent.push_back(e.value.Get<PXR_NS::TfToken>().GetString());
            }
            EXPECT_EQ(tokens->second, sent) << c.key;
            continue;
        }
        const std::map<std::string, std::vector<int>>::const_iterator values = menus.find(c.key);
        if (values == menus.end()) {
            EXPECT_FALSE(c.disabledReason.empty()) << c.key << " is a menu the test does not list";
            continue;
        }
        std::vector<int> sent;
        for (const RenderSettingsKnobs::Choice& e : c.choices) {
            EXPECT_FALSE(e.label.empty()) << c.key;
            sent.push_back(e.value.Get<int>());
        }
        EXPECT_EQ(values->second, sent) << c.key;
    }
}

// Cycles' samples knob changes the node's hash, and the next render is made with the new count,
// as Cycles' engine reports it.
TEST_F(USDRenderCyclesTest, SamplesKnobChangesTheHashAndTheRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kRenderDelegateCyclesId, CyclesSettings::samplesKey()).get());
    ASSERT_TRUE(samples != nullptr);
    EXPECT_EQ(std::string("cyclesSamples"), samples->getName());
    EXPECT_FALSE(samples->getIsSecret());
    samples->setValue(3);
    const U64 hash = node->getHashValue();
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    EXPECT_EQ(PXR_NS::VtValue(3), cyclesReported(node, CyclesSettings::samplesKey()));

    samples->setValue(5);
    EXPECT_NE(hash, node->getHashValue());
    planes.clear();
    ASSERT_TRUE(renderAll(node, &planes, true));
    EXPECT_EQ(PXR_NS::VtValue(5), cyclesReported(node, CyclesSettings::samplesKey()));
}

// Each knob of the Cycles page sends its setting, which Cycles' engine reports back.
TEST_F(USDRenderCyclesTest, CuratedKnobsReachTheDelegate)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    const std::string denoise = "cycles:integrator:use_denoise";
    const std::set<std::string> notNudged = {
        // Denoising is checked on its own: it needs OpenImageDenoise in Cycles' build.
        denoise,
        CyclesSettings::samplesKey(),
        // Session::update_scene() overwrites these from the session's own parameters, so the
        // engine never reports what was sent.
        "cycles:integrator:aa_samples",
        "cycles:integrator:use_sample_subset",
        "cycles:integrator:sample_subset_offset",
        "cycles:integrator:sample_subset_length",
        // A text knob holding numbers, which the nudge would fill with words. The empty sample with
        // both jitter switches nudged on is the case Cycles must survive.
        "cycles:integrator:custom_pixel_jitter_sample",
        // Its default is FLT_MAX, which adding 0.5 does not change, so it would never be sent.
        "cycles:integrator:ao_distance",
        // The denoising render below needs passes and a resolution it can run with.
        "cycles:integrator:denoiser_passes",
        "cycles:integrator:denoiser_upscale_factor",
        // A camera path, which the nudge would make into one that names no camera.
        "natron:dicingCamera",
    };
    std::vector<std::string> nudged;
    for (const RenderSettingsKnobs::CuratedSetting& c : CyclesSettings::curated().settings) {
        KnobIPtr k = settings->knob(kRenderDelegateCyclesId, c.key);
        ASSERT_TRUE(bool(k)) << c.key;
        if (!c.disabledReason.empty()) {
            EXPECT_FALSE(k->isEnabled(0)) << c.key;
            continue;
        }
        if (notNudged.count(c.key)) {
            continue;
        }
        ASSERT_TRUE(nudgeCyclesKnob(k.get())) << c.key;
        nudged.push_back(c.key);
    }
    KnobInt* samples = dynamic_cast<KnobInt*>(settings->knob(kRenderDelegateCyclesId, CyclesSettings::samplesKey()).get());
    ASSERT_TRUE(samples != nullptr);
    samples->setValue(2);
    nudged.push_back(CyclesSettings::samplesKey());
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    RenderSettingsKnobs::Values sent = settings->values(kRenderDelegateCyclesId);
    for (const std::string& key : nudged) {
        ASSERT_EQ(1u, sent.count(key)) << key << " is not sent";
        if (cyclesHostDeepKeys().count(key)) {
            continue;
        }
        EXPECT_EQ(sent[key], cyclesReported(node, key)) << key << " sent " << RenderSettingsKnobs::valueText(sent[key]);
    }
    // The compaction settings reach the host's compaction of the deep AOV instead.
    const DeepCompaction::Settings compaction = CyclesAovs::deepCompaction(sent);
    EXPECT_EQ(PXR_NS::VtValue(compaction.maxSamples), sent[kHydraDeepMaxSamplesKey]);
    EXPECT_EQ(PXR_NS::VtValue(compaction.alphaCull), sent[kHydraDeepAlphaCullKey]);
    EXPECT_EQ(PXR_NS::VtValue(compaction.occlusionCutoff), sent[kHydraDeepOcclusionCutoffKey]);
    EXPECT_EQ(PXR_NS::VtValue(compaction.mergeDistance), sent[kCyclesDeepMergeDistanceKey]);

    KnobBool* useDenoise = dynamic_cast<KnobBool*>(settings->knob(kRenderDelegateCyclesId, denoise).get());
    ASSERT_TRUE(useDenoise != nullptr);
    useDenoise->setValue(true);
    planes.clear();
    std::string error;
    // Without OpenImageDenoise the render may fail; the setting still reaches the delegate.
    appPTR->clearAllCaches();
    (void)renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), allPlanes(), &planes, &error, false);
    EXPECT_EQ(PXR_NS::VtValue(true), cyclesReported(node, denoise)) << error;
}

// Every setting Cycles declares is reached by a knob of its script name, and none by two.
TEST_F(USDRenderCyclesTest, EveryDeclaredSettingHasAKnob)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    const std::vector<std::pair<std::string, std::string>> audit = settings->audit(kRenderDelegateCyclesId);
    EXPECT_FALSE(audit.empty());
    std::set<std::string> names;
    std::set<std::string> setByNatron;
    std::map<std::string, std::string> reached;
    for (const std::pair<std::string, std::string>& reach : audit) {
        std::printf("[  AUDIT   ] Cycles %s -> %s\n", reach.first.c_str(), reach.second.empty() ? "UNREACHABLE" : reach.second.c_str());
        EXPECT_FALSE(reach.second.empty()) << reach.first;
        if (reach.second == "(set by Natron)") {
            setByNatron.insert(reach.first);
            continue;
        }
        EXPECT_TRUE(names.insert(reach.second).second) << reach.second << " reaches two settings";
        reached[reach.first] = reach.second;
    }
    EXPECT_EQ(std::set<std::string>({ "cycles:film:display_pass", "cycles:film:show_active_pixels", "cycles:film:use_sample_count", "cycles:integrator:motion_blur" }), setByNatron);
    std::map<std::string, std::string> declaredNames = cyclesScriptNames();
    for (const std::string& key : cyclesHostDeepKeys()) {
        ASSERT_EQ(1u, declaredNames.count(key)) << key;
        KnobIPtr k = settings->knob(kRenderDelegateCyclesId, key);
        ASSERT_TRUE(bool(k)) << key;
        EXPECT_EQ(declaredNames[key], k->getName()) << key;
        declaredNames.erase(key);
    }
    EXPECT_EQ(declaredNames, reached);
}

namespace {
// Pixels of the cage of kSubdivisionCube's front face, a quad two units wide nine units from the
// camera: (21, 21) is just inside its corner, which a Catmull-Clark limit surface pulls far inward.
const int kCageCornerX = 21;
const int kCageCornerY = 21;

// Usda text for a mesh cube named name, two units wide times scale, at x on the x axis, of scheme,
// with extra text in its body.
std::string
subdivisionCube(const char* name,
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

// Writes a stage of meshes, usda text, with kFixture's camera and a second one far behind it.
bool
writeSubdivisionStage(const QString& file,
                      const std::string& meshes)
{
    const std::string text = std::string("#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n)\n\n"
                                         "def Xform \"World\"\n{\n")
        + meshes + "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n"
                   "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
                   "        double3 xformOp:translate = (0, 0, 10)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                   "    def Camera \"FarCam\"\n    {\n        float focalLength = 35\n"
                   "        float horizontalAperture = 20.955\n        float verticalAperture = 20.955\n"
                   "        double3 xformOp:translate = (0, 0, 400)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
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
coverage(const std::vector<float>& rgba,
         int x0 = 0,
         int x1 = kSize)
{
    double sum = 0.;
    for (int y = 0; y < kSize; ++y) {
        for (int x = x0; x < x1; ++x) {
            sum += rgba[pixelIndex(x, y) * 4 + 3];
        }
    }

    return sum;
}

// Keeps the text of every warning posted while it is attached.
class WarningCollector
    : public PXR_NS::TfDiagnosticMgr::Delegate {
public:
    WarningCollector() { PXR_NS::TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~WarningCollector() override { PXR_NS::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    void IssueError(const PXR_NS::TfError&) override { }
    void IssueFatalError(const PXR_NS::TfCallContext&, const std::string&) override { }
    void IssueStatus(const PXR_NS::TfStatus&) override { }
    void IssueWarning(const PXR_NS::TfWarning& warning) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        messages.push_back(warning.GetCommentary());
    }

    bool any(const std::string& a,
             const std::string& b)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const std::string& m : messages) {
            if ((m.find(a) != std::string::npos) && (m.find(b) != std::string::npos)) {
                return true;
            }
        }

        return false;
    }

    std::mutex mutex;
    std::vector<std::string> messages;
};
} // anon namespace

class USDRenderCyclesSubdivisionTest
    : public USDRenderCyclesTest {
protected:
    // Renders the stage of meshes with fixedSampling() and settings on Cycles' engine; false after
    // a gtest failure.
    bool renderStage(const std::string& meshes,
                     const std::map<std::string, PXR_NS::VtValue>& settings,
                     std::vector<float>* rgba)
    {
        HydraRender::releaseAllCpuEngines();
        NodePtr node = subdivisionGraph(meshes, settings);
        if (!node) {
            return false;
        }
        std::vector<RenderedPlane> planes;
        if (!renderAll(node, &planes)) {
            return false;
        }
        *rgba = planes[0].pixels;

        return true;
    }

    // Puts fixedSampling() and settings on every engine of Cycles'.
    static void setCyclesSettings(const std::map<std::string, PXR_NS::VtValue>& settings)
    {
        std::map<std::string, PXR_NS::VtValue> all = fixedSampling(16);
        all.insert(settings.begin(), settings.end());
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, all);
    }

    // The render node of a graph reading the stage of meshes, with setCyclesSettings(settings);
    // null after a gtest failure. *reader gets the USDRead.
    NodePtr subdivisionGraph(const std::string& meshes,
                             const std::map<std::string, PXR_NS::VtValue>& settings,
                             NodePtr* reader = nullptr)
    {
        setCyclesSettings(settings);
        const QString file = _dir.path() + QString::fromUtf8("/subdivision") + QString::number(_files++) + QString::fromUtf8(".usda");
        if (!_dir.isValid() || !writeSubdivisionStage(file, meshes)) {
            ADD_FAILURE() << "cannot write " << file.toStdString();

            return NodePtr();
        }

        return createGraph(reader, file.toStdString().c_str());
    }

    static std::map<std::string, PXR_NS::VtValue> on(std::map<std::string, PXR_NS::VtValue> settings = std::map<std::string, PXR_NS::VtValue>())
    {
        settings["natron:subdivisionSurfaces"] = PXR_NS::VtValue(true);

        return settings;
    }

    QTemporaryDir _dir;
    int _files = 0;
};

// With Subdivision Surfaces on, a Catmull-Clark cube renders as its rounded limit surface; off, it
// covers what its cage, a cube of scheme none, does, which renders the same either way. The cube of
// scheme none is shaded flat and the other smooth, so only their alpha matches.
TEST_F(USDRenderCyclesSubdivisionTest, SubdivisionSurfacesFollowTheScheme)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string smooth = subdivisionCube("Cube", "catmullClark");
    const std::string none = subdivisionCube("Cube", "none");
    std::vector<float> smoothOff, smoothOn, noneOff, noneOn;
    ASSERT_TRUE(renderStage(smooth, std::map<std::string, PXR_NS::VtValue>(), &smoothOff));
    ASSERT_TRUE(renderStage(smooth, on(), &smoothOn));
    ASSERT_TRUE(renderStage(none, std::map<std::string, PXR_NS::VtValue>(), &noneOff));
    ASSERT_TRUE(renderStage(none, on(), &noneOn));

    const std::size_t corner = pixelIndex(kCageCornerX, kCageCornerY);
    const std::size_t centre = pixelIndex(kNearX, kNearY);
    EXPECT_NEAR(1.f, smoothOff[corner * 4 + 3], 1e-3f);
    EXPECT_LT(smoothOn[corner * 4 + 3], 0.5f);
    EXPECT_NEAR(1.f, smoothOn[centre * 4 + 3], 1e-3f);
    EXPECT_LT(coverage(smoothOn), 0.95 * coverage(smoothOff));

    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    std::size_t alphaDiffers = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        alphaDiffers += (std::fabs(smoothOff[p * 4 + 3] - noneOff[p * 4 + 3]) > kChannelTolerance) ? 1 : 0;
    }
    EXPECT_EQ(0u, alphaDiffers);
    EXPECT_EQ(0u, differingPixels(noneOff, noneOn));
    EXPECT_GT(differingPixels(smoothOff, smoothOn), (std::size_t)(kDifferingFraction * (double)pixels));
}

// A Loop mesh renders as Catmull-Clark, with a warning that names it. Cycles' warnings go to the
// console only.
TEST_F(USDRenderCyclesSubdivisionTest, LoopRendersAsCatmullClarkWithAWarning)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::vector<float> smooth, loop;
    ASSERT_TRUE(renderStage(subdivisionCube("Cube", "catmullClark"), on(), &smooth));
    WarningCollector warnings;
    ASSERT_TRUE(renderStage(subdivisionCube("Cube", "loop"), on(), &loop));

    EXPECT_TRUE(warnings.any("/World/Cube", "Loop"));
    const std::size_t corner = pixelIndex(kCageCornerX, kCageCornerY);
    EXPECT_LT(loop[corner * 4 + 3], 0.5f);
    EXPECT_EQ(0u, differingPixels(smooth, loop));
}

// A coarse dicing rate renders the limit surface in fewer, larger facets than a fine one.
TEST_F(USDRenderCyclesSubdivisionTest, DicingRateSetsTheFacetSize)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string cube = subdivisionCube("Cube", "catmullClark");
    std::map<std::string, PXR_NS::VtValue> fine, coarse;
    fine["natron:dicingRate"] = PXR_NS::VtValue(0.5f);
    coarse["natron:dicingRate"] = PXR_NS::VtValue(8.f);
    std::vector<float> fineRgba, coarseRgba, defaultRgba;
    ASSERT_TRUE(renderStage(cube, on(fine), &fineRgba));
    ASSERT_TRUE(renderStage(cube, on(coarse), &coarseRgba));
    ASSERT_TRUE(renderStage(cube, on(), &defaultRgba));

    EXPECT_GT(differingPixels(fineRgba, coarseRgba), 0u);
    // The coarse surface is a polygon inside the smooth one, so it covers less.
    EXPECT_LT(coverage(coarseRgba), coverage(fineRgba));
    EXPECT_LE(differingPixels(fineRgba, defaultRgba), differingPixels(coarseRgba, defaultRgba));
}

// A dicing rate changed on a live engine dices its subdivided mesh again on that engine, with no
// dirtying Hydra rejects under a scene index. Natron makes an engine again under changed settings,
// so only a test changes them on a live one. The renders go to HydraRender directly, under one
// thread count: a node's render asks for as many threads as the pool has free, and a count other
// than its engine's makes that Cycles engine again.
TEST_F(USDRenderCyclesSubdivisionTest, ALiveDicingRateChangeRedicesOnTheSameEngine)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> fine, coarse;
    fine["natron:dicingRate"] = PXR_NS::VtValue(0.5f);
    coarse["natron:dicingRate"] = PXR_NS::VtValue(8.f);
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    NodePtr node = subdivisionGraph(subdivisionCube("Cube", "catmullClark"), on(fine), &reader);
    ASSERT_TRUE(node != nullptr);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &owner, &request));
    HydraRender::Result fineRender, coarseRender;
    std::string fineErrors, coarseErrors, error;
    {
        const CyclesTestUtils::CodingErrors errors;
        ASSERT_TRUE(HydraRender::render(request, &fineRender, &error)) << error;
        fineErrors = errors.text();
    }
    ASSERT_TRUE(fineRender.trace.converged);
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    setCyclesSettings(on(coarse));
    ASSERT_TRUE(HydraRender::setEngineSetting(&owner, "natron:dicingRate", coarse["natron:dicingRate"]));
    {
        const CyclesTestUtils::CodingErrors errors;
        ASSERT_TRUE(HydraRender::render(request, &coarseRender, &error)) << error;
        coarseErrors = errors.text();
    }
    const std::uint64_t rebuilds = HydraRender::getEngineBuildCount() - builds;
    HydraRender::releaseAllCpuEngines();

    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(fineErrors)) << fineErrors;
    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(coarseErrors)) << coarseErrors;
    // A fresh engine is a settings or thread-count rebuild; a remake is a restart Cycles never showed.
    EXPECT_FALSE(coarseRender.trace.freshEngine);
    EXPECT_EQ(0, coarseRender.trace.remakes);
    EXPECT_TRUE(coarseRender.trace.watched);
    EXPECT_TRUE(coarseRender.trace.converged);
    EXPECT_EQ(0u, rebuilds);
    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    ASSERT_EQ(pixels * 4, fineRender.rgba.size());
    ASSERT_EQ(pixels * 4, coarseRender.rgba.size());
    EXPECT_GT(differingPixels(fineRender.rgba, coarseRender.rgba), 0u);
    // The coarse surface is a polygon inside the smooth one, so it covers less.
    EXPECT_LT(coverage(coarseRender.rgba), coverage(fineRender.rgba));
}

// A cycles:max_level primvar of 1 coarsens its own mesh only, and cycles:dicing_rate scales the
// rate of its own mesh only.
TEST_F(USDRenderCyclesSubdivisionTest, PrimvarsOverrideOneMesh)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string left = subdivisionCube("Left", "catmullClark", 0.5, -1.2);
    const std::string right = subdivisionCube("Right", "catmullClark", 0.5, 1.2);
    const std::string capped = subdivisionCube("Right", "catmullClark", 0.5, 1.2, "        int primvars:cycles:max_level = 1 (\n            interpolation = \"constant\"\n        )\n");
    const std::string scaled = subdivisionCube("Right", "catmullClark", 0.5, 1.2, "        float primvars:cycles:dicing_rate = 16 (\n            interpolation = \"constant\"\n        )\n");
    std::vector<float> both, cappedRgba, scaledRgba;
    ASSERT_TRUE(renderStage(left + right, on(), &both));
    ASSERT_TRUE(renderStage(left + capped, on(), &cappedRgba));
    ASSERT_TRUE(renderStage(left + scaled, on(), &scaledRgba));

    const int half = kSize / 2;
    for (const std::vector<float>* overridden : { &cappedRgba, &scaledRgba }) {
        EXPECT_NEAR(coverage(both, 0, half), coverage(*overridden, 0, half), 0.5);
        EXPECT_LT(coverage(*overridden, half, kSize), coverage(both, half, kSize) - 1.);
    }
}

// Dicing as seen from a camera far behind the render camera coarsens what the render camera sees.
TEST_F(USDRenderCyclesSubdivisionTest, AFarDicingCameraCoarsensTheMesh)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string cube = subdivisionCube("Cube", "catmullClark");
    std::map<std::string, PXR_NS::VtValue> far;
    far["natron:dicingCamera"] = PXR_NS::VtValue(std::string("/World/FarCam"));
    std::vector<float> nearRgba, farRgba;
    ASSERT_TRUE(renderStage(cube, on(), &nearRgba));
    ASSERT_TRUE(renderStage(cube, on(far), &farRgba));

    EXPECT_GT(differingPixels(nearRgba, farRgba), 0u);
    EXPECT_LT(coverage(farRgba), coverage(nearRgba));
}

// USDRender's Subdivision Surfaces knob subdivides a Catmull-Clark cube, and its Dicing Rate knob
// changes the result.
TEST_F(USDRenderCyclesSubdivisionTest, KnobsSubdivideAndDice)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const QString file = _dir.path() + QString::fromUtf8("/knobs.usda");
    ASSERT_TRUE(_dir.isValid());
    ASSERT_TRUE(writeSubdivisionStage(file, subdivisionCube("Cube", "catmullClark")));
    NodePtr node = createGraph(nullptr, file.toStdString().c_str());
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobBool* subdivide = dynamic_cast<KnobBool*>(settings->knob(kRenderDelegateCyclesId, "natron:subdivisionSurfaces").get());
    KnobDouble* rate = dynamic_cast<KnobDouble*>(settings->knob(kRenderDelegateCyclesId, "natron:dicingRate").get());
    ASSERT_TRUE(subdivide != nullptr);
    ASSERT_TRUE(rate != nullptr);
    EXPECT_FALSE(subdivide->getValue());
    EXPECT_FALSE(rate->isEnabled(0));

    std::vector<RenderedPlane> cage, smooth, coarse;
    ASSERT_TRUE(renderAll(node, &cage));
    subdivide->setValue(true);
    EXPECT_TRUE(rate->isEnabled(0));
    ASSERT_TRUE(renderAll(node, &smooth));
    rate->setValue(8.);
    ASSERT_TRUE(renderAll(node, &coarse));

    const std::size_t corner = pixelIndex(kCageCornerX, kCageCornerY);
    EXPECT_NEAR(1.f, cage[0].pixels[corner * 4 + 3], 1e-3f);
    EXPECT_LT(smooth[0].pixels[corner * 4 + 3], 0.5f);
    EXPECT_GT(differingPixels(smooth[0].pixels, coarse[0].pixels), 0u);
}

namespace {
// Usda text for a strip of two quads facing the camera, each two units wide and high, the left one
// over x in [-2, 0] and the right one over [0, 2], with extra text in its body.
std::string
subdivisionStrip(const std::string& extra = std::string())
{
    return std::string("    def Mesh \"Strip\"\n    {\n"
                       "        uniform token subdivisionScheme = \"catmullClark\"\n"
                       "        int[] faceVertexCounts = [4, 4]\n"
                       "        int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                       "        point3f[] points = [(-2, -1, 0), (0, -1, 0), (2, -1, 0), (-2, 1, 0), (0, 1, 0), (2, 1, 0)]\n"
                       "        color3f[] primvars:displayColor = [(0.8, 0.8, 0.8)]\n")
        + extra + "    }\n";
}
} // anon namespace

// A subdivided mesh leaves its hole faces undrawn and draws the others as it would without them.
TEST_F(USDRenderCyclesSubdivisionTest, AHoleFaceIsNotDrawn)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::vector<float> whole, holed;
    ASSERT_TRUE(renderStage(subdivisionStrip(), on(), &whole));
    ASSERT_TRUE(renderStage(subdivisionStrip("        int[] holeIndices = [1]\n"), on(), &holed));

    // Columns well inside the left quad, which spans about 11 to 32, and the right, 32 to 53.
    const double wholeLeft = coverage(whole, 14, 28);
    const double wholeRight = coverage(whole, 36, 50);
    EXPECT_GT(wholeLeft, 100.);
    EXPECT_GT(wholeRight, 100.);
    EXPECT_NEAR(wholeLeft, coverage(holed, 14, 28), 0.02 * wholeLeft);
    EXPECT_LT(coverage(holed, 36, 50), 0.02 * wholeRight);
}

// The authored boundary rule reaches the subdivision. The default sharpens the strip's corners, so
// it covers out to its ends; "edgeOnly" rounds them, pulling the ends in; "none" leaves every face
// on the boundary, which is all of the strip's, undrawn.
TEST_F(USDRenderCyclesSubdivisionTest, TheBoundaryRuleShapesTheEdges)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::vector<float> corners, edgeOnly, none;
    ASSERT_TRUE(renderStage(subdivisionStrip(), on(), &corners));
    ASSERT_TRUE(renderStage(subdivisionStrip("        uniform token interpolateBoundary = \"edgeOnly\"\n"), on(), &edgeOnly));
    ASSERT_TRUE(renderStage(subdivisionStrip("        uniform token interpolateBoundary = \"none\"\n"), on(), &none));

    // The strip spans about columns 11 to 53; 11 to 16 hold its left end.
    const double whole = coverage(corners);
    const double cornersEnd = coverage(corners, 11, 17);
    ASSERT_GT(whole, 100.);
    ASSERT_GT(cornersEnd, 20.);
    EXPECT_LT(coverage(edgeOnly, 11, 17), 0.8 * cornersEnd);
    EXPECT_GT(coverage(edgeOnly), 0.5 * whole);
    EXPECT_LT(coverage(none), 0.1 * whole);
}

// Cycles dices in pixel space as seen from the camera, so a mesh diced from far away is diced
// again when the camera comes close: an engine that rendered the far view first renders the near
// one as a fresh engine does, not as the mesh diced from the far camera looks from near.
TEST_F(USDRenderCyclesSubdivisionTest, MovingTheCameraDicesAgain)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const QString file = _dir.path() + QString::fromUtf8("/moving.usda");
    ASSERT_TRUE(_dir.isValid());
    ASSERT_TRUE(writeSubdivisionStage(file, subdivisionCube("Cube", "catmullClark")));
    std::map<std::string, PXR_NS::VtValue> settings = fixedSampling(16);
    settings["natron:subdivisionSurfaces"] = PXR_NS::VtValue(true);
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    HydraRender::releaseAllCpuEngines();
    NodePtr reader;
    NodePtr node = createGraph(&reader, file.toStdString().c_str());
    ASSERT_TRUE(bool(node));

    static const int reused = 0;
    static const int fresh = 1;
    static const int farDiced = 2;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &reused, &request));
    const PXR_NS::GfFrustum nearView = request.frustum;
    request.frustum.SetPosition(PXR_NS::GfVec3d(0., 0., 400.));
    HydraRender::Result farRender;
    std::string error;
    ASSERT_TRUE(HydraRender::render(request, &farRender, &error)) << error;

    request.frustum = nearView;
    HydraRender::Result moved;
    ASSERT_TRUE(HydraRender::render(request, &moved, &error)) << error;
    request.owner = &fresh;
    HydraRender::Result reference;
    ASSERT_TRUE(HydraRender::render(request, &reference, &error)) << error;

    settings["natron:dicingCamera"] = PXR_NS::VtValue(std::string("/World/FarCam"));
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    request.owner = &farDiced;
    HydraRender::Result stale;
    ASSERT_TRUE(HydraRender::render(request, &stale, &error)) << error;

    const std::size_t pixels = (std::size_t)kSize * (std::size_t)kSize;
    ASSERT_EQ(pixels * 4, moved.rgba.size());
    ASSERT_EQ(pixels * 4, reference.rgba.size());
    ASSERT_EQ(pixels * 4, stale.rgba.size());
    const double staleGap = coverage(reference.rgba) - coverage(stale.rgba);
    ASSERT_GT(staleGap, 1.) << "dicing from the far camera does not coarsen the near view";
    EXPECT_LT(std::fabs(coverage(reference.rgba) - coverage(moved.rgba)), 0.25 * staleGap);
    EXPECT_LE((double)differingPixels(moved.rgba, reference.rgba), kDifferingFraction * (double)pixels);
}

namespace {
// Two assets, each a payload holding a unit cube, left and right of the centre of /World/Cam's view.
class PayloadPair {
public:
    PayloadPair()
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("usdrender_payload_pair_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _dir = std::filesystem::canonical(_dir);
        for (const char* side : { "left", "right" }) {
            std::ofstream asset((_dir / (std::string(side) + ".usda")).string());
            asset << "#usda 1.0\n(\n    defaultPrim = \"Asset\"\n)\ndef Xform \"Asset\"\n{\n    def Cube \"Geo\"\n    {\n        double size = 1\n    }\n}\n";
        }
        std::ofstream root(rootPath());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\ndef Xform \"World\"\n{\n"
             << "    def Xform \"Left\" (\n        prepend payload = @./left.usda@\n    )\n    {\n"
             << "        double3 xformOp:translate = (-1.5, 0, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
             << "    def Xform \"Right\" (\n        prepend payload = @./right.usda@\n    )\n    {\n"
             << "        double3 xformOp:translate = (1.5, 0, 0)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
             << "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 20.955\n"
             << "        float verticalAperture = 20.955\n        double3 xformOp:translate = (0, 0, 10)\n"
             << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
    }

    ~PayloadPair()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    std::string rootPath() const
    {
        return (_dir / "root.usda").string();
    }

private:
    std::filesystem::path _dir;
};

ScenePayload
evaluated(const NodePtr& node,
          const SceneEvaluationContext& context = SceneEvaluationContext())
{
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error)) << error;

    return payload;
}

// The prims a USDRender's primId plane shows, by the paths its metadata gives their ids.
std::set<std::string>
renderedPrims(const NodePtr& node,
              const RenderedPlane& primId)
{
    std::set<std::string> paths;
    NativeEffectBase* effect = dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
    EXPECT_TRUE(effect != nullptr);
    if (!effect) {
        return paths;
    }
    const ImageMetadata metadata = effect->getOutputMetadata(1., ViewIdx(0));
    std::set<std::uint32_t> ids;
    for (float value : primId.pixels) {
        if (bitsOf(value) != 0) {
            ids.insert(bitsOf(value));
        }
    }
    for (std::uint32_t id : ids) {
        char key[32];
        std::snprintf(key, sizeof(key), kUSDRenderMetadataPrimIdPrefix "%08x", id);
        const std::optional<std::string> path = metadata.getString(key);
        EXPECT_TRUE(path.has_value()) << key;
        if (path) {
            paths.insert(*path);
        }
    }

    return paths;
}

// The planes differing in any bit, by name.
std::vector<std::string>
differingPlanes(const std::vector<RenderedPlane>& a,
                const std::vector<RenderedPlane>& b)
{
    std::vector<std::string> names;
    for (std::size_t p = 0; p < std::max(a.size(), b.size()); ++p) {
        bool same = (p < a.size()) && (p < b.size()) && (a[p].pixels.size() == b[p].pixels.size());
        for (std::size_t i = 0; same && (i < a[p].pixels.size()); ++i) {
            same = bitsOf(a[p].pixels[i]) == bitsOf(b[p].pixels[i]);
        }
        if (!same) {
            names.push_back((p < a.size()) ? a[p].layer.getLayerID() : std::to_string(p));
        }
    }

    return names;
}
} // anon namespace

// A viewer's Cycles render alive in the same process, its draw rules boxing the card and hiding
// every light, leaves USDRender's planes bit for bit as they are with no viewer: the draw filter,
// and the headlight that stands in for hidden lights, belong to the viewer's engine alone.
TEST_F(USDRenderCyclesTest, AViewersDrawRulesLeaveTheRenderAsItIs)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr reader;
    NodePtr node = createGraph(&reader, kNormalMapFixture);
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> alone;
    ASSERT_TRUE(renderAll(node, &alone));
    // The render beside the viewer builds its engine while the viewer's lives.
    HydraRender::releaseAllCpuEngines();
    ASSERT_EQ(0u, HydraRender::getCpuEngineCount());

    LiveViewerRender viewer;
    SceneDrawFilter::Rules rules;
    rules[PXR_NS::SdfPath("/World/Card")] = SceneDrawFilter::eRuleHide;
    rules[PXR_NS::SdfPath("/World/Sun")] = SceneDrawFilter::eRuleHidden;
    ASSERT_TRUE(viewer.start(evaluated(reader), kCamera, kSize, rules));
    ASSERT_TRUE(viewer.waitUntilDone());
    EXPECT_TRUE(viewer.pickedPrims().empty()) << "the viewer's rules do not reach its render";

    std::vector<RenderedPlane> beside;
    ASSERT_TRUE(renderAll(node, &beside));
    EXPECT_TRUE(viewer.render().getStatus().active);
    const std::vector<std::string> differing = differingPlanes(alone, beside);
    EXPECT_TRUE(differing.empty()) << differing.size() << " planes differ with a viewer alive, the first " << (differing.empty() ? std::string() : differing.front());
    EXPECT_EQ(renderedPrims(node, alone[2]), (std::set<std::string> { "/World/Card" }));
}

// A viewer's stage with nothing loaded, then every payload loaded and Render Everything on, holds the
// prims USDRender's stage of the default evaluation context does, and its Cycles render shows the
// prims USDRender's does, although its rules box one asset and hide the other.
TEST_F(USDRenderCyclesTest, RenderEverythingMatchesTheRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    PayloadPair assets;
    NodePtr reader;
    NodePtr node = createGraph(&reader, assets.rootPath().c_str());
    ASSERT_TRUE(bool(node));
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes));
    const std::set<std::string> rendered = renderedPrims(node, planes[2]);
    EXPECT_EQ((std::set<std::string> { "/World/Left/Geo", "/World/Right/Geo" }), rendered);
    const std::set<std::string> renderStage = LiveViewerRender::primsOf(SceneOps::compose(evaluated(reader)));
    EXPECT_EQ(1u, renderStage.count("/World/Left/Geo"));

    LiveViewerRender viewer(PXR_NS::UsdStage::LoadNone);
    const U64 contextId = SceneEvaluationContext::makeId();
    SceneDrawFilter::Rules rules;
    rules[PXR_NS::SdfPath("/World/Left")] = SceneDrawFilter::eRuleHide;
    rules[PXR_NS::SdfPath("/World/Right")] = SceneDrawFilter::eRuleHidden;
    ASSERT_TRUE(viewer.start(evaluated(reader, SceneEvaluationContext(contextId, viewer.stage().getLoadSet())), kCamera, kSize, rules));
    ASSERT_TRUE(viewer.waitUntilDone());
    EXPECT_TRUE(viewer.pickedPrims().empty());
    EXPECT_NE(renderStage, viewer.stagePrims()) << "the viewer's stage loaded payloads nobody asked for";

    // Render Everything, as the viewer turns it on: every payload asked for, then drawn regardless.
    const std::uint64_t restarts = viewer.render().getRestartCount();
    viewer.stage().requestLoad({ PXR_NS::SdfPath::AbsoluteRootPath() }, true);
    const SceneStage::LockedSection locked = [&viewer](const std::function<void()>& section) {
        std::lock_guard<std::mutex> lock(viewer.stageLock());
        section();
    };
    ASSERT_TRUE(viewer.stage().serviceLoads(locked, locked));
    SceneLoadSetPtr loadSet;
    {
        std::lock_guard<std::mutex> lock(viewer.stageLock());
        loadSet = viewer.stage().getLoadSet();
    }
    viewer.sync(evaluated(reader, SceneEvaluationContext(contextId, loadSet)));
    viewer.render().setRenderEverything(true);
    viewer.render().invalidate();
    ASSERT_TRUE(viewer.waitUntilDone(restarts));

    EXPECT_EQ(renderStage, viewer.stagePrims());
    EXPECT_EQ(rendered, viewer.pickedPrims());
}

/*
 * A Natron image on a card's material, through Cycles. Rendered off the main thread, where renders
 * run outside the tests: LiveTextureStore::prepare refuses the main thread, which is what the case
 * for a missing texture relies on. The project format keeps each image far below Docker's 64 MB
 * /dev/shm.
 */
class USDRenderCyclesLiveTextureTest
    : public USDRenderCyclesTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "liveTexture", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        LiveTextureStore::instance().clear();
        USDRenderCyclesTest::TearDown();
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
        if (!selectRenderer(renderer, kRenderDelegateCyclesId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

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

    // A quad whose texture coordinates run 0 to 2 in u, so its left half shows tile 1001 and its
    // right half tile 1002, bound to /Live.
    static bool writeUdimQuad(const std::string& path)
    {
        std::ofstream file(path.c_str());

        file << "#usda 1.0\n"
                "(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                "def Mesh \"Quad\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                "    int[] faceVertexCounts = [4]\n"
                "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "    point3f[] points = [(-1.5, -0.5, 0), (1.5, -0.5, 0), (1.5, 0.5, 0), (-1.5, 0.5, 0)]\n"
                "    texCoord2f[] primvars:st = [(0, 0), (2, 0), (2, 1), (0, 1)] (\n        interpolation = \"vertex\"\n    )\n"
                "    uniform token subdivisionScheme = \"none\"\n"
                "    rel material:binding = </Live>\n"
                "}\n";

        return bool(file);
    }

    // A quad like writeUdimQuad()'s bound instead to a material of its own layer, which shows the
    // UDIM file texturePath, as written, as its emission.
    static bool writeQuadWithUdimFile(const std::string& path,
                                      const std::string& texturePath)
    {
        std::ofstream file(path.c_str());

        file << "#usda 1.0\n"
                "(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                "def Mesh \"Quad\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                "    int[] faceVertexCounts = [4]\n"
                "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "    point3f[] points = [(-1.5, -0.5, 0), (1.5, -0.5, 0), (1.5, 0.5, 0), (-1.5, 0.5, 0)]\n"
                "    texCoord2f[] primvars:st = [(0, 0), (2, 0), (2, 1), (0, 1)] (\n        interpolation = \"vertex\"\n    )\n"
                "    uniform token subdivisionScheme = \"none\"\n"
                "    rel material:binding = </Saved>\n"
                "}\n"
                "def Material \"Saved\"\n{\n"
                "    token outputs:surface.connect = </Saved/Surface.outputs:surface>\n"
                "    def Shader \"Surface\"\n    {\n"
                "        uniform token info:id = \"UsdPreviewSurface\"\n"
                "        color3f inputs:diffuseColor = (0, 0, 0)\n"
                "        float inputs:metallic = 0\n"
                "        float inputs:roughness = 1\n"
                "        int inputs:useSpecularWorkflow = 1\n"
                "        color3f inputs:specularColor = (0, 0, 0)\n"
                "        color3f inputs:emissiveColor.connect = </Saved/Texture.outputs:rgb>\n"
                "        token outputs:surface\n"
                "    }\n"
                "    def Shader \"Texture\"\n    {\n"
                "        uniform token info:id = \"UsdUVTexture\"\n"
                "        asset inputs:file = @"
             << texturePath
             << "@\n"
                "        token inputs:sourceColorSpace = \"auto\"\n"
                "        float2 inputs:st.connect = </Saved/St.outputs:result>\n"
                "        float3 outputs:rgb\n"
                "    }\n"
                "    def Shader \"St\"\n    {\n"
                "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                "        string inputs:varname = \"st\"\n"
                "        float2 outputs:result\n"
                "    }\n"
                "}\n";

        return bool(file);
    }

    // source on an emissive material over the quad of writeUdimQuad(), seen by Cycles from 5 units.
    // With no source, the material reads the file texturePath instead, and with neither it has no
    // texture.
    Graph createUdimGraph(const NodePtr& source,
                          const std::string& quadPath,
                          const std::string& texturePath = std::string())
    {
        Graph graph;
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEMISSIVEMATERIAL));
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!material || !reader || !camera || !merge || !settings || !render) {
            ADD_FAILURE() << "a node is not registered";

            return graph;
        }
        KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
        KnobFile* texture = knob<KnobFile>(material, kUSDEmissiveMaterialParamEmissiveTexture);
        KnobBool* useAlpha = knob<KnobBool>(material, kUSDEmissiveMaterialParamUseAlpha);
        KnobDouble* translate = knob<KnobDouble>(camera, kSceneParamTranslate);
        KnobChoice* renderer = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!file || !texture || !useAlpha || !translate || !renderer) {
            ADD_FAILURE() << "a knob is missing";

            return graph;
        }
        file->setValue(quadPath);
        if (!source && !texturePath.empty()) {
            texture->setValue(texturePath);
        }
        setPrimPath(material, "/Live");
        useAlpha->setValue(false);
        setPrimPath(camera, "/Cam");
        translate->setValue(5., ViewSpec::all(), 2);
        if (!selectRenderer(renderer, kRenderDelegateCyclesId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return graph;
        }
        if (source) {
            connectNodes(source, material, kUSDEmissiveMaterialInputEmissive, true);
        }
        connectNodes(reader, merge, 0, true);
        connectNodes(material, merge, 1, true);
        connectNodes(camera, merge, 2, true);
        connectNodes(merge, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, "/Cam", kSize, kSize)) {
            return graph;
        }
        graph.material = material;
        graph.merge = merge;
        graph.render = render;

        return graph;
    }

    // A small opaque EXR of one colour, a tile of a UDIM file set.
    static bool writeTileExr(const std::string& path,
                             float r,
                             float g,
                             float b)
    {
        const int size = 4;
        std::vector<float> pixels(std::size_t(size) * size * 4);
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i + 0] = r;
            pixels[i + 1] = g;
            pixels[i + 2] = b;
            pixels[i + 3] = 1.f;
        }
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
        if (!out) {
            ADD_FAILURE() << OIIO::geterror();

            return false;
        }
        const OIIO::ImageSpec spec(size, size, 4, OIIO::TypeDesc::FLOAT);
        const bool written = out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data());
        const bool closed = out->close();
        EXPECT_TRUE(written && closed) << out->geterror();

        return written && closed;
    }

    /*
     * The mean colour over the pixels of the quad from from to to across its width, 0 being its left
     * edge, and how many there are. The quad is what is brighter than the black around it.
     */
    static int meanAcrossQuad(const RenderedPlane& plane,
                              double from,
                              double to,
                              std::array<double, 3>* mean)
    {
        const auto covered = [&plane](int x, int y) {
            const std::size_t i = (std::size_t(y) * kSize + x) * 4;

            return std::max({ plane.pixels[i], plane.pixels[i + 1], plane.pixels[i + 2] }) > 0.5f;
        };
        int left = kSize;
        int right = -1;
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                if (covered(x, y)) {
                    left = std::min(left, x);
                    right = std::max(right, x);
                }
            }
        }
        *mean = { 0., 0., 0. };
        if (right - left < 16) {
            return 0;
        }
        int count = 0;
        for (int y = 0; y < kSize; ++y) {
            for (int x = left; x <= right; ++x) {
                const double across = (x - left + 0.5) / double(right - left + 1);
                if (!covered(x, y) || (across < from) || (across > to)) {
                    continue;
                }
                const std::size_t i = (std::size_t(y) * kSize + x) * 4;
                for (int k = 0; k < 3; ++k) {
                    (*mean)[k] += plane.pixels[i + k];
                }
                ++count;
            }
        }
        for (int k = 0; (k < 3) && count; ++k) {
            (*mean)[k] /= count;
        }

        return count;
    }
};

TEST_F(USDRenderCyclesLiveTextureTest, AConstantOnACardRendersItsColour)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const Graph graph = createLiveTextureGraph(createConstant(0., 0.5, 0.), true);
    ASSERT_TRUE(bool(graph.render));

    const std::array<double, 4> centre = centreAtFrame(graph.render, 1.);
    EXPECT_NEAR(0.5, centre[1], 0.05);
    EXPECT_LT(centre[0], 0.05);
    EXPECT_LT(centre[2], 0.05);
    EXPECT_FALSE(graph.render->hasPersistentMessage()) << messageOf(graph.render);
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

TEST_F(USDRenderCyclesLiveTextureTest, AnAnimatedRampFollowsTheFrame)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const Graph graph = createLiveTextureGraph(createAnimatedRamp(), true);
    ASSERT_TRUE(bool(graph.render));

    const std::array<double, 4> first = centreAtFrame(graph.render, 1.);
    const std::array<double, 4> tenth = centreAtFrame(graph.render, 10.);
    EXPECT_GT(first[0], 5. * first[1]) << first[0] << ", " << first[1];
    EXPECT_GT(tenth[1], 5. * tenth[0]) << tenth[0] << ", " << tenth[1];
}

// A source's texture is missing here because the main thread does not prepare it.
TEST_F(USDRenderCyclesLiveTextureTest, AMissingTextureShowsMagentaAndWarnsOfItsSource)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(graph.render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), colourPlane(), &planes, &error, false)) << error;
    ASSERT_EQ(1u, planes.size());
    const std::array<double, 4> centre = centreOf(planes[0]);
    EXPECT_NEAR(kLiveTextureMissingColour[0], centre[0], 0.1) << centre[0] << ", " << centre[1] << ", " << centre[2];
    EXPECT_NEAR(kLiveTextureMissingColour[1], centre[1], 0.05);
    EXPECT_NEAR(kLiveTextureMissingColour[2], centre[2], 0.1);
    ASSERT_TRUE(graph.material->hasPersistentMessage());
    EXPECT_NE(std::string::npos, messageOf(graph.material).find(constant->getFullyQualifiedName())) << messageOf(graph.material);
}

TEST_F(USDRenderCyclesLiveTextureTest, DeletingTheSourceShowsMagentaAndWarnsOfIt)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));
    const std::string name = constant->getFullyQualifiedName();
    constant->destroyNode(true, false);
    constant.reset();

    const std::array<double, 4> centre = centreAtFrame(graph.render, 1.);
    EXPECT_NEAR(kLiveTextureMissingColour[0], centre[0], 0.1) << centre[0] << ", " << centre[1] << ", " << centre[2];
    EXPECT_NEAR(kLiveTextureMissingColour[1], centre[1], 0.05);
    EXPECT_NEAR(kLiveTextureMissingColour[2], centre[2], 0.1);
    ASSERT_TRUE(graph.material->hasPersistentMessage());
    EXPECT_NE(std::string::npos, messageOf(graph.material).find(name)) << messageOf(graph.material);
}

TEST_F(USDRenderCyclesLiveTextureTest, UndoingTheDeletionRestoresTheTexture)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));

    // What the delete commands' redo and undo do, with the same arguments.
    const NodesList outputs(1, graph.material);
    constant->deactivate(outputs, false, false, true, false);
    constant->notifyOutputsOfDeletion();
    const std::array<double, 4> missing = centreAtFrame(graph.render, 1.);
    EXPECT_NEAR(kLiveTextureMissingColour[0], missing[0], 0.1) << missing[0] << ", " << missing[1] << ", " << missing[2];
    EXPECT_NEAR(kLiveTextureMissingColour[1], missing[1], 0.05);

    constant->activate(outputs, false, false);
    const std::array<double, 4> restored = centreAtFrame(graph.render, 1.);
    EXPECT_LT(restored[0], 0.05) << restored[0] << ", " << restored[1] << ", " << restored[2];
    EXPECT_NEAR(1., restored[1], 0.1);
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

// Disconnecting is not deleting: the input is cleared, and the material shows its own colour.
TEST_F(USDRenderCyclesLiveTextureTest, DisconnectingTheSourceLeavesTheMaterialsOwnColour)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0., 1., 0.);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));
    KnobColor* own = knob<KnobColor>(graph.material, kUSDEmissiveMaterialParamEmissiveColor);
    ASSERT_TRUE(own != nullptr);
    own->setValue(0.5, ViewSpec::all(), 0);
    own->setValue(0., ViewSpec::all(), 1);
    own->setValue(0., ViewSpec::all(), 2);
    ignore_result(graph.material->disconnectInput(kUSDEmissiveMaterialInputEmissive));

    const std::array<double, 4> centre = centreAtFrame(graph.render, 1.);
    EXPECT_NEAR(0.5, centre[0], 0.05);
    EXPECT_LT(centre[1], 0.05);
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

// A half-covered texture's alpha reaches opacity, seen as a card behind showing through.
TEST_F(USDRenderCyclesLiveTextureTest, ALiveTexturesAlphaIsTheOpacity)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0.5, 0., 0., 0.5);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));
    NodePtr backMaterial = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEMISSIVEMATERIAL));
    NodePtr backCard = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(backMaterial && backCard);
    setPrimPath(backMaterial, "/Blue");
    setPrimPath(backCard, "/Back");
    KnobDouble* translate = knob<KnobDouble>(backCard, kSceneParamTranslate);
    KnobColor* blue = knob<KnobColor>(backMaterial, kUSDEmissiveMaterialParamEmissiveColor);
    ASSERT_TRUE(translate && blue);
    translate->setValue(-1., ViewSpec::all(), 2);
    blue->setValue(0., ViewSpec::all(), 0);
    blue->setValue(0., ViewSpec::all(), 1);
    blue->setValue(1., ViewSpec::all(), 2);
    connectNodes(backMaterial, backCard, 0, true);
    connectNodes(backCard, graph.merge, 3, true);

    const std::array<double, 4> half = centreAtFrame(graph.render, 1.);
    EXPECT_GT(half[0], 0.1);
    EXPECT_GT(half[2], 0.2);

    knob<KnobColor>(constant, kConstantParamColor)->setValue(1., ViewSpec::all(), 3);
    const std::array<double, 4> opaque = centreAtFrame(graph.render, 1.);
    EXPECT_LT(opaque[2], 0.05);
}

// With the alpha unused the colour is the texture's straight colour, as Storm shows it, not darkened by
// the alpha.
TEST_F(USDRenderCyclesLiveTextureTest, AnUnusedAlphaLeavesTheColourStraight)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr constant = createConstant(0.5, 0., 0., 0.5);
    const Graph graph = createLiveTextureGraph(constant, true);
    ASSERT_TRUE(bool(graph.render));
    KnobBool* useAlpha = knob<KnobBool>(graph.material, kUSDEmissiveMaterialParamUseAlpha);
    ASSERT_TRUE(useAlpha != nullptr);
    useAlpha->setValue(false);

    const std::array<double, 4> half = centreAtFrame(graph.render, 1.);
    KnobColor* color = knob<KnobColor>(constant, kConstantParamColor);
    color->setValue(1., ViewSpec::all(), 0);
    color->setValue(1., ViewSpec::all(), 3);
    const std::array<double, 4> opaque = centreAtFrame(graph.render, 1.);
    ASSERT_GT(opaque[0], 0.5);
    EXPECT_NEAR(opaque[0], half[0], 0.05 * opaque[0]) << "half-covered " << half[0] << ", opaque " << opaque[0];
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
}

TEST_F(USDRenderCyclesLiveTextureTest, ALiveNormalMapBendsTheLighting)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const NodePtr normal = createConstant(0.5, 0.5, 1.);
    const Graph graph = createLiveTextureGraph(createConstant(1., 1., 1.), false);
    ASSERT_TRUE(bool(graph.render));
    connectNodes(normal, graph.material, kUSDPreviewSurfaceInputNormal, true);

    const std::array<double, 4> flat = centreAtFrame(graph.render, 1.);
    ASSERT_GT(flat[0], 0.05);

    // Tipped most of the way off the camera's axis, and so off the default light's.
    KnobColor* color = knob<KnobColor>(normal, kConstantParamColor);
    color->setValue(1., ViewSpec::all(), 0);
    color->setValue(0.5, ViewSpec::all(), 2);
    const std::array<double, 4> bent = centreAtFrame(graph.render, 1.);
    EXPECT_LT(bent[0], 0.8 * flat[0]) << "flat " << flat[0] << ", bent " << bent[0];
}

TEST_F(USDRenderCyclesLiveTextureTest, MatchesReferenceRender)
{
    if (!cyclesOrSkip()) {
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
    const Graph graph = createLiveTextureGraph(ramp, true);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    matchGolden(planes[0], "CyclesLiveTexture");
}

// A Constant whose red is 1 only in tile 1002 and green only in tile 1001, declared a two-tile UDIM
// set by a MetadataModify.
TEST_F(USDRenderCyclesLiveTextureTest, EveryTileOfAUdimLiveTextureShows)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string quadPath = tmp.path().toStdString() + "/quad.usda";
    ASSERT_TRUE(writeUdimQuad(quadPath));
    NodePtr constant = createConstant(0., 0., 0.);
    NodePtr modify = createNode(QString::fromUtf8(PLUGINID_NATRON_METADATAMODIFY));
    ASSERT_TRUE(constant && modify);
    KnobColor* color = knob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(color != nullptr);
    ASSERT_NO_THROW(color->setExpression(0, "1 if (udim.tile or 0) == 1002 else 0", false, true));
    ASSERT_NO_THROW(color->setExpression(1, "1 if (udim.tile or 0) == 1001 else 0", false, true));
    ASSERT_TRUE(declareUdimTiles(modify, "1001,1002"));
    connectNodes(constant, modify, 0, true);
    const Graph graph = createUdimGraph(modify, quadPath);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
    std::array<double, 3> first;
    std::array<double, 3> second;
    ASSERT_GT(meanAcrossQuad(planes[0], 0.15, 0.4, &first), 20);
    ASSERT_GT(meanAcrossQuad(planes[0], 0.6, 0.85, &second), 20);
    EXPECT_GT(first[1], 0.9) << "u in 0 to 1 is tile 1001, green " << first[1];
    EXPECT_LT(first[0], 0.05);
    EXPECT_GT(second[0], 0.9) << "u in 1 to 2 is tile 1002, red " << second[0];
    EXPECT_LT(second[1], 0.05);
    matchGolden(planes[0], "CyclesUdimTiles");
}

TEST_F(USDRenderCyclesLiveTextureTest, AFailedUdimTileShowsMagentaAndWarns)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string quadPath = tmp.path().toStdString() + "/quad.usda";
    ASSERT_TRUE(writeUdimQuad(quadPath));
    registerUdimTilesTestEffectOnce();
    NodePtr tiles = createNode(QString::fromUtf8(kUdimTilesTestPluginID));
    ASSERT_TRUE(bool(tiles));
    UdimTilesTestEffect* effect = dynamic_cast<UdimTilesTestEffect*>(tiles->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    effect->setFailing(1002, true);
    const Graph graph = createUdimGraph(tiles, quadPath);
    ASSERT_TRUE(bool(graph.render));

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    std::array<double, 3> first;
    std::array<double, 3> second;
    ASSERT_GT(meanAcrossQuad(planes[0], 0.15, 0.4, &first), 20);
    ASSERT_GT(meanAcrossQuad(planes[0], 0.6, 0.85, &second), 20);
    // Tile 1001 holds its number less 1000 in red.
    EXPECT_GT(first[0], 0.9) << first[0] << ", " << first[1] << ", " << first[2];
    EXPECT_LT(first[1], 0.05);
    EXPECT_LT(first[2], 0.05);
    EXPECT_GT(second[0], 0.9) << second[0] << ", " << second[1] << ", " << second[2];
    EXPECT_LT(second[1], 0.05);
    EXPECT_GT(second[2], 0.9);
    ASSERT_TRUE(graph.material->hasPersistentMessage());
    EXPECT_NE(std::string::npos, messageOf(graph.material).find("UDIM tile 1002")) << messageOf(graph.material);
}

// Tile 1001 green and tile 1002 red, files on disk an emissive UsdPreviewSurface reads.
TEST_F(USDRenderCyclesLiveTextureTest, EveryTileOfAUdimFileShows)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    const std::string quadPath = dir + "/quad.usda";
    ASSERT_TRUE(writeUdimQuad(quadPath));
    ASSERT_TRUE(writeTileExr(dir + "/tile.1001.exr", 0.f, 1.f, 0.f));
    ASSERT_TRUE(writeTileExr(dir + "/tile.1002.exr", 1.f, 0.f, 0.f));
    const std::string pattern = dir + "/tile.<UDIM>.exr";
    QtWarningCollector warnings;
    const Graph graph = createUdimGraph(NodePtr(), quadPath, pattern);
    ASSERT_TRUE(graph.render != nullptr);

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    EXPECT_FALSE(graph.material->hasPersistentMessage()) << messageOf(graph.material);
    EXPECT_FALSE(warnings.any(pattern, "UDIM texture")) << warnings.all();
    std::array<double, 3> first;
    std::array<double, 3> second;
    ASSERT_GT(meanAcrossQuad(planes[0], 0.15, 0.4, &first), 20);
    ASSERT_GT(meanAcrossQuad(planes[0], 0.6, 0.85, &second), 20);
    EXPECT_GT(first[1], 0.9) << "u in 0 to 1 is tile 1001, green: " << first[0] << ", " << first[1] << ", " << first[2];
    EXPECT_LT(first[0], 0.05);
    EXPECT_LT(first[2], 0.05);
    EXPECT_GT(second[0], 0.9) << "u in 1 to 2 is tile 1002, red: " << second[0] << ", " << second[1] << ", " << second[2];
    EXPECT_LT(second[1], 0.05);
    EXPECT_LT(second[2], 0.05);
    matchGolden(planes[0], "CyclesUdimFile");
}

// A relative UDIM path in a saved layer finds the tiles next to that layer, not the working
// directory's.
TEST_F(USDRenderCyclesLiveTextureTest, ARelativeUdimFileInASavedLayerShows)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    const std::string quadPath = dir + "/quad.usda";
    const std::string relative = "./textures/tile.<UDIM>.exr";
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("textures")));
    ASSERT_TRUE(writeQuadWithUdimFile(quadPath, relative));
    ASSERT_TRUE(writeTileExr(dir + "/textures/tile.1001.exr", 0.f, 1.f, 0.f));
    ASSERT_TRUE(writeTileExr(dir + "/textures/tile.1002.exr", 1.f, 0.f, 0.f));
    QtWarningCollector warnings;
    const Graph graph = createUdimGraph(NodePtr(), quadPath);
    ASSERT_TRUE(graph.render != nullptr);

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    EXPECT_FALSE(warnings.any("tile.<UDIM>.exr", "UDIM texture")) << warnings.all();
    std::array<double, 3> first;
    std::array<double, 3> second;
    ASSERT_GT(meanAcrossQuad(planes[0], 0.15, 0.4, &first), 20);
    ASSERT_GT(meanAcrossQuad(planes[0], 0.6, 0.85, &second), 20);
    EXPECT_GT(first[1], 0.9) << "u in 0 to 1 is tile 1001, green: " << first[0] << ", " << first[1] << ", " << first[2];
    EXPECT_LT(first[0], 0.05);
    EXPECT_LT(first[2], 0.05);
    EXPECT_GT(second[0], 0.9) << "u in 1 to 2 is tile 1002, red: " << second[0] << ", " << second[1] << ", " << second[2];
    EXPECT_LT(second[1], 0.05);
    EXPECT_LT(second[2], 0.05);
}

// Tiles 1001 and 1003 on disk: 1002, below the highest, shows magenta and is warned of.
TEST_F(USDRenderCyclesLiveTextureTest, AGapInAUdimFileShowsMagentaAndWarns)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    const std::string quadPath = dir + "/quad.usda";
    ASSERT_TRUE(writeUdimQuad(quadPath));
    ASSERT_TRUE(writeTileExr(dir + "/tile.1001.exr", 0.f, 1.f, 0.f));
    ASSERT_TRUE(writeTileExr(dir + "/tile.1003.exr", 1.f, 0.f, 0.f));
    const std::string pattern = dir + "/tile.<UDIM>.exr";
    QtWarningCollector warnings;
    const Graph graph = createUdimGraph(NodePtr(), quadPath, pattern);
    ASSERT_TRUE(graph.render != nullptr);

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(graph.render, 1., &planes));
    std::array<double, 3> first;
    std::array<double, 3> second;
    ASSERT_GT(meanAcrossQuad(planes[0], 0.15, 0.4, &first), 20);
    ASSERT_GT(meanAcrossQuad(planes[0], 0.6, 0.85, &second), 20);
    EXPECT_GT(first[1], 0.9) << "tile 1001 is green: " << first[0] << ", " << first[1] << ", " << first[2];
    EXPECT_LT(first[0], 0.05);
    EXPECT_LT(first[2], 0.05);
    EXPECT_NEAR(kLiveTextureMissingColour[0], second[0], 0.1) << "tile 1002 is magenta: " << second[0] << ", " << second[1] << ", " << second[2];
    EXPECT_NEAR(kLiveTextureMissingColour[1], second[1], 0.05);
    EXPECT_NEAR(kLiveTextureMissingColour[2], second[2], 0.1);
    EXPECT_TRUE(warnings.any(pattern, "1002")) << warnings.all();
}

// Film and background settings reach the delegate like the integrator ones, and it reports them back
// from the socket they name.
TEST_F(USDRenderCyclesTest, FilmAndBackgroundSettingsReachTheDelegate)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_TRUE(bool(node));
    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    const std::vector<std::string> keys = {
        "cycles:film:exposure",
        "cycles:film:filter_width",
        "cycles:background:transparent_roughness_threshold",
    };
    for (const std::string& key : keys) {
        KnobIPtr k = settings->knob(kRenderDelegateCyclesId, key);
        ASSERT_TRUE(bool(k)) << key;
        ASSERT_TRUE(nudgeCyclesKnob(k.get())) << key;
    }
    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderAll(node, &planes, true));
    RenderSettingsKnobs::Values sent = settings->values(kRenderDelegateCyclesId);
    for (const std::string& key : keys) {
        ASSERT_EQ(1u, sent.count(key)) << key << " is not sent";
        EXPECT_EQ(sent[key], cyclesReported(node, key)) << key << " sent " << RenderSettingsKnobs::valueText(sent[key]);
    }
}

// Under a dome light Cycles renders the dome behind the scene; Transparent Background makes those
// pixels transparent while the dome still lights the cubes as before.
TEST_F(USDRenderCyclesTest, TransparentBackgroundHidesTheDomeOnly)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph(nullptr, kDomeFixture);
    ASSERT_TRUE(bool(node));
    USDRenderSettings* settingsNode = RenderSettingsTestUtils::settingsOf(node);
    ASSERT_TRUE(settingsNode != nullptr);
    KnobBool* transparent = dynamic_cast<KnobBool*>(settingsNode->getKnobByName(kUSDRenderSettingsParamTransparentBackground).get());
    ASSERT_TRUE(transparent != nullptr);
    EXPECT_FALSE(transparent->getValue());

    std::vector<RenderedPlane> opaque;
    ASSERT_TRUE(renderAll(node, &opaque, true));
    const std::size_t corner = pixelIndex(0, 0);
    EXPECT_NEAR(1.f, opaque[0].pixels[corner * 4 + 3], 1e-3f);
    EXPECT_GT(opaque[0].pixels[corner * 4 + 2], 0.05f) << "the dome is not behind the scene";

    transparent->setValue(true);
    std::vector<RenderedPlane> hidden;
    ASSERT_TRUE(renderAll(node, &hidden, true));
    EXPECT_EQ(PXR_NS::VtValue(true), cyclesReported(node, "cycles:background:transparent"));
    EXPECT_EQ(0.f, hidden[0].pixels[corner * 4 + 3]);
    EXPECT_EQ(0.f, hidden[0].pixels[pixelIndex(kSize - 1, kSize - 1) * 4 + 3]);

    // The near cube's front face, two units wide, covers the middle eight pixels each way.
    for (int y = kNearY - 4; y < kNearY + 4; ++y) {
        for (int x = kNearX - 4; x < kNearX + 4; ++x) {
            const std::size_t p = pixelIndex(x, y);
            EXPECT_NEAR(1.f, hidden[0].pixels[p * 4 + 3], 1e-3f) << x << ", " << y;
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(opaque[0].pixels[p * 4 + c], hidden[0].pixels[p * 4 + c], kChannelTolerance) << x << ", " << y << " channel " << c;
            }
        }
    }
}

namespace {
const char* const kGoldenCaseCyclesProject3D = "CyclesProject3DReference";
} // anon namespace

using namespace ProjectionTestUtils;

class USDRenderCyclesProjectionTest
    : public ProjectionFixture<USDRenderCyclesTest> {
protected:
    virtual const char* rendererId() const OVERRIDE
    {
        return kRenderDelegateCyclesId;
    }
};

// Projected from the render camera, the plate reappears on the card pixel for pixel.
TEST_F(USDRenderCyclesProjectionTest, APlateFromTheRenderCameraReproducesThePlate)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));

    RenderedPlane rgba;
    ASSERT_TRUE(renderProjection(graph.render, 1., &rgba));
    EXPECT_PROJECTS(checkProjection(rgba, kProjectionPlaneWidth, 0.));
    EXPECT_FALSE(graph.projector->hasPersistentMessage()) << messageOf(graph.projector);
    EXPECT_FALSE(graph.render->hasPersistentMessage()) << messageOf(graph.render);
    matchGoldenCrop(rgba, RectI(16, 8, 112, 56), kGoldenCaseCyclesProject3D);
}

// A plate larger than the format, projected from half the distance: Crop leaves the card around
// the projector's frame transparent, and without it the plate's overscan covers that band.
TEST_F(USDRenderCyclesProjectionTest, CropHidesThePlateBeyondTheFrame)
{
    if (!cyclesOrSkip()) {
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
TEST_F(USDRenderCyclesProjectionTest, ProjectOnPicksTheFacesThatShowThePlate)
{
    if (!cyclesOrSkip()) {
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
TEST_F(USDRenderCyclesProjectionTest, AnAnimatedProjectorFollowsTheFrame)
{
    if (!cyclesOrSkip()) {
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
TEST_F(USDRenderCyclesProjectionTest, AnOrthographicProjectorIgnoresItsDistance)
{
    if (!cyclesOrSkip()) {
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
TEST_F(USDRenderCyclesProjectionTest, ClipNearFarPutsTheCardOutside)
{
    if (!cyclesOrSkip()) {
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
TEST_F(USDRenderCyclesProjectionTest, GeometrySpaceHeldSticksToTheMovingCard)
{
    if (!cyclesOrSkip()) {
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

// One point 2 units wide at the world origin at the hold, frame 1, moved by its points to x 2.5
// by frame 11. The projector is off by half a checker square, so the origin sees a red square's
// middle and x 2.5 a blue one's: the point keeps the origin's red only if its reference point at
// the origin is told apart from having none.
TEST_F(USDRenderCyclesProjectionTest, AHeldPointAtTheOriginKeepsItsReferencePoint)
{
    if (!cyclesOrSkip()) {
        return;
    }
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString file = tmp.path() + QString::fromUtf8("/point.usda");
    const double moved = kProjectionBox * kProjectionUnitsPerPixel;
    {
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateNew(file.toStdString());
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomPoints points = PXR_NS::UsdGeomPoints::Define(stage, PXR_NS::SdfPath("/Card"));
        points.CreatePointsAttr().Set(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f(0.f)), PXR_NS::UsdTimeCode(1.));
        points.CreatePointsAttr().Set(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f((float)moved, 0.f, 0.f)), PXR_NS::UsdTimeCode(11.));
        points.CreateWidthsAttr().Set(PXR_NS::VtFloatArray(1, 2.f));
        points.SetWidthsInterpolation(PXR_NS::UsdGeomTokens->constant);
        ASSERT_TRUE(stage->GetRootLayer()->Save());
    }
    const Graph graph = createProjectionGraph();
    ASSERT_TRUE(bool(graph.render));
    const double halfSquare = moved / 2.;
    ASSERT_TRUE(setTriple(graph.projectorCamera, kSceneParamTranslate, halfSquare, halfSquare, kProjectionCameraZ));
    KnobChoice* space = knob<KnobChoice>(graph.projector, kUSDProject3DParamProjectionSpace);
    KnobBool* useHold = knob<KnobBool>(graph.projector, kUSDProject3DParamUseFrameHold);
    KnobDouble* hold = knob<KnobDouble>(graph.projector, kUSDProject3DParamFrameHold);
    ASSERT_TRUE(space && useHold && hold);
    space->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    useHold->setValue(true);
    hold->setValue(1.);
    const NodePtr assign = replaceCardWithCurves(graph, file);
    ASSERT_TRUE(bool(assign));

    RenderedPlane rgba;
    ASSERT_TRUE(renderProjection(graph.render, 11., &rgba));
    EXPECT_FALSE(assign->hasPersistentMessage()) << messageOf(assign);
    const int centreX = (int)std::lround(kProjectionWidth / 2. + moved / kProjectionUnitsPerPixel);
    const int centreY = kProjectionHeight / 2;
    const RectI middle(centreX - 2, centreY - 2, centreX + 2, centreY + 2);
    EXPECT_EQ(16, countIn(rgba, middle, eProjectedRed)) << "blue where the point takes its own position for a missing reference point";
}

// Linear curves, not a mesh: held in Geometry space, the plate rides on the projection's frame
// alone as the curves' transform carries them.
TEST_F(USDRenderCyclesProjectionTest, GeometrySpaceHeldSticksToMovingCurvesWithoutReferencePoints)
{
    if (!cyclesOrSkip()) {
        return;
    }
    expectHeldCurvesCarryThePlate();
}

// A transform after the card carries the plate along in Geometry space, and a mirror there
// mirrors it.
TEST_F(USDRenderCyclesProjectionTest, GeometrySpaceFollowsATransformAfterTheCard)
{
    if (!cyclesOrSkip()) {
        return;
    }
    expectATransformAfterTheCardCarriesThePlate();
}

// Project On picks faces, and curves have none: they show the plate under Front and Back alike.
TEST_F(USDRenderCyclesProjectionTest, ProjectOnLeavesCurvesShowingThePlate)
{
    if (!cyclesOrSkip()) {
        return;
    }
    expectCurvesShowThePlateOnEitherSide();
}

// Where the plate's colour is flat the card shows what Storm shows, in World space, held in
// Geometry space and from a plate with overscan.
TEST_F(USDRenderCyclesProjectionTest, Project3DMatchesStormsPlate)
{
    if (!cyclesOrSkip()) {
        return;
    }
    {
        SCOPED_TRACE("World");
        expectStormsWorldPlate(kStormMaxToleranceCycles);
    }
    {
        SCOPED_TRACE("GeometryHeld");
        expectStormsHeldPlate(kStormMaxToleranceCycles);
    }
    {
        SCOPED_TRACE("Overscan");
        expectStormsOverscanPlate(kStormMaxToleranceCycles);
    }
}

// Through a barrel lens the card shows the plate LensDistortion undistorts, as Storm does.
TEST_F(USDRenderCyclesProjectionTest, Project3DUndoesTheLens)
{
    if (!cyclesOrSkip()) {
        return;
    }
    expectALensUndoesTheDistortion(kStormMaxToleranceCycles);
}

// The plate's alpha is the card's opacity over what is behind it, its colour straight.
TEST_F(USDRenderCyclesProjectionTest, AHalfAlphaPlateBlendsOverTheBackground)
{
    if (!cyclesOrSkip()) {
        return;
    }
    expectAHalfAlphaPlateOverTheBackground();
}

namespace {
// Three half-transparent cards, a unit apart in depth, in front of an opaque sphere, all over the
// centre of /World/Cam's view; Cycles shows no background in a scene without a dome light. The
// cards' opacity is presence: in the default mode, Cycles refracts through a card of opacity below
// one, so a camera ray ends at the first card and the deep output holds one sample there.
std::string
deepCardsScene()
{
    std::string text = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n";
    const struct {
        const char* name;
        int z;
        const char* colour;
    } cards[] = { { "Red", 3, "(0.9, 0.1, 0.1)" }, { "Green", 2, "(0.1, 0.9, 0.1)" }, { "Blue", 1, "(0.1, 0.1, 0.9)" } };
    text += "    def Scope \"Looks\"\n    {\n";
    for (const auto& card : cards) {
        const std::string name = card.name;
        text += "        def Material \"" + name + "\"\n        {\n"
                                                   "            token outputs:surface.connect = </World/Looks/"
            + name + "/Surface.outputs:surface>\n"
                     "            def Shader \"Surface\"\n            {\n"
                     "                uniform token info:id = \"UsdPreviewSurface\"\n"
                     "                color3f inputs:diffuseColor = "
            + card.colour + "\n"
                            "                float inputs:opacity = 0.5\n"
                            "                token inputs:opacityMode = \"presence\"\n"
                            "                token outputs:surface\n            }\n        }\n";
    }
    text += "    }\n";
    for (const auto& card : cards) {
        const std::string name = card.name;
        const std::string z = std::to_string(card.z);
        text += "    def Mesh \"Card" + name + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                               "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                               "        point3f[] points = [(-1, -1, "
            + z + "), (1, -1, " + z + "), (1, 1, " + z + "), (-1, 1, " + z + ")]\n"
                                                                             "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                                                                             "        rel material:binding = </World/Looks/"
            + name + ">\n    }\n";
    }
    text += "    def Sphere \"Ball\"\n    {\n        double radius = 1.5\n"
            "        double3 xformOp:translate = (0, 0, -1)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
            "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}

const int kDeepCentre = kSize / 2;
} // anon namespace

class USDRenderCyclesDeepTest
    : public USDRenderCyclesTest {
protected:
    // A camera path reaches the sphere through all three cards one time in eight, so 16 paths a
    // pixel miss it about one time in eight.
    virtual void SetUp() OVERRIDE
    {
        USDRenderCyclesTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(64));
    }

    // A USDRender of deepCardsScene() with Cycles whose Output is deep, null after a gtest failure.
    NodePtr createDeepRender(const QTemporaryDir& tmp)
    {
        const std::string path = (tmp.path() + QString::fromUtf8("/deep-cards.usda")).toStdString();
        {
            std::ofstream file(path.c_str());
            file << deepCardsScene();
            if (!file) {
                ADD_FAILURE() << "cannot write " << path;

                return NodePtr();
            }
        }
        NodePtr node = createGraph(nullptr, path.c_str());
        if (!node) {
            return NodePtr();
        }
        KnobChoice* outputKind = knob<KnobChoice>(node, kUSDRenderParamOutputKind);
        if (!outputKind) {
            return NodePtr();
        }
        outputKind->setValueFromID("deep", 0);
        EXPECT_EQ(eDataKindDeep, node->getEffectiveOutputDataKind());

        return node;
    }

    // node's deep data over the frame, rendered as the scheduler does.
    bool renderDeepImage(const NodePtr& node,
                         DeepImagePtr* image)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, node, 0, getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(1., RenderScale::identity, 0, ViewIdx(0), false, RectI(0, 0, kSize, kSize), RectD(), 0, 1.);
        const bool ok = node->getEffectInstance()->renderDeepRoI(args, image) == EffectInstance::eRenderRoIRetCodeOk;

        QString message;
        int messageType = 0;
        if (!ok && node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &messageType, false);
        }
        EXPECT_TRUE(ok) << message.toStdString();

        return ok && (*image != nullptr);
    }

    static U32 centreCount(const DeepImage& image)
    {
        return image.getSampleTable().getCount(pixelIndex(kDeepCentre, kDeepCentre));
    }

    // The A of each pixel's samples of image, nearest first.
    static std::vector<std::vector<float>> alphasByPixel(const DeepImage& image)
    {
        const SampleTable& table = image.getSampleTable();
        const float* z = image.getChannels().at("Z").data();
        const float* a = image.getChannels().at("A").data();
        std::vector<std::vector<float>> out(table.getCounts().size());
        for (std::size_t i = 0; i < out.size(); ++i) {
            const U64 offset = table.getOffset(i);
            std::vector<std::pair<float, float>> samples;
            for (U32 s = 0; s < table.getCount(i); ++s) {
                samples.emplace_back(z[offset + s], a[offset + s]);
            }
            std::sort(samples.begin(), samples.end());
            for (const std::pair<float, float>& sample : samples) {
                out[i].push_back(sample.second);
            }
        }

        return out;
    }

    // Whether a sample of some pixel of image has an A below alpha.
    static bool hasAlphaBelow(const DeepImage& image,
                              float alpha)
    {
        for (const std::vector<float>& pixel : alphasByPixel(image)) {
            for (float a : pixel) {
                if (a < alpha) {
                    return true;
                }
            }
        }

        return false;
    }

    // Whether some pixel of image has a sample behind samples that already cover it up to cutoff.
    static bool hasSampleBehindCutoff(const DeepImage& image,
                                      float cutoff)
    {
        for (const std::vector<float>& pixel : alphasByPixel(image)) {
            float accumulated = 0.f;
            for (std::size_t s = 0; s < pixel.size(); ++s) {
                // Merged samples round their combined alpha apart from this sum.
                if ((s > 0) && (accumulated >= cutoff + 1e-4f)) {
                    return true;
                }
                accumulated += pixel[s] * (1.f - accumulated);
            }
        }

        return false;
    }

    /**
     * Renders sceneText through /World/Cam, size x size (size x height when height is given), with
     * Cycles at 64 samples, its denoiser off and settings added, asking for its deep AOV besides
     * colour (the opacity only channels when opacityOnly), and the deep AOV's flat pixels when
     * deepFlat. Whether the render succeeded; the deep AOV may still have failed.
     **/
    bool renderDeepResult(const std::string& sceneText,
                          int size,
                          const std::map<std::string, PXR_NS::VtValue>& settings,
                          bool opacityOnly,
                          HydraRender::Result* result,
                          int height = 0,
                          bool deepFlat = false)
    {
        QTemporaryDir tmp;
        if (!tmp.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        const std::string path = (tmp.path() + QString::fromUtf8("/deep.usda")).toStdString();
        {
            std::ofstream file(path.c_str());
            file << sceneText;
            if (!file) {
                ADD_FAILURE() << "cannot write " << path;

                return false;
            }
        }
        std::map<std::string, PXR_NS::VtValue> all = fixedSampling(64);
        all["cycles:integrator:use_denoise"] = PXR_NS::VtValue(false);
        for (const std::pair<const std::string, PXR_NS::VtValue>& setting : settings) {
            all[setting.first] = setting.second;
        }
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, all);
        NodePtr reader;
        NodePtr node = createGraph(&reader, path.c_str());
        if (!node) {
            return false;
        }
        static const int owner = 0;
        HydraRender::Request request;
        if (!cyclesRequest(reader, &owner, &request)) {
            return false;
        }
        request.width = size;
        request.height = (height > 0) ? height : size;
        HydraRender::Aov deepAov;
        deepAov.name = CyclesAovs::deepAov();
        if (opacityOnly) {
            deepAov.settings[kHydraDeepAovSettingContent] = PXR_NS::VtValue(std::string(kHydraDeepAovContentOpacity));
        }
        request.aovs.push_back(deepAov);
        request.deepFlat = deepFlat;
        std::string error;
        const bool ok = HydraRender::render(request, result, &error);
        EXPECT_TRUE(ok) << error;
        HydraRender::release(&owner);

        return ok;
    }

    // The index of channel name in deep's channels, -1 when it has none.
    static int deepChannel(const HydraDeepBuffer& deep,
                           const std::string& name)
    {
        for (std::size_t c = 0; c < deep.channelNames.size(); ++c) {
            if (deep.channelNames[c] == name) {
                return (int)c;
            }
        }

        return -1;
    }

    // The front-to-back composite of pixel's samples in deep: R, G, B and A, or A alone when deep
    // holds no colour.
    static std::array<double, 4> flattenDeep(const HydraDeepBuffer& deep,
                                             std::size_t pixel)
    {
        std::array<double, 4> out = { 0., 0., 0., 0. };
        const int channels[4] = { deepChannel(deep, "R"), deepChannel(deep, "G"), deepChannel(deep, "B"), deepChannel(deep, "A") };
        const int z = deepChannel(deep, "Z");
        const std::uint64_t offset = deep.samples->offsets[pixel];
        const std::uint32_t count = deep.samples->sampleCounts[pixel];
        std::vector<std::uint64_t> order;
        for (std::uint32_t s = 0; s < count; ++s) {
            order.push_back(offset + s);
        }
        std::stable_sort(order.begin(), order.end(), [&deep, z](std::uint64_t a, std::uint64_t b) {
            return deep.samples->channels[z][a] < deep.samples->channels[z][b];
        });
        for (const std::uint64_t i : order) {
            const double transmitted = 1. - out[3];
            for (int c = 0; c < 4; ++c) {
                if (channels[c] >= 0) {
                    out[c] += transmitted * deep.samples->channels[channels[c]][i];
                }
            }
        }

        return out;
    }

    /**
     * The largest difference of a channel between the flattened deep and the colour over the frame.
     * worstPixel, when given, describes the pixel it is at: its flatten, its colour and its samples.
     **/
    static double flattenError(const HydraRender::Result& result,
                               bool alphaOnly,
                               std::string* worstPixel = nullptr)
    {
        double worst = 0.;
        std::size_t worstAt = 0;
        const std::size_t pixels = (std::size_t)result.deep.width * result.deep.height;
        for (std::size_t p = 0; p < pixels; ++p) {
            const std::array<double, 4> flat = flattenDeep(result.deep, p);
            for (int c = alphaOnly ? 3 : 0; c < 4; ++c) {
                const double error = std::abs(flat[c] - (double)result.rgba[p * 4 + c]);
                if (error > worst) {
                    worst = error;
                    worstAt = p;
                }
            }
        }
        if (worstPixel && (pixels > 0)) {
            const std::array<double, 4> flat = flattenDeep(result.deep, worstAt);
            std::ostringstream text;
            text << "worst pixel " << (worstAt % result.deep.width) << "," << (worstAt / result.deep.width) << ": flatten";
            for (int c = 0; c < 4; ++c) {
                text << " " << flat[c];
            }
            text << ", colour";
            for (int c = 0; c < 4; ++c) {
                text << " " << result.rgba[worstAt * 4 + c];
            }
            const std::uint64_t offset = result.deep.samples->offsets[worstAt];
            const std::uint32_t count = result.deep.samples->sampleCounts[worstAt];
            text << ", " << count << " samples:";
            for (std::uint32_t s = 0; s < count; ++s) {
                text << " [";
                for (std::size_t c = 0; c < result.deep.channelNames.size(); ++c) {
                    text << (c ? " " : "") << result.deep.channelNames[c] << "=" << result.deep.samples->channels[c][offset + s];
                }
                text << "]";
            }
            *worstPixel = text.str();
        }

        return worst;
    }

    // text written to name in tmp, its path; empty after a gtest failure.
    static std::string writeScene(const QTemporaryDir& tmp,
                                  const char* name,
                                  const std::string& text)
    {
        const std::string path = (tmp.path() + QString::fromUtf8("/") + QString::fromUtf8(name)).toStdString();
        std::ofstream file(path.c_str());
        file << text;
        file.close();
        if (!file) {
            ADD_FAILURE() << "cannot write " << path;

            return std::string();
        }

        return path;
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

    // DeepMerge's operation of a and b, flattened by a DeepToImage.
    NodePtr createFlattenedMerge(const NodePtr& a,
                                 const NodePtr& b,
                                 const char* operation)
    {
        NodePtr merge = createAfter(PLUGINID_NATRON_DEEPMERGE, a, 0);
        if (!merge) {
            return NodePtr();
        }
        connectNodes(b, merge, 1, true);
        KnobChoice* operationKnob = knob<KnobChoice>(merge, "operation");
        if (!operationKnob) {
            return NodePtr();
        }
        operationKnob->setValueFromID(operation, 0);

        return createAfter(PLUGINID_NATRON_DEEPTOIMAGE, merge);
    }

    static bool renderRgba(const NodePtr& node,
                           RenderedPlane* plane)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || planes.empty() || (planes[0].channels.size() != 4) || (planes[0].pixels.size() != (std::size_t)kSize * kSize * 4)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }
};

namespace {
// count cards of opacity, presence, step apart in depth with the first at z = 3, covering the centre
// of /World/Cam's view, each a colour of its own; Cycles' grey world lights them.
std::string
stackedCardsScene(int count,
                  double opacity,
                  double step)
{
    std::string text = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n    def Scope \"Looks\"\n    {\n";
    for (int i = 0; i < count; ++i) {
        const std::string name = "Look" + std::to_string(i);
        const double r = 0.1 + 0.8 * (double)(i % 3) / 2.;
        const double g = 0.1 + 0.8 * (double)((i / 3) % 3) / 2.;
        const double b = 0.1 + 0.8 * (double)(i % 2);
        text += "        def Material \"" + name + "\"\n        {\n"
                                                   "            token outputs:surface.connect = </World/Looks/"
            + name + "/Surface.outputs:surface>\n"
                     "            def Shader \"Surface\"\n            {\n"
                     "                uniform token info:id = \"UsdPreviewSurface\"\n"
                     "                color3f inputs:diffuseColor = ("
            + std::to_string(r) + ", " + std::to_string(g) + ", " + std::to_string(b) + ")\n"
                                                                                        "                float inputs:opacity = "
            + std::to_string(opacity) + "\n"
                                        "                token inputs:opacityMode = \"presence\"\n"
                                        "                token outputs:surface\n            }\n        }\n";
    }
    text += "    }\n";
    for (int i = 0; i < count; ++i) {
        const std::string z = std::to_string(3. - step * i);
        text += "    def Mesh \"Card" + std::to_string(i) + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                                            "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                            "        point3f[] points = [(-1, -1, "
            + z + "), (1, -1, " + z + "), (1, 1, " + z + "), (-1, 1, " + z + ")]\n"
                                                                             "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                                                                             "        rel material:binding = </World/Looks/Look"
            + std::to_string(i) + ">\n    }\n";
    }
    text += "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}

// Two half-transparent cards a unit apart in depth that overlap over the middle of /World/Cam's
// view, the front one reaching further left and the back one further right.
std::string
overlappingCardsScene()
{
    std::string text = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                       "    def Material \"Look\"\n    {\n"
                       "        token outputs:surface.connect = </World/Look/Surface.outputs:surface>\n"
                       "        def Shader \"Surface\"\n        {\n"
                       "            uniform token info:id = \"UsdPreviewSurface\"\n"
                       "            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
                       "            float inputs:opacity = 0.5\n"
                       "            token inputs:opacityMode = \"presence\"\n"
                       "            token outputs:surface\n        }\n    }\n";
    const struct {
        const char* name;
        const char* left;
        const char* right;
        const char* z;
    } cards[] = { { "Front", "-1.5", "0.5", "1" }, { "Back", "-0.5", "1.5", "0" } };
    for (const auto& card : cards) {
        const std::string l = card.left;
        const std::string r = card.right;
        const std::string z = card.z;
        text += std::string("    def Mesh \"") + card.name + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                                             "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                             "        point3f[] points = [("
            + l + ", -1, " + z + "), (" + r + ", -1, " + z + "), (" + r + ", 1, " + z + "), (" + l + ", 1, " + z + ")]\n"
                                                                                                                   "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                                                                                                                   "        rel material:binding = </World/Look>\n    }\n";
    }
    text += "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}
} // anon namespace

// Cycles' deep output holds colour, alpha and both depths, a sample for each card and the sphere.
TEST_F(USDRenderCyclesDeepTest, DeepOutputHasColourAlphaAndDepths)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createDeepRender(tmp);
    ASSERT_TRUE(bool(node));
    DeepImagePtr image;
    ASSERT_TRUE(renderDeepImage(node, &image));

    std::set<std::string> names;
    for (const std::pair<const std::string, DeepChannelBuffer>& channel : image->getChannels()) {
        names.insert(channel.first);
    }
    EXPECT_EQ((std::set<std::string> { "R", "G", "B", "A", "Z", "ZBack" }), names);
    EXPECT_GE(centreCount(*image), 4u);
}

// Deep Max Samples 2 leaves no pixel with more than two samples, where the same render without it has more; Deep
// Alpha Cull then drops every sample fainter than it, and Deep Occlusion Cutoff every sample behind that much cover.
TEST_F(USDRenderCyclesDeepTest, DeepMaxSamplesCapsEveryPixel)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createDeepRender(tmp);
    ASSERT_TRUE(bool(node));
    DeepImagePtr uncapped;
    ASSERT_TRUE(renderDeepImage(node, &uncapped));
    EXPECT_GT(centreCount(*uncapped), 2u);

    const RenderSettingsKnobs* settings = cyclesSettingsOf(node);
    ASSERT_TRUE(settings != nullptr);
    KnobInt* maxSamples = dynamic_cast<KnobInt*>(settings->knob(kRenderDelegateCyclesId, kHydraDeepMaxSamplesKey).get());
    ASSERT_TRUE(maxSamples != nullptr);
    // The host compacts by Deep Max Samples, which hdCycles never sees: changing it recompacts the frame
    // without making the engine again. The knob is in the node's hash, so no cache needs clearing, and
    // clearing them would drop every Cycles engine.
    const std::uint64_t builds = HydraRender::getEngineBuildCount();
    maxSamples->setValue(2);
    DeepImagePtr capped;
    ASSERT_TRUE(renderDeepImage(node, &capped));
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());

    KnobDouble* alphaCull = dynamic_cast<KnobDouble*>(settings->knob(kRenderDelegateCyclesId, kHydraDeepAlphaCullKey).get());
    KnobDouble* occlusionCutoff = dynamic_cast<KnobDouble*>(settings->knob(kRenderDelegateCyclesId, kHydraDeepOcclusionCutoffKey).get());
    ASSERT_TRUE(alphaCull != nullptr);
    ASSERT_TRUE(occlusionCutoff != nullptr);
    const float cull = 0.2f;
    EXPECT_TRUE(hasAlphaBelow(*capped, cull));
    alphaCull->setValue(cull);
    DeepImagePtr culled;
    ASSERT_TRUE(renderDeepImage(node, &culled));
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_FALSE(hasAlphaBelow(*culled, cull));

    const float cutoff = 0.4f;
    EXPECT_TRUE(hasSampleBehindCutoff(*culled, cutoff));
    occlusionCutoff->setValue(cutoff);
    DeepImagePtr cutOff;
    ASSERT_TRUE(renderDeepImage(node, &cutOff));
    EXPECT_EQ(builds, HydraRender::getEngineBuildCount());
    EXPECT_FALSE(hasSampleBehindCutoff(*cutOff, cutoff));
    EXPECT_LT(cutOff->getSampleTable().getTotalSampleCount(), culled->getSampleTable().getTotalSampleCount());

    const std::vector<U32>& counts = capped->getSampleTable().getCounts();
    ASSERT_EQ((std::size_t)kSize * (std::size_t)kSize, counts.size());
    for (std::size_t i = 0; i < counts.size(); ++i) {
        EXPECT_LE(counts[i], 2u) << "pixel " << (i % kSize) << "," << (i / kSize);
    }
    EXPECT_EQ(2u, centreCount(*capped));
}

// At Cycles' default Deep Working Samples, 16, the deep buffers of a 256x256 frame hold 16 slots of
// 32 bytes a pixel, its sample count and its camera path count.
TEST_F(USDRenderCyclesDeepTest, DeepBuffersAreBoundedByTheWorkingSamples)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const int size = 256;
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), size, std::map<std::string, PXR_NS::VtValue>(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const std::int64_t pixels = (std::int64_t)size * size;
    EXPECT_GT(result.trace.deepBytes, 0);
    EXPECT_LE(result.trace.deepBytes, pixels * (16 * 32 + 2 * (std::int64_t)sizeof(std::uint32_t)));
}

// Forty cards over a pixel, more than its 16 working samples, still flatten to the colour: a path
// past the last free slot joins the nearest one, its light and coverage with it. The transparent
// bounce limit is raised so camera rays reach all forty cards, not just the first eight.
TEST_F(USDRenderCyclesDeepTest, FortyCardsFlattenToTheColour)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["cycles:integrator:transparent_max_bounce"] = PXR_NS::VtValue(64);
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(stackedCardsScene(40, 0.05, 0.2), kSize, settings, false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    ASSERT_EQ((std::size_t)kSize * kSize * 4, result.rgba.size());
    EXPECT_GT(result.deep.samples->sampleCounts[pixelIndex(kDeepCentre, kDeepCentre)], 8u);
    std::string worstPixel;
    EXPECT_LE(flattenError(result, false, &worstPixel), 1e-3) << worstPixel;
}

// Deep buffers that cannot be allocated leave the flat render and fail the deep AOV with the reason.
TEST_F(USDRenderCyclesDeepTest, DeepBuffersThatDoNotFitFailTheDeepAov)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["cycles:film:deep_max_samples"] = PXR_NS::VtValue(1 << 30);
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), kSize, settings, false, &result));
    EXPECT_FALSE(result.deep.valid());
    EXPECT_NE(std::string::npos, result.deepFailure.find("Cycles could not render deep samples")) << result.deepFailure;
    EXPECT_EQ(0, result.trace.deepBytes);
}

// With the denoiser off, the flattened deep output is the colour pass, and the deep AOV's own
// pixels are that flatten.
TEST_F(USDRenderCyclesDeepTest, DeepFlattensToTheColourAndItsPixelsAreTheFlatten)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), kSize, std::map<std::string, PXR_NS::VtValue>(), false, &result, 0, true));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    std::string worstPixel;
    EXPECT_LE(flattenError(result, false, &worstPixel), 1e-3) << worstPixel;

    ASSERT_EQ(pixels * 4, result.deepFlat.size());
    std::size_t covered = 0;
    double worst = 0.;
    for (std::size_t p = 0; p < pixels; ++p) {
        const std::array<double, 4> flat = flattenDeep(result.deep, p);
        covered += (result.deepFlat[p * 4 + 3] > 0.f) ? 1 : 0;
        for (int c = 0; c < 4; ++c) {
            worst = std::max(worst, std::abs(flat[c] - (double)result.deepFlat[p * 4 + c]));
        }
    }
    EXPECT_GT(covered, pixels / 8);
    EXPECT_LE(worst, 1e-4);
}

// Where two cards overlap, the deep output gives a sample for each, with the primId the flat primId
// gives that card where it is alone.
TEST_F(USDRenderCyclesDeepTest, OverlappingCardsGiveTheirOwnPrimIds)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(overlappingCardsScene(), kSize, std::map<std::string, PXR_NS::VtValue>(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int primId = deepChannel(result.deep, "primId.id");
    ASSERT_GE(primId, 0);
    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels, result.primId.size());

    std::set<std::uint32_t> flatIds;
    for (float value : result.primId) {
        if (bitsOf(value) != 0u) {
            flatIds.insert(bitsOf(value));
        }
    }
    ASSERT_EQ(2u, flatIds.size());

    std::size_t alone = 0;
    std::size_t overlapping = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const std::uint64_t offset = result.deep.samples->offsets[p];
        const std::uint32_t count = result.deep.samples->sampleCounts[p];
        std::set<std::uint32_t> deepIds;
        for (std::uint32_t s = 0; s < count; ++s) {
            deepIds.insert(bitsOf(result.deep.samples->channels[(std::size_t)primId][offset + s]));
        }
        const int x = (int)(p % kSize);
        const int y = (int)(p / kSize);
        bool interior = (x > 0) && (y > 0) && (x < kSize - 1) && (y < kSize - 1) && (bitsOf(result.primId[p]) != 0u);
        for (int d = 0; interior && (d < 4); ++d) {
            const std::size_t q = (std::size_t)((y + (d == 2) - (d == 3)) * kSize + x + (d == 0) - (d == 1));
            interior = bitsOf(result.primId[q]) == bitsOf(result.primId[p]);
        }
        if ((count == 1) && interior) {
            EXPECT_EQ(bitsOf(result.primId[p]), *deepIds.begin()) << "pixel " << p;
            alone += 1;
        } else if (count == 2) {
            EXPECT_EQ(flatIds, deepIds) << "pixel " << p;
            overlapping += 1;
        }
    }
    EXPECT_GT(alone, pixels / 16);
    EXPECT_GT(overlapping, pixels / 16);
}

// Opacity Only hands out Z, ZBack and A alone, from a smaller slab, with the alpha Full has.
TEST_F(USDRenderCyclesDeepTest, OpacityOnlyKeepsTheAlphaOfFullInLessMemory)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result full;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), kSize, std::map<std::string, PXR_NS::VtValue>(), false, &full));
    ASSERT_TRUE(full.deep.valid()) << full.deepFailure;
    HydraRender::Result opacity;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), kSize, std::map<std::string, PXR_NS::VtValue>(), true, &opacity));
    ASSERT_TRUE(opacity.deep.valid()) << opacity.deepFailure;

    EXPECT_EQ((std::set<std::string> { "A", "Z", "ZBack" }), std::set<std::string>(opacity.deep.channelNames.begin(), opacity.deep.channelNames.end()));
    EXPECT_EQ(opacity.deep.channelNames.size(), (std::size_t)3);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    std::size_t covered = 0;
    double worst = 0.;
    for (std::size_t p = 0; p < pixels; ++p) {
        const double fullAlpha = flattenDeep(full.deep, p)[3];
        covered += (fullAlpha > 0.) ? 1 : 0;
        worst = std::max(worst, std::abs(flattenDeep(opacity.deep, p)[3] - fullAlpha));
    }
    EXPECT_GT(covered, pixels / 8);
    EXPECT_LE(worst, 1e-4);

    EXPECT_GT(opacity.trace.deepBytes, 0);
    EXPECT_LT(opacity.trace.deepBytes, full.trace.deepBytes);
}

// Opacity Only renders without lighting; a Full render after it is lit with the integrator settings
// it had before, so it matches the Full render before it.
TEST_F(USDRenderCyclesDeepTest, FullAfterOpacityOnlyMatchesFullBeforeIt)
{
    if (!cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QString::fromUtf8("/deep-lit.usda")).toStdString();
    {
        // The cards lit by a distant light from behind the camera, so the colour depends on
        // direct light. A distant light's intensity is radiance over its small disc: this one
        // gives the cards an irradiance near 3.
        std::string scene = deepCardsScene();
        ASSERT_GE(scene.size(), (std::size_t)2);
        scene.insert(scene.size() - 2, "    def DistantLight \"Sun\"\n    {\n        float inputs:intensity = 48000\n        float inputs:angle = 0.5\n    }\n");
        std::ofstream file(path.c_str());
        file << scene;
        ASSERT_TRUE((bool)file) << "cannot write " << path;
    }
    std::map<std::string, PXR_NS::VtValue> settings = fixedSampling(64);
    settings["cycles:integrator:use_denoise"] = PXR_NS::VtValue(false);
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    NodePtr reader;
    NodePtr node = createGraph(&reader, path.c_str());
    ASSERT_TRUE(node != nullptr);
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &owner, &request));
    request.width = kSize;
    request.height = kSize;
    HydraRender::Aov deepAov;
    deepAov.name = CyclesAovs::deepAov();
    request.aovs.push_back(deepAov);

    std::string error;
    HydraRender::Result before;
    ASSERT_TRUE(HydraRender::render(request, &before, &error)) << error;
    ASSERT_TRUE(before.deep.valid()) << before.deepFailure;

    request.aovs.back().settings[kHydraDeepAovSettingContent] = PXR_NS::VtValue(std::string(kHydraDeepAovContentOpacity));
    HydraRender::Result opacity;
    ASSERT_TRUE(HydraRender::render(request, &opacity, &error)) << error;
    ASSERT_TRUE(opacity.deep.valid()) << opacity.deepFailure;
    EXPECT_EQ((std::set<std::string> { "A", "Z", "ZBack" }), std::set<std::string>(opacity.deep.channelNames.begin(), opacity.deep.channelNames.end()));

    request.aovs.back().settings.clear();
    HydraRender::Result after;
    ASSERT_TRUE(HydraRender::render(request, &after, &error)) << error;
    ASSERT_TRUE(after.deep.valid()) << after.deepFailure;
    HydraRender::release(&owner);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, before.rgba.size());
    ASSERT_EQ(pixels * 4, after.rgba.size());
    // The light reaches the cards, so a render left unlit would differ.
    const std::size_t centre = pixelIndex(kDeepCentre, kDeepCentre);
    EXPECT_GT(before.rgba[centre * 4] + before.rgba[centre * 4 + 1] + before.rgba[centre * 4 + 2], 0.05f);
    const std::size_t differing = differingPixels(after.rgba, before.rgba);
    EXPECT_LE((double)differing, kDifferingFraction * (double)pixels) << differing << " of " << pixels << " pixels differ from the Full render before Opacity Only";
    const std::array<double, 4> flatBefore = flattenDeep(before.deep, centre);
    const std::array<double, 4> flatAfter = flattenDeep(after.deep, centre);
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(flatBefore[c], flatAfter[c], kChannelTolerance) << "channel " << c;
    }
}

namespace {
// An absorbing, emitting fog of density density (it scatters nothing, so lighting plays no part)
// filling a box over the whole of /World/Cam's view from z = 1 back to z = back, a homogeneous volume.
std::string
fogBoxScene(double back,
            double density = 0.5)
{
    const std::string middle = std::to_string((1. + back) / 2.);
    const std::string half = std::to_string((1. - back) / 2.);

    return "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
           "    def Material \"Fog\"\n    {\n"
           "        token outputs:cycles:volume.connect = </World/Fog/Volume.outputs:Volume>\n"
           "        def Shader \"Volume\"\n        {\n"
           "            uniform token info:id = \"cycles_principled_volume\"\n"
           "            float inputs:density = "
        + std::to_string(density) + "\n"
                                    "            color3f inputs:color = (0, 0, 0)\n"
                                    "            color3f inputs:absorption_color = (0, 0, 0)\n"
                                    "            float inputs:emission_strength = 1\n"
                                    "            color3f inputs:emission_color = (1, 0.5, 0.25)\n"
                                    "            token outputs:Volume\n        }\n    }\n"
                                    "    def Cube \"Box\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                    "        double size = 2\n"
                                    "        double3 xformOp:translate = (0, 0, "
        + middle + ")\n"
                   "        float3 xformOp:scale = (4, 4, "
        + half + ")\n"
                 "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
                 "        rel material:binding = </World/Fog>\n    }\n"
                 "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                 "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
}

// volume-sphere.0001.vdb's density, a sphere of radius 0.5 at x = -0.625 on the z = 0 plane, seen
// from z = 10, bound to an absorbing, emitting fog that reads it, so neither lighting nor the default
// volume shader plays a part.
std::string
vdbFogScene()
{
    return "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
           "    def Material \"Fog\"\n    {\n"
           "        token outputs:cycles:volume.connect = </World/Fog/Volume.outputs:Volume>\n"
           "        def Shader \"Volume\"\n        {\n"
           "            uniform token info:id = \"cycles_principled_volume\"\n"
           "            string inputs:density_attribute = \"density\"\n"
           "            float inputs:density = 1\n"
           "            color3f inputs:color = (0, 0, 0)\n"
           "            color3f inputs:absorption_color = (0, 0, 0)\n"
           "            float inputs:emission_strength = 1\n"
           "            color3f inputs:emission_color = (1, 0.5, 0.25)\n"
           "            token outputs:Volume\n        }\n    }\n"
           "    def Volume \"Smoke\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
           "        rel material:binding = </World/Fog>\n"
           "        rel field:density = </World/Smoke/density>\n"
           "        def OpenVDBAsset \"density\"\n        {\n"
           "            asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb@\n"
           "            token fieldName = \"density\"\n        }\n    }\n"
           "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
           "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
}

// vdbFogScene()'s sphere as a fog that scatters most of the light it stops and emits none, lit by a
// sphere light above the camera, with an opaque card behind it at z = -2 when card is set.
std::string
scatteringVdbFogScene(bool card)
{
    std::string text = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                       "    def Material \"Fog\"\n    {\n"
                       "        token outputs:cycles:volume.connect = </World/Fog/Volume.outputs:Volume>\n"
                       "        def Shader \"Volume\"\n        {\n"
                       "            uniform token info:id = \"cycles_principled_volume\"\n"
                       "            string inputs:density_attribute = \"density\"\n"
                       "            float inputs:density = 3\n"
                       "            color3f inputs:color = (0.8, 0.8, 0.8)\n"
                       "            color3f inputs:absorption_color = (0, 0, 0)\n"
                       "            float inputs:emission_strength = 0\n"
                       "            token outputs:Volume\n        }\n    }\n"
                       "    def Volume \"Smoke\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                       "        rel material:binding = </World/Fog>\n"
                       "        rel field:density = </World/Smoke/density>\n"
                       "        def OpenVDBAsset \"density\"\n        {\n"
                       "            asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb@\n"
                       "            token fieldName = \"density\"\n        }\n    }\n"
                       "    def SphereLight \"Key\"\n    {\n        float inputs:intensity = 40\n        float inputs:radius = 0.5\n"
                       "        double3 xformOp:translate = (0, 4, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n";
    if (card) {
        text += "    def Mesh \"Card\"\n    {\n"
                "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "        point3f[] points = [(-4, -4, -2), (4, -4, -2), (4, 4, -2), (-4, 4, -2)]\n"
                "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n    }\n";
    }
    text += "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";

    return text;
}

// The renderer settings that leave the background out of the colour and of the deep samples.
std::map<std::string, PXR_NS::VtValue>
transparentFilm()
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["cycles:background:transparent"] = PXR_NS::VtValue(true);

    return settings;
}

// The volume samples of pixel in deep: its samples whose ZBack lies behind their Z, as Z, ZBack.
std::vector<std::pair<float, float>>
volumeSamples(const HydraDeepBuffer& deep,
              int zChannel,
              int zBackChannel,
              std::size_t pixel)
{
    std::vector<std::pair<float, float>> out;
    const std::uint64_t offset = deep.samples->offsets[pixel];
    for (std::uint32_t s = 0; s < deep.samples->sampleCounts[pixel]; ++s) {
        const float z = deep.samples->channels[zChannel][offset + s];
        const float zBack = deep.samples->channels[zBackChannel][offset + s];
        if (zBack > z + 1e-3f) {
            out.push_back(std::make_pair(z, zBack));
        }
    }

    return out;
}

// The length per unit of depth of pixel's camera ray: /World/Cam's default 15.2908 mm vertical
// aperture over its 50 mm focal length spans the square frame, as the render fills it.
double
raySlant(std::size_t pixel)
{
    const double halfTangent = 15.2908 / (2. * 50.);
    const double tx = (((double)(pixel % kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;
    const double ty = (((double)(pixel / kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;

    return std::sqrt(1. + tx * tx + ty * ty);
}

// Checks pixel's samples in deep, with its Z, ZBack and A channels at z, zBack and a and flattening
// to an alpha of flattened, against a fog box of density density from depth 9 to back: its segments
// run from 9 to back without gap or overlap, each with the opacity of its own length of fog, and
// together they have the opacity of the whole box. How many segments there are.
std::size_t
expectUniformFogSegments(const HydraDeepBuffer& deep,
                         int z,
                         int zBack,
                         int a,
                         std::size_t pixel,
                         double flattened,
                         double density,
                         double back,
                         const std::string& what)
{
    const double slant = raySlant(pixel);
    std::vector<std::pair<float, float>> segments = volumeSamples(deep, z, zBack, pixel);
    EXPECT_FALSE(segments.empty()) << what << ", pixel " << pixel;
    if (segments.empty()) {
        return 0;
    }
    std::sort(segments.begin(), segments.end());
    EXPECT_NEAR(9., segments.front().first, 1e-2) << what << ", pixel " << pixel;
    EXPECT_NEAR(back, segments.back().second, 1e-2) << what << ", pixel " << pixel;
    for (std::size_t s = 1; s < segments.size(); ++s) {
        EXPECT_NEAR(segments[s - 1].second, segments[s].first, 1e-3) << what << ", pixel " << pixel << ", segment " << s;
    }
    const std::uint64_t offset = deep.samples->offsets[pixel];
    for (std::uint32_t s = 0; s < deep.samples->sampleCounts[pixel]; ++s) {
        const double front = deep.samples->channels[z][offset + s];
        const double behind = deep.samples->channels[zBack][offset + s];
        if (behind > front + 1e-3) {
            EXPECT_NEAR(1. - std::exp(-density * (behind - front) * slant), deep.samples->channels[a][offset + s], 1e-3)
                << what << ", pixel " << pixel << ", segment " << front << " to " << behind;
        }
    }
    EXPECT_NEAR(1. - std::exp(-density * (back - 9.) * slant), flattened, 1e-3) << what << ", pixel " << pixel;

    return segments.size();
}
} // anon namespace

// A fog box's segments in a pixel run without gap or overlap from where the camera ray enters it to
// where it leaves, and flatten to the colour. Its opacity is the box's along the pixel's ray, which
// crosses the 2 units of fog at a slant away from the centre of the frame: /World/Cam's default
// 15.2908 mm vertical aperture over its 50 mm focal length spans the square frame, as the render
// fills it.
TEST_F(USDRenderCyclesDeepTest, AFogBoxIsCoveredFromItsEntryToItsExit)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-1.), kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int z = deepChannel(result.deep, "Z");
    const int zBack = deepChannel(result.deep, "ZBack");
    ASSERT_TRUE(z >= 0 && zBack >= 0);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    for (std::size_t p = 0; p < pixels; ++p) {
        std::vector<std::pair<float, float>> segments = volumeSamples(result.deep, z, zBack, p);
        ASSERT_FALSE(segments.empty()) << "pixel " << p;
        std::sort(segments.begin(), segments.end());
        EXPECT_NEAR(9., segments.front().first, 1e-2) << "pixel " << p;
        EXPECT_NEAR(11., segments.back().second, 1e-2) << "pixel " << p;
        for (std::size_t s = 1; s < segments.size(); ++s) {
            EXPECT_NEAR(segments[s - 1].second, segments[s].first, 1e-3) << "pixel " << p << ", segment " << s;
        }
        const double halfTangent = 15.2908 / (2. * 50.);
        const double tx = (((double)(p % kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;
        const double ty = (((double)(p / kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;
        const double opticalDepth = 0.5 * 2. * std::sqrt(1. + tx * tx + ty * ty);
        EXPECT_NEAR(1. - std::exp(-opticalDepth), flattenDeep(result.deep, p)[3], 1e-3) << "pixel " << p;
    }
    std::string worstPixel;
    EXPECT_LE(flattenError(result, false, &worstPixel), 1e-3) << worstPixel;
}

// The fog box's uniform density shows in deep as several segments a pixel spread over the box's
// 2 units of depth, none longer than half of it, each with the opacity of its own length of fog:
// 1 - exp(-0.5 * length * slant), the slant being the ray's length per unit of depth.
TEST_F(USDRenderCyclesDeepTest, AUniformFogBoxSpreadsItsSamplesOverItsDepth)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-1.), kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int z = deepChannel(result.deep, "Z");
    const int zBack = deepChannel(result.deep, "ZBack");
    const int a = deepChannel(result.deep, "A");
    ASSERT_TRUE(z >= 0 && zBack >= 0 && a >= 0);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    for (std::size_t p = 0; p < pixels; ++p) {
        const double halfTangent = 15.2908 / (2. * 50.);
        const double tx = (((double)(p % kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;
        const double ty = (((double)(p / kSize) + 0.5) / kSize * 2. - 1.) * halfTangent;
        const double slant = std::sqrt(1. + tx * tx + ty * ty);
        const std::uint64_t offset = result.deep.samples->offsets[p];
        int segments = 0;
        for (std::uint32_t s = 0; s < result.deep.samples->sampleCounts[p]; ++s) {
            const double front = result.deep.samples->channels[z][offset + s];
            const double back = result.deep.samples->channels[zBack][offset + s];
            if (back <= front + 1e-3) {
                continue;
            }
            ++segments;
            EXPECT_LE(back - front, 1. + 1e-2) << "pixel " << p << ", segment " << front << " to " << back;
            EXPECT_NEAR(1. - std::exp(-0.5 * (back - front) * slant), result.deep.samples->channels[a][offset + s], 1e-3)
                << "pixel " << p << ", segment " << front << " to " << back;
        }
        ASSERT_GE(segments, 2) << "pixel " << p << " holds the fog box as " << segments << " segment(s)";
    }
}

// The silhouette of an emitting sphere: an edge pixel's samples cover no more than the pixel's
// colour says is covered, together composite to that coverage, and hold premultiplied colour of
// 0.8 times their alpha. The sphere's material is emission alone: a surface that reflects anything
// would show Cycles' grey world, which lights a stage without lights, brightest at the grazing
// angles of the silhouette.
TEST_F(USDRenderCyclesDeepTest, AnEdgePixelsSamplesAddUpToItsCoverage)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string scene = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                              "    def Material \"Glow\"\n    {\n"
                              "        token outputs:cycles:surface.connect = </World/Glow/Surface.outputs:emission>\n"
                              "        def Shader \"Surface\"\n        {\n"
                              "            uniform token info:id = \"cycles_emission\"\n"
                              "            color3f inputs:color = (0.8, 0.8, 0.8)\n"
                              "            float inputs:strength = 1\n"
                              "            token outputs:emission\n        }\n    }\n"
                              "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                              "        double radius = 0.9\n"
                              "        rel material:binding = </World/Glow>\n    }\n"
                              "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(scene, kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int a = deepChannel(result.deep, "A");
    const int colour[3] = { deepChannel(result.deep, "R"), deepChannel(result.deep, "G"), deepChannel(result.deep, "B") };
    ASSERT_TRUE(a >= 0 && colour[0] >= 0 && colour[1] >= 0 && colour[2] >= 0);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    int edgePixels = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const float coverage = result.rgba[p * 4 + 3];
        if ((coverage < 0.02f) || (coverage > 0.98f)) {
            continue;
        }
        ++edgePixels;
        const std::uint64_t offset = result.deep.samples->offsets[p];
        const std::uint32_t count = result.deep.samples->sampleCounts[p];
        ASSERT_GT(count, 0u) << "pixel " << p << " is " << coverage << " covered";
        for (std::uint32_t s = 0; s < count; ++s) {
            const float alpha = result.deep.samples->channels[a][offset + s];
            EXPECT_LE(alpha, coverage + 1e-3f) << "pixel " << p << ", sample " << s;
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(0.8f * alpha, result.deep.samples->channels[colour[c]][offset + s], 1e-3f) << "pixel " << p << ", sample " << s << ", channel " << c;
            }
        }
        EXPECT_NEAR(coverage, flattenDeep(result.deep, p)[3], 1e-3) << "pixel " << p;
    }
    EXPECT_GT(edgePixels, 20);
}

// A card whose opacity falls from 1 at x = 0 to 0 at its edge at x = 0.5, its material emission and
// transparency mixed by that ramp, so its colour is 0.8 times its opacity and nothing else lights
// it. Over the ramp each pixel's coverage is the card's opacity at its centre, and its deep samples
// hold just that: their alpha is never above the coverage, their colour never above 0.8 times
// their alpha, and they flatten to the coverage.
TEST_F(USDRenderCyclesDeepTest, ASoftEdgedCardsSamplesStayWithinItsCoverage)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string scene = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                              "    def Material \"Ramp\"\n    {\n"
                              "        token outputs:cycles:surface.connect = </World/Ramp/Mix.outputs:closure>\n"
                              "        def Shader \"Coords\"\n        {\n"
                              "            uniform token info:id = \"cycles_texture_coordinate\"\n"
                              "            point3f outputs:object\n        }\n"
                              "        def Shader \"Split\"\n        {\n"
                              "            uniform token info:id = \"cycles_separate_xyz\"\n"
                              "            color3f inputs:vector.connect = </World/Ramp/Coords.outputs:object>\n"
                              "            float outputs:x\n        }\n"
                              "        def Shader \"Range\"\n        {\n"
                              "            uniform token info:id = \"cycles_map_range\"\n"
                              "            float inputs:value.connect = </World/Ramp/Split.outputs:x>\n"
                              "            float inputs:from_min = 0\n"
                              "            float inputs:from_max = 0.5\n"
                              "            float outputs:result\n        }\n"
                              "        def Shader \"Glow\"\n        {\n"
                              "            uniform token info:id = \"cycles_emission\"\n"
                              "            color3f inputs:color = (0.8, 0.8, 0.8)\n"
                              "            float inputs:strength = 1\n"
                              "            token outputs:emission\n        }\n"
                              "        def Shader \"Clear\"\n        {\n"
                              "            uniform token info:id = \"cycles_transparent_bsdf\"\n"
                              "            color3f inputs:color = (1, 1, 1)\n"
                              "            token outputs:BSDF\n        }\n"
                              "        def Shader \"Mix\"\n        {\n"
                              "            uniform token info:id = \"cycles_mix_closure\"\n"
                              "            float inputs:fac.connect = </World/Ramp/Range.outputs:result>\n"
                              "            token inputs:closure1.connect = </World/Ramp/Glow.outputs:emission>\n"
                              "            token inputs:closure2.connect = </World/Ramp/Clear.outputs:BSDF>\n"
                              "            token outputs:closure\n        }\n    }\n"
                              "    def Mesh \"Card\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                              "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "        point3f[] points = [(-2, -2, 0), (0.5, -2, 0), (0.5, 2, 0), (-2, 2, 0)]\n"
                              "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                              "        rel material:binding = </World/Ramp>\n    }\n"
                              "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(scene, kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int a = deepChannel(result.deep, "A");
    const int colour[3] = { deepChannel(result.deep, "R"), deepChannel(result.deep, "G"), deepChannel(result.deep, "B") };
    ASSERT_TRUE(a >= 0 && colour[0] >= 0 && colour[1] >= 0 && colour[2] >= 0);

    // The width of a pixel on the z = 0 plane, 10 units from the camera.
    const double pixelWidth = 10. * 15.2908 / 50. / kSize;
    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    int edgePixels = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const float coverage = result.rgba[p * 4 + 3];
        const double x = ((double)(p % kSize) + 0.5 - kSize / 2.) * pixelWidth;
        // The pixel filter reaches past the pixel, so the ramp's ends are left out.
        if ((x > 2. * pixelWidth) && (x < 0.5 - 2. * pixelWidth)) {
            EXPECT_NEAR(1. - x / 0.5, coverage, 0.02) << "pixel " << p << " at x = " << x;
        }
        if ((coverage < 0.02f) || (coverage > 0.98f)) {
            continue;
        }
        ++edgePixels;
        const std::uint64_t offset = result.deep.samples->offsets[p];
        const std::uint32_t count = result.deep.samples->sampleCounts[p];
        ASSERT_GT(count, 0u) << "pixel " << p << " is " << coverage << " covered";
        for (std::uint32_t s = 0; s < count; ++s) {
            const float alpha = result.deep.samples->channels[a][offset + s];
            EXPECT_GE(alpha, 0.f) << "pixel " << p << ", sample " << s;
            EXPECT_LE(alpha, coverage + 1e-3f) << "pixel " << p << " is " << coverage << " covered, sample " << s;
            for (int c = 0; c < 3; ++c) {
                EXPECT_LE(result.deep.samples->channels[colour[c]][offset + s], 0.8f * alpha + 1e-3f)
                    << "pixel " << p << ", sample " << s << ", channel " << c;
            }
        }
        EXPECT_NEAR(coverage, flattenDeep(result.deep, p)[3], 1e-3) << "pixel " << p;
    }
    // The ramp is 0.5 wide, about ten and a half pixels: ten columns have their centres on it.
    EXPECT_GE(edgePixels, 10 * kSize);
}

// A card half transparent, its other half two diffuse closures, whose sample weights add up to twice
// the transparent one's: picked by sample weight, a path would go through it a third of the time
// and carry on with one and a half times its weight, taking back more than its sample holds. Its
// samples' alpha is never below 0 or above 1, each pixel flattens to its coverage, and over the
// inside of the card the coverage averages to the card's opacity of 0.5: each of about 1400 pixels
// of 64 paths that stop or go through has a standard deviation of 0.0625, so the mean's is 0.0017,
// and 0.01 is six.
TEST_F(USDRenderCyclesDeepTest, ACardWhoseOtherClosuresOutweighItsTransparencyStopsNoLessThanNothing)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string scene = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                              "    def Material \"Half\"\n    {\n"
                              "        token outputs:cycles:surface.connect = </World/Half/Mix.outputs:closure>\n"
                              "        def Shader \"Matte\"\n        {\n"
                              "            uniform token info:id = \"cycles_diffuse_bsdf\"\n"
                              "            color3f inputs:color = (1, 1, 1)\n"
                              "            token outputs:BSDF\n        }\n"
                              "        def Shader \"Sheet\"\n        {\n"
                              "            uniform token info:id = \"cycles_diffuse_bsdf\"\n"
                              "            color3f inputs:color = (1, 1, 1)\n"
                              "            token outputs:BSDF\n        }\n"
                              "        def Shader \"Both\"\n        {\n"
                              "            uniform token info:id = \"cycles_add_closure\"\n"
                              "            token inputs:closure1.connect = </World/Half/Matte.outputs:BSDF>\n"
                              "            token inputs:closure2.connect = </World/Half/Sheet.outputs:BSDF>\n"
                              "            token outputs:closure\n        }\n"
                              "        def Shader \"Clear\"\n        {\n"
                              "            uniform token info:id = \"cycles_transparent_bsdf\"\n"
                              "            color3f inputs:color = (1, 1, 1)\n"
                              "            token outputs:BSDF\n        }\n"
                              "        def Shader \"Mix\"\n        {\n"
                              "            uniform token info:id = \"cycles_mix_closure\"\n"
                              "            float inputs:fac = 0.5\n"
                              "            token inputs:closure1.connect = </World/Half/Both.outputs:closure>\n"
                              "            token inputs:closure2.connect = </World/Half/Clear.outputs:BSDF>\n"
                              "            token outputs:closure\n        }\n    }\n"
                              "    def Mesh \"Card\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                              "        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
                              "        uniform token subdivisionScheme = \"none\"\n        uniform bool doubleSided = 1\n"
                              "        rel material:binding = </World/Half>\n    }\n"
                              "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(scene, kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int a = deepChannel(result.deep, "A");
    ASSERT_GE(a, 0);

    // The width of a pixel on the z = 0 plane, 10 units from the camera.
    const double pixelWidth = 10. * 15.2908 / 50. / kSize;
    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    double insideSum = 0.;
    int inside = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const float coverage = result.rgba[p * 4 + 3];
        const std::uint64_t offset = result.deep.samples->offsets[p];
        const std::uint32_t count = result.deep.samples->sampleCounts[p];
        for (std::uint32_t s = 0; s < count; ++s) {
            const float alpha = result.deep.samples->channels[a][offset + s];
            EXPECT_GE(alpha, 0.f) << "pixel " << p << ", sample " << s;
            EXPECT_LE(alpha, 1.f + 1e-3f) << "pixel " << p << ", sample " << s;
        }
        EXPECT_NEAR(coverage, flattenDeep(result.deep, p)[3], 1e-3) << "pixel " << p;
        const double x = ((double)(p % kSize) + 0.5 - kSize / 2.) * pixelWidth;
        const double y = ((double)(p / kSize) + 0.5 - kSize / 2.) * pixelWidth;
        // The pixel filter reaches past the pixel, so the card's edges are left out.
        if ((std::abs(x) < 1. - 2. * pixelWidth) && (std::abs(y) < 1. - 2. * pixelWidth)) {
            insideSum += coverage;
            ++inside;
        }
    }
    ASSERT_GT(inside, 900);
    EXPECT_NEAR(0.5, insideSum / inside, 0.01);
}

// A fog whose density falls from 2 within 0.1 of its centre to 0 at 0.45, as does its emission, so
// each stretch of it gives off light in step with the light it stops: a sample's colour is its
// alpha times the emission colour, up to the noise of the paths. At its soft edge each pixel's
// deep samples stay within the pixel's coverage and flatten to it.
TEST_F(USDRenderCyclesDeepTest, ASoftFogsEdgeSamplesStayWithinItsCoverage)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::string scene = "#usda 1.0\n(\n    upAxis = \"Y\"\n)\n\ndef Xform \"World\"\n{\n"
                              "    def Material \"Puff\"\n    {\n"
                              "        token outputs:cycles:volume.connect = </World/Puff/Volume.outputs:volume>\n"
                              "        def Shader \"Coords\"\n        {\n"
                              "            uniform token info:id = \"cycles_texture_coordinate\"\n"
                              "            point3f outputs:object\n        }\n"
                              "        def Shader \"Radius\"\n        {\n"
                              "            uniform token info:id = \"cycles_vector_math\"\n"
                              "            uniform token inputs:math_type = \"length\"\n"
                              "            vector3f inputs:vector1.connect = </World/Puff/Coords.outputs:object>\n"
                              "            float outputs:value\n        }\n"
                              "        def Shader \"Falloff\"\n        {\n"
                              "            uniform token info:id = \"cycles_map_range\"\n"
                              "            float inputs:value.connect = </World/Puff/Radius.outputs:value>\n"
                              "            float inputs:from_min = 0.2\n"
                              "            float inputs:from_max = 0.9\n"
                              "            float inputs:to_min = 2\n"
                              "            float inputs:to_max = 0\n"
                              "            bool inputs:clamp = 1\n"
                              "            float outputs:result\n        }\n"
                              "        def Shader \"Volume\"\n        {\n"
                              "            uniform token info:id = \"cycles_principled_volume\"\n"
                              "            float inputs:density.connect = </World/Puff/Falloff.outputs:result>\n"
                              "            float inputs:emission_strength.connect = </World/Puff/Falloff.outputs:result>\n"
                              "            color3f inputs:color = (0, 0, 0)\n"
                              "            color3f inputs:absorption_color = (0, 0, 0)\n"
                              "            color3f inputs:emission_color = (1, 0.5, 0.25)\n"
                              "            token outputs:volume\n        }\n    }\n"
                              "    def Cube \"Box\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                              "        double size = 2\n"
                              "        float3 xformOp:scale = (0.5, 0.5, 0.5)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                              "        rel material:binding = </World/Puff>\n    }\n"
                              "    def Camera \"Cam\"\n    {\n        double3 xformOp:translate = (0, 0, 10)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n}\n";
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(scene, kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int a = deepChannel(result.deep, "A");
    const int colour[3] = { deepChannel(result.deep, "R"), deepChannel(result.deep, "G"), deepChannel(result.deep, "B") };
    ASSERT_TRUE(a >= 0 && colour[0] >= 0 && colour[1] >= 0 && colour[2] >= 0);
    const float emission[3] = { 1.f, 0.5f, 0.25f };
    // A path's stops add up to what its throughput gave up, which is the colour pass's alpha, so
    // the samples flatten to the coverage. Its light is what the fog emitted along the same
    // throughput, which adds up to the emission colour times that alpha only over many paths: the
    // noise of 64.
    const float noise = 0.03f;

    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    int edgePixels = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const float coverage = result.rgba[p * 4 + 3];
        if ((coverage < 0.02f) || (coverage > 0.98f)) {
            continue;
        }
        ++edgePixels;
        const std::uint64_t offset = result.deep.samples->offsets[p];
        const std::uint32_t count = result.deep.samples->sampleCounts[p];
        ASSERT_GT(count, 0u) << "pixel " << p << " is " << coverage << " covered";
        for (std::uint32_t s = 0; s < count; ++s) {
            const float alpha = result.deep.samples->channels[a][offset + s];
            EXPECT_GE(alpha, 0.f) << "pixel " << p << ", sample " << s;
            EXPECT_LE(alpha, coverage + 1e-3f) << "pixel " << p << " is " << coverage << " covered, sample " << s;
            for (int c = 0; c < 3; ++c) {
                EXPECT_LE(result.deep.samples->channels[colour[c]][offset + s], emission[c] * alpha + noise)
                    << "pixel " << p << ", sample " << s << ", channel " << c;
            }
        }
        EXPECT_NEAR(coverage, flattenDeep(result.deep, p)[3], 1e-3) << "pixel " << p;
    }
    EXPECT_GT(edgePixels, 20);
}

// A fog box splits into deep samples by how its opacity builds up, not into a fixed count: one 0.2
// deep at density 0.05, which stops 1% of the light, is one sample, while one 4 deep at density 2,
// which stops all but 0.03%, is several. Either way the samples add up to the box's opacity.
TEST_F(USDRenderCyclesDeepTest, AThinFaintFogIsOneSampleAndADeepDenseOneSeveral)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result thin;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(0.8, 0.05), kSize, transparentFilm(), false, &thin));
    ASSERT_TRUE(thin.deep.valid()) << thin.deepFailure;
    HydraRender::Result dense;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-3., 2.), kSize, transparentFilm(), false, &dense));
    ASSERT_TRUE(dense.deep.valid()) << dense.deepFailure;

    const int z = deepChannel(thin.deep, "Z");
    const int zBack = deepChannel(thin.deep, "ZBack");
    const int a = deepChannel(thin.deep, "A");
    ASSERT_TRUE(z >= 0 && zBack >= 0 && a >= 0);
    ASSERT_EQ(thin.deep.channelNames, dense.deep.channelNames);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    for (std::size_t p = 0; p < pixels; ++p) {
        EXPECT_EQ(1u, expectUniformFogSegments(thin.deep, z, zBack, a, p, flattenDeep(thin.deep, p)[3], 0.05, 9.2, "thin fog")) << "pixel " << p;
        EXPECT_GE(expectUniformFogSegments(dense.deep, z, zBack, a, p, flattenDeep(dense.deep, p)[3], 2., 13., "dense fog"), 3u) << "pixel " << p;
    }
}

// Volume Compression trades samples for error: at 0 the dense fog box keeps as many samples as
// Deep Working Samples lets a volume have, at 10 one, and both add up to the box's opacity.
TEST_F(USDRenderCyclesDeepTest, VolumeCompressionZeroKeepsMoreSamplesThanTen)
{
    if (!cyclesOrSkip()) {
        return;
    }
    std::map<std::string, PXR_NS::VtValue> lossless = transparentFilm();
    lossless["cycles:film:deep_volume_compression"] = PXR_NS::VtValue(0.f);
    HydraRender::Result fine;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-3., 2.), kSize, lossless, false, &fine));
    ASSERT_TRUE(fine.deep.valid()) << fine.deepFailure;
    std::map<std::string, PXR_NS::VtValue> coarsest = transparentFilm();
    coarsest["cycles:film:deep_volume_compression"] = PXR_NS::VtValue(10.f);
    HydraRender::Result coarse;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-3., 2.), kSize, coarsest, false, &coarse));
    ASSERT_TRUE(coarse.deep.valid()) << coarse.deepFailure;

    const int z = deepChannel(fine.deep, "Z");
    const int zBack = deepChannel(fine.deep, "ZBack");
    const int a = deepChannel(fine.deep, "A");
    ASSERT_TRUE(z >= 0 && zBack >= 0 && a >= 0);
    ASSERT_EQ(fine.deep.channelNames, coarse.deep.channelNames);

    const std::size_t pixels = (std::size_t)kSize * kSize;
    for (std::size_t p = 0; p < pixels; ++p) {
        const std::size_t fineSegments = expectUniformFogSegments(fine.deep, z, zBack, a, p, flattenDeep(fine.deep, p)[3], 2., 13., "compression 0");
        const std::size_t coarseSegments = expectUniformFogSegments(coarse.deep, z, zBack, a, p, flattenDeep(coarse.deep, p)[3], 2., 13., "compression 10");
        EXPECT_EQ(1u, coarseSegments) << "pixel " << p;
        EXPECT_GT(fineSegments, coarseSegments) << "pixel " << p;
    }
}

// A VDB fog gives segment samples where the camera sees its sphere, within the sphere's depths. The
// volume is the scene's only object and there is no dome light: the first object must not be taken
// for the world, whose volume is always integrated as homogeneous.
TEST_F(USDRenderCyclesDeepTest, AVdbFogGivesSegments)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result result;
    ASSERT_TRUE(renderDeepResult(vdbFogScene(), kSize, transparentFilm(), false, &result));
    ASSERT_TRUE(result.deep.valid()) << result.deepFailure;
    const int z = deepChannel(result.deep, "Z");
    const int zBack = deepChannel(result.deep, "ZBack");
    ASSERT_TRUE(z >= 0 && zBack >= 0);

    // Separates "the VDB never rendered" from "it rendered but wrote no deep segments": the flat
    // alpha of this same render is checked first, at the sphere's centre (x = -0.625, column 18 of
    // the middle row at 20.93 pixels a unit, the 15.2908 mm default vertical aperture filling the
    // square frame).
    const std::size_t pixels = (std::size_t)kSize * kSize;
    ASSERT_EQ(pixels * 4, result.rgba.size());
    float maxAlpha = 0.f;
    for (std::size_t p = 0; p < pixels; ++p) {
        maxAlpha = std::max(maxAlpha, result.rgba[p * 4 + 3]);
    }
    std::uint64_t totalSamples = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        totalSamples += result.deep.samples->sampleCounts[p];
    }
    const float centreAlpha = result.rgba[pixelIndex(18, kSize / 2) * 4 + 3];
    ASSERT_GT(centreAlpha, 0.f) << "the VDB volume has no opacity: flat alpha at the sphere's centre is " << centreAlpha
                                << ", max flat alpha " << maxAlpha << ", total deep samples " << totalSamples
                                << "; warning: " << result.warning << "; errors: " << result.errors;

    int withSegments = 0;
    for (std::size_t p = 0; p < pixels; ++p) {
        const std::vector<std::pair<float, float>> segments = volumeSamples(result.deep, z, zBack, p);
        withSegments += segments.empty() ? 0 : 1;
        for (const std::pair<float, float>& segment : segments) {
            EXPECT_GE(segment.first, 9.3f) << "pixel " << p;
            EXPECT_LE(segment.second, 10.7f) << "pixel " << p;
        }
    }
    EXPECT_GT(withSegments, 10) << "the volume rendered (flat alpha " << centreAlpha << " at its centre, max " << maxAlpha
                                << ") but " << totalSamples << " deep samples in all hold " << withSegments << " pixels of segments";
}

// An opaque card at z = 0 holding out the fog box, as DeepMerge's Holdout does (the OpenEXR split of
// a volume sample: the part in front of the card keeps 1 - (1 - alpha)^fraction of its alpha and its
// colour in the same ratio), gives what Cycles renders of the box cut at the card.
TEST_F(USDRenderCyclesDeepTest, AFogHeldOutByACardMatchesTheFogInFrontOfIt)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::Result deep;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(-1.), kSize, transparentFilm(), false, &deep));
    ASSERT_TRUE(deep.deep.valid()) << deep.deepFailure;
    HydraRender::Result cut;
    ASSERT_TRUE(renderDeepResult(fogBoxScene(0.), kSize, transparentFilm(), false, &cut));
    const int z = deepChannel(deep.deep, "Z");
    const int zBack = deepChannel(deep.deep, "ZBack");
    const int channels[4] = { deepChannel(deep.deep, "R"), deepChannel(deep.deep, "G"), deepChannel(deep.deep, "B"), deepChannel(deep.deep, "A") };
    ASSERT_TRUE(z >= 0 && zBack >= 0 && channels[0] >= 0 && channels[3] >= 0);
    const double cardDepth = 10.;

    const std::size_t pixels = (std::size_t)kSize * kSize;
    double worst = 0.;
    for (std::size_t p = 0; p < pixels; ++p) {
        std::vector<std::array<double, 6>> samples;
        const std::uint64_t offset = deep.deep.samples->offsets[p];
        for (std::uint32_t s = 0; s < deep.deep.samples->sampleCounts[p]; ++s) {
            std::array<double, 6> sample;
            sample[0] = deep.deep.samples->channels[z][offset + s];
            sample[1] = deep.deep.samples->channels[zBack][offset + s];
            for (int c = 0; c < 4; ++c) {
                sample[2 + c] = deep.deep.samples->channels[channels[c]][offset + s];
            }
            samples.push_back(sample);
        }
        std::sort(samples.begin(), samples.end());
        std::array<double, 4> held = { 0., 0., 0., 0. };
        for (std::array<double, 6>& sample : samples) {
            if (sample[0] >= cardDepth) {
                continue;
            }
            if (sample[1] > cardDepth) {
                const double alpha = sample[5];
                const double fraction = (cardDepth - sample[0]) / (sample[1] - sample[0]);
                const double kept = (alpha >= 1.) ? 1. : 1. - std::pow(1. - alpha, fraction);
                const double scale = (alpha > 0.) ? kept / alpha : fraction;
                for (int c = 0; c < 4; ++c) {
                    sample[2 + c] *= scale;
                }
            }
            const double transmitted = 1. - held[3];
            for (int c = 0; c < 4; ++c) {
                held[c] += transmitted * sample[2 + c];
            }
        }
        for (int c = 0; c < 4; ++c) {
            worst = std::max(worst, std::abs(held[c] - (double)cut.rgba[p * 4 + c]));
        }
    }
    EXPECT_GT(cut.rgba[(pixels / 2) * 4 + 3], 0.3f);
    EXPECT_LE(worst, 2e-3);
}

// A lit fog that scatters, in front of an opaque card, holds the card out by its transmittance through
// the whole of its depth however a camera path through it scatters or ends: over the inside of the
// sphere, the alpha of its samples in front of the card averages to the flat alpha of the fog alone,
// with either volume integrator. Each mean is of about 200 pixels of 64 samples whose alphas lie in
// [0, 1], so the two differ by at most 0.0063 a standard deviation: 0.02 is over three.
TEST_F(USDRenderCyclesDeepTest, AScatteringFogHoldsOutByItsWholeTransmittance)
{
    if (!cyclesOrSkip()) {
        return;
    }
    for (const bool rayMarching : { false, true }) {
        std::map<std::string, PXR_NS::VtValue> settings = transparentFilm();
        settings["cycles:integrator:volume_ray_marching"] = PXR_NS::VtValue(rayMarching);
        HydraRender::Result deep;
        ASSERT_TRUE(renderDeepResult(scatteringVdbFogScene(true), kSize, settings, false, &deep));
        ASSERT_TRUE(deep.deep.valid()) << deep.deepFailure;
        HydraRender::Result alone;
        ASSERT_TRUE(renderDeepResult(scatteringVdbFogScene(false), kSize, settings, false, &alone));
        ASSERT_EQ((std::size_t)kSize * kSize * 4, alone.rgba.size());
        const int z = deepChannel(deep.deep, "Z");
        const int a = deepChannel(deep.deep, "A");
        ASSERT_TRUE(z >= 0 && a >= 0);
        const double cardDepth = 12.;

        // The sphere's centre is column 18 of the middle row and its radius 10.5 pixels.
        const int centreX = 18;
        const int centreY = kSize / 2;
        const int radius = 8;
        double deepSum = 0.;
        double flatSum = 0.;
        int counted = 0;
        for (int y = centreY - radius; y <= centreY + radius; ++y) {
            for (int x = centreX - radius; x <= centreX + radius; ++x) {
                if ((x - centreX) * (x - centreX) + (y - centreY) * (y - centreY) > radius * radius) {
                    continue;
                }
                const std::size_t p = pixelIndex(x, y);
                std::vector<std::pair<double, double>> samples;
                const std::uint64_t offset = deep.deep.samples->offsets[p];
                for (std::uint32_t s = 0; s < deep.deep.samples->sampleCounts[p]; ++s) {
                    samples.push_back(std::make_pair((double)deep.deep.samples->channels[z][offset + s], (double)deep.deep.samples->channels[a][offset + s]));
                }
                std::sort(samples.begin(), samples.end());
                double fog = 0.;
                for (const std::pair<double, double>& sample : samples) {
                    if (sample.first < cardDepth - 0.5) {
                        fog += (1. - fog) * sample.second;
                    }
                }
                deepSum += fog;
                flatSum += alone.rgba[p * 4 + 3];
                ++counted;
            }
        }
        ASSERT_GT(counted, 150);
        const double flatMean = flatSum / counted;
        EXPECT_GT(flatMean, 0.1) << "ray marching " << rayMarching;
        EXPECT_NEAR(flatMean, deepSum / counted, 0.02) << "ray marching " << rayMarching;
    }
}

// A deep card behind the whole scene, combined with Cycles' deep render and flattened, is the colour
// pass over the card; held out by the render, it is the card through what the colour pass's alpha
// lets by. The colour pass comes from a render with the deep AOV, as the node's, so that both trace
// the same paths.
TEST_F(USDRenderCyclesDeepTest, ADeepCardCompsWithTheRenderAsItsColourPassSays)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const std::size_t pixels = (std::size_t)kSize * kSize;
    HydraRender::Result flat;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), kSize, std::map<std::string, PXR_NS::VtValue>(), false, &flat));
    ASSERT_EQ(pixels * 4, flat.rgba.size());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = createDeepRender(tmp);
    ASSERT_TRUE(bool(node));
    const double card[3] = { 0.2, 0.6, 0.9 };
    const double cardDepth = 20.;
    NodePtr behind = createDeepCard(card[0], card[1], card[2], cardDepth);
    ASSERT_TRUE(bool(behind));
    NodePtr combined = createFlattenedMerge(node, behind, "combine");
    ASSERT_TRUE(bool(combined));
    NodePtr heldCard = createDeepCard(card[0], card[1], card[2], cardDepth);
    ASSERT_TRUE(bool(heldCard));
    NodePtr held = createFlattenedMerge(heldCard, node, "holdout");
    ASSERT_TRUE(bool(held));
    NodePtr alone = createAfter(PLUGINID_NATRON_DEEPTOIMAGE, node);
    ASSERT_TRUE(bool(alone));
    RenderedPlane alonePlane;
    ASSERT_TRUE(renderRgba(alone, &alonePlane));
    RenderedPlane combinedPlane;
    ASSERT_TRUE(renderRgba(combined, &combinedPlane));
    RenderedPlane heldPlane;
    ASSERT_TRUE(renderRgba(held, &heldPlane));

    std::size_t partial = 0;
    double aloneWorst = 0.;
    double combinedWorst = 0.;
    double heldWorst = 0.;
    for (std::size_t p = 0; p < pixels; ++p) {
        const double alpha = flat.rgba[p * 4 + 3];
        partial += ((alpha > 0.01) && (alpha < 0.99)) ? 1 : 0;
        for (int c = 0; c < 4; ++c) {
            const double colour = flat.rgba[p * 4 + c];
            const double cardValue = (c < 3) ? card[c] : 1.;
            aloneWorst = std::max(aloneWorst, std::abs(colour - (double)alonePlane.pixels[p * 4 + c]));
            combinedWorst = std::max(combinedWorst, std::abs(colour + (1. - alpha) * cardValue - (double)combinedPlane.pixels[p * 4 + c]));
            heldWorst = std::max(heldWorst, std::abs((1. - alpha) * cardValue - (double)heldPlane.pixels[p * 4 + c]));
        }
    }
    EXPECT_GT(partial, pixels / 16) << "the cards do not show as partly transparent";
    EXPECT_LE(aloneWorst, 2e-3) << "the node's deep render does not flatten to the colour pass";
    EXPECT_LE(combinedWorst, 2e-3);
    EXPECT_LE(heldWorst, 2e-3);
}

// Aborting a render with the deep AOV bound returns within a second. Its release leaves no engine,
// deep buffers and all, and the next deep render of the scene succeeds.
TEST_F(USDRenderCyclesDeepTest, AnAbortedDeepRenderReturnsWithinASecond)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(1000000));
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = writeScene(tmp, "deep-cards.usda", deepCardsScene());
    ASSERT_FALSE(path.empty());
    NodePtr reader;
    NodePtr node = createGraph(&reader, path.c_str());
    ASSERT_TRUE(bool(node));
    static const int owner = 0;
    HydraRender::Request request;
    ASSERT_TRUE(cyclesRequest(reader, &owner, &request));
    HydraRender::Aov deepAov;
    deepAov.name = CyclesAovs::deepAov();
    request.aovs.push_back(deepAov);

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
    EXPECT_FALSE(HydraRender::render(request, &result, &error));
    const Clock::time_point returnedAt = Clock::now();
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_LT(std::chrono::duration<double>(returnedAt - abortedAt).count(), 1.);
    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());

    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(16));
    request.aborted = []() {
        return false;
    };
    HydraRender::Result after;
    error.clear();
    EXPECT_TRUE(HydraRender::render(request, &after, &error)) << error;
    EXPECT_TRUE(after.deep.valid()) << after.deepFailure;
    EXPECT_GT(after.trace.deepBytes, 0);
    HydraRender::release(&owner);
    EXPECT_EQ(0u, HydraRender::getCpuEngineCount());

    // The released engine's buffers are not carried into the next one.
    request.aovs.clear();
    HydraRender::Result plain;
    error.clear();
    EXPECT_TRUE(HydraRender::render(request, &plain, &error)) << error;
    EXPECT_EQ(0, plain.trace.deepBytes);
    HydraRender::release(&owner);
}

// The deep buffers of a 1920x1080 frame at one sample, Full and Opacity Only, printed for memory
// figures; Opacity Only's are the smaller, and Full's within the working samples:
// a pixel's 16 slots of 8 floats, and two counts, of the slots it claimed and of the camera paths
// traced through it.
TEST_F(USDRenderCyclesDeepTest, ReportsTheDeepBuffersOfA1080pFrame)
{
    if (!cyclesOrSkip()) {
        return;
    }
    const int width = 1920;
    const int height = 1080;
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["cycles:samples"] = PXR_NS::VtValue(1);
    HydraRender::Result full;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), width, settings, false, &full, height));
    ASSERT_TRUE(full.deep.valid()) << full.deepFailure;
    const std::int64_t fullBytes = full.trace.deepBytes;
    full = HydraRender::Result();
    HydraRender::Result opacity;
    ASSERT_TRUE(renderDeepResult(deepCardsScene(), width, settings, true, &opacity, height));
    ASSERT_TRUE(opacity.deep.valid()) << opacity.deepFailure;
    const std::int64_t opacityBytes = opacity.trace.deepBytes;

    std::cout << "[ deep   ] " << width << "x" << height << " deep buffers: Full " << fullBytes << " bytes, Opacity Only " << opacityBytes << " bytes" << std::endl;
    const std::int64_t pixels = (std::int64_t)width * height;
    EXPECT_GT(opacityBytes, 0);
    EXPECT_LT(opacityBytes, fullBytes);
    EXPECT_LE(fullBytes, pixels * (16 * 8 * (std::int64_t)sizeof(float) + 2 * (std::int64_t)sizeof(std::uint32_t)));
}
