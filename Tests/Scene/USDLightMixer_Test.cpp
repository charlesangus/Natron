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

#include <pxr/usd/usd/collectionAPI.h>

#include <QFile>
#include <QLatin1Char>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDLightMixer.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kLightsScene = "#usda 1.0\n"
                                 "def Scope \"lights\"\n{\n"
                                 "    def SphereLight \"key1\"\n    {\n"
                                 "        float inputs:intensity = 2\n"
                                 "        float inputs:exposure = 0.5\n"
                                 "        color3f inputs:color = (1, 0.5, 0.25)\n"
                                 "    }\n"
                                 "    def SphereLight \"key2\"\n    {\n"
                                 "        float inputs:intensity = 3\n"
                                 "    }\n"
                                 "    def SphereLight \"key3\"\n    {\n"
                                 "    }\n"
                                 "    def RectLight \"fill\"\n    {\n"
                                 "        float inputs:intensity = 4\n"
                                 "    }\n"
                                 "}\n"
                                 "def Cube \"geo\"\n{\n}\n";

const char* const kLightsSceneWithoutKey2 = "#usda 1.0\n"
                                            "def Scope \"lights\"\n{\n"
                                            "    def SphereLight \"key1\"\n    {\n"
                                            "    }\n"
                                            "    def SphereLight \"key3\"\n    {\n"
                                            "    }\n"
                                            "    def RectLight \"fill\"\n    {\n"
                                            "        float inputs:intensity = 4\n"
                                            "    }\n"
                                            "}\n";

const char* const kInactiveLightScene = "#usda 1.0\n"
                                        "def Scope \"lights\"\n{\n"
                                        "    def SphereLight \"on\"\n    {\n"
                                        "        float inputs:intensity = 2\n"
                                        "    }\n"
                                        "    def SphereLight \"off\" (\n        active = false\n    )\n    {\n"
                                        "        float inputs:intensity = 3\n"
                                        "    }\n"
                                        "}\n";

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

bool
companionOn(const NodePtr& node,
            const std::string& name)
{
    KnobBoolPtr companion = getKnob<KnobBool>(node, name + "Authored");

    return companion && companion->getValue();
}

std::string
getMessage(const NodePtr& node)
{
    QString message;
    int type = -1;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

USDLightMixer*
getMixer(const NodePtr& node)
{
    return node ? dynamic_cast<USDLightMixer*>(node->getEffectInstance().get()) : NULL;
}

PXR_NS::SdfLayerRefPtr
getTopLayer(const ScenePayload& payload)
{
    return payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
}

PXR_NS::UsdLuxLightAPI
getLight(const PXR_NS::UsdStageRefPtr& stage,
         const char* path)
{
    return PXR_NS::UsdLuxLightAPI(stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim());
}

float
getFloat(const PXR_NS::UsdAttribute& attribute,
         PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
{
    float value = -1.f;

    EXPECT_TRUE(attribute && attribute.Get(&value, time));

    return value;
}

PXR_NS::TfToken
getVisibility(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    PXR_NS::TfToken visibility;
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

    EXPECT_TRUE(prim.IsValid()) << path;
    if (prim) {
        (void)PXR_NS::UsdGeomImageable(prim).GetVisibilityAttr().Get(&visibility);
    }

    return visibility;
}

std::vector<std::string>
getCollectionIncludes(const PXR_NS::UsdStageRefPtr& stage,
                      const std::string& name)
{
    std::vector<std::string> result;
    const PXR_NS::UsdPrim holder = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(kUSDLightMixerCollectionsPrim)) : PXR_NS::UsdPrim();

    EXPECT_TRUE(holder.IsValid());
    if (!holder) {
        return result;
    }
    const PXR_NS::UsdCollectionAPI collection(holder, PXR_NS::TfToken(name));
    PXR_NS::TfToken rule;
    EXPECT_TRUE(collection.GetExpansionRuleAttr().Get(&rule));
    EXPECT_EQ(PXR_NS::UsdTokens->explicitOnly, rule);
    PXR_NS::SdfPathVector targets;
    (void)collection.GetIncludesRel().GetTargets(&targets);
    for (const PXR_NS::SdfPath& target : targets) {
        result.push_back(target.GetString());
    }
    std::sort(result.begin(), result.end());

    return result;
}
} // namespace

class USDLightMixerTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr createSceneReader(const QTemporaryDir& dir,
                              const char* fileName,
                              const char* text)
    {
        const QString path = dir.filePath(QString::fromUtf8(fileName));
        {
            QFile f(path);
            EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(text);
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (reader) {
            KnobFilePtr file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    NodePtr createMixer(const NodePtr& input)
    {
        NodePtr mixer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTMIXER));
        EXPECT_TRUE(bool(mixer));
        if (mixer && input) {
            EXPECT_TRUE(mixer->connectInput(input, 0));
        }

        return mixer;
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;

        EXPECT_TRUE(ok) << error;

        return ok;
    }

    static PXR_NS::UsdStageRefPtr evaluateStage(const NodePtr& node)
    {
        ScenePayload payload;

        return evaluate(node, &payload) ? SceneOps::compose(payload) : PXR_NS::UsdStageRefPtr();
    }

    void saveAndReload(const char* fileName)
    {
        ProjectPtr project = getApp()->getProject();
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString dirPath = tmp.path() + QLatin1Char('/');
        QString savedFilePath;
        ASSERT_TRUE(project->saveProject(dirPath, QString::fromUtf8(fileName), &savedFilePath));
        project->reset(false, true);
        ASSERT_TRUE(project->loadProject(dirPath, QString::fromUtf8(fileName)));
    }

    void setFrameRange(int first,
                       int last)
    {
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != NULL);
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }
};

TEST_F(USDLightMixerTest, PassesALightThroughWithReadableKnobsUnderUsdLights)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    NodePtr mixer = createMixer(light);
    ASSERT_TRUE(bool(mixer));

    ScenePayload input;
    ScenePayload output;
    ASSERT_TRUE(evaluate(light, &input));
    ASSERT_TRUE(evaluate(mixer, &output));
    EXPECT_EQ(input.getContentHash(), output.getContentHash());
    EXPECT_TRUE(getMessage(mixer).empty());

    struct Expected {
        const char* name;
        const char* label;
    };
    const Expected knobs[] = {
        { kUSDLightMixerParamLightPattern, "Light Pattern" },
        { kUSDLightMixerParamMixerTable, "Mixer Table" },
        { kUSDLightMixerParamShowDiffuse, "Show Diffuse" },
        { kUSDLightMixerParamShowSpecular, "Show Specular" },
        { kUSDLightMixerParamShowNormalize, "Show Normalize" },
        { kUSDLightMixerParamAddGroup, "Add Group" },
        { kUSDLightMixerParamGroupList, "Group List" },
    };
    for (const Expected& expected : knobs) {
        KnobIPtr knob = mixer->getKnobByName(expected.name);
        ASSERT_TRUE(bool(knob)) << expected.name;
        EXPECT_EQ(std::string(expected.label), knob->getLabel()) << expected.name;
    }

    Plugin* plugin = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTMIXER), -1, -1, false);
    ASSERT_TRUE(plugin != NULL);
    EXPECT_EQ(QString::fromUtf8("USD/Lights"), plugin->getGrouping().join(QLatin1Char('/')));
}

TEST_F(USDLightMixerTest, OverrideSetsSurviveSaveAndLoadAndRemovalDropsThem)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    LightMixerValues seed;
    seed.intensity = 2.;
    const LightMixerOverrides key = effect->ensureLightOverrides("/lights/key1", &seed);
    const LightMixerOverrides fill = effect->ensureLightOverrides("/lights/fill");
    ASSERT_TRUE(key.intensity && fill.intensity);
    EXPECT_EQ(1, key.index);
    EXPECT_EQ(2, fill.index);
    EXPECT_EQ(std::string("/lights/key1"), key.group->getLabel());
    EXPECT_EQ(std::string("Intensity"), key.intensity->getLabel());
    EXPECT_EQ(std::string("Enable Color Temperature"), key.enableColorTemperature->getLabel());
    EXPECT_DOUBLE_EQ(2., key.intensity->getValue());
    EXPECT_FALSE(companionOn(mixer, "light1_intensity"));
    EXPECT_EQ(2u, effect->getLightOverrides().size());
    EXPECT_EQ(key.intensity, effect->ensureLightOverrides("/lights/key1").intensity);

    key.intensity->setValue(5.);
    EXPECT_TRUE(companionOn(mixer, "light1_intensity"));
    EXPECT_TRUE(effect->getAuthoredCompanion(key.intensity) == getKnob<KnobBool>(mixer, "light1_intensityAuthored"));

    const std::string name = mixer->getScriptName_mt_safe();
    mixer.reset();
    saveAndReload("light-mixer-overrides.ntpz");

    NodePtr loaded = getApp()->getProject()->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobStringPtr keyPath = getKnob<KnobString>(loaded, "light1_lightPath");
    KnobStringPtr fillPath = getKnob<KnobString>(loaded, "light2_lightPath");
    ASSERT_TRUE(keyPath && fillPath);
    EXPECT_EQ(std::string("/lights/key1"), keyPath->getValue());
    EXPECT_EQ(std::string("/lights/fill"), fillPath->getValue());
    KnobDoublePtr loadedIntensity = getKnob<KnobDouble>(loaded, "light1_intensity");
    ASSERT_TRUE(bool(loadedIntensity));
    EXPECT_DOUBLE_EQ(5., loadedIntensity->getValue());
    EXPECT_TRUE(companionOn(loaded, "light1_intensity"));
    EXPECT_FALSE(companionOn(loaded, "light1_exposure"));
    EXPECT_FALSE(companionOn(loaded, "light2_intensity"));
    EXPECT_FALSE(companionOn(loaded, "light2_enable"));

    USDLightMixer* loadedEffect = getMixer(loaded);
    ASSERT_TRUE(loadedEffect != NULL);
    EXPECT_TRUE(loadedEffect->removeLightOverrides("/lights/fill"));
    EXPECT_FALSE(loadedEffect->removeLightOverrides("/lights/fill"));
    EXPECT_FALSE(bool(loaded->getKnobByName("light2_intensity")));
    loaded.reset();
    saveAndReload("light-mixer-removed.ntpz");

    NodePtr reloaded = getApp()->getProject()->getNodeByName(name);
    ASSERT_TRUE(bool(reloaded));
    EXPECT_TRUE(bool(reloaded->getKnobByName("light1_intensity")));
    EXPECT_FALSE(bool(reloaded->getKnobByName("light2_lightPath")));
    EXPECT_FALSE(bool(reloaded->getKnobByName("light2_intensity")));
    USDLightMixer* reloadedEffect = getMixer(reloaded);
    ASSERT_TRUE(reloadedEffect != NULL);
    EXPECT_EQ(1u, reloadedEffect->getLightOverrides().size());
}

TEST_F(USDLightMixerTest, AuthoredOverridesChangeOnlyTheirAttributes)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    setFrameRange(1, 3);
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    const LightMixerOverrides key = effect->ensureLightOverrides("/lights/key1");
    key.intensity->setValue(5.);
    for (int d = 0; d < 3; ++d) {
        key.color->setValue(0.25, ViewSpec::all(), d);
    }
    const LightMixerOverrides fill = effect->ensureLightOverrides("/lights/fill");
    fill.exposure->setValueAtTime(1., 0., ViewSpec::all(), 0);
    fill.exposure->setValueAtTime(3., 2., ViewSpec::all(), 0);
    fill.exposure->setValue(fill.exposure->getValue(), ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    EXPECT_TRUE(companionOn(mixer, "light2_exposure"));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(mixer, &payload));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));

    const PXR_NS::UsdLuxLightAPI keyLight = getLight(stage, "/lights/key1");
    EXPECT_FLOAT_EQ(5.f, getFloat(keyLight.GetIntensityAttr()));
    EXPECT_FLOAT_EQ(0.5f, getFloat(keyLight.GetExposureAttr()));
    PXR_NS::GfVec3f color;
    ASSERT_TRUE(keyLight.GetColorAttr().Get(&color));
    EXPECT_FLOAT_EQ(0.25f, color[0]);
    EXPECT_FLOAT_EQ(0.25f, color[2]);
    EXPECT_FLOAT_EQ(3.f, getFloat(getLight(stage, "/lights/key2").GetIntensityAttr()));

    const PXR_NS::SdfLayerRefPtr top = getTopLayer(payload);
    ASSERT_TRUE(bool(top));
    EXPECT_FALSE(bool(top->GetPrimAtPath(PXR_NS::SdfPath("/lights/key2"))));
    EXPECT_FALSE(bool(top->GetAttributeAtPath(PXR_NS::SdfPath("/lights/key1.inputs:exposure"))));
    EXPECT_FALSE(bool(top->GetAttributeAtPath(PXR_NS::SdfPath("/lights/fill.inputs:intensity"))));

    const PXR_NS::UsdAttribute fillExposure = getLight(stage, "/lights/fill").GetExposureAttr();
    EXPECT_GE(fillExposure.GetNumTimeSamples(), 2u);
    EXPECT_FLOAT_EQ(0.f, getFloat(fillExposure, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(2.f, getFloat(fillExposure, PXR_NS::UsdTimeCode(3.)));
    EXPECT_FLOAT_EQ(4.f, getFloat(getLight(stage, "/lights/fill").GetIntensityAttr()));
    EXPECT_TRUE(getMessage(mixer).empty());

    const LightMixerOverrides key2 = effect->ensureLightOverrides("/lights/key2");
    key2.enable->setValue(false);
    const PXR_NS::UsdStageRefPtr disabled = evaluateStage(mixer);
    ASSERT_TRUE(bool(disabled));
    const PXR_NS::UsdPrim key2Prim = disabled->GetPrimAtPath(PXR_NS::SdfPath("/lights/key2"));
    ASSERT_TRUE(key2Prim.IsValid());
    EXPECT_FALSE(key2Prim.IsActive());
    EXPECT_TRUE(disabled->GetPrimAtPath(PXR_NS::SdfPath("/lights/key1")).IsActive());
}

TEST_F(USDLightMixerTest, AMissingLightAuthorsNothingAndWarns)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    effect->ensureLightOverrides("/lights/gone").intensity->setValue(7.);
    ScenePayload input;
    ScenePayload output;
    ASSERT_TRUE(evaluate(reader, &input));
    ASSERT_TRUE(evaluate(mixer, &output));
    EXPECT_EQ(input.getContentHash(), output.getContentHash());
    const std::string message = getMessage(mixer);
    EXPECT_NE(std::string::npos, message.find("/lights/gone")) << message;
    EXPECT_NE(std::string::npos, message.find("(1)")) << message;

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/lights/gone")).IsValid());
}

TEST_F(USDLightMixerTest, MuteAndSoloHideByVisibility)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);
    getKnob<KnobString>(mixer, kUSDLightMixerParamLightPattern)->setValue(std::string("/lights/key* /lights/fill"));

    const LightMixerOverrides key1 = effect->ensureLightOverrides("/lights/key1");
    const LightMixerOverrides key2 = effect->ensureLightOverrides("/lights/key2");
    const LightMixerOverrides fill = effect->ensureLightOverrides("/lights/fill");
    const PXR_NS::TfToken invisible = PXR_NS::UsdGeomTokens->invisible;
    const PXR_NS::TfToken inherited = PXR_NS::UsdGeomTokens->inherited;

    key1.mute->setValue(true);
    PXR_NS::UsdStageRefPtr stage = evaluateStage(mixer);
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/key1"));
    EXPECT_EQ(inherited, getVisibility(stage, "/lights/key2"));
    EXPECT_EQ(inherited, getVisibility(stage, "/lights/key3"));
    EXPECT_EQ(inherited, getVisibility(stage, "/lights/fill"));

    key1.mute->setValue(false);
    key2.solo->setValue(true);
    stage = evaluateStage(mixer);
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/key1"));
    EXPECT_EQ(inherited, getVisibility(stage, "/lights/key2"));
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/key3"));
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/fill"));
    EXPECT_EQ(inherited, getVisibility(stage, "/geo"));

    fill.solo->setValue(true);
    fill.mute->setValue(true);
    stage = evaluateStage(mixer);
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/key1"));
    EXPECT_EQ(inherited, getVisibility(stage, "/lights/key2"));
    EXPECT_EQ(invisible, getVisibility(stage, "/lights/fill"));

    key2.solo->setValue(false);
    fill.solo->setValue(false);
    fill.mute->setValue(false);
    stage = evaluateStage(mixer);
    ASSERT_TRUE(bool(stage));
    for (const char* path : { "/lights/key1", "/lights/key2", "/lights/key3", "/lights/fill" }) {
        EXPECT_EQ(inherited, getVisibility(stage, path)) << path;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        EXPECT_TRUE(prim.IsActive()) << path;
        EXPECT_FALSE(PXR_NS::UsdGeomImageable(prim).GetVisibilityAttr().HasAuthoredValue()) << path;
    }
}

TEST_F(USDLightMixerTest, GroupsAuthorCollectionsThatSurviveSaveAndLoad)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    const LightMixerGroup keys = effect->addLightGroup("keys", "/lights/key*");
    ASSERT_TRUE(keys.excludes && keys.groupName);
    EXPECT_EQ(std::string("keys"), keys.groupName->getValue());
    keys.excludes->setValue(std::string("/lights/key2"));

    std::vector<std::string> expected;
    expected.push_back("/lights/key1");
    expected.push_back("/lights/key3");
    EXPECT_EQ(expected, getCollectionIncludes(evaluateStage(mixer), "keys"));
    EXPECT_TRUE(getMessage(mixer).empty()) << getMessage(mixer);

    const std::string name = mixer->getScriptName_mt_safe();
    mixer.reset();
    saveAndReload("light-mixer-groups.ntpz");

    NodePtr loaded = getApp()->getProject()->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    USDLightMixer* loadedEffect = getMixer(loaded);
    ASSERT_TRUE(loadedEffect != NULL);
    const std::vector<LightMixerGroup> groups = loadedEffect->getLightGroups();
    ASSERT_EQ(1u, groups.size());
    EXPECT_EQ(std::string("keys"), groups[0].groupName->getValue());
    EXPECT_EQ(std::string("/lights/key*"), groups[0].includes->getValue());
    EXPECT_EQ(std::string("/lights/key2"), groups[0].excludes->getValue());
    EXPECT_EQ(expected, getCollectionIncludes(evaluateStage(loaded), "keys"));

    (void)loadedEffect->addLightGroup("nothing", "/lights/none*");
    const PXR_NS::UsdStageRefPtr stage = evaluateStage(loaded);
    EXPECT_TRUE(getCollectionIncludes(stage, "nothing").empty());
    const std::string message = getMessage(loaded);
    EXPECT_NE(std::string::npos, message.find("nothing")) << message;

    EXPECT_TRUE(loadedEffect->removeLightGroup(groups[0].index));
    EXPECT_EQ(1u, loadedEffect->getLightGroups().size());
}

TEST_F(USDLightMixerTest, GroupMastersScaleOffsetAndTintTheirMembers)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    const LightMixerGroup warm = effect->addLightGroup("warm", "/lights/key1");
    const LightMixerGroup cool = effect->addLightGroup("cool", "/lights/key1");
    const LightMixerGroup plain = effect->addLightGroup("plain", "/lights/fill");
    ASSERT_TRUE(warm.masterIntensity && cool.masterIntensity && plain.masterIntensity);
    warm.masterIntensity->setValue(2.);
    cool.masterIntensity->setValue(0.5);
    warm.masterExposure->setValue(1.);
    cool.masterExposure->setValue(1.);

    ScenePayload payload;
    ASSERT_TRUE(evaluate(mixer, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdLuxLightAPI key = getLight(stage, "/lights/key1");
    EXPECT_FLOAT_EQ(2.f, getFloat(key.GetIntensityAttr()));
    EXPECT_FLOAT_EQ(2.5f, getFloat(key.GetExposureAttr()));
    EXPECT_FLOAT_EQ(4.f, getFloat(getLight(stage, "/lights/fill").GetIntensityAttr()));
    const PXR_NS::SdfLayerRefPtr top = getTopLayer(payload);
    ASSERT_TRUE(bool(top));
    EXPECT_FALSE(bool(top->GetAttributeAtPath(PXR_NS::SdfPath("/lights/key1.inputs:color"))));
    EXPECT_FALSE(bool(top->GetPrimAtPath(PXR_NS::SdfPath("/lights/fill"))));

    const LightMixerOverrides overrides = effect->ensureLightOverrides("/lights/key1");
    overrides.color->setValue(0.5, ViewSpec::all(), 0);
    overrides.color->setValue(0.5, ViewSpec::all(), 1);
    overrides.color->setValue(0.5, ViewSpec::all(), 2);
    warm.tint->setValue(0.5, ViewSpec::all(), 0);
    warm.tint->setValue(1., ViewSpec::all(), 1);
    warm.tint->setValue(2., ViewSpec::all(), 2);
    stage = evaluateStage(mixer);
    ASSERT_TRUE(bool(stage));
    PXR_NS::GfVec3f color;
    ASSERT_TRUE(getLight(stage, "/lights/key1").GetColorAttr().Get(&color));
    EXPECT_FLOAT_EQ(0.25f, color[0]);
    EXPECT_FLOAT_EQ(0.5f, color[1]);
    EXPECT_FLOAT_EQ(1.f, color[2]);
}

TEST_F(USDLightMixerTest, ASoloOnALightRemovedUpstreamHidesNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    effect->ensureLightOverrides("/lights/key2").solo->setValue(true);
    PXR_NS::UsdStageRefPtr stage = evaluateStage(mixer);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, getVisibility(stage, "/lights/key1"));

    NodePtr without = createSceneReader(dir, "without-key2.usda", kLightsSceneWithoutKey2);
    ASSERT_TRUE(mixer->replaceInput(without, 0));
    stage = evaluateStage(mixer);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/lights/key2")).IsValid());
    for (const char* path : { "/lights/key1", "/lights/key3", "/lights/fill" }) {
        EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, getVisibility(stage, path)) << path;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        EXPECT_FALSE(PXR_NS::UsdGeomImageable(prim).GetVisibilityAttr().HasAuthoredValue()) << path;
    }
    const std::string message = getMessage(mixer);
    EXPECT_NE(std::string::npos, message.find("/lights/key2")) << message;
}

TEST_F(USDLightMixerTest, GroupMastersReachTheInactiveLightsTheTableLists)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "inactive.usda", kInactiveLightScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);

    const LightMixerGroup all = effect->addLightGroup("all", "/lights/*");
    ASSERT_TRUE(bool(all.masterIntensity));
    all.masterIntensity->setValue(2.);

    LightMixerListing listing;
    listing.input = reader->getEffectInstance();
    listing.pattern = "//*";
    listing.time = 1.;
    LightMixerListing::GroupPatterns patterns;
    patterns.index = all.index;
    patterns.includes = "/lights/*";
    listing.groups.push_back(patterns);
    std::vector<LightMixerRow> rows;
    std::string error;
    ASSERT_TRUE(USDLightMixer::listLights(listing, &rows, &error)) << error;
    const std::vector<LightMixerRow>::const_iterator off = std::find_if(rows.begin(), rows.end(), [](const LightMixerRow& row) { return row.path == "/lights/off"; });
    ASSERT_TRUE(off != rows.end());
    EXPECT_FALSE(off->values.active);
    EXPECT_NE(off->groups.end(), std::find(off->groups.begin(), off->groups.end(), all.index));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(mixer, &payload));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    std::vector<std::string> expected;
    expected.push_back("/lights/off");
    expected.push_back("/lights/on");
    EXPECT_EQ(expected, getCollectionIncludes(stage, "all"));
    EXPECT_FLOAT_EQ(4.f, getFloat(getLight(stage, "/lights/on").GetIntensityAttr()));
    const PXR_NS::SdfLayerRefPtr top = getTopLayer(payload);
    ASSERT_TRUE(bool(top));
    const PXR_NS::SdfAttributeSpecHandle offIntensity = top->GetAttributeAtPath(PXR_NS::SdfPath("/lights/off.inputs:intensity"));
    ASSERT_TRUE(bool(offIntensity));
    const PXR_NS::VtValue authored = offIntensity->GetDefaultValue();
    ASSERT_TRUE(authored.IsHolding<float>());
    EXPECT_FLOAT_EQ(6.f, authored.UncheckedGet<float>());
}

TEST_F(USDLightMixerTest, AnOverrideOutsideTheLightPatternIsNotMissing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr reader = createSceneReader(dir, "lights.usda", kLightsScene);
    NodePtr mixer = createMixer(reader);
    USDLightMixer* effect = getMixer(mixer);
    ASSERT_TRUE(effect != NULL);
    getKnob<KnobString>(mixer, kUSDLightMixerParamLightPattern)->setValue(std::string("/lights/key*"));

    effect->ensureLightOverrides("/lights/fill").intensity->setValue(9.);
    effect->ensureLightOverrides("/lights/gone").intensity->setValue(7.);
    const PXR_NS::UsdStageRefPtr stage = evaluateStage(mixer);
    ASSERT_TRUE(bool(stage));
    EXPECT_FLOAT_EQ(9.f, getFloat(getLight(stage, "/lights/fill").GetIntensityAttr()));
    const std::string message = getMessage(mixer);
    EXPECT_NE(std::string::npos, message.find("(1)")) << message;
    EXPECT_NE(std::string::npos, message.find("/lights/gone")) << message;
    EXPECT_EQ(std::string::npos, message.find("/lights/fill")) << message;

    LightMixerListing listing;
    listing.input = reader->getEffectInstance();
    listing.pattern = "/lights/key*";
    listing.time = 1.;
    listing.overridePaths.push_back("/lights/fill");
    listing.overridePaths.push_back("/lights/gone");
    std::vector<LightMixerRow> rows;
    std::string error;
    ASSERT_TRUE(USDLightMixer::listLights(listing, &rows, &error)) << error;
    const std::vector<LightMixerRow>::const_iterator fill = std::find_if(rows.begin(), rows.end(), [](const LightMixerRow& row) { return row.path == "/lights/fill"; });
    ASSERT_TRUE(fill != rows.end());
    EXPECT_FALSE(fill->matched);
    EXPECT_TRUE(std::none_of(rows.begin(), rows.end(), [](const LightMixerRow& row) { return row.path == "/lights/gone"; }));
    EXPECT_EQ(3, std::count_if(rows.begin(), rows.end(), [](const LightMixerRow& row) { return row.matched; }));
}
