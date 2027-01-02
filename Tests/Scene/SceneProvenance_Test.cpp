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
#include <atomic>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

using SceneOps::SceneOpinion;
using SceneOps::ScenePrimArc;
using SceneOps::ScenePrimComposition;

namespace {
void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
getString(const NodePtr& node,
          const char* name)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    EXPECT_TRUE(knob != NULL) << name;

    return knob ? knob->getValue() : std::string();
}

PXR_NS::UsdAttribute
attributeAt(const PXR_NS::UsdStageRefPtr& stage,
            const std::string& primPath,
            const std::string& name)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(primPath));

    EXPECT_TRUE(bool(prim)) << primPath;

    return prim ? prim.GetAttribute(PXR_NS::TfToken(name)) : PXR_NS::UsdAttribute();
}
} // anonymous namespace

class SceneProvenanceTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }
};

TEST_F(SceneProvenanceTest, EachOpinionResolvesToTheNodeThatAuthoredIt)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(camera && transform);
    const std::string cameraPath = getString(camera, kSceneParamPrimPath);
    ASSERT_FALSE(cameraPath.empty());
    setString(transform, kUSDEditTransformParamPrimPattern, cameraPath);
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    translate->setValue(5., ViewSpec::all(), 1);
    ASSERT_TRUE(transform->connectInput(camera, 0));

    PXR_NS::UsdStageRefPtr stage = compose(transform);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdTimeCode time(1.);

    std::string identifier;
    const PXR_NS::UsdAttribute focalLength = attributeAt(stage, cameraPath, "focalLength");
    ASSERT_TRUE(bool(focalLength));
    EXPECT_EQ(camera, SceneOps::authoringNodeOf(focalLength, time, &identifier));
    EXPECT_FALSE(identifier.empty());

    const std::string opName = "xformOp:transform:" + transform->getScriptName_mt_safe();
    const PXR_NS::UsdAttribute op = attributeAt(stage, cameraPath, opName);
    ASSERT_TRUE(bool(op)) << opName;
    EXPECT_EQ(transform, SceneOps::authoringNodeOf(op, time, &identifier));

    // The edit's xformOpOrder is stronger than the camera's.
    const PXR_NS::UsdAttribute order = attributeAt(stage, cameraPath, "xformOpOrder");
    ASSERT_TRUE(bool(order));
    EXPECT_EQ(transform, SceneOps::authoringNodeOf(order, time, &identifier));

    // An attribute nobody authored falls back to its schema: no node, no layer.
    const PXR_NS::UsdAttribute exposure = attributeAt(stage, cameraPath, "exposure");
    if (exposure && !exposure.HasAuthoredValue()) {
        EXPECT_FALSE(bool(SceneOps::authoringNodeOf(exposure, time, &identifier)));
        EXPECT_TRUE(identifier.empty());
    }
}

TEST_F(SceneProvenanceTest, AReauthoredLayerResolvesToTheSameNode)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    const std::string cameraPath = getString(camera, kSceneParamPrimPath);
    KnobDouble* focal = dynamic_cast<KnobDouble*>(camera->getKnobByName(kUSDCameraParamFocalLength).get());
    ASSERT_TRUE(focal != NULL);

    ASSERT_TRUE(bool(compose(camera)));
    focal->setValue(focal->getValue() + 10.);
    PXR_NS::UsdStageRefPtr stage = compose(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(camera, SceneOps::authoringNodeOf(attributeAt(stage, cameraPath, "focalLength"), PXR_NS::UsdTimeCode(1.), NULL));
}

TEST_F(SceneProvenanceTest, GraftedOpinionsKeepTheirAuthors)
{
    NodePtr world = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    NodePtr a = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(world && a);
    setString(world, kSceneParamPrimPath, "/World");
    setString(a, kSceneParamPrimPath, "/A");
    dynamic_cast<KnobDouble*>(world->getKnobByName(kSceneParamTranslate).get())->setValue(100., ViewSpec::all(), 0);
    dynamic_cast<KnobDouble*>(a->getKnobByName(kSceneParamTranslate).get())->setValue(3., ViewSpec::all(), 1);
    ASSERT_TRUE(world->connectInput(a, 0));

    PXR_NS::UsdStageRefPtr stage = compose(world);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdTimeCode time(1.);

    // A's opinion reaches /World/A through the graft's reference, from A's own layer.
    const PXR_NS::UsdAttribute aOp = attributeAt(stage, "/World/A", "xformOp:transform");
    ASSERT_TRUE(bool(aOp));
    EXPECT_EQ(a, SceneOps::authoringNodeOf(aOp, time, NULL));

    // /World's own transform is in the re-parenting node's layers.
    const PXR_NS::UsdAttribute worldOp = attributeAt(stage, "/World", "xformOp:transform");
    ASSERT_TRUE(bool(worldOp));
    EXPECT_EQ(world, SceneOps::authoringNodeOf(worldOp, time, NULL));
}

TEST_F(SceneProvenanceTest, AFileReadInReportsItsPath)
{
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file != NULL);
    file->setValue(NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda");

    PXR_NS::UsdStageRefPtr stage = compose(reader);
    ASSERT_TRUE(bool(stage));
    std::string identifier;
    const PXR_NS::UsdAttribute size = attributeAt(stage, "/World/Box", "size");
    ASSERT_TRUE(bool(size));
    EXPECT_FALSE(bool(SceneOps::authoringNodeOf(size, PXR_NS::UsdTimeCode(1.), &identifier)));
    const std::string suffix = "scene-reference.usda";
    ASSERT_GE(identifier.size(), suffix.size()) << identifier;
    EXPECT_EQ(suffix, identifier.substr(identifier.size() - suffix.size()));
}

namespace {
const ScenePrimArc*
findArc(const ScenePrimComposition& composition,
        ScenePrimArc::Type type)
{
    for (const ScenePrimArc& arc : composition.arcs) {
        if (arc.type == type) {
            return &arc;
        }
    }

    return nullptr;
}
} // anonymous namespace

TEST_F(SceneProvenanceTest, ACompositionReportsEveryArcAndLayer)
{
    const PXR_NS::SdfLayerRefPtr referenced = PXR_NS::SdfLayer::CreateAnonymous("referenced.usda");
    ASSERT_TRUE(referenced->ImportFromString("#usda 1.0\ndef Xform \"Ref\" { }\n"));
    const PXR_NS::SdfLayerRefPtr payloaded = PXR_NS::SdfLayer::CreateAnonymous("payloaded.usda");
    ASSERT_TRUE(payloaded->ImportFromString("#usda 1.0\ndef Xform \"Pay\" { }\n"));
    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("root.usda");
    const std::string text = "#usda 1.0\n"
                             "class Xform \"_cls\" { }\n"
                             "def Xform \"Prim\" (\n"
                             "    inherits = </_cls>\n"
                             "    references = @"
        + referenced->GetIdentifier() + "@</Ref>\n"
                                        "    payload = @"
        + payloaded->GetIdentifier() + "@</Pay>\n"
                                       "    variants = { string look = \"red\" }\n"
                                       "    prepend variantSets = \"look\"\n"
                                       ")\n"
                                       "{\n"
                                       "    variantSet \"look\" = {\n"
                                       "        \"red\" { }\n"
                                       "    }\n"
                                       "}\n";
    ASSERT_TRUE(root->ImportFromString(text));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath primPath("/Prim");

    ScenePrimComposition composition = SceneOps::getPrimComposition(stage->GetPrimAtPath(primPath));
    EXPECT_FALSE(composition.isPrototype);
    ASSERT_TRUE(findArc(composition, ScenePrimArc::eRoot) != nullptr);
    EXPECT_EQ(root->GetIdentifier(), findArc(composition, ScenePrimArc::eRoot)->targetLayer);

    const ScenePrimArc* reference = findArc(composition, ScenePrimArc::eReference);
    ASSERT_TRUE(reference != nullptr);
    EXPECT_EQ("/Ref", reference->targetPath);
    EXPECT_EQ(referenced->GetIdentifier(), reference->targetLayer);
    EXPECT_EQ(root->GetIdentifier(), reference->introducingLayer);
    EXPECT_TRUE(reference->loaded);
    EXPECT_FALSE(reference->ancestral);

    const ScenePrimArc* payload = findArc(composition, ScenePrimArc::ePayload);
    ASSERT_TRUE(payload != nullptr);
    EXPECT_EQ("/Pay", payload->targetPath);
    EXPECT_EQ(payloaded->GetIdentifier(), payload->targetLayer);
    EXPECT_TRUE(payload->loaded);

    const ScenePrimArc* variant = findArc(composition, ScenePrimArc::eVariant);
    ASSERT_TRUE(variant != nullptr);
    EXPECT_EQ("/Prim{look=red}", variant->targetPath);

    const ScenePrimArc* inherit = findArc(composition, ScenePrimArc::eInherit);
    ASSERT_TRUE(inherit != nullptr);
    EXPECT_EQ("/_cls", inherit->targetPath);
    EXPECT_EQ(root->GetIdentifier(), inherit->introducingLayer);

    // An unloaded payload keeps its authored arc, with no target in the prim index.
    stage->Unload(primPath);
    composition = SceneOps::getPrimComposition(stage->GetPrimAtPath(primPath));
    payload = findArc(composition, ScenePrimArc::ePayload);
    ASSERT_TRUE(payload != nullptr);
    EXPECT_FALSE(payload->loaded);
    EXPECT_EQ("/Pay", payload->targetPath);
    EXPECT_EQ(payloaded->GetIdentifier(), payload->targetLayer);
    EXPECT_EQ(root->GetIdentifier(), payload->introducingLayer);
    EXPECT_TRUE(findArc(composition, ScenePrimArc::eReference) != nullptr);
}

TEST_F(SceneProvenanceTest, ACompositionMapsLayersToNodesAndHandlesPrototypes)
{
    NodePtr world = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    NodePtr a = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(world && a);
    setString(world, kSceneParamPrimPath, "/World");
    setString(a, kSceneParamPrimPath, "/A");
    ASSERT_TRUE(world->connectInput(a, 0));

    PXR_NS::UsdStageRefPtr stage = compose(world);
    ASSERT_TRUE(bool(stage));
    const ScenePrimComposition grafted = SceneOps::getPrimComposition(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")));
    bool targetsA = false;
    for (const ScenePrimArc& arc : grafted.arcs) {
        targetsA = targetsA || ((arc.type == ScenePrimArc::eReference) && (arc.targetOwner == a));
    }
    EXPECT_TRUE(targetsA);

    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("instances.usda");
    ASSERT_TRUE(root->ImportFromString("#usda 1.0\n"
                                       "def Xform \"Source\" {\n"
                                       "    def Xform \"Child\" { }\n"
                                       "}\n"
                                       "def Xform \"Instance\" (\n"
                                       "    instanceable = true\n"
                                       "    references = </Source>\n"
                                       ") { }\n"));
    PXR_NS::UsdStageRefPtr instances = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(bool(instances));
    const PXR_NS::UsdPrim instance = instances->GetPrimAtPath(PXR_NS::SdfPath("/Instance"));
    ASSERT_TRUE(instance.IsInstance());

    const ScenePrimComposition own = SceneOps::getPrimComposition(instance);
    EXPECT_TRUE(own.prototypePath.empty());
    EXPECT_FALSE(own.arcs.empty());

    const ScenePrimComposition prototype = SceneOps::getPrimComposition(instance.GetPrototype());
    EXPECT_TRUE(prototype.isPrototype);
    EXPECT_TRUE(prototype.arcs.empty());

    const PXR_NS::UsdPrim proxy = instance.GetChild(PXR_NS::TfToken("Child"));
    ASSERT_TRUE(proxy.IsInstanceProxy());
    const ScenePrimComposition viaProxy = SceneOps::getPrimComposition(proxy);
    EXPECT_TRUE(viaProxy.isInstanceProxy);
    EXPECT_EQ(proxy.GetPrimInPrototype().GetPath().GetString(), viaProxy.prototypePath);
    EXPECT_TRUE(viaProxy.arcs.empty());
}

TEST_F(SceneProvenanceTest, OpinionsListEveryNodeStrongestFirstWithTheirValues)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr setter = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(camera && transform && setter);
    const std::string cameraPath = getString(camera, kSceneParamPrimPath);
    ASSERT_FALSE(cameraPath.empty());
    setString(transform, kUSDEditTransformParamPrimPattern, cameraPath);
    setString(setter, kUSDSetAttributeParamPrimPattern, cameraPath);
    setString(setter, kUSDSetAttributeParamAttributeName, "focalLength");
    KnobDouble* value = dynamic_cast<KnobDouble*>(setter->getKnobByName(kUSDSetAttributeParamValue).get());
    ASSERT_TRUE(value != NULL);
    value->setValue(99.);
    ASSERT_TRUE(transform->connectInput(camera, 0));
    ASSERT_TRUE(setter->connectInput(transform, 0));

    PXR_NS::UsdStageRefPtr stage = compose(setter);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(cameraPath));
    ASSERT_TRUE(bool(prim));

    // The prim is defined by the camera, then overridden by the edit and the setter, which is
    // downstream and so strongest.
    std::vector<NodePtr> primOwners;
    for (const SceneOpinion& opinion : SceneOps::getPrimOpinions(prim)) {
        if (opinion.owner) {
            primOwners.push_back(opinion.owner);
        }
    }
    ASSERT_EQ(3u, primOwners.size());
    EXPECT_EQ(setter, primOwners[0]);
    EXPECT_EQ(transform, primOwners[1]);
    EXPECT_EQ(camera, primOwners[2]);

    std::vector<SceneOpinion> focal;
    for (const SceneOpinion& opinion : SceneOps::getPropertyOpinions(prim, PXR_NS::TfToken("focalLength"), PXR_NS::UsdTimeCode(1.))) {
        if (opinion.owner) {
            focal.push_back(opinion);
        }
    }
    ASSERT_EQ(2u, focal.size());
    EXPECT_EQ(setter, focal[0].owner);
    EXPECT_TRUE(focal[0].value.IsEmpty());
    SceneOps::readOpinionValue(&focal[0]);
    SceneOps::readOpinionValue(&focal[1]);
    ASSERT_TRUE(focal[0].value.IsHolding<float>());
    EXPECT_FLOAT_EQ(99.f, focal[0].value.UncheckedGet<float>());
    EXPECT_EQ(camera, focal[1].owner);
    EXPECT_FALSE(focal[1].value.IsEmpty());
    EXPECT_FALSE(focal[0].layerIdentifier.empty());
    EXPECT_DOUBLE_EQ(1., focal[0].layerScale);

    EXPECT_TRUE(SceneOps::getPropertyOpinions(prim, PXR_NS::TfToken("noSuchProperty"), PXR_NS::UsdTimeCode(1.)).empty());
    EXPECT_TRUE(SceneOps::getPrimOpinions(PXR_NS::UsdPrim()).empty());
}

TEST_F(SceneProvenanceTest, OpinionsCarryLayerOffsetsAndTimeSamples)
{
    const PXR_NS::SdfLayerRefPtr referenced = PXR_NS::SdfLayer::CreateAnonymous("referenced.usda");
    ASSERT_TRUE(referenced->ImportFromString("#usda 1.0\n"
                                             "def Xform \"Ref\" {\n"
                                             "    double animated.timeSamples = { 1: 5, 2: 6 }\n"
                                             "}\n"));
    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("root.usda");
    ASSERT_TRUE(root->ImportFromString("#usda 1.0\n"
                                       "def Xform \"Prim\" (\n"
                                       "    references = @"
                                       + referenced->GetIdentifier() + "@</Ref> (offset = 10; scale = 2)\n"
                                                                       ") { }\n"));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Prim"));
    ASSERT_TRUE(bool(prim));

    const std::vector<SceneOpinion> specs = SceneOps::getPrimOpinions(prim);
    ASSERT_EQ(2u, specs.size());
    EXPECT_EQ("def Xform", specs[0].primDescription);
    EXPECT_DOUBLE_EQ(0., specs[0].layerOffset);
    EXPECT_EQ(referenced->GetIdentifier(), specs[1].layerIdentifier);
    EXPECT_DOUBLE_EQ(10., specs[1].layerOffset);
    EXPECT_DOUBLE_EQ(2., specs[1].layerScale);

    const std::vector<SceneOpinion> animated = SceneOps::getPropertyOpinions(prim, PXR_NS::TfToken("animated"), PXR_NS::UsdTimeCode(12.));
    ASSERT_EQ(1u, animated.size());
    EXPECT_EQ(2u, animated[0].numTimeSamples);
    SceneOpinion read = animated[0];
    SceneOps::readOpinionValue(&read);
    EXPECT_TRUE(read.value.IsEmpty());
}

TEST_F(SceneProvenanceTest, ValueTextStopsAtItsLength)
{
    bool cut = true;

    EXPECT_EQ("1.5", SceneOps::valueText(PXR_NS::VtValue(1.5), 100, nullptr, &cut));
    EXPECT_FALSE(cut);
    EXPECT_EQ("1.5", SceneOps::valueText(PXR_NS::VtValue(1.5), 3, nullptr, &cut));
    EXPECT_FALSE(cut);

    const PXR_NS::VtValue big(PXR_NS::VtFloatArray(1000000, 1.25f));
    const std::string start = SceneOps::valueText(big, 100, nullptr, &cut);
    EXPECT_TRUE(cut);
    EXPECT_LE(start.size(), 100u);
    EXPECT_EQ('[', start[0]);
    EXPECT_GT(SceneOps::valueText(big).size(), 1000000u);

    const std::atomic<bool> cancelled(true);
    EXPECT_LE(SceneOps::valueText(big, std::numeric_limits<std::size_t>::max(), &cancelled).size(), 1u);

    EXPECT_TRUE(SceneOps::valueText(PXR_NS::VtValue()).empty());
}

TEST_F(SceneProvenanceTest, ReadsThePrimRowsByPath)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneProvenanceTest");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Xform \"Prim\" (\n"
                                        "    kind = \"component\"\n"
                                        ") {\n"
                                        "    custom double size = 3\n"
                                        "    custom double animated.timeSamples = { 1: 5, 2: 6 }\n"
                                        "    custom rel links = </Other>\n"
                                        "}\n"
                                        "def Scope \"Other\" { }\n"));
    SceneStage stage;
    stage.sync(SceneOps::appendLayer(ScenePayload(), layer, 0x5ce0b5ULL));

    const std::vector<std::string> attributes = SceneOps::getAttributeNames(stage, "/Prim");
    EXPECT_NE(attributes.end(), std::find(attributes.begin(), attributes.end(), "size"));
    EXPECT_NE(attributes.end(), std::find(attributes.begin(), attributes.end(), "animated"));
    EXPECT_TRUE(SceneOps::getAttributeNames(stage, "/Missing").empty());

    SceneOps::ScenePrimAttribute attribute;
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "size", 1., 24., &attribute));
    EXPECT_EQ("double", attribute.typeName);
    EXPECT_EQ(SceneOps::eSceneValueSourceDefault, attribute.source);
    ASSERT_TRUE(attribute.value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(3., attribute.value.UncheckedGet<double>());
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "animated", 2., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceTimeSamples, attribute.source);
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "visibility", 1., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceFallback, attribute.source);
    EXPECT_TRUE(attribute.author.schemaFallback);
    EXPECT_FALSE(SceneOps::readAttribute(stage, "/Prim", "noSuchAttribute", 1., 24., &attribute));

    const std::vector<std::string> relationships = SceneOps::getRelationshipNames(stage, "/Prim");
    EXPECT_NE(relationships.end(), std::find(relationships.begin(), relationships.end(), "links"));
    SceneOps::ScenePrimRelationship relationship;
    ASSERT_TRUE(SceneOps::readRelationship(stage, "/Prim", "links", &relationship));
    EXPECT_EQ(std::vector<std::string> { "/Other" }, relationship.targets);

    SceneOps::ScenePrimMetadata metadata;
    ASSERT_TRUE(SceneOps::readMetadata(stage, "/Prim", &metadata));
    const auto kind = std::find_if(metadata.fields.begin(), metadata.fields.end(),
                                   [](const SceneOps::ScenePrimMetadata::Field& field) { return field.key == "kind"; });
    ASSERT_NE(metadata.fields.end(), kind);
    EXPECT_EQ(layer->GetIdentifier(), kind->author.layerIdentifier);

    std::vector<std::string> names;
    EXPECT_TRUE(bool(SceneOps::beginPrimDefinition(stage, "/Prim", &names)));
    EXPECT_NE(names.end(), std::find(names.begin(), names.end(), "size"));
    EXPECT_FALSE(bool(SceneOps::beginPrimDefinition(stage, "/Missing", &names)));

    EXPECT_EQ("/some/where/shot.usda", SceneOps::layerFileOf("/some/where/shot.usda"));
    EXPECT_TRUE(SceneOps::layerFileOf(PXR_NS::SdfLayer::CreateAnonymous("x.usda")->GetIdentifier()).empty());
}

namespace {
bool
writeText(const QString& path,
          const char* text)
{
    QFile file(path);

    return file.open(QIODevice::WriteOnly) && (file.write(QByteArray(text)) >= 0);
}

void
expectVec3(const PXR_NS::GfVec3d& expected,
           const PXR_NS::GfVec3d& actual)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-9) << i;
    }
}
} // anonymous namespace

TEST_F(SceneProvenanceTest, ComputedRowsReadTransformsBoundsVisibilityAndMaterials)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneProvenanceTest");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Xform \"Parent\" (\n"
                                        "    prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                        ") {\n"
                                        "    double3 xformOp:translate = (1, 2, 3)\n"
                                        "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                        "    rel material:binding = </Looks/Red>\n"
                                        "    def Sphere \"Ball\" {\n"
                                        "        double radius = 2\n"
                                        "        float3[] extent = [(-2, -2, -2), (2, 2, 2)]\n"
                                        "    }\n"
                                        "}\n"
                                        "def Xform \"Hidden\" {\n"
                                        "    token visibility = \"invisible\"\n"
                                        "    def Xform \"Child\" { }\n"
                                        "}\n"
                                        "def Scope \"Looks\" {\n"
                                        "    def Material \"Red\" { }\n"
                                        "}\n"
                                        "def Xform \"Blocked\" {\n"
                                        "    custom double size = None\n"
                                        "    custom double pulse.timeSamples = { 1: 5, 2: None }\n"
                                        "}\n"
                                        "def Sphere \"Unsized\" {\n"
                                        "    double radius = None\n"
                                        "}\n"
                                        "def Camera \"Shot\" { }\n"
                                        "def Xform \"Turned\" {\n"
                                        "    double3 xformOp:translate = (4, 5, 6)\n"
                                        "    float3 xformOp:rotateXYZ = (10, 20, 30)\n"
                                        "    float3 xformOp:scale = (2, 3, 4)\n"
                                        "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\", \"xformOp:scale\"]\n"
                                        "}\n"
                                        "def Xform \"Flat\" {\n"
                                        "    double3 xformOp:translate = (7, 8, 9)\n"
                                        "    float3 xformOp:scale = (1, 0, 1)\n"
                                        "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
                                        "}\n"));
    SceneStage stage;
    stage.sync(SceneOps::appendLayer(ScenePayload(), layer, 0x5ce0b6ULL));

    SceneOps::ScenePrimAttribute row;
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedWorldTransform, &row));
    EXPECT_EQ(SceneOps::eSceneValueSourceComputed, row.source);
    ASSERT_TRUE(row.value.IsHolding<PXR_NS::GfMatrix4d>());
    expectVec3(PXR_NS::GfVec3d(1., 2., 3.), row.value.UncheckedGet<PXR_NS::GfMatrix4d>().ExtractTranslation());
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedLocalTransform, &row));
    ASSERT_TRUE(row.value.IsHolding<PXR_NS::GfMatrix4d>());
    expectVec3(PXR_NS::GfVec3d(0., 0., 0.), row.value.UncheckedGet<PXR_NS::GfMatrix4d>().ExtractTranslation());

    const std::function<bool()> never = []() { return false; };
    SceneOps::SceneComputedBounds bounds;
    EXPECT_TRUE(SceneOps::mayHaveBounds(stage, "/Parent/Ball"));
    EXPECT_TRUE(SceneOps::mayHaveBounds(stage, "/Parent"));
    ASSERT_TRUE(SceneOps::computeBounds(stage.getStage(), "/Parent/Ball", 1., never, &bounds));
    ASSERT_FALSE(bounds.world.IsEmpty());
    expectVec3(PXR_NS::GfVec3d(-1., 0., 1.), bounds.world.GetMin());
    expectVec3(PXR_NS::GfVec3d(3., 4., 5.), bounds.world.GetMax());
    expectVec3(PXR_NS::GfVec3d(-2., -2., -2.), bounds.local.GetMin());
    EXPECT_FALSE(bounds.loadedPrimsOnly);
    ASSERT_TRUE(SceneOps::computeBounds(stage.getStage(), "/Parent", 1., never, &bounds));
    expectVec3(PXR_NS::GfVec3d(-1., 0., 1.), bounds.world.GetMin());
    expectVec3(PXR_NS::GfVec3d(-2., -2., -2.), bounds.local.GetMin());

    // A prim with no geometry has no bound rather than an empty range to show.
    for (const char* empty : { "/Hidden/Child", "/Shot", "/Looks" }) {
        EXPECT_FALSE(SceneOps::mayHaveBounds(stage, empty)) << empty;
        ASSERT_TRUE(SceneOps::computeBounds(stage.getStage(), empty, 1., never, &bounds)) << empty;
        EXPECT_TRUE(bounds.world.IsEmpty()) << empty;
        EXPECT_TRUE(bounds.local.IsEmpty()) << empty;
    }
    EXPECT_FALSE(SceneOps::computeBounds(stage.getStage(), "/Parent", 1., []() { return true; }, &bounds));

    PXR_NS::VtValue translate, rotate, scale;
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedWorldTransform, &row));
    ASSERT_TRUE(SceneOps::decomposeTransform(row.value, &translate, &rotate, &scale));
    ASSERT_TRUE(translate.IsHolding<PXR_NS::GfVec3d>());
    expectVec3(PXR_NS::GfVec3d(1., 2., 3.), translate.UncheckedGet<PXR_NS::GfVec3d>());
    ASSERT_TRUE(scale.IsHolding<PXR_NS::GfVec3d>());
    expectVec3(PXR_NS::GfVec3d(1., 1., 1.), scale.UncheckedGet<PXR_NS::GfVec3d>());
    EXPECT_FALSE(SceneOps::decomposeTransform(PXR_NS::VtValue(1.), &translate, &rotate, &scale));

    ASSERT_TRUE(SceneOps::readComputed(stage, "/Turned", 1., 24., SceneOps::eSceneComputedLocalTransform, &row));
    ASSERT_TRUE(SceneOps::decomposeTransform(row.value, &translate, &rotate, &scale));
    ASSERT_TRUE(translate.IsHolding<PXR_NS::GfVec3d>() && rotate.IsHolding<PXR_NS::GfVec3d>() && scale.IsHolding<PXR_NS::GfVec3d>());
    const PXR_NS::GfVec3d turnedRotate = rotate.UncheckedGet<PXR_NS::GfVec3d>();
    const PXR_NS::GfVec3d turnedScale = scale.UncheckedGet<PXR_NS::GfVec3d>();
    expectVec3(PXR_NS::GfVec3d(4., 5., 6.), translate.UncheckedGet<PXR_NS::GfVec3d>());
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(10. * (i + 1), turnedRotate[i], 1e-4) << i;
        EXPECT_NEAR(2. + i, turnedScale[i], 1e-5) << i;
    }

    // A zero scale leaves no rotation to extract, so only the translate is reported.
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Flat", 1., 24., SceneOps::eSceneComputedLocalTransform, &row));
    ASSERT_TRUE(SceneOps::decomposeTransform(row.value, &translate, &rotate, &scale));
    ASSERT_TRUE(translate.IsHolding<PXR_NS::GfVec3d>());
    expectVec3(PXR_NS::GfVec3d(7., 8., 9.), translate.UncheckedGet<PXR_NS::GfVec3d>());
    EXPECT_TRUE(rotate.IsEmpty());
    EXPECT_TRUE(scale.IsEmpty());

    EXPECT_FALSE(SceneOps::readComputed(stage, "/Looks", 1., 24., SceneOps::eSceneComputedWorldTransform, &row));
    EXPECT_TRUE(SceneOps::readComputed(stage, "/Looks", 1., 24., SceneOps::eSceneComputedVisibility, &row));
    EXPECT_FALSE(SceneOps::readComputed(stage, "/Looks/Red", 1., 24., SceneOps::eSceneComputedVisibility, &row));
    EXPECT_FALSE(SceneOps::readComputed(stage, "/Missing", 1., 24., SceneOps::eSceneComputedVisibility, &row));

    ASSERT_TRUE(SceneOps::readComputed(stage, "/Hidden/Child", 1., 24., SceneOps::eSceneComputedVisibility, &row));
    ASSERT_TRUE(row.value.IsHolding<PXR_NS::TfToken>());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, row.value.UncheckedGet<PXR_NS::TfToken>());
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedVisibility, &row));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, row.value.UncheckedGet<PXR_NS::TfToken>());
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedPurpose, &row));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->default_, row.value.UncheckedGet<PXR_NS::TfToken>());

    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedMaterialAllPurposes, &row));
    ASSERT_TRUE(row.value.IsHolding<std::string>());
    EXPECT_EQ("/Looks/Red", row.value.UncheckedGet<std::string>());
    EXPECT_EQ(layer->GetIdentifier(), row.author.layerIdentifier);
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Parent/Ball", 1., 24., SceneOps::eSceneComputedMaterialPreview, &row));
    EXPECT_EQ("/Looks/Red", row.value.UncheckedGet<std::string>());
    ASSERT_TRUE(SceneOps::readComputed(stage, "/Hidden", 1., 24., SceneOps::eSceneComputedMaterialAllPurposes, &row));
    EXPECT_TRUE(row.value.UncheckedGet<std::string>().empty());

    SceneOps::ScenePrimAttribute attribute;
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Blocked", "size", 1., 24., &attribute));
    EXPECT_TRUE(attribute.blocked);
    EXPECT_TRUE(attribute.value.IsEmpty());
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Parent/Ball", "radius", 1., 24., &attribute));
    EXPECT_FALSE(attribute.blocked);
    EXPECT_EQ(SceneOps::eSceneValueSourceDefault, attribute.source);

    // A blocked default still resolves to the schema's fallback, and says it is blocked.
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Unsized", "radius", 1., 24., &attribute));
    EXPECT_TRUE(attribute.blocked);
    EXPECT_EQ(SceneOps::eSceneValueSourceFallback, attribute.source);

    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Blocked", "pulse", 1., 24., &attribute));
    EXPECT_FALSE(attribute.blocked);
    EXPECT_EQ(SceneOps::eSceneValueSourceTimeSamples, attribute.source);
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Blocked", "pulse", 2., 24., &attribute));
    EXPECT_TRUE(attribute.blocked);
    EXPECT_EQ(SceneOps::eSceneValueSourceTimeSamples, attribute.source);
    EXPECT_TRUE(attribute.value.IsEmpty());
}

TEST_F(SceneProvenanceTest, ValueClipsReportTheirSourceAndSamples)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString first = dir.filePath(QString::fromUtf8("clip1.usda"));
    const QString second = dir.filePath(QString::fromUtf8("clip2.usda"));
    const QString manifest = dir.filePath(QString::fromUtf8("manifest.usda"));
    ASSERT_TRUE(writeText(first, "#usda 1.0\nover \"Prim\" {\n    double size.timeSamples = { 1: 10, 2: 20 }\n}\n"));
    ASSERT_TRUE(writeText(second, "#usda 1.0\nover \"Prim\" {\n    double size.timeSamples = { 3: 30, 4: 40 }\n}\n"));
    ASSERT_TRUE(writeText(manifest, "#usda 1.0\nover \"Prim\" {\n    double size\n}\n"));

    const std::string text = "#usda 1.0\n"
                             "def Xform \"Prim\" (\n"
                             "    clips = {\n"
                             "        dictionary default = {\n"
                             "            asset[] assetPaths = [@"
        + first.toStdString() + "@, @" + second.toStdString() + "@]\n"
                                                                "            asset manifestAssetPath = @"
        + manifest.toStdString() + "@\n"
                                   "            string primPath = \"/Prim\"\n"
                                   "            double2[] active = [(1, 0), (3, 1)]\n"
                                   "            double2[] times = [(1, 1), (4, 4)]\n"
                                   "        }\n"
                                   "    }\n"
                                   ") {\n"
                                   "    double size\n"
                                   "    custom double weight = 7\n"
                                   "}\n";
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneProvenanceTest");
    ASSERT_TRUE(layer->ImportFromString(text));
    SceneStage stage;
    stage.sync(SceneOps::appendLayer(ScenePayload(), layer, 0x5ce0b7ULL));

    SceneOps::ScenePrimAttribute attribute;
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "size", 1., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceValueClips, attribute.source);
    ASSERT_TRUE(attribute.value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(10., attribute.value.UncheckedGet<double>());

    // Past the clips' range the last clip holds its last sample.
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "size", 100., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceValueClips, attribute.source);
    ASSERT_TRUE(attribute.value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(40., attribute.value.UncheckedGet<double>());
    EXPECT_FALSE(attribute.blocked);

    // The manifest does not list it, so no clip applies and the authored default shows.
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "weight", 3., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceDefault, attribute.source);
    ASSERT_TRUE(attribute.value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(7., attribute.value.UncheckedGet<double>());

    const std::vector<double> timeCodes = SceneOps::getTimeSampleCodes(stage, "/Prim", "size");
    EXPECT_NE(timeCodes.end(), std::find(timeCodes.begin(), timeCodes.end(), 1.));
    EXPECT_NE(timeCodes.end(), std::find(timeCodes.begin(), timeCodes.end(), 4.));
    std::vector<SceneOps::SceneTimeSample> samples;
    ASSERT_TRUE(SceneOps::readTimeSamples(stage, "/Prim", "size", { 1., 4. }, 24., &samples));
    ASSERT_EQ(2u, samples.size());
    EXPECT_EQ(SceneOps::eSceneValueSourceValueClips, samples[0].source);
    EXPECT_EQ(SceneOps::eSceneValueSourceValueClips, samples[1].source);
    ASSERT_TRUE(samples[1].value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(40., samples[1].value.UncheckedGet<double>());
}

TEST_F(SceneProvenanceTest, TimeSamplesAndPropertyMetadataReadByPath)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneProvenanceTest");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Xform \"Prim\" {\n"
                                        "    custom double animated = 4\n"
                                        "    custom double animated.timeSamples = { 1: 5, 10: 6, 20: 7 }\n"
                                        "    custom rel links = </Prim>\n"
                                        "}\n"));
    SceneStage stage;
    stage.sync(SceneOps::appendLayer(ScenePayload(), layer, 0x5ce0b8ULL));

    EXPECT_EQ((std::vector<double> { 1., 10., 20. }), SceneOps::getTimeSampleCodes(stage, "/Prim", "animated"));
    EXPECT_TRUE(SceneOps::getTimeSampleCodes(stage, "/Prim", "visibility").empty());
    EXPECT_TRUE(SceneOps::getTimeSampleCodes(stage, "/Missing", "animated").empty());

    std::vector<SceneOps::SceneTimeSample> samples;
    ASSERT_TRUE(SceneOps::readTimeSamples(stage, "/Prim", "animated", { 10., 20. }, 12., &samples));
    ASSERT_EQ(2u, samples.size());
    EXPECT_DOUBLE_EQ(10., samples[0].timeCode);
    EXPECT_DOUBLE_EQ(5., samples[0].frame);
    EXPECT_EQ(SceneOps::eSceneValueSourceTimeSamples, samples[0].source);
    ASSERT_TRUE(samples[1].value.IsHolding<double>());
    EXPECT_DOUBLE_EQ(7., samples[1].value.UncheckedGet<double>());
    EXPECT_FALSE(SceneOps::readTimeSamples(stage, "/Prim", "noSuchAttribute", { 1. }, 24., &samples));

    SceneOps::ScenePrimAttribute attribute;
    ASSERT_TRUE(SceneOps::readAttribute(stage, "/Prim", "animated", 1., 24., &attribute));
    EXPECT_EQ(SceneOps::eSceneValueSourceTimeSamples, attribute.source);

    SceneOps::ScenePrimMetadata metadata;
    ASSERT_TRUE(SceneOps::readPropertyMetadata(stage, "/Prim", "animated", &metadata));
    const auto typeName = std::find_if(metadata.fields.begin(), metadata.fields.end(),
                                       [](const SceneOps::ScenePrimMetadata::Field& field) { return field.key == "typeName"; });
    ASSERT_NE(metadata.fields.end(), typeName);
    EXPECT_EQ(layer->GetIdentifier(), typeName->author.layerIdentifier);
    metadata = SceneOps::ScenePrimMetadata();
    EXPECT_TRUE(SceneOps::readPropertyMetadata(stage, "/Prim", "links", &metadata));
    EXPECT_FALSE(metadata.fields.empty());
    EXPECT_FALSE(SceneOps::readPropertyMetadata(stage, "/Prim", "noSuchProperty", &metadata));
}

namespace {
bool
endsWith(const std::string& text,
         const std::string& suffix)
{
    return (text.size() >= suffix.size()) && (text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
}
} // anonymous namespace

TEST_F(SceneProvenanceTest, LayerStackListsNodeLayersAndArcs)
{
    const std::string fixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr reference = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREFERENCE));
    ASSERT_TRUE(reader && transform && reference);
    KnobFile* readFile = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(readFile != NULL);
    readFile->setValue(fixture);
    setString(transform, kUSDEditTransformParamPrimPattern, "/World/Box");
    KnobDouble* translate = dynamic_cast<KnobDouble*>(transform->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    translate->setValue(5., ViewSpec::all(), 0);
    ASSERT_TRUE(transform->connectInput(reader, 0));
    setString(reference, kSceneParamPrimPath, "/World/Box");
    KnobFile* referenceFile = dynamic_cast<KnobFile*>(reference->getKnobByName(kUSDReferenceParamFile).get());
    ASSERT_TRUE(referenceFile != NULL);
    referenceFile->setValue(fixture);
    setString(reference, kUSDReferenceParamSourcePrim, "/World/Ball");
    ASSERT_TRUE(reference->connectInput(transform, 0));

    PXR_NS::UsdStageRefPtr stage = compose(reference);
    ASSERT_TRUE(bool(stage));

    std::vector<SceneOps::SceneLayerStackRow> rows;
    SceneOps::getStageLayerStackRows(stage, "/World/Box", &rows);
    std::size_t editRow = rows.size();
    std::size_t fileRow = rows.size();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        EXPECT_FALSE(rows[i].isArc);
        if (rows[i].owner == transform) {
            editRow = i;
        } else if (!rows[i].owner && endsWith(SceneOps::layerFileOf(rows[i].layerIdentifier), "scene-reference.usda")) {
            fileRow = i;
        }
    }
    ASSERT_LT(editRow, rows.size());
    ASSERT_LT(fileRow, rows.size());
    EXPECT_LT(editRow, fileRow);
    EXPECT_TRUE(rows[editRow].holdsSpec);
    EXPECT_TRUE(rows[fileRow].holdsSpec);
    EXPECT_GT(rows[fileRow].depth, 0);

    rows.clear();
    SceneOps::getArcLayerStackRows(stage, "/World/Box", &rows);
    ASSERT_GE(rows.size(), 2u);
    EXPECT_EQ(1, std::count_if(rows.begin(), rows.end(), [](const SceneOps::SceneLayerStackRow& row) { return row.isArc; }));
    EXPECT_TRUE(rows[0].isArc);
    EXPECT_EQ(ScenePrimArc::eReference, rows[0].arcType);
    EXPECT_EQ("/World/Ball", rows[0].arcTarget);
    const auto referenced = std::find_if(rows.begin() + 1, rows.end(),
                                         [](const SceneOps::SceneLayerStackRow& row) { return endsWith(SceneOps::layerFileOf(row.layerIdentifier), "scene-reference.usda"); });
    ASSERT_NE(rows.end(), referenced);
    EXPECT_TRUE(referenced->holdsSpec);
    EXPECT_GT(referenced->depth, 0);

    rows.clear();
    SceneOps::getStageLayerStackRows(stage, std::string(), &rows);
    EXPECT_FALSE(rows.empty());
    for (const SceneOps::SceneLayerStackRow& row : rows) {
        EXPECT_FALSE(row.holdsSpec);
    }
    rows.clear();
    SceneOps::getArcLayerStackRows(stage, std::string(), &rows);
    EXPECT_TRUE(rows.empty());
}
