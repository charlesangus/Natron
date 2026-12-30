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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <pxr/usd/usdShade/material.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialSettings.h"
#include "Engine/Nodes/Scene/USDOpenPBR.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-material-settings.usda";
const char* const kFloorMaterial = "/World/Materials/Floor";
const char* const kAllMaterials = "/World/Materials/*";

// A material that already carries two Cycles config values, and a mesh that is no material.
const char* const kUpstreamAsset = R"(#usda 1.0
def Scope "Looks"
{
    def Material "M"
    {
        token config:cycles:displacement_method = "true"
        float config:cycles:volume_step_rate = 0.5
    }
}
def Mesh "Mesh"
{
}
)";

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

// The words of a camelCase name, capitalised; an acronym stays whole.
std::string
readableScriptName(const std::string& scriptName)
{
    std::string ret;

    for (std::size_t i = 0; i < scriptName.size(); ++i) {
        const char c = scriptName[i];
        const bool upper = (c >= 'A') && (c <= 'Z');
        if (upper && (i > 0)) {
            const char previous = scriptName[i - 1];
            const bool previousLower = (previous >= 'a') && (previous <= 'z');
            const bool previousUpper = (previous >= 'A') && (previous <= 'Z');
            const bool nextLower = (i + 1 < scriptName.size()) && (scriptName[i + 1] >= 'a') && (scriptName[i + 1] <= 'z');
            if (previousLower || (previousUpper && nextLower)) {
                ret += ' ';
            }
        }
        ret += ((i == 0) && (c >= 'a') && (c <= 'z')) ? (char)(c - 'a' + 'A') : c;
    }

    return ret;
}

std::vector<MaterialSetting>
allSettings()
{
    std::vector<MaterialSetting> ret = MaterialSettings::moonray();
    const std::vector<MaterialSetting>& cycles = MaterialSettings::cycles();
    ret.insert(ret.end(), cycles.begin(), cycles.end());

    return ret;
}

int
nonDefaultChoice(const MaterialSetting& setting)
{
    return (setting.defaultChoice + 1) % (int)setting.choices.size();
}

PXR_NS::UsdAttribute
getConfig(const PXR_NS::UsdStageRefPtr& stage,
          const std::string& path,
          const MaterialSetting& setting)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim ? prim.GetAttribute(PXR_NS::TfToken("config:" + setting.configKey)) : PXR_NS::UsdAttribute();
}

bool
hasAnyConfig(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path)
{
    for (const MaterialSetting& setting : allSettings()) {
        if (getConfig(stage, path, setting)) {
            return true;
        }
    }

    return false;
}
} // anonymous namespace

class USDMaterialSettingsTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    NodePtr createReader(const std::string& path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return reader;
        }
        KnobFile* knob = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path);
        }

        return reader;
    }

    // A USDMaterialSettings over input, on the prims pattern selects; null after a gtest failure.
    NodePtr createSettings(const NodePtr& input,
                           const std::string& pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMATERIALSETTINGS));
        EXPECT_TRUE(bool(node));
        if (!input || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(node->connectInput(input, 0));
        KnobStringPtr knob = getKnob<KnobString>(node, kUSDMaterialSettingsParamMaterialPattern);
        EXPECT_TRUE(knob != nullptr);
        if (!knob) {
            return NodePtr();
        }
        knob->setValue(pattern);

        return node;
    }

    // The toggle is set after the value, because editing a value turns its toggle on.
    static void setAuthored(const NodePtr& node,
                            const MaterialSetting& setting,
                            bool authored)
    {
        KnobBoolPtr knob = getKnob<KnobBool>(node, setting.scriptName + "Authored");
        ASSERT_TRUE(knob != nullptr) << setting.scriptName;
        knob->setValue(authored);
    }

    static void setNonDefault(const NodePtr& node,
                              const MaterialSetting& setting)
    {
        switch (setting.type) {
        case MaterialSettingType::Bool: {
            KnobBoolPtr knob = getKnob<KnobBool>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(setting.defaultValue == 0.);
            break;
        }
        case MaterialSettingType::Int: {
            KnobIntPtr knob = getKnob<KnobInt>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue((int)setting.defaultValue + 2);
            break;
        }
        case MaterialSettingType::Float: {
            KnobDoublePtr knob = getKnob<KnobDouble>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(setting.defaultValue + 1.5);
            break;
        }
        case MaterialSettingType::String: {
            KnobStringPtr knob = getKnob<KnobString>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(std::string("customValue"));
            break;
        }
        case MaterialSettingType::Enum: {
            KnobChoicePtr knob = getKnob<KnobChoice>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(nonDefaultChoice(setting));
            break;
        }
        }
    }

    static void expectNonDefaultAuthored(const PXR_NS::UsdStageRefPtr& stage,
                                         const std::string& path,
                                         const MaterialSetting& setting)
    {
        SCOPED_TRACE(setting.configKey);
        const PXR_NS::UsdAttribute attribute = getConfig(stage, path, setting);
        ASSERT_TRUE(bool(attribute));
        switch (setting.type) {
        case MaterialSettingType::Bool: {
            bool value = setting.defaultValue != 0.;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Bool, attribute.GetTypeName());
            ASSERT_TRUE(attribute.Get(&value));
            EXPECT_EQ(setting.defaultValue == 0., value);
            break;
        }
        case MaterialSettingType::Int: {
            int value = 0;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Int, attribute.GetTypeName());
            ASSERT_TRUE(attribute.Get(&value));
            EXPECT_EQ((int)setting.defaultValue + 2, value);
            break;
        }
        case MaterialSettingType::Float: {
            float value = 0.f;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, attribute.GetTypeName());
            ASSERT_TRUE(attribute.Get(&value));
            EXPECT_NEAR(setting.defaultValue + 1.5, value, 1e-6);
            break;
        }
        case MaterialSettingType::String: {
            std::string value;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->String, attribute.GetTypeName());
            ASSERT_TRUE(attribute.Get(&value));
            EXPECT_EQ(std::string("customValue"), value);
            break;
        }
        case MaterialSettingType::Enum: {
            const MaterialSettingChoice& chosen = setting.choices[nonDefaultChoice(setting)];
            if (setting.renderer == kShaderTargetCycles) {
                PXR_NS::TfToken value;
                EXPECT_EQ(PXR_NS::SdfValueTypeNames->Token, attribute.GetTypeName());
                ASSERT_TRUE(attribute.Get(&value));
                EXPECT_EQ(chosen.name, value.GetString());
            } else {
                int value = -1;
                EXPECT_EQ(PXR_NS::SdfValueTypeNames->Int, attribute.GetTypeName());
                ASSERT_TRUE(attribute.Get(&value));
                EXPECT_EQ(chosen.value, value);
            }
            break;
        }
        }
    }

    static QString getWarning(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return (type == eMessageTypeWarning) ? message : QString();
    }

    static const MaterialSetting& findSetting(const std::vector<MaterialSetting>& settings,
                                              const std::string& scriptName)
    {
        for (const MaterialSetting& setting : settings) {
            if (setting.scriptName == scriptName) {
                return setting;
            }
        }
        ADD_FAILURE() << scriptName;

        return settings.front();
    }

    QTemporaryDir _dir;
};

TEST_F(USDMaterialSettingsTest, EveryTableEntryHasAValueKnobAndAnAuthoredToggle)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMATERIALSETTINGS));
    ASSERT_TRUE(node != nullptr);

    for (const MaterialSetting& setting : allSettings()) {
        SCOPED_TRACE(setting.configKey);
        KnobIPtr value = node->getKnobByName(setting.scriptName);
        ASSERT_TRUE(value != nullptr);
        EXPECT_EQ(readableScriptName(setting.scriptName), value->getLabel());
        EXPECT_EQ(setting.label, value->getLabel());
        KnobBoolPtr authored = getKnob<KnobBool>(node, setting.scriptName + "Authored");
        ASSERT_TRUE(authored != nullptr);
        EXPECT_FALSE(authored->getValue());

        switch (setting.type) {
        case MaterialSettingType::Bool: {
            KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ(setting.defaultValue != 0., knob->getValue());
            break;
        }
        case MaterialSettingType::Int: {
            KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ((int)setting.defaultValue, knob->getValue());
            break;
        }
        case MaterialSettingType::Float: {
            KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_DOUBLE_EQ(setting.defaultValue, knob->getValue());
            break;
        }
        case MaterialSettingType::String: {
            KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ(setting.defaultText, knob->getValue());
            break;
        }
        case MaterialSettingType::Enum: {
            KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ(setting.defaultChoice, knob->getValue());
            break;
        }
        }
    }
}

// The MaterialX Cycles translation authors True on a displacement terminal the material leaves
// unset, so the table's Bump default alone would misstate what an unauthored setting does there.
TEST_F(USDMaterialSettingsTest, TheDisplacementMethodTooltipStatesTheUnauthoredMethods)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMATERIALSETTINGS));
    ASSERT_TRUE(node != nullptr);
    KnobIPtr knob = node->getKnobByName("displacementMethod");
    ASSERT_TRUE(knob != nullptr);
    const std::string& hint = knob->getHintToolTip();
    EXPECT_NE(std::string::npos, hint.find("translated from MaterialX uses True")) << hint;
    EXPECT_NE(std::string::npos, hint.find("any other material uses Bump")) << hint;

    for (const MaterialSetting& setting : MaterialSettings::cycles()) {
        if (setting.key != "displacement_method") {
            KnobIPtr other = node->getKnobByName(setting.scriptName);
            ASSERT_TRUE(other != nullptr);
            EXPECT_EQ(setting.hint, other->getHintToolTip()) << setting.key;
        }
    }
}

TEST_F(USDMaterialSettingsTest, EnabledSettingsAreAuthoredWithTheirTypeAndValue)
{
    NodePtr node = createSettings(createReader(kFixture), kFloorMaterial);
    ASSERT_TRUE(node != nullptr);
    for (const MaterialSetting& setting : allSettings()) {
        setNonDefault(node, setting);
        setAuthored(node, setting, true);
    }

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    for (const MaterialSetting& setting : allSettings()) {
        expectNonDefaultAuthored(stage, kFloorMaterial, setting);
    }
}

TEST_F(USDMaterialSettingsTest, DisabledSettingsAuthorNothing)
{
    NodePtr node = createSettings(createReader(kFixture), kFloorMaterial);
    ASSERT_TRUE(node != nullptr);
    const std::vector<MaterialSetting> settings = allSettings();
    for (std::size_t i = 0; i < settings.size(); ++i) {
        setNonDefault(node, settings[i]);
        setAuthored(node, settings[i], (i % 2) == 0);
    }

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    for (std::size_t i = 0; i < settings.size(); ++i) {
        SCOPED_TRACE(settings[i].configKey);
        if ((i % 2) == 0) {
            expectNonDefaultAuthored(stage, kFloorMaterial, settings[i]);
        } else {
            EXPECT_FALSE(bool(getConfig(stage, kFloorMaterial, settings[i])));
        }
    }

    for (const MaterialSetting& setting : settings) {
        setAuthored(node, setting, false);
    }
    ScenePayload none;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &none));
    PXR_NS::UsdStageRefPtr noneStage = SceneOps::compose(none);
    ASSERT_TRUE(noneStage != nullptr);
    EXPECT_FALSE(hasAnyConfig(noneStage, kFloorMaterial));
}

TEST_F(USDMaterialSettingsTest, AnEnabledDefaultOverridesAConfigValueFromUpstream)
{
    const QString path = _dir.filePath(QString::fromUtf8("upstream.usda"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(kUpstreamAsset);
    file.close();

    NodePtr node = createSettings(createReader(path.toStdString()), "/Looks/M");
    ASSERT_TRUE(node != nullptr);
    const std::vector<MaterialSetting>& cycles = MaterialSettings::cycles();
    const MaterialSetting& displacement = findSetting(cycles, "displacementMethod");
    const MaterialSetting& stepRate = findSetting(cycles, "volumeStepRate");
    ASSERT_EQ((int)MaterialSettingType::Enum, (int)displacement.type);

    ScenePayload untouched;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &untouched));
    PXR_NS::UsdStageRefPtr before = SceneOps::compose(untouched);
    ASSERT_TRUE(before != nullptr);
    PXR_NS::TfToken token;
    ASSERT_TRUE(getConfig(before, "/Looks/M", displacement).Get(&token));
    EXPECT_EQ(std::string("true"), token.GetString());

    setAuthored(node, displacement, true);
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    ASSERT_TRUE(getConfig(stage, "/Looks/M", displacement).Get(&token));
    EXPECT_EQ(displacement.choices[displacement.defaultChoice].name, token.GetString());
    EXPECT_EQ(std::string("bump"), token.GetString());

    float rate = 0.f;
    ASSERT_TRUE(getConfig(stage, "/Looks/M", stepRate).Get(&rate));
    EXPECT_NEAR(0.5f, rate, 1e-6);
}

TEST_F(USDMaterialSettingsTest, ANonMaterialMatchIsSkipped)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr node = createSettings(createReader(kFixture), "/World/Floor");
    ASSERT_TRUE(node != nullptr);
    setAuthored(node, caustics, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(getWarning(node).isEmpty());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Floor"))));
    EXPECT_FALSE(hasAnyConfig(stage, "/World/Floor"));

    getKnob<KnobString>(node, kUSDMaterialSettingsParamMaterialPattern)->setValue(std::string("/World/Floor ") + kFloorMaterial);
    ScenePayload mixed;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &mixed));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr mixedStage = SceneOps::compose(mixed);
    ASSERT_TRUE(mixedStage != nullptr);
    EXPECT_FALSE(hasAnyConfig(mixedStage, "/World/Floor"));
    EXPECT_TRUE(bool(getConfig(mixedStage, kFloorMaterial, caustics)));
}

TEST_F(USDMaterialSettingsTest, NoMaterialMatchedWarnsAndPassesTheSceneThrough)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr node = createSettings(createReader(kFixture), "/World/NoSuchMaterial");
    ASSERT_TRUE(node != nullptr);
    setAuthored(node, caustics, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(getWarning(node).isEmpty());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath(kFloorMaterial))));
    EXPECT_FALSE(hasAnyConfig(stage, kFloorMaterial));
}

// USDAssignMaterial moves the material of its Material input under the project's materials scope,
// so the path its own node gave it matches nothing downstream; the warning names where it went.
TEST_F(USDMaterialSettingsTest, NoMatchNamesTheMaterialAnAssignMovedIntoTheScope)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr pbr = createNode(QString::fromUtf8(PLUGINID_NATRON_USDOPENPBR));
    NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    ASSERT_TRUE(pbr && assign);
    KnobStringPtr primPath = getKnob<KnobString>(pbr, kSceneParamPrimPath);
    KnobStringPtr assignPattern = getKnob<KnobString>(assign, kUSDAssignMaterialParamPrimPattern);
    ASSERT_TRUE(primPath && assignPattern);
    primPath->setValue(std::string("/Looks/F26"));
    assignPattern->setValue(std::string("/World/Floor"));
    ASSERT_TRUE(assign->connectInput(createReader(kFixture), kUSDAssignMaterialInputScene));
    ASSERT_TRUE(assign->connectInput(pbr, kUSDAssignMaterialInputMaterial));

    NodePtr node = createSettings(assign, "/Looks/F26");
    ASSERT_TRUE(node != nullptr);
    setNonDefault(node, caustics);
    setAuthored(node, caustics, true);
    const std::string moved("/materials/Looks/F26");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string warning = getWarning(node).toStdString();
    EXPECT_NE(std::string::npos, warning.find("/Looks/F26\" matches no prim")) << warning;
    EXPECT_NE(std::string::npos, warning.find("did you mean " + moved + "?")) << warning;

    // A path wrong above the material still names it, by the material's name.
    getKnob<KnobString>(node, kUSDMaterialSettingsParamMaterialPattern)->setValue(std::string("/F26"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string byName = getWarning(node).toStdString();
    EXPECT_NE(std::string::npos, byName.find("did you mean " + moved + "?")) << byName;

    // A name no material in the scope has suggests nothing.
    getKnob<KnobString>(node, kUSDMaterialSettingsParamMaterialPattern)->setValue(std::string("/Looks/NoSuchMaterial"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string none = getWarning(node).toStdString();
    EXPECT_FALSE(none.empty());
    EXPECT_EQ(std::string::npos, none.find("did you mean")) << none;

    getKnob<KnobString>(node, kUSDMaterialSettingsParamMaterialPattern)->setValue(moved);
    ScenePayload matched;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &matched));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(matched);
    ASSERT_TRUE(stage != nullptr);
    expectNonDefaultAuthored(stage, moved, caustics);
}

TEST_F(USDMaterialSettingsTest, FindGraftedMaterialsTriesTheScopedPathThenTheName)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    ASSERT_TRUE(stage != nullptr);
    PXR_NS::UsdGeomScope::Define(stage, PXR_NS::SdfPath("/materials"));
    PXR_NS::UsdShadeMaterial::Define(stage, PXR_NS::SdfPath("/materials/Looks/Metal"));
    PXR_NS::UsdShadeMaterial::Define(stage, PXR_NS::SdfPath("/materials/Other/Metal"));
    PXR_NS::UsdShadeMaterial::Define(stage, PXR_NS::SdfPath("/materials/Looks/Wood"));
    PXR_NS::UsdGeomScope::Define(stage, PXR_NS::SdfPath("/materials/Looks/Stone"));

    typedef std::vector<PXR_NS::SdfPath> Paths;
    EXPECT_EQ(Paths { PXR_NS::SdfPath("/materials/Looks/Metal") }, SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/Metal", "materials"));
    EXPECT_EQ((Paths { PXR_NS::SdfPath("/materials/Looks/Metal"), PXR_NS::SdfPath("/materials/Other/Metal") }),
              SceneNodeAuthoring::findGraftedMaterials(stage, "/Metal", "materials"));
    EXPECT_EQ((Paths { PXR_NS::SdfPath("/materials/Looks/Wood"), PXR_NS::SdfPath("/materials/Looks/Metal") }),
              SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/Wood /Looks/Metal", "materials"));
    // Only materials are named, a path already in the scope is not re-scoped, and a pattern that
    // is more than a list of paths, or no scope, suggests nothing.
    EXPECT_TRUE(SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/Stone", "materials").empty());
    EXPECT_TRUE(SceneNodeAuthoring::findGraftedMaterials(stage, "/materials/Looks/Gone", "materials").empty());
    EXPECT_TRUE(SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/*", "materials").empty());
    EXPECT_TRUE(SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/Metal", "").empty());
    EXPECT_TRUE(SceneNodeAuthoring::findGraftedMaterials(stage, "/Looks/Metal", "elsewhere").empty());

    EXPECT_EQ(std::string(), SceneNodeAuthoring::describeGraftedMaterials(Paths(), "materials"));
    const std::string sentence = SceneNodeAuthoring::describeGraftedMaterials(Paths { PXR_NS::SdfPath("/materials/Looks/Metal") }, "materials");
    EXPECT_NE(std::string::npos, sentence.find("/materials: did you mean /materials/Looks/Metal?")) << sentence;
}

TEST_F(USDMaterialSettingsTest, ABlankPatternPassesTheSceneThrough)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr node = createSettings(createReader(kFixture), "");
    ASSERT_TRUE(node != nullptr);
    setAuthored(node, caustics, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath(kFloorMaterial))));
    EXPECT_FALSE(hasAnyConfig(stage, kFloorMaterial));
}

TEST_F(USDMaterialSettingsTest, MaterialsFromAUSDReadEachReceiveTheSettings)
{
    const MaterialSetting& priority = findSetting(MaterialSettings::moonray(), "priority");
    const MaterialSetting& displacement = findSetting(MaterialSettings::cycles(), "displacementMethod");
    NodePtr node = createSettings(createReader(kFixture), kAllMaterials);
    ASSERT_TRUE(node != nullptr);
    setNonDefault(node, priority);
    setAuthored(node, priority, true);
    setNonDefault(node, displacement);
    setAuthored(node, displacement, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const std::vector<std::string> materials = {
        "/World/Materials/Floor", "/World/Materials/CausticGlass", "/World/Materials/OverlapRed",
        "/World/Materials/OverlapBlue", "/World/Materials/ImportedMoonRay"
    };
    for (const std::string& material : materials) {
        SCOPED_TRACE(material);
        expectNonDefaultAuthored(stage, material, priority);
        expectNonDefaultAuthored(stage, material, displacement);
    }
}

TEST_F(USDMaterialSettingsTest, AUSDOpenPBRMaterialReceivesTheSettings)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr pbr = createNode(QString::fromUtf8(PLUGINID_NATRON_USDOPENPBR));
    ASSERT_TRUE(pbr != nullptr);
    KnobStringPtr primPath = getKnob<KnobString>(pbr, kSceneParamPrimPath);
    ASSERT_TRUE(primPath != nullptr);
    const std::string materialPath = primPath->getValue();

    NodePtr node = createSettings(pbr, materialPath);
    ASSERT_TRUE(node != nullptr);
    setNonDefault(node, caustics);
    setAuthored(node, caustics, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(materialPath));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(prim.IsA<PXR_NS::UsdShadeMaterial>());
    expectNonDefaultAuthored(stage, materialPath, caustics);
}

TEST_F(USDMaterialSettingsTest, AKnobEditChangesTheHashAndTheOutput)
{
    const MaterialSetting& caustics = findSetting(MaterialSettings::moonray(), "castsCaustics");
    NodePtr node = createSettings(createReader(kFixture), kFloorMaterial);
    ASSERT_TRUE(node != nullptr);
    KnobBoolPtr value = getKnob<KnobBool>(node, caustics.scriptName);
    ASSERT_TRUE(value != nullptr);
    setAuthored(node, caustics, true);
    value->setValue(true);

    ScenePayload first;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &first));
    PXR_NS::UsdStageRefPtr firstStage = SceneOps::compose(first);
    ASSERT_TRUE(firstStage != nullptr);
    bool authored = false;
    ASSERT_TRUE(getConfig(firstStage, kFloorMaterial, caustics).Get(&authored));
    EXPECT_TRUE(authored);

    const U64 before = node->getHashValue();
    value->setValue(false);
    EXPECT_NE(before, node->getHashValue());

    ScenePayload second;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &second));
    PXR_NS::UsdStageRefPtr secondStage = SceneOps::compose(second);
    ASSERT_TRUE(secondStage != nullptr);
    ASSERT_TRUE(getConfig(secondStage, kFloorMaterial, caustics).Get(&authored));
    EXPECT_FALSE(authored);

    const U64 beforeToggle = node->getHashValue();
    setAuthored(node, caustics, false);
    EXPECT_NE(beforeToggle, node->getHashValue());
}
