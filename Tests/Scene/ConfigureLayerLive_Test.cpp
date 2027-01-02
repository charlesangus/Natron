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

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <list>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDConfigureLayer.h"
#include "Engine/Nodes/Scene/USDLayerBegin.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kReferenceScene = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";

std::vector<PXR_NS::SdfLayerRefPtr>
layersOf(const ScenePayload& payload)
{
    std::vector<PXR_NS::SdfLayerRefPtr> layers;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(payload)) {
        layers.push_back(entry.layer);
    }

    return layers;
}

// Empty when layer does not author it.
std::string
upAxisOf(const PXR_NS::SdfLayerRefPtr& layer)
{
    PXR_NS::TfToken upAxis;

    layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis, &upAxis);

    return upAxis.GetString();
}

// 0 when layer does not author it.
double
metersPerUnitOf(const PXR_NS::SdfLayerRefPtr& layer)
{
    double metersPerUnit = 0.;

    layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->metersPerUnit, &metersPerUnit);

    return metersPerUnit;
}
} // anonymous namespace

class ConfigureLayerLiveTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    NodePtr after(const char* pluginID,
                  const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    NodePtr sphere()
    {
        return after(PLUGINID_NATRON_USDSPHERE, NodePtr());
    }

    NodePtr read()
    {
        NodePtr node = after(PLUGINID_NATRON_USDREAD, NodePtr());
        KnobFile* file = node ? dynamic_cast<KnobFile*>(node->getKnobByName(kUSDReadParamFile).get()) : NULL;

        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(std::string(kReferenceScene));
        }

        return node;
    }

    // Deactivates the prim at the path the sphere node authors.
    NodePtr pruneSphere(const NodePtr& input,
                        const NodePtr& sphereNode)
    {
        NodePtr node = after(PLUGINID_NATRON_USDPRUNE, input);
        KnobString* pattern = node ? dynamic_cast<KnobString*>(node->getKnobByName(kUSDPruneParamPrimPattern).get()) : NULL;

        EXPECT_TRUE(pattern != NULL);
        if (pattern) {
            pattern->setValue("/" + sphereNode->getScriptName());
        }

        return node;
    }

    NodePtr configure(const NodePtr& input,
                      const char* appliesTo)
    {
        NodePtr node = after(PLUGINID_NATRON_USDCONFIGURELAYER, input);
        KnobChoice* mode = node ? dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDConfigureLayerParamAppliesTo).get()) : NULL;

        EXPECT_TRUE(mode != NULL);
        if (mode) {
            mode->setValueFromID(appliesTo, 0);
        }

        return node;
    }

    static void setAuthored(const NodePtr& node,
                            const char* name,
                            bool authored)
    {
        KnobBool* toggle = dynamic_cast<KnobBool*>(node->getKnobByName(std::string(name) + "Authored").get());

        ASSERT_TRUE(toggle != NULL) << name;
        toggle->setValue(authored);
    }

    static void author(const NodePtr& node,
                       const char* name,
                       double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
        setAuthored(node, name, true);
    }

    static void author(const NodePtr& node,
                       const char* name,
                       const std::string& value)
    {
        KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
        setAuthored(node, name, true);
    }

    static void authorUpAxis(const NodePtr& node,
                             SceneMetadata::UpAxisEnum value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDConfigureLayerParamUpAxis).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue((int)value);
        setAuthored(node, kUSDConfigureLayerParamUpAxis, true);
    }

    static void setSavePath(const NodePtr& node,
                            const std::string& path)
    {
        KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(kUSDConfigureLayerParamSavePath).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(path);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          const char* id)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValueFromID(id, 0);
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void setProjectUpAxisZ(bool z)
    {
        KnobChoice* upAxis = dynamic_cast<KnobChoice*>(getApp()->getProject()->getKnobByName("upAxis").get());

        ASSERT_TRUE(upAxis != NULL);
        upAxis->setValue(z ? 1 : 0);
        ASSERT_EQ(z, getApp()->getProject()->isProjectUpAxisZ());
    }

    void setProjectMetersPerUnit(double metersPerUnit)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(metersPerUnit);
        ASSERT_EQ(metersPerUnit, getApp()->getProject()->getProjectMetersPerUnit());
    }

    static EffectInstance::RenderRoIRetCode evaluateOn(const NodePtr& node,
                                                       const SceneEvaluationContext& context,
                                                       ScenePayload* payload,
                                                       std::string* error)
    {
        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), payload, error);
    }

    static QString messageOf(const NodePtr& node,
                             int* type = NULL)
    {
        QString text;
        int kind = 0;

        node->getPersistentMessage(&text, &kind, false);
        if (type) {
            *type = kind;
        }

        return text;
    }

    // Rows of a name, a type and a value.
    static void setStageVariables(const NodePtr& node,
                                  const std::list<std::vector<std::string>>& rows)
    {
        KnobLayerCustomData* table = dynamic_cast<KnobLayerCustomData*>(node->getKnobByName(kUSDConfigureLayerParamStageVariables).get());

        ASSERT_TRUE(table != NULL);
        table->setTable(rows);
    }

    NodePtr readPayloadScene()
    {
        NodePtr node = after(PLUGINID_NATRON_USDREAD, NodePtr());
        KnobFile* file = node ? dynamic_cast<KnobFile*>(node->getKnobByName(kUSDReadParamFile).get()) : NULL;

        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(std::string(NATRON_TESTS_FIXTURES_DIR "/sceneKindPayloads/world.usda"));
        }

        return node;
    }

    // Later inputs are stronger.
    NodePtr merge(const NodePtr& weaker,
                  const NodePtr& stronger)
    {
        NodePtr node = after(PLUGINID_NATRON_USDMERGE, weaker);

        if (node) {
            EXPECT_TRUE(node->connectInput(stronger, 1));
        }

        return node;
    }

    static void expectMetadata(const ScenePayload& payload,
                               SceneMetadata::UpAxisEnum upAxis,
                               double metersPerUnit,
                               double timeCodesPerSecond)
    {
        EXPECT_EQ(upAxis, payload.getMetadata().upAxis);
        EXPECT_EQ(metersPerUnit, payload.getMetadata().metersPerUnit);
        EXPECT_EQ(timeCodesPerSecond, payload.getMetadata().timeCodesPerSecond);
    }
};

TEST_F(ConfigureLayerLiveTest, ExplicitFieldsReachTheMetadataAndLeaveUpstreamLayersAlone)
{
    ASSERT_FALSE(getApp()->getProject()->isProjectUpAxisZ());
    const double projectMetersPerUnit = getApp()->getProject()->getProjectMetersPerUnit();
    ASSERT_NE(0.5, projectMetersPerUnit);
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(node, kUSDConfigureLayerParamDefaultPrim, "/" + ball->getScriptName());
    author(node, kUSDConfigureLayerParamRenderSettingsPrimPath, std::string("/Render/Settings"));

    const ScenePayload input = evaluate(ball);
    const ScenePayload output = evaluate(node);
    EXPECT_EQ(SceneMetadata::eUpAxisZ, output.getMetadata().upAxis);
    EXPECT_EQ(0.5, output.getMetadata().metersPerUnit);
    EXPECT_EQ(ball->getScriptName(), output.getMetadata().defaultPrim);
    EXPECT_EQ(std::string("/Render/Settings"), output.getMetadata().renderSettingsPrimPath);
    // Not toggled.
    EXPECT_EQ(input.getMetadata().timeCodesPerSecond, output.getMetadata().timeCodesPerSecond);

    const std::vector<PXR_NS::SdfLayerRefPtr> before = layersOf(input);
    const std::vector<PXR_NS::SdfLayerRefPtr> layers = layersOf(output);
    ASSERT_EQ((std::size_t)1, before.size());
    ASSERT_EQ((std::size_t)2, layers.size());
    EXPECT_TRUE(before[0] == layers[0]);
    EXPECT_EQ(std::string("Y"), upAxisOf(layers[0]));
    EXPECT_EQ(projectMetersPerUnit, metersPerUnitOf(layers[0]));
    EXPECT_EQ(std::string("Z"), upAxisOf(layers[1]));
    EXPECT_EQ(0.5, metersPerUnitOf(layers[1]));
    EXPECT_TRUE(layers[1]->GetRootPrims().empty());
}

TEST_F(ConfigureLayerLiveTest, NoLiveFieldEmitsNoLayer)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    // Values left untoggled are not explicit ones.
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    setAuthored(node, kUSDConfigureLayerParamUpAxis, false);

    const ScenePayload input = evaluate(ball);
    SceneLayerRegionSettings settings;
    settings.node = node->getFullyQualifiedName();
    const ScenePayload preceding = evaluate(node);
    EXPECT_TRUE(preceding.isSameStack(input));
    EXPECT_EQ(input.getContentHash(), preceding.getContentHash());
    EXPECT_EQ(SceneOps::claimPreceding(input, settings.node, settings).getStackHash(), preceding.getStackHash());
    EXPECT_EQ(input.getMetadata().upAxis, preceding.getMetadata().upAxis);

    KnobChoice* mode = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDConfigureLayerParamAppliesTo).get());
    ASSERT_TRUE(mode != NULL);
    mode->setValueFromID("following", 0);
    const ScenePayload following = evaluate(node);
    EXPECT_TRUE(following.isSameStack(input));
    EXPECT_EQ(SceneOps::openRegion(input, settings.node, settings).getStackHash(), following.getStackHash());
}

TEST_F(ConfigureLayerLiveTest, SavePathAndColourFieldsEmitNoLayer)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    setSavePath(node, "ball.usda");
    author(node, kUSDConfigureLayerParamColorManagementSystem, std::string("ocio"));
    KnobFile* configuration = dynamic_cast<KnobFile*>(node->getKnobByName(kUSDConfigureLayerParamColorConfiguration).get());
    ASSERT_TRUE(configuration != NULL);
    configuration->setValue(std::string("/configs/show.ocio"));
    setAuthored(node, kUSDConfigureLayerParamColorConfiguration, true);

    const ScenePayload output = evaluate(node);
    EXPECT_TRUE(output.isSameStack(evaluate(ball)));
    const std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(output);
    ASSERT_EQ((std::size_t)1, regions.size());
    ASSERT_TRUE(regions[0] != nullptr);
    EXPECT_TRUE(regions[0]->settings.colorConfiguration.has_value());
    EXPECT_TRUE(regions[0]->settings.colorManagementSystem.has_value());
}

TEST_F(ConfigureLayerLiveTest, ALaterNodeOverridesOnlyItsOwnField)
{
    NodePtr ball = sphere();
    NodePtr first = configure(ball, "preceding");
    NodePtr second = configure(first, "preceding");
    ASSERT_TRUE(ball && first && second);
    authorUpAxis(first, SceneMetadata::eUpAxisZ);
    author(first, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(first, kUSDConfigureLayerParamDefaultPrim, ball->getScriptName());
    author(first, kUSDConfigureLayerParamTimeCodesPerSecond, 48.);
    author(second, kUSDConfigureLayerParamMetersPerUnit, 0.25);

    const ScenePayload output = evaluate(second);
    EXPECT_EQ((std::size_t)3, output.getNumLayers());
    EXPECT_EQ(SceneMetadata::eUpAxisZ, output.getMetadata().upAxis);
    EXPECT_EQ(0.25, output.getMetadata().metersPerUnit);
    EXPECT_EQ(ball->getScriptName(), output.getMetadata().defaultPrim);
    EXPECT_EQ(48., output.getMetadata().timeCodesPerSecond);

    // The second node's layer follows the first's values.
    authorUpAxis(first, SceneMetadata::eUpAxisY);
    EXPECT_EQ(SceneMetadata::eUpAxisY, evaluate(second).getMetadata().upAxis);
}

TEST_F(ConfigureLayerLiveTest, TimeRangeCommentAndCustomDataLandOnTheLayer)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamStartTime, 5.);
    author(node, kUSDConfigureLayerParamEndTime, 50.);
    author(node, kUSDConfigureLayerParamFramesPerSecond, 30.);
    author(node, kUSDConfigureLayerParamComment, std::string("approved for lighting"));
    KnobLayerCustomData* table = dynamic_cast<KnobLayerCustomData*>(node->getKnobByName(kUSDConfigureLayerParamCustomData).get());
    ASSERT_TRUE(table != NULL);
    std::list<std::vector<std::string>> rows;
    rows.push_back({ "department", "String", "lighting" });
    rows.push_back({ "version", "Integer", "12" });
    table->setTable(rows);

    const std::vector<PXR_NS::SdfLayerRefPtr> layers = layersOf(evaluate(node));
    ASSERT_EQ((std::size_t)2, layers.size());
    const PXR_NS::SdfLayerRefPtr& layer = layers[1];
    ASSERT_TRUE(layer->HasStartTimeCode());
    EXPECT_EQ(5., layer->GetStartTimeCode());
    ASSERT_TRUE(layer->HasEndTimeCode());
    EXPECT_EQ(50., layer->GetEndTimeCode());
    ASSERT_TRUE(layer->HasFramesPerSecond());
    EXPECT_EQ(30., layer->GetFramesPerSecond());
    EXPECT_EQ(std::string("approved for lighting"), layer->GetDocumentation());
    EXPECT_FALSE(layer->HasDefaultPrim());

    const PXR_NS::VtDictionary customData = layer->GetCustomLayerData();
    ASSERT_EQ((std::size_t)2, customData.size());
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::string>(customData, "department"));
    EXPECT_EQ(std::string("lighting"), PXR_NS::VtDictionaryGet<std::string>(customData, "department"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<int>(customData, "version"));
    EXPECT_EQ(12, PXR_NS::VtDictionaryGet<int>(customData, "version"));
}

TEST_F(ConfigureLayerLiveTest, StageVariablesLandOnTheLayerAsTheTypesExpressionsRead)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    setStageVariables(node, { { "LOOK", "String", "red" }, { "TAKE", "Integer", "3" }, { "FINAL", "Boolean", "true" }, { "PURPOSE", "Token", "render" }, { "PASSES", "Token Array", "beauty shadow" }, { "ARTISTS", "String Array", "ann bob" } });

    const std::vector<PXR_NS::SdfLayerRefPtr> layers = layersOf(evaluate(node));
    ASSERT_EQ((std::size_t)2, layers.size());
    const PXR_NS::VtDictionary variables = layers[1]->GetExpressionVariables();
    ASSERT_EQ((std::size_t)6, variables.size());
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::string>(variables, "LOOK"));
    EXPECT_EQ(std::string("red"), PXR_NS::VtDictionaryGet<std::string>(variables, "LOOK"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::int64_t>(variables, "TAKE"));
    EXPECT_EQ((std::int64_t)3, PXR_NS::VtDictionaryGet<std::int64_t>(variables, "TAKE"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<bool>(variables, "FINAL"));
    EXPECT_TRUE(PXR_NS::VtDictionaryGet<bool>(variables, "FINAL"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::string>(variables, "PURPOSE"));
    EXPECT_EQ(std::string("render"), PXR_NS::VtDictionaryGet<std::string>(variables, "PURPOSE"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<PXR_NS::VtStringArray>(variables, "PASSES"));
    EXPECT_TRUE(PXR_NS::VtStringArray({ "beauty", "shadow" }) == PXR_NS::VtDictionaryGet<PXR_NS::VtStringArray>(variables, "PASSES"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<PXR_NS::VtStringArray>(variables, "ARTISTS"));
    EXPECT_TRUE(PXR_NS::VtStringArray({ "ann", "bob" }) == PXR_NS::VtDictionaryGet<PXR_NS::VtStringArray>(variables, "ARTISTS"));
}

TEST_F(ConfigureLayerLiveTest, TheComposedRootKeepsTheStageVariablesDownstream)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    NodePtr pruned = pruneSphere(node, ball);
    ASSERT_TRUE(ball && node && pruned);
    setStageVariables(node, { { "LOOK", "String", "red" }, { "TAKE", "Integer", "3" } });

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(pruned));
    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::VtDictionary variables = stage->GetRootLayer()->GetExpressionVariables();
    EXPECT_EQ((std::size_t)2, variables.size());
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::string>(variables, "LOOK"));
    EXPECT_EQ(std::string("red"), PXR_NS::VtDictionaryGet<std::string>(variables, "LOOK"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::int64_t>(variables, "TAKE"));
    EXPECT_EQ((std::int64_t)3, PXR_NS::VtDictionaryGet<std::int64_t>(variables, "TAKE"));
}

TEST_F(ConfigureLayerLiveTest, StageVariablesMergeByNameAndTheLaterNodeWins)
{
    NodePtr ball = sphere();
    NodePtr first = configure(ball, "preceding");
    NodePtr second = configure(first, "preceding");
    ASSERT_TRUE(ball && first && second);
    setStageVariables(first, { { "LOOK", "String", "red" }, { "TAKE", "Integer", "3" } });
    setStageVariables(second, { { "LOOK", "String", "blue" }, { "SHOT", "String", "a10" } });

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(second));
    ASSERT_TRUE(static_cast<bool>(stage));
    PXR_NS::VtDictionary expected;
    expected["LOOK"] = PXR_NS::VtValue(std::string("blue"));
    expected["TAKE"] = PXR_NS::VtValue((std::int64_t)3);
    expected["SHOT"] = PXR_NS::VtValue(std::string("a10"));
    EXPECT_TRUE(expected == stage->GetRootLayer()->GetExpressionVariables());
}

TEST_F(ConfigureLayerLiveTest, ALiveStageFollowsTheStageVariables)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = tmp.path().toStdString() + "/asset.usda";
    {
        std::ofstream file(path);
        file << "#usda 1.0\n"
                "def Xform \"Asset\" (\n"
                "    variants = {\n"
                "        string look = \"`${LOOK}`\"\n"
                "    }\n"
                "    prepend variantSets = \"look\"\n"
                ")\n"
                "{\n"
                "    variantSet \"look\" = {\n"
                "        \"blue\" {\n"
                "            def Scope \"Blue\"\n"
                "            {\n"
                "            }\n"
                "        }\n"
                "        \"red\" {\n"
                "            def Scope \"Red\"\n"
                "            {\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "}\n";
        ASSERT_TRUE(file.good());
    }
    NodePtr reader = read();
    NodePtr node = configure(reader, "preceding");
    ASSERT_TRUE(reader && node);
    dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get())->setValue(path);
    const PXR_NS::SdfPath red("/Asset/Red");
    const PXR_NS::SdfPath blue("/Asset/Blue");

    SceneStage stage;
    setStageVariables(node, { { "LOOK", "String", "red" } });
    ASSERT_TRUE(stage.sync(evaluate(node)));
    EXPECT_TRUE(static_cast<bool>(stage.getStage()->GetPrimAtPath(red)));
    EXPECT_FALSE(static_cast<bool>(stage.getStage()->GetPrimAtPath(blue)));

    setStageVariables(node, { { "LOOK", "String", "blue" } });
    const ScenePayload changed = evaluate(node);
    EXPECT_FALSE(stage.isSyncedTo(changed));
    ASSERT_TRUE(stage.sync(changed));
    EXPECT_TRUE(stage.isSyncedTo(changed));
    EXPECT_FALSE(static_cast<bool>(stage.getStage()->GetPrimAtPath(red)));
    EXPECT_TRUE(static_cast<bool>(stage.getStage()->GetPrimAtPath(blue)));

    setStageVariables(node, {});
    ASSERT_TRUE(stage.sync(evaluate(node)));
    EXPECT_FALSE(stage.getStage()->GetRootLayer()->HasExpressionVariables());
    EXPECT_FALSE(static_cast<bool>(stage.getStage()->GetPrimAtPath(blue)));
}

TEST_F(ConfigureLayerLiveTest, AStageVariableRowThatCannotBeWrittenFailsNamingIt)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    const std::vector<std::string> good = { "LOOK", "String", "red" };
    const std::vector<std::vector<std::string>> bad = {
        { "LOOK", "String", "blue" },
        { "", "String", "blue" },
        { "TAKE", "Integer", "three" },
        { "SCALE", "Float", "0.5" },
        { "MY-LOOK", "String", "blue" },
        { "MY LOOK", "String", "blue" },
        { "2ND", "String", "blue" },
        { "ns:LOOK", "String", "blue" },
        { "L\xc3\xb6\xc3\xb6K", "String", "blue" },
    };

    for (const std::vector<std::string>& row : bad) {
        SCOPED_TRACE(row[0] + " " + row[1]);
        setStageVariables(node, { good, row });
        ScenePayload output;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluateOn(node, SceneEvaluationContext(), &output, &error));
        int type = -1;
        const QString message = messageOf(node, &type);
        EXPECT_TRUE(message.startsWith(QString::fromUtf8("Stage Variables row 2: "))) << message.toStdString();
        EXPECT_EQ((int)eMessageTypeError, type);
    }

    setStageVariables(node, { good });
    EXPECT_EQ((std::size_t)2, evaluate(node).getNumLayers());
    EXPECT_TRUE(messageOf(node).isEmpty()) << messageOf(node).toStdString();

    setStageVariables(node, { good, { "_look_2", "String", "blue" } });
    EXPECT_EQ((std::size_t)2, evaluate(node).getNumLayers());
    EXPECT_TRUE(messageOf(node).isEmpty()) << messageOf(node).toStdString();
}

TEST_F(ConfigureLayerLiveTest, CustomDataTakesNamesAStageVariableCannotHave)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    KnobLayerCustomData* customData = dynamic_cast<KnobLayerCustomData*>(node->getKnobByName(kUSDConfigureLayerParamCustomData).get());
    ASSERT_TRUE(customData != NULL);
    customData->setTable({ { "L\xc3\xb6\xc3\xb6k", "String", "a" }, { "ns:key", "String", "b" } });

    const ScenePayload output = evaluate(node);
    EXPECT_TRUE(messageOf(node).isEmpty()) << messageOf(node).toStdString();
    ASSERT_EQ((std::size_t)2, output.getNumLayers());
    const PXR_NS::VtDictionary written = layersOf(output)[1]->GetCustomLayerData();
    EXPECT_EQ((std::size_t)1, written.count("L\xc3\xb6\xc3\xb6k"));
    EXPECT_EQ((std::size_t)1, written.count("ns:key"));
    ASSERT_TRUE(PXR_NS::VtDictionaryIsHolding<std::string>(written, "ns:key"));
    EXPECT_EQ(std::string("b"), PXR_NS::VtDictionaryGet<std::string>(written, "ns:key"));
    EXPECT_EQ((std::size_t)0, written.count("ns"));
}

TEST_F(ConfigureLayerLiveTest, EveryControlInScopeHasItsKnobAndNoOther)
{
    enum ExpectedEnum {
        // A knob with a companion toggle.
        eExpectedToggled,
        // A knob with none: an empty Save Path or table sets nothing, and Applies To always applies.
        eExpectedPlain,
        // Left out on purpose: the node has no such control.
        eExpectedAbsent
    };
    struct Control {
        const char* label;
        const char* name;
        ExpectedEnum expected;
    };
    const Control controls[] = {
        { "Applies To", "appliesTo", eExpectedPlain },
        { "Save Path", "savePath", eExpectedPlain },
        { "Default Prim", "defaultPrim", eExpectedToggled },
        { "Comment", "comment", eExpectedToggled },
        { "Start Time", "startTime", eExpectedToggled },
        { "End Time", "endTime", eExpectedToggled },
        { "Time Codes Per Second", "timeCodesPerSecond", eExpectedToggled },
        { "Frames Per Second", "framesPerSecond", eExpectedToggled },
        { "Up Axis", "upAxis", eExpectedToggled },
        { "Meters Per Unit", "metersPerUnit", eExpectedToggled },
        { "Color Configuration", "colorConfiguration", eExpectedToggled },
        { "Color Management System", "colorManagementSystem", eExpectedToggled },
        { "Render Settings Prim Path", "renderSettingsPrimPath", eExpectedToggled },
        { "Custom Data", "customData", eExpectedPlain },
        { "Stage Variables", "stageVariables", eExpectedPlain },
        { "Flatten Input", "flattenInput", eExpectedAbsent },
        { "Start New Layer", "startNewLayer", eExpectedAbsent },
        { "Set Input Active Layer to Explicit", "setInputActiveLayerToExplicit", eExpectedAbsent },
        { "Also Set Metadata on Stage Root Layer", "alsoSetMetadataOnStageRootLayer", eExpectedAbsent },
    };
    NodePtr node = configure(NodePtr(), "preceding");
    ASSERT_TRUE(static_cast<bool>(node));

    std::set<std::string> toggles;
    for (const Control& control : controls) {
        SCOPED_TRACE(control.label);
        const std::string name(control.name);
        const KnobIPtr knob = node->getKnobByName(name);
        const KnobIPtr toggle = node->getKnobByName(name + "Authored");
        EXPECT_EQ(control.expected != eExpectedAbsent, static_cast<bool>(knob)) << name;
        EXPECT_EQ(control.expected == eExpectedToggled, static_cast<bool>(toggle)) << name << "Authored";
        if (knob) {
            EXPECT_EQ(std::string(control.label), knob->getLabel());
        }
        if (toggle) {
            EXPECT_TRUE(dynamic_cast<KnobBool*>(toggle.get()) != NULL);
            toggles.insert(name + "Authored");
        }
    }

    // A control left out has no fixed script name to look for: match its label too.
    for (const KnobIPtr& knob : node->getKnobs()) {
        for (const Control& control : controls) {
            if (control.expected == eExpectedAbsent) {
                EXPECT_NE(QString::fromUtf8(control.label).toLower(), QString::fromStdString(knob->getLabel()).toLower()) << knob->getName();
            }
        }
        const std::string& name = knob->getName();
        const std::string suffix("Authored");
        if ((name.size() > suffix.size()) && (name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)) {
            EXPECT_EQ((std::size_t)1, toggles.count(name)) << name << " is the toggle of no listed control";
        }
    }
}

TEST_F(ConfigureLayerLiveTest, ChangingAValueChangesTheLayer)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    const ScenePayload before = evaluate(node);
    ASSERT_EQ((std::size_t)2, before.getNumLayers());

    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.25);
    const ScenePayload changed = evaluate(node);
    ASSERT_EQ((std::size_t)2, changed.getNumLayers());
    EXPECT_NE(before.getContentHash(), changed.getContentHash());
    EXPECT_EQ(0.25, metersPerUnitOf(layersOf(changed)[1]));
    // Payloads are immutable: the earlier one still holds its own layer.
    EXPECT_EQ(0.5, metersPerUnitOf(layersOf(before)[1]));

    setAuthored(node, kUSDConfigureLayerParamMetersPerUnit, false);
    EXPECT_EQ((std::size_t)1, evaluate(node).getNumLayers());
}

TEST_F(ConfigureLayerLiveTest, PrecedingGathersItsLayerWithTheOnesItConfigures)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    setSavePath(node, "ball.usda");
    authorUpAxis(node, SceneMetadata::eUpAxisZ);

    const ScenePayload output = evaluate(node);
    EXPECT_EQ((std::size_t)0, output.getNumOpenRegions());
    const std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(output);
    ASSERT_EQ((std::size_t)2, regions.size());
    ASSERT_TRUE(regions[0] != nullptr);
    EXPECT_EQ(regions[0], regions[1]);
    EXPECT_EQ(std::string("ball.usda"), regions[0]->settings.savePath);
    EXPECT_TRUE(regions[0]->settings.upAxis.has_value());
}

TEST_F(ConfigureLayerLiveTest, PrecedingRightAfterAReadHoldsOnlyItsLayer)
{
    NodePtr reader = read();
    NodePtr node = configure(reader, "preceding");
    ASSERT_TRUE(reader && node);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);

    const ScenePayload input = evaluate(reader);
    const ScenePayload output = evaluate(node);
    EXPECT_EQ(0.5, output.getMetadata().metersPerUnit);
    EXPECT_EQ(input.getMetadata().upAxis, output.getMetadata().upAxis);
    const std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(output);
    ASSERT_EQ(input.getNumLayers() + 1, regions.size());
    EXPECT_TRUE(regions[regions.size() - 2] == nullptr);
    ASSERT_TRUE(regions.back() != nullptr);
    EXPECT_EQ(node->getFullyQualifiedName(), regions.back()->node);
}

TEST_F(ConfigureLayerLiveTest, FollowingPutsItsLayerInTheRegionItOpens)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "following");
    NodePtr edit = pruneSphere(node, ball);
    ASSERT_TRUE(ball && node && edit);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);

    EXPECT_EQ(SceneMetadata::eUpAxisZ, evaluate(node).getMetadata().upAxis);
    const ScenePayload output = evaluate(edit);
    EXPECT_EQ((std::size_t)1, output.getNumOpenRegions());
    const std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(output);
    ASSERT_EQ((std::size_t)3, regions.size());
    EXPECT_TRUE(regions[0] == nullptr);
    ASSERT_TRUE(regions[1] != nullptr);
    EXPECT_EQ(node->getFullyQualifiedName(), regions[1]->node);
    EXPECT_EQ(regions[1], regions[2]);
}

TEST_F(ConfigureLayerLiveTest, ABareRegionIsConfiguredInEitherMode)
{
    NodePtr ball = sphere();
    NodePtr begin = after(PLUGINID_NATRON_USDLAYERBEGIN, ball);
    ASSERT_TRUE(ball && begin);
    for (const char* mode : { "preceding", "following" }) {
        SCOPED_TRACE(mode);
        NodePtr node = configure(begin, mode);
        ASSERT_TRUE(bool(node));
        setSavePath(node, "shot.usda");
        authorUpAxis(node, SceneMetadata::eUpAxisZ);

        const ScenePayload output = evaluate(node);
        EXPECT_EQ((std::size_t)1, output.getNumOpenRegions());
        const std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(output);
        ASSERT_EQ((std::size_t)2, regions.size());
        EXPECT_TRUE(regions[0] == nullptr);
        ASSERT_TRUE(regions[1] != nullptr);
        EXPECT_EQ(begin->getFullyQualifiedName(), regions[1]->node);
        EXPECT_EQ(std::string("shot.usda"), regions[1]->settings.savePath);
        EXPECT_TRUE(regions[1]->parent == nullptr);
        EXPECT_EQ(regions[1], SceneOps::getInnermostOpenRegion(output));
    }
}

TEST_F(ConfigureLayerLiveTest, ABareRegionWithLayersIsConfiguredByPrecedingAndNestedIntoByFollowing)
{
    NodePtr ball = sphere();
    NodePtr begin = after(PLUGINID_NATRON_USDLAYERBEGIN, ball);
    ASSERT_TRUE(ball && begin);
    NodePtr edit = pruneSphere(begin, ball);
    NodePtr preceding = configure(edit, "preceding");
    NodePtr following = configure(edit, "following");
    ASSERT_TRUE(edit && preceding && following);
    authorUpAxis(preceding, SceneMetadata::eUpAxisZ);
    authorUpAxis(following, SceneMetadata::eUpAxisZ);

    const ScenePayload configured = evaluate(preceding);
    EXPECT_EQ((std::size_t)1, configured.getNumOpenRegions());
    std::vector<SceneLayerRegionPtr> regions = SceneOps::regionsOf(configured);
    ASSERT_EQ((std::size_t)3, regions.size());
    ASSERT_TRUE(regions[1] != nullptr);
    EXPECT_EQ(regions[1], regions[2]);
    EXPECT_EQ(begin->getFullyQualifiedName(), regions[1]->node);
    EXPECT_EQ(preceding->getFullyQualifiedName(), regions[1]->settings.node);

    const ScenePayload nested = evaluate(following);
    EXPECT_EQ((std::size_t)2, nested.getNumOpenRegions());
    regions = SceneOps::regionsOf(nested);
    ASSERT_EQ((std::size_t)3, regions.size());
    ASSERT_TRUE(regions[1] != nullptr);
    ASSERT_TRUE(regions[2] != nullptr);
    EXPECT_EQ(begin->getFullyQualifiedName(), regions[1]->node);
    EXPECT_EQ(following->getFullyQualifiedName(), regions[2]->node);
    EXPECT_EQ(regions[1], regions[2]->parent);
}

TEST_F(ConfigureLayerLiveTest, ExplicitValuesSurviveTheNodesDownstream)
{
    ASSERT_FALSE(getApp()->getProject()->isProjectUpAxisZ());
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(node, kUSDConfigureLayerParamTimeCodesPerSecond, 48.);
    author(node, kUSDConfigureLayerParamStartTime, 5.);
    author(node, kUSDConfigureLayerParamDefaultPrim, ball->getScriptName());
    author(node, kUSDConfigureLayerParamRenderSettingsPrimPath, std::string("/Render/Settings"));

    NodePtr prune = pruneSphere(node, ball);
    NodePtr attribute = after(PLUGINID_NATRON_USDSETATTRIBUTE, node);
    ASSERT_TRUE(prune && attribute);
    setString(attribute, kUSDSetAttributeParamPrimPattern, "/" + ball->getScriptName());
    setString(attribute, kUSDSetAttributeParamAttributeName, "tint");
    setChoice(attribute, kUSDSetAttributeParamValueType, "float");
    for (const NodePtr& edit : { prune, attribute }) {
        SCOPED_TRACE(edit->getScriptName());
        const ScenePayload output = evaluate(edit);
        const std::vector<PXR_NS::SdfLayerRefPtr> layers = layersOf(output);
        ASSERT_EQ((std::size_t)3, layers.size());
        // The node's own layer still carries the project's axis.
        EXPECT_EQ(std::string("Y"), upAxisOf(layers.back()));
        expectMetadata(output, SceneMetadata::eUpAxisZ, 0.5, 48.);
        EXPECT_EQ(ball->getScriptName(), output.getMetadata().defaultPrim);
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(PXR_NS::UsdGeomTokens->z, PXR_NS::UsdGeomGetStageUpAxis(stage));
        EXPECT_EQ(48., stage->GetTimeCodesPerSecond());
    }

    NodePtr breaker = after(PLUGINID_NATRON_USDLAYERBREAK, node);
    NodePtr afterBreak = pruneSphere(breaker, ball);
    ASSERT_TRUE(breaker && afterBreak);
    expectMetadata(evaluate(breaker), SceneMetadata::eUpAxisZ, 0.5, 48.);
    const ScenePayload broken = evaluate(afterBreak);
    expectMetadata(broken, SceneMetadata::eUpAxisZ, 0.5, 48.);
    const ScenePayload stripped = SceneOps::stripContext(broken);
    EXPECT_EQ((std::size_t)1, stripped.getNumLayers());
    expectMetadata(stripped, SceneMetadata::eUpAxisZ, 0.5, 48.);
    ASSERT_TRUE(SceneOps::getExplicitMetadata(stripped).startTime.has_value());
    EXPECT_EQ(5., *SceneOps::getExplicitMetadata(stripped).startTime);

    NodePtr xform = after(PLUGINID_NATRON_USDXFORMPRIM, node);
    NodePtr afterXform = after(PLUGINID_NATRON_USDPRUNE, xform);
    ASSERT_TRUE(xform && afterXform);
    setString(xform, kSceneParamPrimPath, "/Set");
    setString(afterXform, kUSDPruneParamPrimPattern, "/Set/" + ball->getScriptName());
    for (const NodePtr& edit : { xform, afterXform }) {
        SCOPED_TRACE(edit->getScriptName());
        const ScenePayload output = evaluate(edit);
        expectMetadata(output, SceneMetadata::eUpAxisZ, 0.5, 48.);
        const SceneLayerRegionSettings& settings = SceneOps::getExplicitMetadata(output);
        EXPECT_TRUE(settings.startTime.has_value());
        // Their prims moved under the Xform.
        EXPECT_FALSE(settings.defaultPrim.has_value());
        EXPECT_FALSE(settings.renderSettingsPrimPath.has_value());
        EXPECT_EQ(std::string(), output.getMetadata().defaultPrim);
    }
}

TEST_F(ConfigureLayerLiveTest, AnExplicitValueEqualToTheProjectsHoldsWhenTheProjectChanges)
{
    ASSERT_FALSE(getApp()->getProject()->isProjectUpAxisZ());
    const double projectMetersPerUnit = getApp()->getProject()->getProjectMetersPerUnit();
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    NodePtr edit = pruneSphere(node, ball);
    ASSERT_TRUE(ball && node && edit);
    author(node, kUSDConfigureLayerParamComment, std::string("kept"));

    const ScenePayload implicit = evaluate(node);
    EXPECT_FALSE(SceneOps::getExplicitMetadata(implicit).upAxis.has_value());
    EXPECT_TRUE(SceneOps::getExplicitMetadata(implicit).comment.has_value());

    // The layer's content is what it was: only what is explicit changes.
    authorUpAxis(node, SceneMetadata::eUpAxisY);
    author(node, kUSDConfigureLayerParamMetersPerUnit, projectMetersPerUnit);
    const ScenePayload toggled = evaluate(node);
    EXPECT_TRUE(SceneOps::sameLayerContent(layersOf(implicit).back(), layersOf(toggled).back()));
    EXPECT_FALSE(toggled.isSameStack(implicit));
    EXPECT_TRUE(SceneOps::getExplicitMetadata(toggled).upAxis.has_value());
    EXPECT_TRUE(SceneOps::getExplicitMetadata(toggled).metersPerUnit.has_value());

    setProjectUpAxisZ(true);
    setProjectMetersPerUnit(projectMetersPerUnit * 0.5);
    EXPECT_EQ(SceneMetadata::eUpAxisZ, evaluate(ball).getMetadata().upAxis);
    const ScenePayload output = evaluate(edit);
    EXPECT_EQ(SceneMetadata::eUpAxisY, output.getMetadata().upAxis);
    EXPECT_EQ(projectMetersPerUnit, output.getMetadata().metersPerUnit);

    setAuthored(node, kUSDConfigureLayerParamUpAxis, false);
    setAuthored(node, kUSDConfigureLayerParamMetersPerUnit, false);
    const ScenePayload released = evaluate(edit);
    EXPECT_EQ(SceneMetadata::eUpAxisZ, released.getMetadata().upAxis);
    EXPECT_EQ(projectMetersPerUnit * 0.5, released.getMetadata().metersPerUnit);
}

TEST_F(ConfigureLayerLiveTest, AConfiguredMaterialInputDoesNotConfigureTheMainScene)
{
    const double projectMetersPerUnit = getApp()->getProject()->getProjectMetersPerUnit();
    NodePtr ball = sphere();
    NodePtr surface = after(PLUGINID_NATRON_USDPREVIEWSURFACE, NodePtr());
    NodePtr material = configure(surface, "preceding");
    ASSERT_TRUE(ball && surface && material);
    authorUpAxis(material, SceneMetadata::eUpAxisZ);
    author(material, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(material, kUSDConfigureLayerParamComment, std::string("material"));
    NodePtr assign = after(PLUGINID_NATRON_USDASSIGNMATERIAL, ball);
    ASSERT_TRUE(bool(assign));
    setString(assign, kUSDAssignMaterialParamPrimPattern, "/" + ball->getScriptName());
    ASSERT_TRUE(assign->connectInput(material, kUSDAssignMaterialInputMaterial));

    const ScenePayload output = evaluate(assign);
    EXPECT_TRUE(SceneOps::getExplicitMetadata(output).isEmpty());
    EXPECT_EQ(SceneMetadata::eUpAxisY, output.getMetadata().upAxis);
    EXPECT_EQ(projectMetersPerUnit, output.getMetadata().metersPerUnit);

    // Nor does it override what the main scene sets, though its layers sit above.
    NodePtr mainScene = configure(ball, "preceding");
    ASSERT_TRUE(bool(mainScene));
    author(mainScene, kUSDConfigureLayerParamMetersPerUnit, 0.25);
    author(mainScene, kUSDConfigureLayerParamTimeCodesPerSecond, 48.);
    author(material, kUSDConfigureLayerParamTimeCodesPerSecond, 96.);
    NodePtr assignConfigured = after(PLUGINID_NATRON_USDASSIGNMATERIAL, mainScene);
    ASSERT_TRUE(bool(assignConfigured));
    setString(assignConfigured, kUSDAssignMaterialParamPrimPattern, "/" + ball->getScriptName());
    ASSERT_TRUE(assignConfigured->connectInput(material, kUSDAssignMaterialInputMaterial));
    const ScenePayload configured = evaluate(assignConfigured);
    expectMetadata(configured, SceneMetadata::eUpAxisY, 0.25, 48.);
    EXPECT_FALSE(SceneOps::getExplicitMetadata(configured).comment.has_value());
}

TEST_F(ConfigureLayerLiveTest, AMergeKeepsAnExplicitValueOverAStrongerPlainBranch)
{
    NodePtr ball = sphere();
    NodePtr other = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && other && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(node, kUSDConfigureLayerParamTimeCodesPerSecond, 48.);
    NodePtr merged = merge(node, other);
    ASSERT_TRUE(bool(merged));

    const ScenePayload output = evaluate(merged);
    ASSERT_EQ((std::size_t)3, output.getNumLayers());
    EXPECT_EQ(std::string("Y"), upAxisOf(layersOf(output).back()));
    expectMetadata(output, SceneMetadata::eUpAxisZ, 0.5, 48.);
}

TEST_F(ConfigureLayerLiveTest, AMergeKeepsExplicitPrimPathsOverAStrongerPlainBranch)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    NodePtr plain = after(PLUGINID_NATRON_USDRENDERSETTINGS, read());
    ASSERT_TRUE(ball && node && plain);
    const std::string name = ball->getScriptName();
    const SceneMetadata plainMetadata = evaluate(plain).getMetadata();
    ASSERT_EQ(std::string("World"), plainMetadata.defaultPrim);
    ASSERT_EQ(std::string(kUSDRenderSettingsDefaultPrimPath), plainMetadata.renderSettingsPrimPath);

    NodePtr merged = merge(node, plain);
    ASSERT_TRUE(bool(merged));
    const ScenePayload unset = evaluate(merged);
    EXPECT_EQ(plainMetadata.defaultPrim, unset.getMetadata().defaultPrim);
    EXPECT_EQ(plainMetadata.renderSettingsPrimPath, unset.getMetadata().renderSettingsPrimPath);

    author(node, kUSDConfigureLayerParamDefaultPrim, "/" + name);
    author(node, kUSDConfigureLayerParamRenderSettingsPrimPath, std::string("/Render/Explicit"));
    NodePtr pruned = pruneSphere(merged, ball);
    ASSERT_TRUE(bool(pruned));
    for (const NodePtr& output : { merged, pruned }) {
        const ScenePayload payload = evaluate(output);
        EXPECT_EQ(name, payload.getMetadata().defaultPrim);
        EXPECT_EQ(std::string("/Render/Explicit"), payload.getMetadata().renderSettingsPrimPath);
    }
}

TEST_F(ConfigureLayerLiveTest, RenderSettingsMadeActiveDownstreamReplaceTheExplicitOnes)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    NodePtr active = after(PLUGINID_NATRON_USDRENDERSETTINGS, node);
    NodePtr merged = merge(active, sphere());
    ASSERT_TRUE(ball && node && active && merged);

    // Evaluated without the explicit value first, so that the settings layer is reused over it.
    EXPECT_EQ(std::string(kUSDRenderSettingsDefaultPrimPath), evaluate(merged).getMetadata().renderSettingsPrimPath);
    author(node, kUSDConfigureLayerParamRenderSettingsPrimPath, std::string("/Render/Explicit"));
    author(node, kUSDConfigureLayerParamDefaultPrim, ball->getScriptName());
    EXPECT_EQ(std::string("/Render/Explicit"), evaluate(node).getMetadata().renderSettingsPrimPath);
    for (const NodePtr& output : { active, merged }) {
        const ScenePayload payload = evaluate(output);
        EXPECT_EQ(std::string(kUSDRenderSettingsDefaultPrimPath), payload.getMetadata().renderSettingsPrimPath);
        EXPECT_EQ(ball->getScriptName(), payload.getMetadata().defaultPrim);
    }
}

TEST_F(ConfigureLayerLiveTest, AMergeOfTwoConfiguredBranchesTakesTheStrongerFieldByField)
{
    NodePtr ball = sphere();
    NodePtr other = sphere();
    NodePtr weaker = configure(ball, "preceding");
    NodePtr stronger = configure(other, "preceding");
    ASSERT_TRUE(ball && other && weaker && stronger);
    authorUpAxis(weaker, SceneMetadata::eUpAxisZ);
    author(weaker, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    author(stronger, kUSDConfigureLayerParamMetersPerUnit, 0.25);
    author(stronger, kUSDConfigureLayerParamTimeCodesPerSecond, 48.);
    NodePtr merged = merge(weaker, stronger);
    ASSERT_TRUE(bool(merged));
    expectMetadata(evaluate(merged), SceneMetadata::eUpAxisZ, 0.25, 48.);

    setChoice(merged, kUSDMergeParamOpinionOrder, "lower");
    expectMetadata(evaluate(merged), SceneMetadata::eUpAxisZ, 0.5, 48.);
}

TEST_F(ConfigureLayerLiveTest, AnAxisDifferingFromTheProjectsWarns)
{
    ASSERT_FALSE(getApp()->getProject()->isProjectUpAxisZ());
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);

    evaluate(node);
    int type = -1;
    EXPECT_EQ(QString::fromUtf8("Layer says Z-up; the project is Y-up; nothing is converted."), messageOf(node, &type));
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(ConfigureLayerLiveTest, UnitsDifferingFromTheProjectsWarn)
{
    ASSERT_EQ(1., getApp()->getProject()->getProjectMetersPerUnit());
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.5);

    evaluate(node);
    int type = -1;
    EXPECT_EQ(QString::fromUtf8("Layer says 0.5 meters per unit; the project is 1; nothing is converted."), messageOf(node, &type));
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(ConfigureLayerLiveTest, ATimeRangeRunningBackwardsWarnsAndIsAuthoredAsGiven)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamStartTime, 10.);
    author(node, kUSDConfigureLayerParamEndTime, 5.);

    const ScenePayload output = evaluate(node);
    EXPECT_EQ(QString::fromUtf8("Start Time 10 is after End Time 5; both are authored as given."), messageOf(node));
    ASSERT_TRUE(SceneOps::getExplicitMetadata(output).startTime.has_value());
    ASSERT_TRUE(SceneOps::getExplicitMetadata(output).endTime.has_value());
    EXPECT_EQ(10., *SceneOps::getExplicitMetadata(output).startTime);
    EXPECT_EQ(5., *SceneOps::getExplicitMetadata(output).endTime);
}

TEST_F(ConfigureLayerLiveTest, ADefaultPrimMissingFromTheSceneWarnsAndIsAuthoredAnyway)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamDefaultPrim, std::string("Missing"));

    const ScenePayload output = evaluate(node);
    EXPECT_EQ(QString::fromUtf8("Default Prim Missing is not found in the loaded scene; it is authored anyway."), messageOf(node));
    EXPECT_EQ(std::string("Missing"), output.getMetadata().defaultPrim);
}

TEST_F(ConfigureLayerLiveTest, CasesThatApplyShareOneMessageOnePerLine)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    author(node, kUSDConfigureLayerParamStartTime, 10.);
    author(node, kUSDConfigureLayerParamEndTime, 5.);

    evaluate(node);
    int type = -1;
    EXPECT_EQ(QString::fromUtf8("Layer says Z-up; the project is Y-up; nothing is converted.\n"
                                "Start Time 10 is after End Time 5; both are authored as given."),
              messageOf(node, &type));
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(ConfigureLayerLiveTest, TheMessageClearsOnceTheConfigurationIsClean)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    author(node, kUSDConfigureLayerParamDefaultPrim, std::string("Missing"));
    evaluate(node);
    EXPECT_FALSE(messageOf(node).isEmpty());

    setAuthored(node, kUSDConfigureLayerParamUpAxis, false);
    evaluate(node);
    EXPECT_EQ(QString::fromUtf8("Default Prim Missing is not found in the loaded scene; it is authored anyway."), messageOf(node));

    // An empty Default Prim names nothing to find.
    author(node, kUSDConfigureLayerParamDefaultPrim, std::string());
    evaluate(node);
    EXPECT_TRUE(messageOf(node).isEmpty()) << messageOf(node).toStdString();
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(ConfigureLayerLiveTest, ChangingTheProjectReEvaluatesTheWarning)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    setProjectUpAxisZ(true);
    authorUpAxis(node, SceneMetadata::eUpAxisZ);
    evaluate(node);
    EXPECT_TRUE(messageOf(node).isEmpty()) << messageOf(node).toStdString();

    setProjectUpAxisZ(false);
    evaluate(node);
    EXPECT_EQ(QString::fromUtf8("Layer says Z-up; the project is Y-up; nothing is converted."), messageOf(node));
}

TEST_F(ConfigureLayerLiveTest, MetersPerUnitOfZeroFails)
{
    NodePtr ball = sphere();
    NodePtr node = configure(ball, "preceding");
    ASSERT_TRUE(ball && node);
    author(node, kUSDConfigureLayerParamMetersPerUnit, 0.);

    ScenePayload output;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluateOn(node, SceneEvaluationContext(), &output, &error));
    int type = -1;
    EXPECT_EQ(QString::fromUtf8("Meters Per Unit must be greater than zero."), messageOf(node, &type));
    EXPECT_EQ((int)eMessageTypeError, type);

    author(node, kUSDConfigureLayerParamMetersPerUnit, -1.);
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluateOn(node, SceneEvaluationContext(), &output, &error));
}

TEST_F(ConfigureLayerLiveTest, ADefaultPrimInAnUnloadedPayloadWarnsWithoutLoadingIt)
{
    NodePtr world = readPayloadScene();
    NodePtr node = configure(world, "preceding");
    ASSERT_TRUE(world && node);
    author(node, kUSDConfigureLayerParamDefaultPrim, std::string("World/Island/Grove"));

    const SceneEvaluationContext viewer(SceneEvaluationContext::makeId(), std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    ScenePayload output;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluateOn(node, viewer, &output, &error)) << error;
    EXPECT_EQ(QString::fromUtf8("Default Prim World/Island/Grove is not found in the loaded scene; it is authored anyway."), messageOf(node));
    EXPECT_EQ(std::string("World/Island/Grove"), output.getMetadata().defaultPrim);

    // The same prim is found once the payload is loaded.
    NodePtr loadedWorld = readPayloadScene();
    NodePtr loadedNode = configure(loadedWorld, "preceding");
    ASSERT_TRUE(loadedWorld && loadedNode);
    author(loadedNode, kUSDConfigureLayerParamDefaultPrim, std::string("World/Island/Grove"));
    const SceneEvaluationContext everything(SceneEvaluationContext::makeId(), SceneLoadSet::everything());
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluateOn(loadedNode, everything, &output, &error)) << error;
    EXPECT_TRUE(messageOf(loadedNode).isEmpty()) << messageOf(loadedNode).toStdString();
}
