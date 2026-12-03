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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// What the textures read before the swap: images whose left and right halves differ, so a swap that
// does not reach the renderer shows as two colours.
const char* const kCyclesHalves = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-alpha-halves.png";
const char* const kMoonRayHalves = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-halves.png";

// The columns sampled across the plane, on either side of the images' halves.
const int kLeft = 14;
const int kRight = 34;

bool
setColour(const NodePtr& constant,
          double r,
          double g,
          double b)
{
    KnobColorPtr colour = constant ? std::dynamic_pointer_cast<KnobColor>(constant->getKnobByName(kConstantParamColor)) : KnobColorPtr();
    EXPECT_TRUE(colour != nullptr);
    if (!colour) {
        return false;
    }
    colour->setValue(r, ViewSpec::all(), 0);
    colour->setValue(g, ViewSpec::all(), 1);
    colour->setValue(b, ViewSpec::all(), 2);
    colour->setValue(1., ViewSpec::all(), 3);

    return true;
}

// The path of the material bound to prim in the scene node outputs, empty when none is.
std::string
getBoundMaterial(const NodePtr& node,
                 const char* prim)
{
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    const PXR_NS::UsdPrim bound = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(prim)) : PXR_NS::UsdPrim();
    if (!bound) {
        return std::string();
    }

    return PXR_NS::UsdShadeMaterialBindingAPI(bound).ComputeBoundMaterial().GetPath().GetString();
}

// Puts tweak, on the material the USDAssignMaterial feeding render binds to prim, between the
// USDAssignMaterial and the USDRenderSettings, image on its Image 1 input.
NodePtr
insertTweak(const NodePtr& render,
            const NodePtr& tweak,
            const char* prim,
            const NodePtr& image)
{
    NodePtr settings = render ? render->getInput(0) : NodePtr();
    NodePtr assign = settings ? settings->getInput(0) : NodePtr();
    EXPECT_TRUE(settings && assign && tweak && image);
    if (!settings || !assign || !tweak || !image) {
        return NodePtr();
    }
    KnobStringPtr pattern = std::dynamic_pointer_cast<KnobString>(tweak->getKnobByName(kUSDShaderTweakParamMaterialPattern));
    EXPECT_TRUE(pattern != nullptr);
    if (!pattern) {
        return NodePtr();
    }
    const std::string material = getBoundMaterial(assign, prim);
    EXPECT_FALSE(material.empty()) << "nothing is bound to " << prim;
    pattern->setValue(material);
    EXPECT_EQ(0, settings->disconnectInput(0));
    EXPECT_TRUE(tweak->connectInput(assign, kUSDShaderTweakInputScene));
    EXPECT_TRUE(tweak->connectInput(image, kUSDShaderTweakInputScene + 1));
    EXPECT_TRUE(settings->connectInput(tweak, 0));

    return tweak;
}

std::shared_ptr<USDShaderTweak>
effectOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<USDShaderTweak>(node->getEffectInstance()) : std::shared_ptr<USDShaderTweak>();
}

void
setMode(const NodePtr& node,
        int id,
        USDShaderTweak::ModeEnum mode)
{
    KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowMode)));
    ASSERT_TRUE(knob != nullptr);
    knob->setValue((int)mode);
}

QString
getWarning(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return (type == eMessageTypeWarning) ? message : QString();
}
} // anonymous namespace

class USDShaderTweakCyclesTest
    : public CyclesShaderTestUtils::CyclesShaderTest {
};

class USDShaderTweakMoonRayTest
    : public MoonRayShaderTestUtils::MoonRayShaderTest {
};

// A builder's emission reads an image texture at half strength. The tweak swaps the texture for a
// Constant and multiplies the strength by 4, so Cycles renders twice the Constant's colour across
// the whole plane.
TEST_F(USDShaderTweakCyclesTest, AValueTweakAndAnImageSwapReachCycles)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(CyclesShaderTestUtils::kPlaneFixture, CyclesShaderTestUtils::kPlane));
    NodePtr texture = shader("cycles_image_texture");
    NodePtr emission = shader("cycles_emission");
    ASSERT_TRUE(texture && emission);
    ASSERT_TRUE(setText(texture, "filename", std::string(kCyclesHalves)));
    ASSERT_TRUE(set(emission, "strength", { 0.5 }));
    ASSERT_TRUE(connect(texture, "color", emission, "color"));
    ASSERT_TRUE(connectTerminal(emission, "emission", "cycles_surface"));

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(setColour(constant, 0.25, 0.5, 0.75));
    NodePtr tweak = insertTweak(_render, createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK)), CyclesShaderTestUtils::kPlane, constant);
    std::shared_ptr<USDShaderTweak> effect = effectOf(tweak);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addImageSwap("cycles/" + texture->getScriptName(), "filename", 1);
    const int strength = effect->addTweak("cycles/" + emission->getScriptName(), "strength", "float", std::vector<double> { 4. });
    setMode(tweak, strength, USDShaderTweak::eModeMultiply);

    CyclesShaderTestUtils::CyclesRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_FALSE(tweak->hasPersistentMessage()) << getWarning(tweak).toStdString();
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    const float expected[3] = { 0.5f, 1.f, 1.5f };
    for (int x : { kLeft, kRight }) {
        const float* pixel = CyclesShaderTestUtils::pixelAt(rendered, x, CyclesShaderTestUtils::kSize / 2);
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(expected[k], pixel[k], 0.08f) << "x " << x << " channel " << k;
        }
    }
}

// A builder's grey, rough Principled BSDF without specular renders the plane once as it is, then with
// the tweak replacing its base colour. The plane is diffuse under one light, so each channel scales
// by the new base colour over the grey.
TEST_F(USDShaderTweakCyclesTest, AReplacedPrincipledBaseColourReachesCycles)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(CyclesShaderTestUtils::kPlaneFixture, CyclesShaderTestUtils::kPlane));
    NodePtr principled = shader("cycles_principled_bsdf");
    ASSERT_TRUE(principled != nullptr);
    ASSERT_TRUE(set(principled, "base_color", { 0.5, 0.5, 0.5 }));
    ASSERT_TRUE(set(principled, "roughness", { 1. }));
    ASSERT_TRUE(set(principled, "specular_ior_level", { 0. }));
    ASSERT_TRUE(connectTerminal(principled, "BSDF", "cycles_surface"));

    CyclesShaderTestUtils::CyclesRender grey;
    ASSERT_TRUE(render(&grey));
    EXPECT_TRUE(grey.warning.empty()) << grey.warning;

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr tweak = insertTweak(_render, createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK)), CyclesShaderTestUtils::kPlane, constant);
    std::shared_ptr<USDShaderTweak> effect = effectOf(tweak);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addTweak("cycles/" + principled->getScriptName(), "base_color", "color3f", std::vector<double> { 0.8, 0.2, 0.4 });

    CyclesShaderTestUtils::CyclesRender tweaked;
    ASSERT_TRUE(render(&tweaked));
    EXPECT_FALSE(tweak->hasPersistentMessage()) << getWarning(tweak).toStdString();
    EXPECT_TRUE(tweaked.warning.empty()) << tweaked.warning;
    const float expected[3] = { 1.6f, 0.4f, 0.8f };
    for (int x : { kLeft, kRight }) {
        const float* before = CyclesShaderTestUtils::pixelAt(grey, x, CyclesShaderTestUtils::kSize / 2);
        const float* after = CyclesShaderTestUtils::pixelAt(tweaked, x, CyclesShaderTestUtils::kSize / 2);
        for (int k = 0; k < 3; ++k) {
            ASSERT_GT(before[k], 0.02f) << "x " << x << " channel " << k;
            EXPECT_NEAR(expected[k], after[k] / before[k], 0.15f) << "x " << x << " channel " << k << ": " << after[k] << " over " << before[k];
        }
    }
}

// A builder's DwaBaseMaterial reads its albedo from an ImageMap whose gain halves blue. The tweak
// swaps the map's texture for a grey Constant and replaces the gain with one that quarters red, so
// MoonRay renders the plane the same on both sides, red a quarter of green and blue equal to it.
TEST_F(USDShaderTweakMoonRayTest, AValueTweakAndAnImageSwapReachMoonRay)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(MoonRayShaderTestUtils::kPlaneFixture, MoonRayShaderTestUtils::kPlane));
    NodePtr image = shader("ImageMap");
    NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(image && dwa);
    ASSERT_TRUE(setText(image, "texture", std::string(kMoonRayHalves)));
    ASSERT_TRUE(set(image, "gain_offset_enabled", { 1. }));
    ASSERT_TRUE(set(image, "gain", { 1., 1., 0.5 }));
    ASSERT_TRUE(connect(image, "out", dwa, "albedo"));
    ASSERT_TRUE(connectTerminal(dwa, "out", "moonray_surface"));

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(setColour(constant, 0.6, 0.6, 0.6));
    NodePtr tweak = insertTweak(_render, createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK)), MoonRayShaderTestUtils::kPlane, constant);
    std::shared_ptr<USDShaderTweak> effect = effectOf(tweak);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addImageSwap("moonray/" + image->getScriptName(), "texture", 1);
    (void)effect->addTweak("moonray/" + image->getScriptName(), "gain", "color3f", std::vector<double> { 0.25, 1., 1. });

    MoonRayShaderTestUtils::MoonRayRender rendered;
    ASSERT_TRUE(render(&rendered));
    EXPECT_FALSE(tweak->hasPersistentMessage()) << getWarning(tweak).toStdString();
    EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
    for (int x : { kLeft, kRight }) {
        const float* pixel = MoonRayShaderTestUtils::pixelAt(rendered, x, MoonRayShaderTestUtils::kSize / 2);
        ASSERT_GT(pixel[1], 0.02f) << "x " << x;
        EXPECT_NEAR(0.25f, pixel[0] / pixel[1], 0.08f) << "x " << x << ": " << pixel[0] << ", " << pixel[1] << ", " << pixel[2];
        EXPECT_NEAR(1.f, pixel[2] / pixel[1], 0.15f) << "x " << x << ": " << pixel[0] << ", " << pixel[1] << ", " << pixel[2];
    }
}
