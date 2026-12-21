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
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDConfigureLayer.h"
#include "Engine/Nodes/Scene/USDLayerBegin.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Project.h"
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
