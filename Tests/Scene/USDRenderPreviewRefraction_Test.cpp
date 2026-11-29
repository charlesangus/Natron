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
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>

#include "BaseTest.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/Scene/CyclesTestUtils.h"
#include "Tests/TestWatchdog.h"
#include "ofxNatron.h"

NATRON_NAMESPACE_USING

/*
 * A UsdPreviewSurface glass ball in front of a card, Tests/fixtures/scene-preview-refraction.usda,
 * through each path-tracing delegate. The card's left half emits red and its right half green; at
 * ior 1.5 the ball inverts it, so in the ball's left half the card shows green and in its right half
 * red. Seen straight through, as plain transparency, presence or a cutout give, the colours keep
 * their sides. The ball's columns are those whose whole pixel footprint, traced through the ball,
 * lands on the card at least 0.4 of the ball's radius from the seam, so every sample in a pixel finds
 * the one colour whether the mesh is shaded smooth or faceted.
 */

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-preview-refraction.usda";
const char* const kGlass = "/World/Looks/Glass/Surface";
const char* const kCamera = "/World/Cam";
const char* const kCyclesRendererId = "HdCyclesPlugin";
const int kSize = 32;
const int kRow = 16;
const int kCardLeftColumn = 2;
const int kCardRightColumn = 29;
const int kBallLeftColumn = 8;
const int kBallRightColumn = 23;
const float kExactAlpha = 1e-3f;
const float kSampledAlpha = 0.15f;

struct Rgba {
    float r;
    float g;
    float b;
    float a;
};

// The bundled gtest has no GTEST_SKIP, so the test returns early on false; requireVar=1 turns that
// skip into a failure.
bool
pluginOrSkip(const char* plugin,
             const char* requireVar,
             const char* reason)
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName(plugin)) {
        return true;
    }
    const char* require = std::getenv(requireVar);
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << requireVar << "=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

bool
moonRayOrSkip()
{
    return pluginOrSkip("hd_moonray", "NATRON_TEST_REQUIRE_MOONRAY",
                        "OpenUSD has no hd_moonray plug-in registered; this build image predates the "
                        "MoonRay render delegate (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2");
}

// Rows count from the bottom; kRow is the middle one either way.
Rgba
at(const std::vector<float>& rgba,
   int column)
{
    const std::size_t i = ((std::size_t)kRow * (std::size_t)kSize + (std::size_t)column) * 4;
    const Rgba p = { rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3] };

    return p;
}

::testing::AssertionResult
isRed(const Rgba& p)
{
    if ((p.r > 0.2f) && (p.r > 3.f * p.g)) {
        return ::testing::AssertionSuccess();
    }

    return ::testing::AssertionFailure() << "(" << p.r << ", " << p.g << ", " << p.b << ") is not red";
}

::testing::AssertionResult
isGreen(const Rgba& p)
{
    if ((p.g > 0.2f) && (p.g > 3.f * p.r)) {
        return ::testing::AssertionSuccess();
    }

    return ::testing::AssertionFailure() << "(" << p.r << ", " << p.g << ", " << p.b << ") is not green";
}

void
expectCardSeenDirectly(const std::vector<float>& rgba)
{
    EXPECT_TRUE(isRed(at(rgba, kCardLeftColumn)));
    EXPECT_TRUE(isGreen(at(rgba, kCardRightColumn)));
    EXPECT_NEAR(1.f, at(rgba, kCardLeftColumn).a, 1e-3f);
}

void
expectRefracted(const std::vector<float>& rgba,
                float alphaTolerance = kExactAlpha)
{
    expectCardSeenDirectly(rgba);
    EXPECT_TRUE(isGreen(at(rgba, kBallLeftColumn))) << "the ball does not invert the card behind it";
    EXPECT_TRUE(isRed(at(rgba, kBallRightColumn))) << "the ball does not invert the card behind it";
    EXPECT_NEAR(1.f, at(rgba, kBallLeftColumn).a, alphaTolerance);
}

void
expectSeenStraightThrough(const std::vector<float>& rgba,
                          float alphaTolerance = kExactAlpha)
{
    expectCardSeenDirectly(rgba);
    EXPECT_TRUE(isRed(at(rgba, kBallLeftColumn))) << "the ball bends the card behind it";
    EXPECT_TRUE(isGreen(at(rgba, kBallRightColumn))) << "the ball bends the card behind it";
    EXPECT_NEAR(1.f, at(rgba, kBallLeftColumn).a, alphaTolerance);
}

// Where the cutout removes the ball, the card is as bright as beside it.
void
expectCutAway(const std::vector<float>& rgba)
{
    expectCardSeenDirectly(rgba);
    EXPECT_NEAR(at(rgba, kCardLeftColumn).r, at(rgba, kBallLeftColumn).r, 0.05f);
    EXPECT_NEAR(at(rgba, kCardRightColumn).g, at(rgba, kBallRightColumn).g, 0.05f);
}

// Where the cutout keeps the ball, it is opaque, and its black surface hides the card.
void
expectOpaque(const std::vector<float>& rgba)
{
    expectCardSeenDirectly(rgba);
    const Rgba left = at(rgba, kBallLeftColumn);
    const Rgba right = at(rgba, kBallRightColumn);
    EXPECT_LT(left.r, 0.25f * at(rgba, kCardLeftColumn).r);
    EXPECT_LT(left.g, 0.25f * at(rgba, kCardRightColumn).g);
    EXPECT_LT(right.r, 0.25f * at(rgba, kCardLeftColumn).r);
    EXPECT_LT(right.g, 0.25f * at(rgba, kCardRightColumn).g);
    EXPECT_NEAR(1.f, left.a, 1e-3f);
}

const char* const kIorOne = "float inputs:ior = 1";
const char* const kPresence = "token inputs:opacityMode = \"presence\"";
const char* const kThresholdAbove = "float inputs:opacityThreshold = 0.5";
const char* const kThresholdBelow = "float inputs:opacityThreshold = 0.05";
} // anon namespace

class PreviewRefractionTestBase
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        if (::testing::Test::HasFailure() && !_rendered.empty()) {
            dumpRendered();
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

    // text as name in the temporary directory, its path in *path. False after a gtest failure.
    bool writeScene(const char* name,
                    const std::string& text,
                    std::string* path)
    {
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        *path = _dir.filePath(QString::fromUtf8(name)).toStdString();
        QFile file(QString::fromStdString(*path));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || (file.write(text.c_str()) <= 0)) {
            ADD_FAILURE() << "could not write " << *path;

            return false;
        }

        return true;
    }

    // The fixture, or with glassInput authored on the glass, through renderer: its RGBA in *rgba.
    // False after a gtest failure.
    bool render(const std::string& renderer,
                const char* glassInput,
                std::vector<float>* rgba)
    {
        std::string scene = kFixture;
        if (glassInput) {
            std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
            text += "over \"World\"\n{\n    over \"Looks\"\n    {\n        over \"Glass\"\n        {\n";
            text += "            over \"Surface\"\n            {\n";
            text += std::string("                ") + glassInput + "\n";
            text += "            }\n        }\n    }\n}\n";
            if (!writeScene("glass.usda", text, &scene)) {
                return false;
            }
        }

        return renderScene(renderer, scene, rgba);
    }

    // The fixture with the ball's doubleSided line removed, so the ball takes the schema's default,
    // through renderer.
    bool renderBallNotDoubleSided(const std::string& renderer,
                                  std::vector<float>* rgba)
    {
        QFile fixture(QString::fromUtf8(kFixture));
        if (!fixture.open(QIODevice::ReadOnly)) {
            ADD_FAILURE() << "could not read " << kFixture;

            return false;
        }
        std::string text = fixture.readAll().toStdString();
        const std::string line = "uniform bool doubleSided = 1";
        const std::size_t at = text.find(line);
        if ((at == std::string::npos) || (text.find("doubleSided", at + line.size()) != std::string::npos)) {
            ADD_FAILURE() << kFixture << " no longer authors doubleSided once, on the ball";

            return false;
        }
        text.erase(at, line.size());
        std::string scene;

        return writeScene("ball.usda", text, &scene) && renderScene(renderer, scene, rgba);
    }

    // The fixture with each card turned half a turn about its own vertical axis: each covers the
    // same region as before but faces away from the camera, and neither authors doubleSided.
    bool renderCardsFacingAway(const std::string& renderer,
                               std::vector<float>* rgba)
    {
        std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
        text += "over \"World\"\n{\n";
        const char* const cards[] = { "CardLeft", "CardRight" };
        const char* const offsets[] = { "(-4, 0, -6)", "(4, 0, -6)" };
        for (int i = 0; i < 2; ++i) {
            text += std::string("    over \"") + cards[i] + "\"\n    {\n";
            text += std::string("        double3 xformOp:translate = ") + offsets[i] + "\n";
            text += "        float xformOp:rotateY = 180\n";
            text += "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateY\"]\n";
            text += "    }\n";
        }
        text += "}\n";
        std::string scene;

        return writeScene("cards.usda", text, &scene) && renderScene(renderer, scene, rgba);
    }

    bool renderScene(const std::string& renderer,
                     const std::string& scene,
                     std::vector<float>* rgba)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !node) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* rendererKnob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !rendererKnob) {
            ADD_FAILURE() << "USDRead or USDRender lacks its file or renderer knob";

            return false;
        }
        file->setValue(scene);
        if (!selectRenderer(rendererKnob, renderer)) {
            ADD_FAILURE() << "the Renderer menu has no " << renderer;

            return false;
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, node, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return false;
        }

        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error);
        TestWatchdog::setPhase("test body");
        if (!ok) {
            ADD_FAILURE() << error;

            return false;
        }
        if ((planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)kSize * (std::size_t)kSize * 4)) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        *rgba = planes[0].pixels;
        _rendered = *rgba;

        return true;
    }

    // To $NATRON_GUI_TEST_OUT, else the working directory, named for the test.
    void dumpRendered() const
    {
        const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
        const char* outDir = std::getenv("NATRON_GUI_TEST_OUT");
        const QString dir = (outDir && *outDir) ? QString::fromUtf8(outDir) : QDir::currentPath();
        if (!QDir().mkpath(dir)) {
            std::cout << "[  dump    ] cannot create " << dir.toStdString() << std::endl;

            return;
        }
        const std::string path = QDir(dir).filePath(QString::fromStdString(std::string(info->test_case_name()) + "." + info->name() + ".exr")).toStdString();
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
        if (!out) {
            std::cout << "[  dump    ] " << OIIO::geterror() << std::endl;

            return;
        }
        // The render's rows count from the bottom, an EXR's from the top.
        const OIIO::stride_t row = (OIIO::stride_t)kSize * 4 * (OIIO::stride_t)sizeof(float);
        const OIIO::ImageSpec spec(kSize, kSize, 4, OIIO::TypeDesc::FLOAT);
        if (!out->open(path, spec) || !out->write_image(OIIO::TypeDesc::FLOAT, &_rendered[(std::size_t)(kSize - 1) * kSize * 4], OIIO::AutoStride, -row) || !out->close()) {
            std::cout << "[  dump    ] " << path << ": " << out->geterror() << std::endl;

            return;
        }
        std::cout << "[  dump    ] the render is in " << path << std::endl;
    }

    QTemporaryDir _dir;
    std::vector<float> _rendered;
};

class USDRenderCyclesPreviewRefractionTest
    : public PreviewRefractionTestBase {
protected:
    virtual void SetUp() OVERRIDE
    {
        PreviewRefractionTestBase::SetUp();
        HydraRender::setRendererSettings(kCyclesRendererId, CyclesTestUtils::fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kCyclesRendererId, std::map<std::string, PXR_NS::VtValue>());
        PreviewRefractionTestBase::TearDown();
    }
};

TEST_F(USDRenderCyclesPreviewRefractionTest, GlassRefractsTheCardBehindIt)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kCyclesRendererId, nullptr, &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, AnIorOfOneIsPlainTransparency)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kCyclesRendererId, kIorOne, &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, PresenceFadesWithoutRefracting)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kCyclesRendererId, kPresence, &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, OpacityBelowTheThresholdIsCutAway)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kCyclesRendererId, kThresholdAbove, &rgba));
    expectCutAway(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, OpacityAtTheThresholdIsOpaque)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kCyclesRendererId, kThresholdBelow, &rgba));
    expectOpaque(rgba);
}

// Four samples a pixel: presence below one is sampled, not blended.
class USDRenderMoonRayPreviewRefractionTest
    : public PreviewRefractionTestBase {
protected:
    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        PreviewRefractionTestBase::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("teardown");
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        PreviewRefractionTestBase::TearDown();
        _watchdog.stop();
    }

    static void setCullBackfaces(bool cull)
    {
        std::map<std::string, PXR_NS::VtValue> settings;
        settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
        settings["cullBackfaces"] = PXR_NS::VtValue(cull);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }

    TestWatchdog _watchdog;
};

TEST_F(USDRenderMoonRayPreviewRefractionTest, GlassRefractsTheCardBehindIt)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, nullptr, &rgba));
    expectRefracted(rgba);
}

// USD's doubleSided defaults to false; MoonRay still sees the faces the refracted ray leaves through.
TEST_F(USDRenderMoonRayPreviewRefractionTest, GlassNotAuthoredDoubleSidedRefracts)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderBallNotDoubleSided(kMoonRayRendererId, &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, CardsSeenFromBehindShowByDefault)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderCardsFacingAway(kMoonRayRendererId, &rgba));
    expectCardSeenDirectly(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, CullBackfacesHidesCardsSeenFromBehind)
{
    if (!moonRayOrSkip()) {
        return;
    }
    setCullBackfaces(true);
    std::vector<float> rgba;
    ASSERT_TRUE(renderCardsFacingAway(kMoonRayRendererId, &rgba));
    const int columns[] = { kCardLeftColumn, kCardRightColumn };
    for (int column : columns) {
        const Rgba p = at(rgba, column);
        EXPECT_LT(p.a, 0.05f) << "a card seen from behind is not culled at column " << column;
        EXPECT_LT(p.r, 0.05f) << "column " << column;
        EXPECT_LT(p.g, 0.05f) << "column " << column;
    }
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, AnIorOfOneIsPlainTransparency)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, kIorOne, &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, PresenceFadesWithoutRefracting)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, kPresence, &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, OpacityBelowTheThresholdIsCutAway)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, kThresholdAbove, &rgba));
    expectCutAway(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, OpacityAtTheThresholdIsOpaque)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, kThresholdBelow, &rgba));
    expectOpaque(rgba);
}

// On the CPU, deep enough to go into the ball and out again. Each sample picks one lobe and scales its
// alpha by the inverse of that pick's probability, so a single sample's alpha lands either side of
// one; the pixel's mean converges on it.
class USDRenderUtilityPreviewRefractionTest
    : public PreviewRefractionTestBase {
protected:
    virtual void SetUp() OVERRIDE
    {
        PreviewRefractionTestBase::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings;
        settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
        settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(64);
        settings[kUtilitySettingSubdivLevel] = PXR_NS::VtValue(0);
        settings[kUtilitySettingMaxRayDepth] = PXR_NS::VtValue(4);
        settings[kUtilitySettingRefractionDepth] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, settings);
        HydraRender::releaseAll();
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAll();
        PreviewRefractionTestBase::TearDown();
    }
};

TEST_F(USDRenderUtilityPreviewRefractionTest, GlassRefractsTheCardBehindIt)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, nullptr, &rgba));
    expectRefracted(rgba, kSampledAlpha);
}

TEST_F(USDRenderUtilityPreviewRefractionTest, AnIorOfOneIsPlainTransparency)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kIorOne, &rgba));
    expectSeenStraightThrough(rgba, kSampledAlpha);
}

TEST_F(USDRenderUtilityPreviewRefractionTest, PresenceFadesWithoutRefracting)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kPresence, &rgba));
    expectSeenStraightThrough(rgba, kSampledAlpha);
}

TEST_F(USDRenderUtilityPreviewRefractionTest, OpacityBelowTheThresholdIsCutAway)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kThresholdAbove, &rgba));
    expectCutAway(rgba);
}

TEST_F(USDRenderUtilityPreviewRefractionTest, OpacityAtTheThresholdIsOpaque)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kThresholdBelow, &rgba));
    expectOpaque(rgba);
}
