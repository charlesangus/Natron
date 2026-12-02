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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING
using namespace CyclesShaderTestUtils;

namespace {
const double kChangedMean = 0.01;

const char* const kCyclesSettings[] = { "displacement_method", "emission_sampling_method", "use_transparent_shadow", "use_bump_map_correction",
                                        "volume_sampling_method", "volume_interpolation_method", "volume_step_rate", "pass_id" };
} // anon namespace

class USDRenderCyclesSettingsTest
    : public CyclesShaderTest {
protected:
    // The value of config:<key> on the builder's material, empty when it is not authored.
    PXR_NS::VtValue authored(const std::string& key)
    {
        ScenePayload payload;
        std::string error;
        const bool ok = _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(ok) << error;
        const PXR_NS::UsdStageRefPtr stage = ok ? SceneOps::compose(payload) : PXR_NS::UsdStageRefPtr();
        const PXR_NS::UsdPrim material = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)) : PXR_NS::UsdPrim();
        EXPECT_TRUE(bool(material)) << "the builder authored no material at " << kMaterialPath;
        PXR_NS::VtValue value;
        if (material) {
            const PXR_NS::UsdAttribute attribute = material.GetAttribute(PXR_NS::TfToken("config:" + key));
            if (attribute) {
                attribute.Get(&value);
            }
        }

        return value;
    }

    // The plane displaced by a checker 0.3 units deep, on a diffuse surface.
    void displacedPlane()
    {
        ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
        NodePtr diffuse = shader("cycles_diffuse_bsdf");
        NodePtr checker = shader("cycles_checker_texture");
        NodePtr displacement = shader("cycles_displacement");
        ASSERT_TRUE(diffuse && checker && displacement);
        ASSERT_TRUE(set(checker, "color1", { 0., 0., 0. }));
        ASSERT_TRUE(set(checker, "color2", { 1., 1., 1. }));
        ASSERT_TRUE(set(checker, "scale", { 4. }));
        ASSERT_TRUE(set(displacement, "scale", { 0.3 }));
        ASSERT_TRUE(connect(checker, "fac", displacement, "height"));
        ASSERT_TRUE(connectTerminal(diffuse, "BSDF", "cycles_surface"));
        ASSERT_TRUE(connectTerminal(displacement, "displacement", "cycles_displacement"));
    }
};

// Every setting of Cycles' Shader node is a knob of the Output node, labelled after its script name,
// that no shader can connect to: it is the material's, not a shader's.
TEST_F(USDRenderCyclesSettingsTest, EveryCyclesMaterialSettingIsAnOutputKnob)
{
    _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    _output = builderOutput(_builder);
    ASSERT_TRUE(_builder && _output);
    const std::vector<std::string> ports = shaderEffect(_output)->getPorts();

    std::vector<std::string> keys;
    for (const ShaderSetting& setting : shaderOutputSettings()) {
        if (setting.target == kShaderTargetCycles) {
            keys.push_back(setting.key);
        }
        const KnobIPtr knob = shaderEffect(_output)->getAttributeKnob(setting.attribute);
        ASSERT_TRUE(knob != nullptr) << setting.attribute;
        EXPECT_EQ(NetworkNode::knobNameOf(setting.attribute), knob->getName());
        EXPECT_EQ(shaderLabelFromScriptName(knob->getName()), knob->getLabel());
        EXPECT_TRUE(std::find(ports.begin(), ports.end(), setting.attribute) == ports.end()) << setting.attribute << " is a port";
    }
    for (const char* name : kCyclesSettings) {
        EXPECT_TRUE(std::find(keys.begin(), keys.end(), std::string("cycles:") + name) != keys.end()) << "no Output knob sets " << name;
    }
    EXPECT_EQ(sizeof(kCyclesSettings) / sizeof(kCyclesSettings[0]), keys.size());
}

// A setting is authored on the material only once it leaves its default, so a material whose
// settings are untouched takes whatever defaults the renderer has.
TEST_F(USDRenderCyclesSettingsTest, ASettingIsAuthoredOnTheMaterialOnceChanged)
{
    _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    _graph = builderGraph(_builder);
    _output = builderOutput(_builder);
    ASSERT_TRUE(_builder && _graph && _output);
    KnobStringBase* primPath = dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != nullptr);
    primPath->setValue(std::string(kMaterialPath));
    NodePtr diffuse = shader("cycles_diffuse_bsdf");
    ASSERT_TRUE(diffuse && connectTerminal(diffuse, "BSDF", "cycles_surface"));

    EXPECT_TRUE(authored("cycles:displacement_method").IsEmpty());
    EXPECT_TRUE(authored("cycles:use_transparent_shadow").IsEmpty());
    EXPECT_TRUE(authored("cycles:volume_step_rate").IsEmpty());

    ASSERT_TRUE(setText(_output, "cycles_displacement_method", std::string("true")));
    ASSERT_TRUE(set(_output, "cycles_use_transparent_shadow", { 0. }));
    ASSERT_TRUE(set(_output, "cycles_volume_step_rate", { 0.5 }));
    ASSERT_TRUE(set(_output, "cycles_pass_id", { 3. }));
    const PXR_NS::VtValue method = authored("cycles:displacement_method");
    ASSERT_TRUE(method.IsHolding<PXR_NS::TfToken>());
    EXPECT_EQ("true", method.UncheckedGet<PXR_NS::TfToken>().GetString());
    const PXR_NS::VtValue shadow = authored("cycles:use_transparent_shadow");
    ASSERT_TRUE(shadow.IsHolding<bool>());
    EXPECT_FALSE(shadow.UncheckedGet<bool>());
    const PXR_NS::VtValue rate = authored("cycles:volume_step_rate");
    ASSERT_TRUE(rate.IsHolding<float>());
    EXPECT_FLOAT_EQ(0.5f, rate.UncheckedGet<float>());
    const PXR_NS::VtValue pass = authored("cycles:pass_id");
    ASSERT_TRUE(pass.IsHolding<int>());
    EXPECT_EQ(3, pass.UncheckedGet<int>());
}

// Bump only shades the plane as if it were displaced; True moves its surface, which shows in its
// outline and in the shadows the raised squares cast, so the two render differently.
TEST_F(USDRenderCyclesSettingsTest, GoldenSwitchingBumpToTrueDisplacementChangesTheRender)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    displacedPlane();
    if (HasFatalFailure()) {
        return;
    }
    CyclesRender bump;
    ASSERT_TRUE(render(&bump));
    EXPECT_TRUE(bump.warning.empty()) << bump.warning;

    ASSERT_TRUE(setText(_output, "cycles_displacement_method", std::string("true")));
    CyclesRender moved;
    ASSERT_TRUE(render(&moved));
    EXPECT_TRUE(moved.warning.empty()) << moved.warning;
    EXPECT_GT(meanDifference(bump, moved), kChangedMean);
    ProjectionTestUtils::matchGoldenCrop(moved.rgba, RectI(0, 0, kSize, kSize), "cycles-settings-true-displacement");

    ASSERT_TRUE(setText(_output, "cycles_displacement_method", std::string("bump")));
    CyclesRender back;
    ASSERT_TRUE(render(&back));
    EXPECT_LT(meanDifference(bump, back), 1e-3);
}
