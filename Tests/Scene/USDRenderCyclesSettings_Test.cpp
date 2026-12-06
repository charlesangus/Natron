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
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING
using namespace CyclesShaderTestUtils;

namespace {
const double kChangedMean = 0.01;

// The material settings of the Cycles manifest, generated from Cycles' Shader node.
std::vector<QJsonObject>
manifestSettings()
{
    std::vector<QJsonObject> ret;
    for (const QJsonValue& setting : shaderManifest(kShaderTargetCycles).value(QLatin1String("settings")).toArray()) {
        ret.push_back(setting.toObject());
    }

    return ret;
}

std::string
nameOf(const QJsonObject& setting)
{
    return setting.value(QLatin1String("name")).toString().toStdString();
}

std::string
typeOf(const QJsonObject& setting)
{
    return setting.value(QLatin1String("type")).toString().toStdString();
}

std::vector<std::string>
enumNames(const QJsonObject& setting)
{
    std::vector<std::string> ret;
    for (const QJsonValue& entry : setting.value(QLatin1String("enum")).toArray()) {
        ret.push_back(entry.toObject().value(QLatin1String("name")).toString().toStdString());
    }

    return ret;
}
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

    // Sets the Output knob of setting to a value other than its default; false when it cannot.
    bool setAwayFromDefault(const QJsonObject& setting)
    {
        const std::string attribute = std::string(kShaderTargetCycles) + "_" + nameOf(setting);
        const std::string type = typeOf(setting);
        const QJsonValue value = setting.value(QLatin1String("default"));
        if (type == "enum") {
            for (const std::string& name : enumNames(setting)) {
                if (name != value.toString().toStdString()) {
                    return setText(_output, attribute, name);
                }
            }

            return false;
        }
        if (type == "boolean") {
            return set(_output, attribute, { value.toBool() ? 0. : 1. });
        }
        if (type == "float") {
            return set(_output, attribute, { (value.toDouble() == 0.) ? 0.5 : value.toDouble() * 0.5 });
        }
        if (type == "int") {
            return set(_output, attribute, { value.toDouble() + 3. });
        }
        ADD_FAILURE() << "no test value for a " << type << " setting";

        return false;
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

    const std::vector<QJsonObject> settings = manifestSettings();
    ASSERT_FALSE(settings.empty()) << "the Cycles manifest has no material settings";
    EXPECT_EQ(settings.size(), keys.size());
    for (const QJsonObject& setting : settings) {
        const std::string name = nameOf(setting);
        const std::string type = typeOf(setting);
        const QJsonValue value = setting.value(QLatin1String("default"));
        EXPECT_TRUE(std::find(keys.begin(), keys.end(), std::string(kShaderTargetCycles) + ":" + name) != keys.end()) << "no Output knob sets " << name;
        const KnobIPtr knob = shaderEffect(_output)->getAttributeKnob(std::string(kShaderTargetCycles) + "_" + name);
        if (!knob) {
            ADD_FAILURE() << "no Output knob for " << name;
            continue;
        }
        if (type == "enum") {
            KnobChoice* choice = dynamic_cast<KnobChoice*>(knob.get());
            ASSERT_TRUE(choice != nullptr) << name;
            std::vector<std::string> ids;
            for (const ChoiceOption& entry : choice->getEntries_mt_safe()) {
                ids.push_back(entry.id);
            }
            EXPECT_EQ(enumNames(setting), ids) << name;
            const int defaultIndex = choice->getDefaultValue(0);
            ASSERT_TRUE(defaultIndex >= 0 && defaultIndex < (int)ids.size()) << name;
            EXPECT_EQ(value.toString().toStdString(), ids[defaultIndex]) << name;
        } else if (type == "boolean") {
            KnobBool* toggle = dynamic_cast<KnobBool*>(knob.get());
            ASSERT_TRUE(toggle != nullptr) << name;
            EXPECT_EQ(value.toBool(), toggle->getDefaultValue(0)) << name;
        } else if (type == "float") {
            KnobDouble* number = dynamic_cast<KnobDouble*>(knob.get());
            ASSERT_TRUE(number != nullptr) << name;
            EXPECT_DOUBLE_EQ(value.toDouble(), number->getDefaultValue(0)) << name;
        } else if (type == "int") {
            KnobInt* number = dynamic_cast<KnobInt*>(knob.get());
            ASSERT_TRUE(number != nullptr) << name;
            EXPECT_EQ(value.toInt(), number->getDefaultValue(0)) << name;
        } else {
            ADD_FAILURE() << name << " is a " << type << ", which no Output knob holds";
        }
    }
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

    // Cycles does not clamp the step rate, so the knob reads as no less than 0.01.
    ASSERT_TRUE(set(_output, "cycles_volume_step_rate", { 0. }));
    const PXR_NS::VtValue zeroRate = authored("cycles:volume_step_rate");
    ASSERT_TRUE(zeroRate.IsHolding<float>());
    EXPECT_FLOAT_EQ(0.01f, zeroRate.UncheckedGet<float>());

    for (const char* attribute : { "cycles_displacement_method", "cycles_use_transparent_shadow", "cycles_volume_step_rate", "cycles_pass_id" }) {
        const KnobIPtr knob = shaderEffect(_output)->getAttributeKnob(attribute);
        ASSERT_TRUE(knob != nullptr) << attribute;
        knob->resetToDefaultValue(0);
    }
    EXPECT_TRUE(authored("cycles:displacement_method").IsEmpty());
    EXPECT_TRUE(authored("cycles:use_transparent_shadow").IsEmpty());
    EXPECT_TRUE(authored("cycles:volume_step_rate").IsEmpty());
    EXPECT_TRUE(authored("cycles:pass_id").IsEmpty());
}

// Cycles takes every setting at a value other than its default without a rejection, and a setting
// reset to its default is no longer authored, so the material renders as it did before.
TEST_F(USDRenderCyclesSettingsTest, EverySettingRendersAndResetsToItsDefault)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    displacedPlane();
    if (HasFatalFailure()) {
        return;
    }
    CyclesRender untouched;
    ASSERT_TRUE(render(&untouched));
    EXPECT_TRUE(untouched.warning.empty()) << untouched.warning;

    const std::vector<QJsonObject> settings = manifestSettings();
    ASSERT_FALSE(settings.empty());
    for (const QJsonObject& setting : settings) {
        ASSERT_TRUE(setAwayFromDefault(setting)) << nameOf(setting);
        EXPECT_FALSE(authored(std::string(kShaderTargetCycles) + ":" + nameOf(setting)).IsEmpty()) << nameOf(setting);
    }
    CyclesRender changed;
    ASSERT_TRUE(render(&changed));
    EXPECT_TRUE(changed.warning.empty()) << changed.warning;

    for (const QJsonObject& setting : settings) {
        const KnobIPtr knob = shaderEffect(_output)->getAttributeKnob(std::string(kShaderTargetCycles) + "_" + nameOf(setting));
        ASSERT_TRUE(knob != nullptr) << nameOf(setting);
        knob->resetToDefaultValue(0);
        EXPECT_TRUE(authored(std::string(kShaderTargetCycles) + ":" + nameOf(setting)).IsEmpty()) << nameOf(setting);
    }
    CyclesRender reset;
    ASSERT_TRUE(render(&reset));
    EXPECT_TRUE(reset.warning.empty()) << reset.warning;
    EXPECT_LT(meanDifference(untouched, reset), 1e-3);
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
    EXPECT_FALSE(authored("cycles:displacement_method").IsEmpty());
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

// A render can start the moment an edit marks the node's hash, before the edit's notifications have
// run, and it authors the setting only when the knob differs from its default: by then it must.
TEST_F(USDRenderCyclesSettingsTest, AnOutputSettingDiffersFromItsDefaultWhenItsEditMarksTheHash)
{
    _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    _output = builderOutput(_builder);
    ASSERT_TRUE(_builder && _output);
    const KnobIPtr knob = shaderEffect(_output)->getAttributeKnob("cycles_displacement_method");
    ASSERT_TRUE(knob != nullptr);
    ASSERT_FALSE(knob->differsFromDefault());

    const Node* output = _output.get();
    const KnobI* watched = knob.get();
    std::mutex mutex;
    int marks = 0;
    int marksBeforeTheValueShows = 0;
    Node::setHashMarkTraceForTesting([&](const Node* node, const char* /*reason*/, const KnobI* marking) {
        if ((node != output) || (marking != watched)) {
            return;
        }
        const bool differs = watched->differsFromDefault();
        std::lock_guard<std::mutex> l(mutex);
        ++marks;
        if (!differs) {
            ++marksBeforeTheValueShows;
        }
    });
    const bool set = setText(_output, "cycles_displacement_method", std::string("true"));
    Node::setHashMarkTraceForTesting(Node::HashMarkTrace());
    ASSERT_TRUE(set);

    std::lock_guard<std::mutex> l(mutex);
    EXPECT_GT(marks, 0);
    EXPECT_EQ(0, marksBeforeTheValueShows);
    EXPECT_TRUE(knob->differsFromDefault());
}
