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
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>

#include "BaseTest.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"
#include "Engine/Nodes/Scene/SceneReparentNode.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
PXR_NS::SdfLayerRefPtr
makeLayer(const std::string& body,
          const std::string& header = std::string())
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneReparentTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + header + "\n" + body));

    return layer;
}

ScenePayload
stack(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    ScenePayload payload;
    U64 hash = 1;

    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        payload = SceneOps::appendLayer(payload, layer, hash++);
    }

    return payload;
}

const char* const kCard = "def Xform \"Card1\"\n{\n"
                          "    double3 xformOp:translate.timeSamples = {\n        1: (0, 0, 0),\n        10: (9, 0, 0),\n    }\n"
                          "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                          "    def Mesh \"Geo\"\n    {\n    }\n}\n";

std::string
sphere(double radius)
{
    return "def Sphere \"Sphere1\"\n{\n    double radius = " + std::to_string(radius) + "\n}\n";
}

SceneReparentArgs
graftUnderT1(const std::vector<ScenePayload>& inputs,
             bool autoRename = false)
{
    SceneReparentArgs args;

    args.inputs = inputs;
    args.destinationPath = "/T1";
    args.destinationType = "Xform";
    args.ancestorType = "Xform";
    args.autoRename = autoRename;
    args.layerTag = "SceneReparentTest";

    return args;
}

// Authors /T1's translate as an "over", memoized on the value.
void
setTranslateOverrides(SceneReparentArgs* args,
                      double x)
{
    args->overridesKey.nodeDigest = (U64)(x * 1000.) + 1;
    args->overridesKey.readsFrameRange = false;
    args->overridesKey.framesPerSecond = 24.;
    args->authorOverrides = [x](const SceneLayerEdit& edit, std::string* /*errorMessage*/) {
        return edit.layer->ImportFromString("#usda 1.0\nover \"T1\"\n{\n    double3 xformOp:translate = (" + std::to_string(x) + ", 0, 0)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n");
    };
}

ScenePayload
reparent(const SceneReparentArgs& args,
         SceneGraftMemo* memo,
         std::vector<SceneRootGraft>* grafts = NULL,
         std::vector<SceneUnmappedLink>* unmappedLinks = NULL)
{
    ScenePayload output;
    std::string error;

    EXPECT_TRUE(SceneOps::reparentRoots(args, memo, &output, grafts, unmappedLinks, &error)) << error;

    return output;
}

std::vector<std::string>
rootPrimNames(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<std::string> names;

    for (const PXR_NS::UsdPrim& root : stage->GetPseudoRoot().GetChildren()) {
        names.push_back(root.GetName().GetString());
    }

    return names;
}

// Two roots: /geo, bound to the material /looks/<material> and with an attribute connected to
// it, and /looks.
std::string
boundGeo(const std::string& material)
{
    return "def Xform \"geo\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
           "    rel material:binding = </looks/"
        + material + ">\n"
                     "    custom float c\n    float c.connect = </looks/"
        + material + ".outputs:x>\n"
                     "    def Mesh \"sub\"\n    {\n    }\n}\n"
                     "def Scope \"looks\"\n{\n"
                     "    def Material \"M\"\n    {\n        float outputs:x\n    }\n"
                     "    def Material \"N\"\n    {\n        float outputs:x\n    }\n}\n";
}

PXR_NS::SdfPath
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& path)
{
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeBoundMaterial();

    return material ? material.GetPath() : PXR_NS::SdfPath();
}

// Records the ObjectsChanged notices one stage sends.
class NoticeLog
    : public PXR_NS::TfWeakBase {
public:
    explicit NoticeLog(const PXR_NS::UsdStageRefPtr& stage)
    {
        _key = PXR_NS::TfNotice::Register(PXR_NS::TfCreateWeakPtr(this), &NoticeLog::onObjectsChanged,
                                          PXR_NS::UsdStagePtr(stage));
    }

    ~NoticeLog()
    {
        PXR_NS::TfNotice::Revoke(_key);
    }

    void onObjectsChanged(const PXR_NS::UsdNotice::ObjectsChanged& notice)
    {
        ++notices;
        for (const PXR_NS::SdfPath& path : notice.GetResyncedPaths()) {
            resynced.push_back(path);
        }
    }

    int notices = 0;
    std::vector<PXR_NS::SdfPath> resynced;

private:
    PXR_NS::TfNotice::Key _key;
};
} // anonymous namespace

TEST(SceneReparentTest, GraftsEveryInputsRootsUnderTheDestination)
{
    const ScenePayload card = stack({ makeLayer(kCard) });
    const ScenePayload ball = stack({ makeLayer(sphere(1.)) });
    SceneGraftMemo memo;
    std::vector<SceneRootGraft> grafts;

    const ScenePayload result = reparent(graftUnderT1({ card, ball }), &memo, &grafts);
    // The structure layer, then one graft layer per input.
    EXPECT_EQ(3u, result.getNumLayers());

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(result);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(std::vector<std::string>({ "T1" }), rootPrimNames(stage));
    EXPECT_EQ(PXR_NS::TfToken("Xform"), stage->GetPrimAtPath(PXR_NS::SdfPath("/T1")).GetTypeName());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1/Geo")).IsValid());
    const PXR_NS::UsdPrim ballPrim = stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Sphere1"));
    ASSERT_TRUE(ballPrim.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Sphere"), ballPrim.GetTypeName());
    double radius = 0.;
    EXPECT_TRUE(ballPrim.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(1., radius);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Sphere1")).IsValid());

    ASSERT_EQ(2u, grafts.size());
    EXPECT_EQ(0u, grafts[0].inputIndex);
    EXPECT_EQ("/Card1", grafts[0].sourcePath);
    EXPECT_EQ("/T1/Card1", grafts[0].graftedPath);
    EXPECT_EQ(1u, grafts[1].inputIndex);
    EXPECT_EQ("/T1/Sphere1", grafts[1].graftedPath);
}

TEST(SceneReparentTest, AnimatedXformOpSurvivesTheGraft)
{
    SceneGraftMemo memo;
    const ScenePayload result = reparent(graftUnderT1({ stack({ makeLayer(kCard) }) }), &memo);
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(result);

    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdGeomXformable card(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1")));
    ASSERT_TRUE(static_cast<bool>(card));
    bool resetsXformStack = false;
    const std::vector<PXR_NS::UsdGeomXformOp> ops = card.GetOrderedXformOps(&resetsXformStack);
    ASSERT_EQ(1u, ops.size());
    std::vector<double> times;
    EXPECT_TRUE(ops[0].GetTimeSamples(&times));
    EXPECT_EQ(std::vector<double>({ 1., 10. }), times);
    EXPECT_DOUBLE_EQ(9., card.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(10.)).ExtractTranslation()[0]);
    EXPECT_DOUBLE_EQ(4., card.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(5.)).ExtractTranslation()[0]);
}

TEST(SceneReparentTest, CollidingRootsComposeWithTheLaterInputStronger)
{
    const ScenePayload weak = stack({ makeLayer("def Mesh \"Card1\"\n{\n    custom int who = 1\n    custom int onlyWeak = 1\n}\n") });
    const ScenePayload strong = stack({ makeLayer("def Xform \"Card1\"\n{\n    custom int who = 2\n}\n") });
    SceneGraftMemo memo;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1({ weak, strong }), &memo));

    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdPrim card = stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1"));
    ASSERT_TRUE(card.IsValid());
    int who = 0;
    int onlyWeak = 0;
    EXPECT_TRUE(card.GetAttribute(PXR_NS::TfToken("who")).Get(&who));
    EXPECT_TRUE(card.GetAttribute(PXR_NS::TfToken("onlyWeak")).Get(&onlyWeak));
    EXPECT_EQ(2, who);
    EXPECT_EQ(1, onlyWeak);
    EXPECT_EQ(PXR_NS::TfToken("Xform"), card.GetTypeName());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1_1")).IsValid());
}

TEST(SceneReparentTest, AutoRenameTakesTheFirstFreeSuffix)
{
    const ScenePayload first = stack({ makeLayer("def Xform \"Card1\"\n{\n    custom int who = 1\n}\n") });
    const ScenePayload second = stack({ makeLayer("def Xform \"Card1\"\n{\n    custom int who = 2\n}\n") });
    const ScenePayload third = stack({ makeLayer("def Xform \"Card1\"\n{\n    custom int who = 3\n}\n") });
    SceneGraftMemo memo;
    std::vector<SceneRootGraft> grafts;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1({ first, second, third }, true), &memo, &grafts));

    ASSERT_TRUE(static_cast<bool>(stage));
    const char* const paths[] = { "/T1/Card1", "/T1/Card1_1", "/T1/Card1_2" };
    for (int i = 0; i < 3; ++i) {
        const PXR_NS::UsdPrim card = stage->GetPrimAtPath(PXR_NS::SdfPath(paths[i]));
        ASSERT_TRUE(card.IsValid()) << paths[i];
        int who = 0;
        EXPECT_TRUE(card.GetAttribute(PXR_NS::TfToken("who")).Get(&who));
        EXPECT_EQ(i + 1, who) << paths[i];
        ASSERT_LT((std::size_t)i, grafts.size());
        EXPECT_EQ("/Card1", grafts[i].sourcePath);
        EXPECT_EQ(paths[i], grafts[i].graftedPath);
    }
}

TEST(SceneReparentTest, NestedDestinationDefinesItsAncestors)
{
    SceneReparentArgs args = graftUnderT1({ stack({ makeLayer(kCard) }) });
    args.destinationPath = "/set/props/T1";
    args.ancestorType = "Scope";
    SceneGraftMemo memo;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(args, &memo));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(PXR_NS::TfToken("Scope"), stage->GetPrimAtPath(PXR_NS::SdfPath("/set")).GetTypeName());
    EXPECT_EQ(PXR_NS::TfToken("Scope"), stage->GetPrimAtPath(PXR_NS::SdfPath("/set/props")).GetTypeName());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), stage->GetPrimAtPath(PXR_NS::SdfPath("/set/props/T1")).GetTypeName());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set/props/T1/Card1/Geo")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set")).IsDefined());
}

TEST(SceneReparentTest, InputsWithoutRootsContributeNothing)
{
    const ScenePayload onlyOvers = stack({ makeLayer("over \"Elsewhere\"\n{\n}\n") });
    SceneGraftMemo memo;
    const ScenePayload result = reparent(graftUnderT1({ ScenePayload(), onlyOvers }), &memo);

    EXPECT_EQ(1u, result.getNumLayers());
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(result);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(std::vector<std::string>({ "T1" }), rootPrimNames(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1")).GetChildren().empty());
}

TEST(SceneReparentTest, InputRootAtTheDestinationIsAnError)
{
    SceneGraftMemo memo;
    const ScenePayload good = reparent(graftUnderT1({ stack({ makeLayer(kCard) }) }), &memo);
    ScenePayload output = good;
    std::string error;

    EXPECT_FALSE(SceneOps::reparentRoots(graftUnderT1({ stack({ makeLayer("def Xform \"T1\"\n{\n}\n") }) }), &memo, &output, NULL, NULL, &error));
    EXPECT_NE(std::string::npos, error.find("/T1")) << error;
    EXPECT_TRUE(output.isSameStack(good));

    SceneReparentArgs relative = graftUnderT1({});
    relative.destinationPath = "T1";
    EXPECT_FALSE(SceneOps::reparentRoots(relative, &memo, &output, NULL, NULL, &error));
}

TEST(SceneReparentTest, UnchangedInputsKeepTheirLayers)
{
    const ScenePayload card = stack({ makeLayer(kCard) });
    const ScenePayload ball = stack({ makeLayer(sphere(1.)) });
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ card, ball });
    setTranslateOverrides(&args, 1.);

    const ScenePayload first = reparent(args, &memo);
    const U64 authored = memo.getGraftLayerAuthorCount();
    EXPECT_EQ(2u, authored);
    const ScenePayload second = reparent(args, &memo);

    EXPECT_TRUE(second.isSameStack(first));
    EXPECT_EQ(first.getImpl(), second.getImpl());
    EXPECT_EQ(authored, memo.getGraftLayerAuthorCount());

    // Another payload object holding the same layers is the same input.
    args.inputs = { ScenePayload(card.getImpl()), ScenePayload(ball.getImpl()) };
    EXPECT_TRUE(reparent(args, &memo).isSameStack(first));
    EXPECT_EQ(authored, memo.getGraftLayerAuthorCount());
}

// Swapping one input's stack swaps its graft layer alone, so the other input's subtree, and /T1,
// are not recomposed.
TEST(SceneReparentTest, EditingOneInputResyncsOnlyItsGraftedRoot)
{
    const ScenePayload card = stack({ makeLayer(kCard) });
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ card, stack({ makeLayer(sphere(1.)) }) });
    setTranslateOverrides(&args, 1.);
    const ScenePayload before = reparent(args, &memo);

    SceneStage stage;
    ASSERT_TRUE(stage.isValid());
    EXPECT_TRUE(stage.sync(before));

    args.inputs[1] = stack({ makeLayer(sphere(2.)) });
    const ScenePayload after = reparent(args, &memo);
    const std::vector<SceneLayerEntry> beforeLayers = SceneOps::getLayers(before);
    const std::vector<SceneLayerEntry> afterLayers = SceneOps::getLayers(after);
    ASSERT_EQ(4u, beforeLayers.size());
    ASSERT_EQ(4u, afterLayers.size());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ(beforeLayers[i].layer, afterLayers[i].layer) << "layer " << i;
    }
    EXPECT_NE(beforeLayers[3].layer, afterLayers[3].layer);

    NoticeLog log(stage.getStage());
    EXPECT_TRUE(stage.sync(after));
    EXPECT_EQ(1, log.notices);
    ASSERT_FALSE(log.resynced.empty());
    for (const PXR_NS::SdfPath& path : log.resynced) {
        EXPECT_TRUE(path.HasPrefix(PXR_NS::SdfPath("/T1/Sphere1"))) << path;
    }
    double radius = 0.;
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/T1/Sphere1")).GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(2., radius);
}

TEST(SceneReparentTest, OverridesEditResyncsOnlyTheDestinationsProperties)
{
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ stack({ makeLayer(kCard) }), stack({ makeLayer(sphere(1.)) }) });
    setTranslateOverrides(&args, 1.);
    const ScenePayload before = reparent(args, &memo);

    SceneStage stage;
    ASSERT_TRUE(stage.isValid());
    EXPECT_TRUE(stage.sync(before));

    setTranslateOverrides(&args, 3.);
    const ScenePayload after = reparent(args, &memo);
    NoticeLog log(stage.getStage());
    EXPECT_TRUE(stage.sync(after));

    EXPECT_EQ(1, log.notices);
    ASSERT_FALSE(log.resynced.empty());
    for (const PXR_NS::SdfPath& path : log.resynced) {
        EXPECT_TRUE(path.IsPropertyPath()) << path;
        EXPECT_EQ(PXR_NS::SdfPath("/T1"), path.GetPrimPath()) << path;
    }
    PXR_NS::GfVec3d translate;
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/T1")).GetAttribute(PXR_NS::TfToken("xformOp:translate")).Get(&translate));
    EXPECT_EQ(3., translate[0]);
}

TEST(SceneReparentTest, OverridesMayOnlyAuthorOvers)
{
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ stack({ makeLayer(kCard) }) });
    args.overridesKey.nodeDigest = 7;
    args.authorOverrides = [](const SceneLayerEdit& edit, std::string* /*errorMessage*/) {
        return edit.layer->ImportFromString("#usda 1.0\ndef Xform \"T1\"\n{\n}\n");
    };
    ScenePayload output;
    std::string error;

    EXPECT_FALSE(SceneOps::reparentRoots(args, &memo, &output, NULL, NULL, &error));
    EXPECT_NE(std::string::npos, error.find("over")) << error;
}

// A render may hold a payload after its node re-authored or was deleted: the payload alone keeps
// the wrappers and the input layers they sublayer.
TEST(SceneReparentTest, PayloadHeldPastItsMemoStillComposes)
{
    ScenePayload held;
    std::string wrapperIdentifier;
    {
        SceneGraftMemo memo;
        held = reparent(graftUnderT1({ stack({ makeLayer(kCard) }), stack({ makeLayer(sphere(5.)) }) }), &memo);
        // The memo moves on to other inputs, then goes away with them.
        reparent(graftUnderT1({ stack({ makeLayer(sphere(6.)) }) }), &memo);
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(held);
        ASSERT_EQ(3u, layers.size());
        ASSERT_TRUE(static_cast<bool>(layers[2].dependencies));
        ASSERT_EQ(1u, layers[2].dependencies->layers.size());
        wrapperIdentifier = layers[2].dependencies->layers[0]->GetIdentifier();
    }

    EXPECT_TRUE(PXR_NS::SdfLayer::Find(wrapperIdentifier));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(held);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1/Geo")).IsValid());
    double radius = 0.;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Sphere1")).GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(5., radius);

    // Restacked downstream, as a merge does, the entries keep what they reference.
    const ScenePayload merged = SceneOps::appendLayer(SceneOps::appendEntry(ScenePayload(), SceneOps::getLayers(held)[2]),
                                                      makeLayer("def Xform \"Other\"\n{\n}\n"), 99);
    held = ScenePayload();
    EXPECT_TRUE(PXR_NS::SdfLayer::Find(wrapperIdentifier));
    const PXR_NS::UsdStageRefPtr mergedStage = SceneOps::compose(merged);
    ASSERT_TRUE(static_cast<bool>(mergedStage));
    EXPECT_TRUE(mergedStage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Sphere1")).GetAttribute(PXR_NS::TfToken("radius")).Get(&radius));
    EXPECT_EQ(5., radius);
}

// An input whose layers run at another rate keeps its timing once grafted.
TEST(SceneReparentTest, GraftedSamplesKeepTheirInputsRate)
{
    const ScenePayload input = stack({ makeLayer("def Xform \"Card1\"\n{\n    double v.timeSamples = {\n        0: 0,\n        48: 48,\n    }\n}\n",
                                                 "(\n    timeCodesPerSecond = 48\n)\n") });
    SceneGraftMemo memo;
    const ScenePayload result = reparent(graftUnderT1({ input }), &memo);

    EXPECT_EQ(48., result.getMetadata().timeCodesPerSecond);
    const PXR_NS::UsdStageRefPtr flat = SceneOps::compose(input);
    const PXR_NS::UsdStageRefPtr grafted = SceneOps::compose(result);
    ASSERT_TRUE(static_cast<bool>(flat));
    ASSERT_TRUE(static_cast<bool>(grafted));
    for (double time : { 0., 24., 48. }) {
        double flatValue = -1.;
        double graftedValue = -2.;
        EXPECT_TRUE(flat->GetPrimAtPath(PXR_NS::SdfPath("/Card1")).GetAttribute(PXR_NS::TfToken("v")).Get(&flatValue, PXR_NS::UsdTimeCode(time)));
        EXPECT_TRUE(grafted->GetPrimAtPath(PXR_NS::SdfPath("/T1/Card1")).GetAttribute(PXR_NS::TfToken("v")).Get(&graftedValue, PXR_NS::UsdTimeCode(time)));
        EXPECT_EQ(flatValue, graftedValue) << "time " << time;
    }
}

// One scene output connected to two inputs keeps a graft layer per input across evaluations.
TEST(SceneReparentTest, OneSourceOnTwoInputsKeepsALayerPerInput)
{
    const ScenePayload card = stack({ makeLayer(kCard) });
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ card, card });
    setTranslateOverrides(&args, 1.);

    const std::vector<SceneLayerEntry> first = SceneOps::getLayers(reparent(args, &memo));
    ASSERT_EQ(4u, first.size());
    const U64 authored = memo.getGraftLayerAuthorCount();
    EXPECT_EQ(2u, authored);

    for (double x : { 1., 2., 3. }) {
        setTranslateOverrides(&args, x);
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(reparent(args, &memo));
        ASSERT_EQ(4u, layers.size());
        EXPECT_EQ(first[2].layer, layers[2].layer) << "translate " << x;
        EXPECT_EQ(first[3].layer, layers[3].layer) << "translate " << x;
        std::vector<std::string> identifiers;
        for (const SceneLayerEntry& entry : layers) {
            identifiers.push_back(entry.layer->GetIdentifier());
        }
        std::sort(identifiers.begin(), identifiers.end());
        EXPECT_EQ(identifiers.end(), std::adjacent_find(identifiers.begin(), identifiers.end())) << "translate " << x;
    }
    EXPECT_EQ(authored, memo.getGraftLayerAuthorCount());
}

TEST(SceneReparentTest, LinkIndexListsTargetsOutOfTheirRoot)
{
    const PXR_NS::SdfLayerRefPtr file = makeLayer(boundGeo("M") + "def Xform \"inside\"\n{\n    rel own = </inside/child>\n    def Xform \"child\"\n    {\n    }\n}\n");
    const std::vector<std::string> expected = { "/geo.c", "/geo.material:binding" };
    std::vector<std::string> links;
    for (const PXR_NS::SdfPath& path : SceneOps::findLayerLinks(file)) {
        links.push_back(path.GetString());
    }
    std::sort(links.begin(), links.end());
    EXPECT_EQ(expected, links);

    // Only the layer stack scan follows the sublayer.
    const PXR_NS::SdfLayerRefPtr wrapper = SceneOps::createNodeLayer("SceneReparentTest");
    wrapper->SetSubLayerPaths({ file->GetIdentifier() });
    EXPECT_TRUE(SceneOps::findLayerLinks(wrapper).empty());
    EXPECT_EQ(2u, SceneOps::findLayerStackLinks(wrapper).size());

    // A memoized layer carries what its author records of its sublayers, and restacked, as a
    // merge does, its entry keeps it.
    SceneLayerMemo memo;
    SceneLayerMemo::Key key;
    key.upstreamRead = SceneLayerMemo::Key::eUpstreamReadNothing;
    key.readsFrameRange = false;
    ScenePayload produced;
    std::string error;
    const SceneLayerMemo::AuthorFunc author = [&file](const SceneLayerEdit& edit, std::string* /*errorMessage*/) {
        edit.layer->SetSubLayerPaths({ file->GetIdentifier() });
        *edit.sublayerLinks = SceneOps::findLayerStackLinks(edit.layer);

        return true;
    };
    ASSERT_TRUE(memo.produce(key, ScenePayload(), "SceneReparentTest", author, &produced, &error)) << error;
    EXPECT_EQ(2u, SceneOps::getLinks(produced).size());
    const ScenePayload restacked = SceneOps::appendLayer(SceneOps::appendEntry(ScenePayload(), SceneOps::getLayers(produced)[0]), makeLayer(sphere(1.)), 7);
    EXPECT_EQ(2u, SceneOps::getLinks(restacked).size());
}

TEST(SceneReparentTest, GraftedBindingFollowsItsMaterial)
{
    const ScenePayload input = stack({ makeLayer(boundGeo("M")) });
    SceneGraftMemo memo;
    std::vector<SceneUnmappedLink> unmapped;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1({ input }), &memo, NULL, &unmapped));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(unmapped.empty());
    EXPECT_EQ(PXR_NS::SdfPath("/T1/looks/M"), boundMaterial(stage, "/T1/geo"));
    EXPECT_EQ(PXR_NS::SdfPath("/T1/looks/M"), boundMaterial(stage, "/T1/geo/sub"));
    std::vector<PXR_NS::SdfPath> connections;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/geo")).GetAttribute(PXR_NS::TfToken("c")).GetConnections(&connections));
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/T1/looks/M.outputs:x") }), connections);
}

TEST(SceneReparentTest, UnmappableTargetsAreReported)
{
    // /looks is a class, so it is not grafted, and the input has no /nowhere.
    const ScenePayload input = stack({ makeLayer("def Xform \"geo\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                                                 "    rel material:binding = </looks/M>\n"
                                                 "    rel mixed = [</geo>, </nowhere/X>]\n}\n"
                                                 "class Scope \"looks\"\n{\n    def Material \"M\"\n    {\n    }\n}\n") });
    SceneGraftMemo memo;
    std::vector<SceneUnmappedLink> unmapped;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1({ input }), &memo, NULL, &unmapped));

    ASSERT_TRUE(static_cast<bool>(stage));
    std::vector<std::string> reported;
    for (const SceneUnmappedLink& link : unmapped) {
        EXPECT_EQ(0u, link.inputIndex);
        reported.push_back(link.propertyPath + " -> " + link.targetPath);
    }
    std::sort(reported.begin(), reported.end());
    EXPECT_EQ(std::vector<std::string>({ "/T1/geo.material:binding -> /looks/M", "/T1/geo.mixed -> /nowhere/X" }), reported);

    // The targets that map still compose.
    std::vector<PXR_NS::SdfPath> targets;
    stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/geo")).GetRelationship(PXR_NS::TfToken("mixed")).GetTargets(&targets);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/T1/geo") }), targets);
    EXPECT_TRUE(boundMaterial(stage, "/T1/geo").IsEmpty());

    // A memoized graft reports them again.
    unmapped.clear();
    reparent(graftUnderT1({ input }), &memo, NULL, &unmapped);
    EXPECT_EQ(2u, unmapped.size());
}

TEST(SceneReparentTest, EditingOneInputWithRepairedLinksResyncsOnlyItsRoots)
{
    SceneGraftMemo memo;
    SceneReparentArgs args = graftUnderT1({ stack({ makeLayer(boundGeo("M")) }), stack({ makeLayer(sphere(1.)) }) });
    SceneStage stage;
    ASSERT_TRUE(stage.isValid());
    EXPECT_TRUE(stage.sync(reparent(args, &memo)));

    args.inputs[1] = stack({ makeLayer(sphere(2.)) });
    {
        NoticeLog log(stage.getStage());
        EXPECT_TRUE(stage.sync(reparent(args, &memo)));
        ASSERT_FALSE(log.resynced.empty());
        for (const PXR_NS::SdfPath& path : log.resynced) {
            EXPECT_TRUE(path.HasPrefix(PXR_NS::SdfPath("/T1/Sphere1"))) << path;
        }
    }
    EXPECT_EQ(PXR_NS::SdfPath("/T1/looks/M"), boundMaterial(stage.getStage(), "/T1/geo"));

    args.inputs[0] = stack({ makeLayer(boundGeo("N")) });
    {
        NoticeLog log(stage.getStage());
        EXPECT_TRUE(stage.sync(reparent(args, &memo)));
        ASSERT_FALSE(log.resynced.empty());
        for (const PXR_NS::SdfPath& path : log.resynced) {
            EXPECT_TRUE(path.HasPrefix(PXR_NS::SdfPath("/T1/geo")) || path.HasPrefix(PXR_NS::SdfPath("/T1/looks"))) << path;
        }
    }
    EXPECT_EQ(PXR_NS::SdfPath("/T1/looks/N"), boundMaterial(stage.getStage(), "/T1/geo"));
}

namespace {
// /Asset bound to the shared material /materials/M, and the /materials scope holding it.
const char* const kAssetBoundToSharedMaterial = "def Xform \"Asset\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                                                "    rel material:binding = </materials/M>\n"
                                                "    def Mesh \"geo\"\n    {\n    }\n}\n"
                                                "def Scope \"materials\"\n{\n    def Material \"M\"\n    {\n    }\n}\n";

SceneReparentArgs
graftUnderT1KeepingMaterials(const std::vector<ScenePayload>& inputs,
                             bool autoRename = false)
{
    SceneReparentArgs args = graftUnderT1(inputs, autoRename);

    args.passThroughRoot = "materials";

    return args;
}
} // anonymous namespace

TEST(SceneReparentTest, PassedThroughRootStaysAtItsPathAndBindingsFollowIt)
{
    const ScenePayload input = stack({ makeLayer(kAssetBoundToSharedMaterial) });
    SceneGraftMemo memo;
    std::vector<SceneRootGraft> grafts;
    std::vector<SceneUnmappedLink> unmapped;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1KeepingMaterials({ input }), &memo, &grafts, &unmapped));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(unmapped.empty());
    std::vector<std::string> roots = rootPrimNames(stage);
    std::sort(roots.begin(), roots.end());
    EXPECT_EQ(std::vector<std::string>({ "T1", "materials" }), roots);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/Asset/geo")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/M")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/materials")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")).IsValid());
    EXPECT_EQ(PXR_NS::SdfPath("/materials/M"), boundMaterial(stage, "/T1/Asset"));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/M"), boundMaterial(stage, "/T1/Asset/geo"));

    ASSERT_EQ(2u, grafts.size());
    for (const SceneRootGraft& graft : grafts) {
        const bool isScope = (graft.sourcePath == "/materials");
        EXPECT_EQ(isScope, graft.passedThrough) << graft.sourcePath;
        EXPECT_EQ(isScope ? "/materials" : "/T1/Asset", graft.graftedPath);
        EXPECT_FALSE(graft.holdsGprim);
    }
}

TEST(SceneReparentTest, PassedThroughRootsOfTwoInputsComposeAndAreNeverRenamed)
{
    const ScenePayload weak = stack({ makeLayer("def Scope \"materials\"\n{\n"
                                                "    def Material \"M\"\n    {\n        custom int who = 1\n        custom int onlyWeak = 1\n    }\n}\n") });
    const ScenePayload strong = stack({ makeLayer("def Scope \"materials\"\n{\n"
                                                  "    def Material \"M\"\n    {\n        custom int who = 2\n    }\n"
                                                  "    def Material \"N\"\n    {\n    }\n}\n") });
    SceneGraftMemo memo;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1KeepingMaterials({ weak, strong }, true), &memo));

    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdPrim material = stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/M"));
    ASSERT_TRUE(material.IsValid());
    int who = 0;
    int onlyWeak = 0;
    EXPECT_TRUE(material.GetAttribute(PXR_NS::TfToken("who")).Get(&who));
    EXPECT_TRUE(material.GetAttribute(PXR_NS::TfToken("onlyWeak")).Get(&onlyWeak));
    EXPECT_EQ(2, who);
    EXPECT_EQ(1, onlyWeak);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/N")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials_1")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/materials")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/materials_1")).IsValid());
}

TEST(SceneReparentTest, WithoutAPassThroughRootEveryRootIsGrafted)
{
    const ScenePayload input = stack({ makeLayer(kAssetBoundToSharedMaterial) });
    SceneGraftMemo memo;

    // Kept at the top first, then grafted once the pass-through is withdrawn on the same memo.
    reparent(graftUnderT1KeepingMaterials({ input }), &memo);
    std::vector<SceneRootGraft> grafts;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1({ input }), &memo, &grafts));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(std::vector<std::string>({ "T1" }), rootPrimNames(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/T1/materials/M")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials")).IsValid());
    EXPECT_EQ(PXR_NS::SdfPath("/T1/materials/M"), boundMaterial(stage, "/T1/Asset/geo"));
    for (const SceneRootGraft& graft : grafts) {
        EXPECT_FALSE(graft.passedThrough) << graft.sourcePath;
    }
}

TEST(SceneReparentTest, PassedThroughRootHoldingGeometryIsReported)
{
    const ScenePayload input = stack({ makeLayer("def Scope \"materials\"\n{\n    def Xform \"props\"\n    {\n        def Mesh \"Box\"\n        {\n        }\n    }\n}\n") });
    SceneGraftMemo memo;
    std::vector<SceneRootGraft> grafts;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(graftUnderT1KeepingMaterials({ input }), &memo, &grafts));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/props/Box")).IsValid());
    ASSERT_EQ(1u, grafts.size());
    EXPECT_TRUE(grafts[0].passedThrough);
    EXPECT_TRUE(grafts[0].holdsGprim);

    // A memoized input reports it again.
    reparent(graftUnderT1KeepingMaterials({ input }), &memo, &grafts);
    ASSERT_EQ(1u, grafts.size());
    EXPECT_TRUE(grafts[0].holdsGprim);
}

TEST(SceneReparentTest, PassedThroughRootMayBeTheDestination)
{
    const ScenePayload input = stack({ makeLayer("def Scope \"materials\"\n{\n    def Material \"M\"\n    {\n    }\n}\n"
                                                 "def Material \"Other\"\n{\n}\n") });
    SceneReparentArgs args = graftUnderT1KeepingMaterials({ input });
    args.destinationPath = "/materials";
    args.destinationType = "Scope";
    args.ancestorType = "Scope";
    SceneGraftMemo memo;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reparent(args, &memo));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(std::vector<std::string>({ "materials" }), rootPrimNames(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/M")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/Other")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/materials")).IsValid());
}

namespace {
ScenePayload
graft(const SceneGraftPrimsArgs& args,
      SceneGraftMemo* memo,
      std::vector<SceneRootGraft>* grafts = NULL,
      std::vector<SceneUnmappedLink>* unmappedLinks = NULL)
{
    ScenePayload output;
    std::string error;

    EXPECT_TRUE(SceneOps::graftPrims(args, memo, &output, grafts, unmappedLinks, &error)) << error;

    return output;
}

SceneGraftPrim
graftOf(std::size_t inputIndex,
        const std::string& sourcePath,
        const std::string& graftedPath,
        double offset = 0.)
{
    SceneGraftPrim prim;

    prim.inputIndex = inputIndex;
    prim.sourcePath = PXR_NS::SdfPath(sourcePath);
    prim.graftedPath = PXR_NS::SdfPath(graftedPath);
    prim.layerOffset = PXR_NS::SdfLayerOffset(offset);

    return prim;
}

SceneGraftPrimsArgs
graftOntoShot(const std::vector<ScenePayload>& inputs,
              const std::vector<SceneGraftPrim>& grafts)
{
    SceneGraftPrimsArgs args;

    args.inputs = inputs;
    args.grafts = grafts;
    args.base = stack({ makeLayer("def Xform \"Shot\"\n{\n}\n") });
    args.layerTag = "SceneReparentTest";

    return args;
}
} // anonymous namespace

TEST(SceneReparentTest, GraftedNonRootPrimShiftsItsSamplesByItsOffset)
{
    const ScenePayload input = stack({ makeLayer("def Xform \"World\"\n{\n" + std::string(kCard) + "}\n") });
    SceneGraftMemo memo;
    std::vector<SceneRootGraft> grafts;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(graft(graftOntoShot({ input }, { graftOf(0, "/World/Card1", "/Shot/Card", 5.) }), &memo, &grafts));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot")).IsDefined());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/Card/Geo")).IsDefined());
    const PXR_NS::UsdGeomXformable card(stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/Card")));
    ASSERT_TRUE(static_cast<bool>(card));
    bool resetsXformStack = false;
    const std::vector<PXR_NS::UsdGeomXformOp> ops = card.GetOrderedXformOps(&resetsXformStack);
    ASSERT_EQ(1u, ops.size());
    std::vector<double> times;
    EXPECT_TRUE(ops[0].GetTimeSamples(&times));
    EXPECT_EQ(std::vector<double>({ 6., 15. }), times);
    EXPECT_DOUBLE_EQ(9., card.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(15.)).ExtractTranslation()[0]);
    EXPECT_DOUBLE_EQ(4., card.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(10.)).ExtractTranslation()[0]);

    ASSERT_EQ(1u, grafts.size());
    EXPECT_EQ(0u, grafts[0].inputIndex);
    EXPECT_EQ("/World/Card1", grafts[0].sourcePath);
    EXPECT_EQ("/Shot/Card", grafts[0].graftedPath);
    EXPECT_FALSE(grafts[0].passedThrough);
}

TEST(SceneReparentTest, GraftedPrimsLinkingEachOtherKeepTheirLinks)
{
    const ScenePayload input = stack({ makeLayer("def Xform \"World\"\n{\n"
                                                 "    def Xform \"geo\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                                 "        rel material:binding = </World/looks/M>\n"
                                                 "        rel back = </World/geo>\n"
                                                 "        rel away = </World/other>\n    }\n"
                                                 "    def Scope \"looks\"\n    {\n"
                                                 "        def Material \"M\"\n        {\n            rel user = </World/geo>\n        }\n    }\n"
                                                 "    def Xform \"other\"\n    {\n    }\n}\n") });
    SceneGraftMemo memo;
    std::vector<SceneUnmappedLink> unmapped;
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(graft(graftOntoShot({ input }, { graftOf(0, "/World/geo", "/Shot/geo"), graftOf(0, "/World/looks", "/Shot/mtl") }), &memo, NULL, &unmapped));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(PXR_NS::SdfPath("/Shot/mtl/M"), boundMaterial(stage, "/Shot/geo"));
    std::vector<PXR_NS::SdfPath> targets;
    stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/mtl/M")).GetRelationship(PXR_NS::TfToken("user")).GetTargets(&targets);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/Shot/geo") }), targets);
    targets.clear();
    stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/geo")).GetRelationship(PXR_NS::TfToken("back")).GetTargets(&targets);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/Shot/geo") }), targets);

    ASSERT_EQ(1u, unmapped.size());
    EXPECT_EQ(0u, unmapped[0].inputIndex);
    EXPECT_EQ("/Shot/geo.away", unmapped[0].propertyPath);
    EXPECT_EQ("/World/other", unmapped[0].targetPath);
    targets.clear();
    stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/geo")).GetRelationship(PXR_NS::TfToken("away")).GetTargets(&targets);
    EXPECT_TRUE(targets.empty());
}

TEST(SceneReparentTest, GraftPrimsKeepingUnmappedTargetsAuthorsThemAsGiven)
{
    const ScenePayload input = stack({ makeLayer("def Xform \"World\"\n{\n"
                                                 "    def Xform \"geo\"\n    {\n"
                                                 "        rel mixed = [</World/geo>, </World/other/X>, </World/looks/M>]\n    }\n"
                                                 "    def Scope \"looks\"\n    {\n        def Material \"M\"\n        {\n        }\n    }\n"
                                                 "    def Xform \"other\"\n    {\n    }\n}\n") });
    SceneGraftMemo memo;
    SceneGraftPrimsArgs args = graftOntoShot({ input }, { graftOf(0, "/World/geo", "/Shot/geo"), graftOf(0, "/World/looks", "/Shot/mtl") });
    args.keepUnmappedTargets = true;
    std::vector<SceneUnmappedLink> unmapped;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(graft(args, &memo, NULL, &unmapped));

    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(unmapped.empty());
    std::vector<PXR_NS::SdfPath> targets;
    stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/geo")).GetRelationship(PXR_NS::TfToken("mixed")).GetTargets(&targets);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/Shot/geo"), PXR_NS::SdfPath("/World/other/X"), PXR_NS::SdfPath("/Shot/mtl/M") }), targets);

    // Turning the option off on the same memo authors the graft without them again.
    args.keepUnmappedTargets = false;
    stage = SceneOps::compose(graft(args, &memo, NULL, &unmapped));
    ASSERT_TRUE(static_cast<bool>(stage));
    ASSERT_EQ(1u, unmapped.size());
    EXPECT_EQ("/World/other/X", unmapped[0].targetPath);
    targets.clear();
    stage->GetPrimAtPath(PXR_NS::SdfPath("/Shot/geo")).GetRelationship(PXR_NS::TfToken("mixed")).GetTargets(&targets);
    EXPECT_EQ(std::vector<PXR_NS::SdfPath>({ PXR_NS::SdfPath("/Shot/geo"), PXR_NS::SdfPath("/Shot/mtl/M") }), targets);
}

TEST(SceneReparentTest, GraftPrimsRejectsTheAbsoluteRoot)
{
    SceneGraftMemo memo;
    ScenePayload output;
    std::string error;

    EXPECT_FALSE(SceneOps::graftPrims(graftOntoShot({ stack({ makeLayer(kCard) }) }, { graftOf(0, "/", "/Shot/All") }), &memo, &output, NULL, NULL, &error));
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_FALSE(SceneOps::graftPrims(graftOntoShot({ stack({ makeLayer(kCard) }) }, { graftOf(1, "/Card1", "/Shot/Card") }), &memo, &output, NULL, NULL, &error));
    EXPECT_FALSE(error.empty());
}

class ScenePathMappingTest
    : public BaseTest {
};

TEST_F(ScenePathMappingTest, EveryInputMapsInGraftModeAndInputZeroAloneInWrapMode)
{
    NodePtr xform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(bool(xform));
    KnobString* primPath = dynamic_cast<KnobString*>(xform->getKnobByName(kSceneParamPrimPath).get());
    KnobString* wrapName = dynamic_cast<KnobString*>(xform->getKnobByName(kSceneReparentParamWrapName).get());
    KnobChoice* mode = dynamic_cast<KnobChoice*>(xform->getKnobByName(kSceneReparentParamMode).get());
    ASSERT_TRUE(primPath != nullptr);
    ASSERT_TRUE(wrapName != nullptr);
    ASSERT_TRUE(mode != nullptr);
    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(xform->getEffectInstance().get());
    ASSERT_TRUE(mapping != nullptr);

    mode->setValue((int)eSceneReparentModeGraft);
    primPath->setValue(std::string("/Grp"));
    EXPECT_EQ(std::string("/Grp"), mapping->getDefinedPrimPath());
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(std::string("/Box/Geo"), mapping->mapToInputPath(i, "/Grp/Box/Geo")) << i;
        EXPECT_EQ(std::string(), mapping->mapToInputPath(i, "/Grp")) << i;
        EXPECT_EQ(std::string(), mapping->mapToInputPath(i, "/Other/Box")) << i;
        EXPECT_TRUE(mapping->contributesFromInput(i)) << i;
    }

    mode->setValue((int)eSceneReparentModeWrap);
    primPath->setValue(std::string("/World/Box"));
    wrapName->setValue(std::string("Wrap1"));
    EXPECT_EQ(std::string("/World/Wrap1"), mapping->getDefinedPrimPath());
    EXPECT_EQ(std::string("/World/Box/Geo"), mapping->mapToInputPath(0, "/World/Wrap1/Box/Geo"));
    EXPECT_EQ(std::string("/World/Ball"), mapping->mapToInputPath(0, "/World/Ball"));
    for (int i = 1; i < 3; ++i) {
        EXPECT_EQ(std::string(), mapping->mapToInputPath(i, "/World/Wrap1/Box/Geo")) << i;
        EXPECT_EQ(std::string(), mapping->mapToInputPath(i, "/World/Ball")) << i;
        EXPECT_FALSE(mapping->contributesFromInput(i)) << i;
    }
    EXPECT_TRUE(mapping->contributesFromInput(0));
}
