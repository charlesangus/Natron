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
#include <cstdint>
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

#include <unistd.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/types.h>

#include "BaseTest.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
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
 * the one colour whether the mesh is shaded smooth or faceted. Storm rasterises: it blends the ball
 * over the card without bending it.
 */

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-preview-refraction.usda";
const char* const kGlass = "/World/Looks/Glass/Surface";
const char* const kCamera = "/World/Cam";
const char* const kCyclesRendererId = "HdCyclesPlugin";
const char* const kSampleClampIndirectKey = "cycles:integrator:sample_clamp_indirect";
const int kSize = 32;
const int kRow = 16;
const int kCardLeftColumn = 2;
const int kCardRightColumn = 29;
const int kBallLeftColumn = 8;
const int kBallRightColumn = 23;
// Two half-size balls stacked 2 apart, centred on rows 5 and 26; their columns sit 0.65 of a radius
// either side of the seam.
const int kUpperBallRow = 26;
const int kLowerBallRow = 5;
const int kSmallBallLeftColumn = 12;
const int kSmallBallRightColumn = 19;
const float kExactAlpha = 1e-3f;
const float kSampledAlpha = 0.15f;

struct Rgba {
    float r;
    float g;
    float b;
    float a;
};

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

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

// False when no 4.5 context could be made, which fails the test only under NATRON_TEST_REQUIRE_GL=1.
bool
glOrSkip()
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
        std::printf("[  SKIPPED ] %s\n", error.c_str());
    }

    return false;
}

// Rows count from the bottom; kRow is the middle one either way.
Rgba
atRow(const std::vector<float>& rgba,
      int row,
      int column)
{
    const std::size_t i = ((std::size_t)row * (std::size_t)kSize + (std::size_t)column) * 4;
    const Rgba p = { rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3] };

    return p;
}

Rgba
at(const std::vector<float>& rgba,
   int column)
{
    return atRow(rgba, kRow, column);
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

void
expectBallRegion(const std::vector<float>& rgba,
                 int row,
                 bool refracts)
{
    const Rgba left = atRow(rgba, row, kSmallBallLeftColumn);
    const Rgba right = atRow(rgba, row, kSmallBallRightColumn);
    EXPECT_TRUE(refracts ? isGreen(left) : isRed(left)) << "row " << row << (refracts ? " does not invert the card" : " bends the card");
    EXPECT_TRUE(refracts ? isRed(right) : isGreen(right)) << "row " << row << (refracts ? " does not invert the card" : " bends the card");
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

// The glass ball in front of white cards, lit only by a dome far brighter than the indirect clamp's
// usual limits: what reaches the camera through the ball is the dome's light after a refraction and
// a diffuse bounce.
const char* const kBrightDomeScene = "over \"World\"\n{\n"
                                     "    def DomeLight \"Dome\"\n    {\n        float inputs:intensity = 12000\n    }\n"
                                     "    over \"Looks\"\n    {\n"
                                     "        over \"Red\"\n        {\n            over \"Surface\"\n            {\n"
                                     "                color3f inputs:diffuseColor = (1, 1, 1)\n                color3f inputs:emissiveColor = (0, 0, 0)\n"
                                     "            }\n        }\n"
                                     "        over \"Green\"\n        {\n            over \"Surface\"\n            {\n"
                                     "                color3f inputs:diffuseColor = (1, 1, 1)\n                color3f inputs:emissiveColor = (0, 0, 0)\n"
                                     "            }\n        }\n"
                                     "    }\n}\n";

float
brightestThroughTheBall(const std::vector<float>& rgba)
{
    float brightest = 0.f;
    for (int column : { kBallLeftColumn, kBallRightColumn }) {
        const Rgba p = at(rgba, column);
        brightest = std::max(brightest, std::max(p.r, std::max(p.g, p.b)));
    }

    return brightest;
}

const char* const kIorOne = "float inputs:ior = 1";
const char* const kPresence = "token inputs:opacityMode = \"presence\"";
const char* const kThresholdAbove = "float inputs:opacityThreshold = 0.5";
const char* const kThresholdBelow = "float inputs:opacityThreshold = 0.05";
const char* const kBlueEmission = "color3f inputs:emissiveColor = (0, 0, 1)";
const char* const kBlueEmissionOpaque = "color3f inputs:emissiveColor = (0, 0, 1)\n                float inputs:opacity = 1";

// The emission of a refracting glass is as bright as that of the same glass made opaque: opacity
// does not scale it.
void
expectEmissionUndimmed(const std::vector<float>& glass,
                       const std::vector<float>& opaque)
{
    const int columns[] = { kBallLeftColumn, kBallRightColumn };
    for (int column : columns) {
        EXPECT_GT(at(opaque, column).b, 0.5f) << "the opaque ball does not emit at column " << column;
        EXPECT_GT(at(glass, column).b, 0.8f * at(opaque, column).b) << "opacity dims the emission at column " << column;
    }
}

ScenePayload
withGlassInput(const ScenePayload& base,
               const char* input,
               const PXR_NS::SdfValueTypeName& type,
               const PXR_NS::VtValue& value,
               U64 hash)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("PreviewRefractionTestEdit");
    PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath(kGlass));
    PXR_NS::SdfAttributeSpec::New(prim, input, type)->SetDefaultValue(value);

    return SceneOps::appendLayer(base, layer, hash);
}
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

    bool render(const std::string& renderer,
                const char* glassInput,
                std::vector<float>* rgba,
                const char* fileName = "glass.usda")
    {
        std::string scene = kFixture;
        if (glassInput) {
            std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
            text += "over \"World\"\n{\n    over \"Looks\"\n    {\n        over \"Glass\"\n        {\n";
            text += "            over \"Surface\"\n            {\n";
            text += std::string("                ") + glassInput + "\n";
            text += "            }\n        }\n    }\n}\n";
            if (!writeScene(fileName, text, &scene)) {
                return false;
            }
        }

        return renderScene(renderer, scene, rgba);
    }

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

    bool renderOpacityFromPrimvar(const std::string& renderer,
                                  const char* opacity,
                                  std::vector<float>* rgba)
    {
        std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
        text += "over \"World\"\n{\n";
        text += std::string("    over \"Ball\"\n    {\n        float primvars:glassOpacity = ") + opacity + " (\n";
        text += "            interpolation = \"constant\"\n        )\n    }\n";
        text += "    over \"Looks\"\n    {\n        over \"Glass\"\n        {\n";
        text += "            def Shader \"Opacity\"\n            {\n";
        text += "                uniform token info:id = \"UsdPrimvarReader_float\"\n";
        text += "                string inputs:varname = \"glassOpacity\"\n";
        text += "                float outputs:result\n            }\n";
        text += "            over \"Surface\"\n            {\n";
        text += "                float inputs:opacity.connect = </World/Looks/Glass/Opacity.outputs:result>\n";
        text += "            }\n        }\n    }\n}\n";
        std::string scene;

        return writeScene("primvar.usda", text, &scene) && renderScene(renderer, scene, rgba);
    }

    // The Surface's own ior is authored to the opposite of what the primvar carries, so only the
    // connection can produce the expected look.
    bool renderIorFromPrimvar(const std::string& renderer,
                              const char* ior,
                              const char* staticIor,
                              std::vector<float>* rgba)
    {
        std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
        text += "over \"World\"\n{\n";
        text += std::string("    over \"Ball\"\n    {\n        float primvars:glassIor = ") + ior + " (\n";
        text += "            interpolation = \"constant\"\n        )\n    }\n";
        text += "    over \"Looks\"\n    {\n        over \"Glass\"\n        {\n";
        text += "            def Shader \"Ior\"\n            {\n";
        text += "                uniform token info:id = \"UsdPrimvarReader_float\"\n";
        text += "                string inputs:varname = \"glassIor\"\n";
        text += "                float outputs:result\n            }\n";
        text += "            over \"Surface\"\n            {\n";
        text += std::string("                float inputs:ior = ") + staticIor + "\n";
        text += "                float inputs:ior.connect = </World/Looks/Glass/Ior.outputs:result>\n";
        text += "            }\n        }\n    }\n}\n";
        std::string scene;

        return writeScene("primvarIor.usda", text, &scene) && renderScene(renderer, scene, rgba);
    }

    // Two half-size balls share the one Glass material; each carries its own constant ior primvar.
    // Each call writes its own file: a scene is cached by path, so a rewritten file renders as the first.
    bool renderIorPerPrim(const std::string& renderer,
                          const char* sceneName,
                          const char* upperIor,
                          const char* lowerIor,
                          std::vector<float>* rgba)
    {
        std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n";
        text += "over \"World\"\n{\n";
        const char* const names[] = { "Ball", "BallLower" };
        const char* const offsets[] = { "(0, 1, 0)", "(0, -1, 0)" };
        const char* const iors[] = { upperIor, lowerIor };
        for (int i = 0; i < 2; ++i) {
            text += std::string("    ") + (i == 0 ? "over" : "def Mesh") + " \"" + names[i] + "\"";
            if (i == 1) {
                text += " (\n        references = </World/Ball>\n    )";
            }
            text += "\n    {\n";
            text += std::string("        double3 xformOp:translate = ") + offsets[i] + "\n";
            text += "        float3 xformOp:scale = (0.5, 0.5, 0.5)\n";
            text += "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n";
            text += std::string("        float primvars:glassIor = ") + iors[i] + " (\n";
            text += "            interpolation = \"constant\"\n        )\n    }\n";
        }
        text += "    over \"Looks\"\n    {\n        over \"Glass\"\n        {\n";
        text += "            def Shader \"Ior\"\n            {\n";
        text += "                uniform token info:id = \"UsdPrimvarReader_float\"\n";
        text += "                string inputs:varname = \"glassIor\"\n";
        text += "                float outputs:result\n            }\n";
        text += "            over \"Surface\"\n            {\n";
        text += "                float inputs:ior = 1.25\n";
        text += "                float inputs:ior.connect = </World/Looks/Glass/Ior.outputs:result>\n";
        text += "            }\n        }\n    }\n}\n";
        std::string scene;

        return writeScene(sceneName, text, &scene) && renderScene(renderer, scene, rgba);
    }

    // With reportedClamp, the caches are kept through the render so that the engine stays to report
    // the indirect clamp it renders with.
    bool renderScene(const std::string& renderer,
                     const std::string& scene,
                     std::vector<float>* rgba,
                     PXR_NS::VtValue* reportedClamp = nullptr)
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
        if (_sampleClampIndirect >= 0.) {
            USDRenderSettings* settingsEffect = dynamic_cast<USDRenderSettings*>(settings->getEffectInstance().get());
            const RenderSettingsKnobs* knobs = settingsEffect ? settingsEffect->renderSettings() : nullptr;
            KnobDouble* clamp = knobs ? dynamic_cast<KnobDouble*>(knobs->knob(kCyclesRendererId, kSampleClampIndirectKey).get()) : nullptr;
            if (!clamp) {
                ADD_FAILURE() << "the settings node has no Cycles indirect clamp knob";

                return false;
            }
            clamp->setValue(_sampleClampIndirect);
        }

        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (reportedClamp) {
            appPTR->clearAllCaches();
        }
        TestWatchdog::setPhase("render");
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error, !reportedClamp);
        TestWatchdog::setPhase("test body");
        if (!ok) {
            ADD_FAILURE() << error;

            return false;
        }
        if (reportedClamp && !HydraRender::engineSetting(dynamic_cast<USDRender*>(node->getEffectInstance().get()), kSampleClampIndirectKey, reportedClamp)) {
            ADD_FAILURE() << "the USDRender node has no engine after its render";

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
    // Negative leaves the Cycles Sample Clamp Indirect knob at its default.
    double _sampleClampIndirect = -1.;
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

// A connected opacity drives the glass as a constant one does: low, it refracts, and at 1 the black
// surface hides the card.
TEST_F(USDRenderCyclesPreviewRefractionTest, ConnectedOpacityRefractsBelowOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderOpacityFromPrimvar(kCyclesRendererId, "0.1", &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, ConnectedOpacityOfOneIsOpaque)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderOpacityFromPrimvar(kCyclesRendererId, "1", &rgba));
    expectOpaque(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, ConnectedIorRefracts)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorFromPrimvar(kCyclesRendererId, "1.5", "1", &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, ConnectedIorOfOneIsPlainTransparency)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorFromPrimvar(kCyclesRendererId, "1", "1.5", &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, ConnectedIorVariesPerPrim)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorPerPrim(kCyclesRendererId, "primvarIorPerPrim.usda", "1.5", "1", &rgba));
    expectBallRegion(rgba, kUpperBallRow, true);
    expectBallRegion(rgba, kLowerBallRow, false);
    std::vector<float> swapped;
    ASSERT_TRUE(renderIorPerPrim(kCyclesRendererId, "primvarIorPerPrimSwapped.usda", "1", "1.5", &swapped));
    expectBallRegion(swapped, kUpperBallRow, false);
    expectBallRegion(swapped, kLowerBallRow, true);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, EmissionSurvivesRefraction)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> glass, opaque;
    ASSERT_TRUE(render(kCyclesRendererId, kBlueEmission, &glass, "emissive-glass.usda"));
    expectRefracted(glass);
    ASSERT_TRUE(render(kCyclesRendererId, kBlueEmissionOpaque, &opaque, "emissive-opaque.usda"));
    expectEmissionUndimmed(glass, opaque);
}

TEST_F(USDRenderCyclesPreviewRefractionTest, IndirectClampIsOffByDefault)
{
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    ASSERT_TRUE(bool(settings));
    USDRenderSettings* effect = dynamic_cast<USDRenderSettings*>(settings->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const RenderSettingsKnobs* knobs = effect->renderSettings();
    ASSERT_TRUE(knobs != nullptr);
    KnobDouble* clamp = dynamic_cast<KnobDouble*>(knobs->knob(kCyclesRendererId, kSampleClampIndirectKey).get());
    ASSERT_TRUE(clamp != nullptr);
    EXPECT_EQ(0., clamp->getDefaultValue(0));
    EXPECT_EQ(0., clamp->getValue());
}

TEST_F(USDRenderCyclesPreviewRefractionTest, ABrightDomeThroughGlassKeepsItsLightByDefault)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n" + kBrightDomeScene;
    std::string scene;
    ASSERT_TRUE(writeScene("bright-dome.usda", text, &scene));
    std::vector<float> rgba;
    ASSERT_TRUE(renderScene(kCyclesRendererId, scene, &rgba));
    EXPECT_GT(brightestThroughTheBall(rgba), 100.f) << "the indirect clamp dims the dome's light through the glass";
}

TEST_F(USDRenderCyclesPreviewRefractionTest, AnIndirectClampOfTenStillLimitsTheLightThroughGlass)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::string text = std::string("#usda 1.0\n(\n    subLayers = [@") + kFixture + "@]\n)\n" + kBrightDomeScene;
    std::string scene;
    ASSERT_TRUE(writeScene("bright-dome-clamped.usda", text, &scene));
    std::vector<float> unclamped;
    PXR_NS::VtValue offClamp;
    ASSERT_TRUE(renderScene(kCyclesRendererId, scene, &unclamped, &offClamp));
    EXPECT_EQ(PXR_NS::VtValue(0.f), offClamp);
    HydraRender::releaseAllCpuEngines();
    _sampleClampIndirect = 10.;
    std::vector<float> clamped;
    PXR_NS::VtValue tenClamp;
    ASSERT_TRUE(renderScene(kCyclesRendererId, scene, &clamped, &tenClamp));
    EXPECT_EQ(PXR_NS::VtValue(10.f), tenClamp);
    // Only light after a bounce is limited: the dome's reflection off the glass's own surface is
    // direct light and stays, so the clamp is measured against the unclamped render, not as an
    // absolute bound.
    const float off = brightestThroughTheBall(unclamped);
    const float ten = brightestThroughTheBall(clamped);
    EXPECT_LT(ten, 0.5f * off) << "clamped " << ten << ", unclamped " << off;
}

// Edits of the glass on one live engine, each on top of the fixture as a downstream node's layer.
// The renders go to HydraRender directly, under one thread count: a node's render asks for as many
// threads as the pool has free, and a count other than its engine's makes that Cycles engine again.
TEST_F(USDRenderCyclesPreviewRefractionTest, EditsOfTheGlassReachTheLiveEngine)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(read));
    KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file);
    file->setValue(std::string(kFixture));

    static const int owner = 0;
    HydraRender::Request request;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, read->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &request.scene, &error)) << error;
    request.time = PXR_NS::UsdTimeCode(1.);
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(request.scene, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(bool(lease.getStage())) << error;
        ASSERT_TRUE(HydraRender::cameraFrustum(lease.getStage(), PXR_NS::SdfPath(kCamera), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) << error;
    }
    request.owner = &owner;
    request.width = kSize;
    request.height = kSize;
    request.renderer = kCyclesRendererId;
    request.settings = CyclesTestUtils::fixedSampling(16);
    request.threads = 2;
    const ScenePayload base = request.scene;

    const std::size_t floats = (std::size_t)kSize * (std::size_t)kSize * 4;
    auto renderEdit = [&](const ScenePayload& scene, std::vector<float>* rgba) {
        request.scene = scene;
        HydraRender::Result result;
        TestWatchdog::setPhase("render");
        const bool ok = HydraRender::render(request, &result, &error);
        TestWatchdog::setPhase("test body");
        if (!ok) {
            ADD_FAILURE() << error;

            return false;
        }
        if (result.rgba.size() != floats) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        *rgba = result.rgba;
        _rendered = result.rgba;

        return true;
    };

    std::vector<float> rgba;
    ASSERT_TRUE(renderEdit(base, &rgba));
    expectRefracted(rgba);
    const std::uint64_t builds = HydraRender::getEngineBuildCount();

    ASSERT_TRUE(renderEdit(withGlassInput(base, "inputs:emissiveColor", PXR_NS::SdfValueTypeNames->Color3f, PXR_NS::VtValue(PXR_NS::GfVec3f(0.f, 0.f, 1.f)), 0x656d6973ULL), &rgba));
    expectRefracted(rgba);
    EXPECT_GT(at(rgba, kBallLeftColumn).b, 0.5f) << "the emissive colour did not reach the glass";
    EXPECT_GT(at(rgba, kBallRightColumn).b, 0.5f) << "the emissive colour did not reach the glass";
    EXPECT_LT(at(rgba, kCardLeftColumn).b, 0.1f);

    ASSERT_TRUE(renderEdit(withGlassInput(base, "inputs:opacity", PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue(0.9f), 0x6f706163ULL), &rgba));
    expectOpaque(rgba);

    // A weak lens: the card stays within its focal length, so it is seen upright.
    ASSERT_TRUE(renderEdit(withGlassInput(base, "inputs:ior", PXR_NS::SdfValueTypeNames->Float, PXR_NS::VtValue(1.1f), 0x696f72ULL), &rgba));
    expectSeenStraightThrough(rgba);

    EXPECT_EQ(builds, HydraRender::getEngineBuildCount()) << "an edit made the engine again instead of reaching it";
    HydraRender::release(&owner);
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

TEST_F(USDRenderMoonRayPreviewRefractionTest, CullBackfacesKeepsAuthoredDoubleSidedGlass)
{
    if (!moonRayOrSkip()) {
        return;
    }
    setCullBackfaces(true);
    std::vector<float> rgba;
    ASSERT_TRUE(render(kMoonRayRendererId, nullptr, &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, EmissionSurvivesRefraction)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> glass, opaque;
    ASSERT_TRUE(render(kMoonRayRendererId, kBlueEmission, &glass, "emissive-glass.usda"));
    expectRefracted(glass);
    ASSERT_TRUE(render(kMoonRayRendererId, kBlueEmissionOpaque, &opaque, "emissive-opaque.usda"));
    expectEmissionUndimmed(glass, opaque);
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

TEST_F(USDRenderMoonRayPreviewRefractionTest, ConnectedIorRefracts)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorFromPrimvar(kMoonRayRendererId, "1.5", "1", &rgba));
    expectRefracted(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, ConnectedIorOfOneIsPlainTransparency)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorFromPrimvar(kMoonRayRendererId, "1", "1.5", &rgba));
    expectSeenStraightThrough(rgba);
}

TEST_F(USDRenderMoonRayPreviewRefractionTest, ConnectedIorVariesPerPrim)
{
    if (!moonRayOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(renderIorPerPrim(kMoonRayRendererId, "primvarIorPerPrim.usda", "1.5", "1", &rgba));
    expectBallRegion(rgba, kUpperBallRow, true);
    expectBallRegion(rgba, kLowerBallRow, false);
    std::vector<float> swapped;
    ASSERT_TRUE(renderIorPerPrim(kMoonRayRendererId, "primvarIorPerPrimSwapped.usda", "1", "1.5", &swapped));
    expectBallRegion(swapped, kUpperBallRow, false);
    expectBallRegion(swapped, kLowerBallRow, true);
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
    virtual int pixelSamples() const
    {
        return 64;
    }

    virtual void SetUp() OVERRIDE
    {
        PreviewRefractionTestBase::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings;
        settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
        settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(pixelSamples());
        settings[kUtilitySettingSubdivisionSurfaces] = PXR_NS::VtValue(false);
        settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
        settings[kUtilitySettingMaxRayDepth] = PXR_NS::VtValue(4);
        settings[kUtilitySettingReflectionDepth] = PXR_NS::VtValue(1);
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

// Each 64-sample test is its own gtest suite, so ctest gives it its own timeout: together they would
// exceed one in a debug build.
class USDRenderUtilityPreviewGlassTest
    : public USDRenderUtilityPreviewRefractionTest {
};

class USDRenderUtilityPreviewIorOneTest
    : public USDRenderUtilityPreviewRefractionTest {
};

class USDRenderUtilityPreviewPresenceTest
    : public USDRenderUtilityPreviewRefractionTest {
};

TEST_F(USDRenderUtilityPreviewGlassTest, GlassRefractsTheCardBehindIt)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, nullptr, &rgba));
    expectRefracted(rgba, kSampledAlpha);
}

TEST_F(USDRenderUtilityPreviewIorOneTest, AnIorOfOneIsPlainTransparency)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kIorOne, &rgba));
    expectSeenStraightThrough(rgba, kSampledAlpha);
}

TEST_F(USDRenderUtilityPreviewPresenceTest, PresenceFadesWithoutRefracting)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kPresence, &rgba));
    expectSeenStraightThrough(rgba, kSampledAlpha);
}

// The cutout tests assert no sampled alpha: the ball is wholly kept or wholly removed, so a few
// samples a pixel give the same image as many, at a sixteenth of the cost.
class USDRenderUtilityPreviewCutoutTest
    : public USDRenderUtilityPreviewRefractionTest {
protected:
    virtual int pixelSamples() const OVERRIDE
    {
        return 4;
    }
};

TEST_F(USDRenderUtilityPreviewCutoutTest, OpacityBelowTheThresholdIsCutAway)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kThresholdAbove, &rgba));
    expectCutAway(rgba);
}

TEST_F(USDRenderUtilityPreviewCutoutTest, OpacityAtTheThresholdIsOpaque)
{
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateUtilityId, kThresholdBelow, &rgba));
    expectOpaque(rgba);
}

class USDRenderStormPreviewRefractionTest
    : public PreviewRefractionTestBase {
};

TEST_F(USDRenderStormPreviewRefractionTest, GlassBlendsWithoutRefracting)
{
    if (!glOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    ASSERT_TRUE(render(kRenderDelegateStormId, nullptr, &rgba));
    expectSeenStraightThrough(rgba, kSampledAlpha);
}
