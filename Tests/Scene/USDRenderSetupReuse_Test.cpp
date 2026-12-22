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
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <list>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const int kWidth = 200;
const int kHeight = 100;

// A square that emits (2, 1, 0.5) and reflects nothing.
const char* const kGlowingCard = R"(#usda 1.0
(
    upAxis = "Y"
)

def Mesh "Card" (
    prepend apiSchemas = ["MaterialBindingAPI"]
)
{
    uniform token subdivisionScheme = "none"
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    rel material:binding = </Glow>
}

def Material "Glow"
{
    token outputs:surface.connect = </Glow/Surface.outputs:surface>

    def Shader "Surface"
    {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor = (0, 0, 0)
        color3f inputs:emissiveColor = (2, 1, 0.5)
        float inputs:roughness = 1
        token outputs:surface
    }
}
)";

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
    std::cout << "[  SKIPPED ] USDRenderSetupReuse: " << error << std::endl;

    return true;
}
} // anon namespace

class USDRenderSetupReuseTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // The settings off the main thread, which is given a provisional summary until a worker read
    // it, so that the counters below move for the render alone.
    static void settle(const NodePtr& node)
    {
        USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
        ASSERT_TRUE(render != nullptr);
        std::string error;
        const bool known = std::async(std::launch::async, [render, &error]() {
            std::string id;

            return render->activeRenderer(1., ViewIdx(0), &id, &error); }).get();
        ASSERT_TRUE(known) << error;
        ASSERT_TRUE(render->waitForSettingsReads(10000));
    }
};

// A camera move keeps the setup's settings and reads only the camera, walking the scene's layers
// once for the setup's structure digest; an edit of the settings prim reads the whole setup again.
TEST_F(USDRenderSetupReuseTest, ACameraEditReadsOnlyTheCameraAndASettingsEditReadsTheSetupAgain)
{
    if (skipWithoutGL()) {
        return;
    }
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_NE(reader, nullptr);
    ASSERT_NE(settings, nullptr);
    ASSERT_NE(transform, nullptr);
    ASSERT_NE(node, nullptr);
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_NE(file, nullptr);
    file->setValue(std::string(kFixture));
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight));
    KnobString* pattern = dynamic_cast<KnobString*>(transform->getKnobByName(kUSDEditTransformParamPrimPattern).get());
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    KnobBool* disableMotionBlur = dynamic_cast<KnobBool*>(settings->getKnobByName(kUSDRenderSettingsParamDisableMotionBlur).get());
    ASSERT_NE(pattern, nullptr);
    ASSERT_NE(translate, nullptr);
    ASSERT_NE(disableMotionBlur, nullptr);
    pattern->setValue(std::string("/World/Cam"));
    connectNodes(reader, settings, 0, true);
    connectNodes(settings, transform, 0, true);
    connectNodes(transform, node, 0, true);

    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    // Clearing every cache would purge the node's kept setups too: only the images go, so that each
    // render runs again.
    auto render = [&]() {
        planes.clear();
        appPTR->clearNodeCache();
        appPTR->clearDiskCache();

        return renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), colour, &planes, &error, false /*byPassCache*/);
    };

    settle(node);
    ASSERT_TRUE(render()) << error;
    ASSERT_FALSE(planes.empty());
    const std::vector<float> before = planes[0].pixels;

    translate->setValue(0.5, ViewSpec::all(), 0);
    settle(node);
    std::uint64_t setupReads = USDRender::renderSetupReadCount();
    std::uint64_t reuses = USDRender::renderSetupReuseCount();
    std::uint64_t cameraReads = USDRender::renderSetupCameraReadCount();
    std::uint64_t primReads = USDRender::settingsPrimReadCount();
    std::uint64_t digests = USDRender::renderSetupStructureDigestCount();
    ASSERT_TRUE(render()) << error;
    EXPECT_EQ(setupReads, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 1, USDRender::renderSetupReuseCount());
    EXPECT_EQ(cameraReads + 1, USDRender::renderSetupCameraReadCount());
    EXPECT_EQ(primReads, USDRender::settingsPrimReadCount());
    EXPECT_EQ(digests + 1, USDRender::renderSetupStructureDigestCount());
    ASSERT_FALSE(planes.empty());
    EXPECT_NE(before, planes[0].pixels);

    disableMotionBlur->setValue(!disableMotionBlur->getValue());
    settle(node);
    setupReads = USDRender::renderSetupReadCount();
    reuses = USDRender::renderSetupReuseCount();
    cameraReads = USDRender::renderSetupCameraReadCount();
    primReads = USDRender::settingsPrimReadCount();
    ASSERT_TRUE(render()) << error;
    EXPECT_EQ(setupReads + 1, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses, USDRender::renderSetupReuseCount());
    EXPECT_EQ(cameraReads, USDRender::renderSetupCameraReadCount());
    EXPECT_LT(primReads, USDRender::settingsPrimReadCount());
}

// Both exposures are off the default, so the camera holds the same attributes before and after the
// edit: a newly authored one changes the scene's structure, which reads the whole setup again.
TEST_F(USDRenderSetupReuseTest, AnExposureEditOnTheSameFrameRescalesTheLightOnTheKeptSetup)
{
    if (skipWithoutGL()) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string cardPath = dir.filePath(QString::fromUtf8("card.usda")).toStdString();
    {
        std::ofstream card(cardPath);
        card << kGlowingCard;
        ASSERT_TRUE(card.good());
    }
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_NE(reader, nullptr);
    ASSERT_NE(camera, nullptr);
    ASSERT_NE(merge, nullptr);
    ASSERT_NE(settings, nullptr);
    ASSERT_NE(node, nullptr);
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    KnobString* cameraPath = dynamic_cast<KnobString*>(camera->getKnobByName(kSceneParamPrimPath).get());
    KnobDouble* translate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
    KnobDouble* exposure = dynamic_cast<KnobDouble*>(camera->getKnobByName(kUSDCameraParamExposure).get());
    ASSERT_NE(file, nullptr);
    ASSERT_NE(cameraPath, nullptr);
    ASSERT_NE(translate, nullptr);
    ASSERT_NE(exposure, nullptr);
    file->setValue(cardPath);
    cameraPath->setValue(std::string("/Cam"));
    translate->setValue(10., ViewSpec::all(), 2);
    exposure->setValue(-1.);
    connectNodes(reader, merge, 0, true);
    connectNodes(camera, merge, 1, true);
    connectNodes(merge, settings, 0, true);
    connectNodes(settings, node, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/Cam", kWidth, kHeight));

    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());
    const std::size_t valueCount = (std::size_t)kWidth * kHeight * 4;
    std::vector<RenderedPlane> planes;
    std::string error;
    // Clearing every cache would purge the node's kept setups too.
    auto render = [&]() {
        planes.clear();
        appPTR->clearNodeCache();
        appPTR->clearDiskCache();

        return renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), colour, &planes, &error, false /*byPassCache*/);
    };

    settle(node);
    ASSERT_TRUE(render()) << error;
    ASSERT_FALSE(planes.empty());
    const std::vector<float> before = planes[0].pixels;
    ASSERT_EQ(valueCount, before.size());
    const std::size_t centre = ((std::size_t)(kHeight / 2) * kWidth + kWidth / 2) * 4;
    ASSERT_NEAR(1.f, before[centre], 0.05f) << "the card's red of 2, one stop down";

    exposure->setValue(-2.);
    settle(node);
    const std::uint64_t setupReads = USDRender::renderSetupReadCount();
    const std::uint64_t reuses = USDRender::renderSetupReuseCount();
    const std::uint64_t cameraReads = USDRender::renderSetupCameraReadCount();
    ASSERT_TRUE(render()) << error;
    EXPECT_EQ(setupReads, USDRender::renderSetupReadCount());
    EXPECT_EQ(reuses + 1, USDRender::renderSetupReuseCount());
    EXPECT_EQ(cameraReads + 1, USDRender::renderSetupCameraReadCount());
    ASSERT_FALSE(planes.empty());
    const std::vector<float>& after = planes[0].pixels;
    ASSERT_EQ(valueCount, after.size());
    EXPECT_NEAR(0.5f, after[centre], 0.025f);
    float worst = 0.f;
    for (std::size_t i = 0; i < valueCount; ++i) {
        const float expected = ((i % 4) == 3) ? before[i] : (before[i] * 0.5f);
        worst = std::max(worst, std::abs(after[i] - expected));
    }
    EXPECT_LE(worst, 1e-3f);
}
