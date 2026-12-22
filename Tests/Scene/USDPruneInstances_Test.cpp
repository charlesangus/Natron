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
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<std::int64_t> Ids;
typedef std::vector<bool> Mask;
typedef std::vector<std::string> Texts;

const char* const kDeactivate = "deactivate";
const char* const kHide = "hide";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

// The scene the tests prune: five instances of a prototype outside their instancer, whose body
// ends in properties, a mesh, a light and a prim no instance uses.
std::string
sceneOf(const std::string& properties)
{
    return "def Xform \"World\"\n{\n"
           "    def PointInstancer \"inst\"\n    {\n"
           "        rel prototypes = </World/Protos/Ball>\n"
           "        point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0)]\n"
        + properties
        + "    }\n"
          "    def Scope \"Protos\"\n    {\n        def Sphere \"Ball\"\n        {\n        }\n        def Sphere \"Unused\"\n        {\n        }\n    }\n"
          "    def Mesh \"Box\"\n    {\n    }\n"
          "    def SphereLight \"Key\"\n    {\n    }\n}\n";
}

const char* const kFive = "        int[] protoIndices = [0, 0, 0, 0, 0]\n";

// Two instances at frame 1, and a third born at frame 2.
const char* const kBorn = "        int[] protoIndices.timeSamples = { 1: [0, 0], 2: [0, 0, 0] }\n"
                          "        int64[] ids.timeSamples = { 1: [5, 6], 2: [5, 6, 7] }\n";

PXR_NS::UsdGeomPointInstancer
instancerOf(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));

    EXPECT_TRUE(bool(instancer));

    return instancer;
}

Mask
maskAt(const PXR_NS::UsdStageRefPtr& stage,
       const char* path,
       double time = 1.)
{
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    return instancer ? instancer.ComputeMaskAtTime(PXR_NS::UsdTimeCode(time)) : Mask();
}

Mask
maskAt(const PXR_NS::UsdStageRefPtr& stage,
       double time = 1.)
{
    return instancerOf(stage).ComputeMaskAtTime(PXR_NS::UsdTimeCode(time));
}

Ids
invisibleAt(const PXR_NS::UsdStageRefPtr& stage,
            double time = 1.)
{
    PXR_NS::VtInt64Array ids;
    instancerOf(stage).GetInvisibleIdsAttr().Get(&ids, PXR_NS::UsdTimeCode(time));

    return Ids(ids.cbegin(), ids.cend());
}

Ids
inactiveIds(const PXR_NS::UsdStageRefPtr& stage)
{
    PXR_NS::SdfInt64ListOp ids;
    instancerOf(stage).GetPrim().GetMetadata(PXR_NS::UsdGeomTokens->inactiveIds, &ids);

    return ids.GetExplicitItems();
}

Texts
inactivePrims(const PXR_NS::UsdStageRefPtr& stage)
{
    Texts paths;

    for (const PXR_NS::UsdPrim& prim : stage->TraverseAll()) {
        if (!prim.IsActive()) {
            paths.push_back(prim.GetPath().GetString());
        }
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}

bool
isVisible(const PXR_NS::UsdStageRefPtr& stage,
          const char* path)
{
    const PXR_NS::UsdGeomImageable imageable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    EXPECT_TRUE(bool(imageable)) << path;

    return imageable && (imageable.ComputeVisibility(PXR_NS::UsdTimeCode(1.)) != PXR_NS::UsdGeomTokens->invisible);
}

const PXR_NS::SdfLayer*
topLayer(const ScenePayload& payload)
{
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);

    return layers.empty() ? 0 : layers.back().layer.operator->();
}

// The message on node: its type, or -1 for none, and its text.
std::pair<int, std::string>
messageOf(const NodePtr& node)
{
    if (!node->hasPersistentMessage()) {
        return std::make_pair(-1, std::string());
    }
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return std::make_pair(type, message.toStdString());
}

const std::pair<int, std::string> kNoMessage(-1, std::string());

std::pair<int, std::string>
warning(const std::string& text)
{
    return std::make_pair((int)eMessageTypeWarning, text);
}
// A point instancer of three instances named name, drawing the prims targets name.
std::string
instancerBody(const std::string& name,
              const std::string& targets,
              const std::string& indent)
{
    return indent + "def PointInstancer \"" + name + "\"\n" + indent + "{\n"
        + indent + "    rel prototypes = [" + targets + "]\n"
        + indent + "    point3f[] positions = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]\n"
        + indent + "    int[] protoIndices = [0, 0, 0]\n"
        + indent + "}\n";
}

// /World/outer draws /World/Protos/Holder, which holds /World/Protos/Holder/inner. What inner draws
// is innerTargets; /World/Far holds a leaf and a prim nothing draws.
std::string
nestedScene(const std::string& innerTargets,
            const std::string& extra = std::string())
{
    return "def Xform \"World\"\n{\n"
        + instancerBody("outer", "</World/Protos/Holder>", "    ")
        + "    def Scope \"Protos\"\n    {\n        def Scope \"Holder\"\n        {\n"
        + instancerBody("inner", innerTargets, "            ")
        + "        }\n    }\n"
          "    def Scope \"Far\"\n    {\n        def Sphere \"Leaf\"\n        {\n        }\n"
          "        def Sphere \"Spare\"\n        {\n        }\n    }\n"
        + extra
        + "    def Mesh \"Box\"\n    {\n    }\n}\n";
}

} // anonymous namespace

class USDPruneInstancesTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        std::error_code ignored;
        for (const std::filesystem::path& file : _files) {
            std::filesystem::remove(file, ignored);
        }

        BaseTest::TearDown();
    }

    // A USDRead of a file holding body.
    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_prune_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    NodePtr prune(const NodePtr& input,
                  const std::string& pattern,
                  const char* mode,
                  bool isolate = false)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDPruneParamPrimPattern, pattern);
        KnobChoice* modeKnob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDPruneParamMode).get());
        EXPECT_TRUE(modeKnob != NULL);
        if (modeKnob) {
            modeKnob->setValueFromID(mode, 0);
        }
        setBool(node, kUSDPruneParamPruneUnselected, isolate);
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        ASSERT_TRUE(bool(range));
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    static ScenePayload evaluate(const NodePtr& node,
                                 const SceneEvaluationContext& context = SceneEvaluationContext())
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error))
            << error;

        return payload;
    }

    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node)
    {
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));

        EXPECT_TRUE(bool(stage));

        return stage;
    }

    // The error evaluating node gives, which its message has to repeat.
    static std::string errorOf(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
        EXPECT_EQ((int)eMessageTypeError, messageOf(node).first);

        return messageOf(node).second;
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDPruneInstancesTest, DeactivateRemovesTheNamedInstances)
{
    NodePtr node = prune(readUsda(sceneOf(kFive)), "/World/inst<1 3>", kDeactivate);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Mask({ true, false, true, false, true }), maskAt(stage));
    EXPECT_EQ(Texts(), inactivePrims(stage));
    EXPECT_FALSE(instancerOf(stage).GetInvisibleIdsAttr().HasAuthoredValue());
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDPruneInstancesTest, HideAddsToWhatTheInputHides)
{
    NodePtr node = prune(readUsda(sceneOf(std::string(kFive) + "        int64[] invisibleIds = [0]\n")), "/World/inst<1 3>", kHide);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 0, 1, 3 }), invisibleAt(stage));
    EXPECT_EQ(Mask({ false, false, true, false, true }), maskAt(stage));
    EXPECT_EQ(Ids(), inactiveIds(stage));
}

TEST_F(USDPruneInstancesTest, HideAddsToEveryFrameOfAnAnimatedInput)
{
    setProjectRange(1, 3);
    NodePtr node = prune(readUsda(sceneOf(std::string(kFive) + "        int64[] invisibleIds.timeSamples = { 1: [0], 3: [4] }\n")), "/World/inst<1>", kHide);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 0, 1 }), invisibleAt(stage, 1.));
    EXPECT_EQ(Ids({ 0, 1 }), invisibleAt(stage, 2.));
    EXPECT_EQ(Ids({ 1, 4 }), invisibleAt(stage, 3.));
}

TEST_F(USDPruneInstancesTest, IndicesBecomeTheAuthoredIds)
{
    NodePtr input = readUsda(sceneOf(std::string(kFive) + "        int64[] ids = [10, 11, 12, 13, 14]\n"));
    PXR_NS::UsdStageRefPtr stage = composed(prune(input, "/World/inst<1>", kDeactivate));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 11 }), inactiveIds(stage));
    stage = composed(prune(input, "/World/inst<1>", kHide));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 11 }), invisibleAt(stage));
}

TEST_F(USDPruneInstancesTest, PrimsAndInstancesArePrunedTogether)
{
    NodePtr input = readUsda(sceneOf(kFive));
    PXR_NS::UsdStageRefPtr stage = composed(prune(input, "/World/Box /World/inst<2>", kDeactivate));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box" }), inactivePrims(stage));
    EXPECT_EQ(Mask({ true, true, false, true, true }), maskAt(stage));

    stage = composed(prune(input, "/World/inst<2> /World/Box", kHide));
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(isVisible(stage, "/World/Box"));
    EXPECT_TRUE(isVisible(stage, "/World/inst"));
    EXPECT_EQ(Mask({ true, true, false, true, true }), maskAt(stage));
}

TEST_F(USDPruneInstancesTest, AStarPrunesInstancesBornLater)
{
    setProjectRange(1, 3);
    NodePtr input = readUsda(sceneOf(kBorn));
    PXR_NS::UsdStageRefPtr stage = composed(prune(input, "/World/inst<*>", kHide));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 5, 6 }), invisibleAt(stage, 1.));
    EXPECT_EQ(Ids({ 5, 6, 7 }), invisibleAt(stage, 2.));
    EXPECT_EQ(Ids({ 5, 6, 7 }), invisibleAt(stage, 3.));

    stage = composed(prune(input, "/World/inst<*>", kDeactivate));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 5, 6, 7 }), inactiveIds(stage));
    EXPECT_EQ(Mask({ false, false, false }), maskAt(stage, 2.));

    // An index names the instance of the first frame only.
    stage = composed(prune(input, "/World/inst<1>", kDeactivate));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Mask({ true, false, true }), maskAt(stage, 2.));
}

TEST_F(USDPruneInstancesTest, TheLayerFollowsTheProjectRange)
{
    setProjectRange(1, 1);
    NodePtr node = prune(readUsda(sceneOf(kBorn)), "/World/inst<*>", kDeactivate);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 5, 6 }), inactiveIds(stage));

    setProjectRange(1, 2);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 5, 6, 7 }), inactiveIds(stage));
}

TEST_F(USDPruneInstancesTest, TheLayerFollowsWhatTheInputHides)
{
    NodePtr first = prune(readUsda(sceneOf(kFive)), "/World/inst<0>", kHide);
    NodePtr second = prune(first, "/World/inst<1>", kHide);
    PXR_NS::UsdStageRefPtr stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 0, 1 }), invisibleAt(stage));

    setString(first, kUSDPruneParamPrimPattern, "/World/inst<4>");
    stage = composed(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 1, 4 }), invisibleAt(stage));
}

TEST_F(USDPruneInstancesTest, BadEntriesAreErrors)
{
    NodePtr node = prune(readUsda(sceneOf(kFive)), "/World/Box<0>", kDeactivate);
    EXPECT_EQ("/World/Box is not a point instancer, so /World/Box<...> selects no instance. To select the prim itself, leave out the <...>.",
              errorOf(node));
    setString(node, kUSDPruneParamPrimPattern, "/World/inst<1,3>");
    EXPECT_EQ("/World/inst<1,3> separates its instances with commas. Use spaces instead: /World/inst<1 3>.", errorOf(node));
    setString(node, kUSDPruneParamPrimPattern, "/World/* - /World/inst<1>");
    EXPECT_NE(std::string::npos, errorOf(node).find("joined to a set operator"));

    setString(node, kUSDPruneParamPrimPattern, "/World/inst<1>");
    EXPECT_EQ(Mask({ true, false, true, true, true }), maskAt(composed(node)));
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDPruneInstancesTest, SquareBracketsMatchPrimNames)
{
    std::string boxes;
    for (int i = 0; i < 5; ++i) {
        boxes += "    def Mesh \"Box" + std::to_string(i) + "\"\n    {\n    }\n";
    }
    NodePtr input = readUsda("def Xform \"World\"\n{\n" + boxes + "}\n");
    NodePtr node = prune(input, "/World/Box[0-3]", kDeactivate);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box0", "/World/Box1", "/World/Box2", "/World/Box3" }), inactivePrims(stage));
    EXPECT_EQ(kNoMessage, messageOf(node));

    stage = composed(prune(input, "/World/Box[13] /World/Box4", kDeactivate));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box1", "/World/Box3", "/World/Box4" }), inactivePrims(stage));
}

TEST_F(USDPruneInstancesTest, SelectingNothingPassesTheInputThroughWithAWarning)
{
    NodePtr input = readUsda(sceneOf(kFive));
    const ScenePayload upstream = evaluate(input);
    NodePtr node = prune(input, "/World/inst<9>", kDeactivate);
    EXPECT_TRUE(evaluate(node).isSameStack(upstream));
    EXPECT_EQ(warning("/World/inst does not have these instances: 9. Its instances are numbered 0 to 4.\nThe scene is passed through unchanged."), messageOf(node));

    setString(node, kUSDPruneParamPrimPattern, "/World/Nowhere /World/none<*>");
    EXPECT_TRUE(evaluate(node).isSameStack(upstream));
    EXPECT_EQ(warning("The prim pattern \"/World/Nowhere\" matches no prim; the scene is passed through unchanged.\n"
                      "No loaded prim is at /World/none, so none of its instances is selected."),
              messageOf(node));
}

TEST_F(USDPruneInstancesTest, WhatSelectsNothingBesideAPrunedInstanceIsAWarning)
{
    NodePtr node = prune(readUsda(sceneOf(kFive)), "/World/Nowhere /World/inst<1 9>", kDeactivate);
    const std::pair<int, std::string> expected = warning("The prim pattern \"/World/Nowhere\" matches no prim; only the instances are pruned.\n"
                                                         "/World/inst does not have these instances: 9. Its instances are numbered 0 to 4.");
    const ScenePayload rendered = evaluate(node);
    EXPECT_EQ(Mask({ true, false, true, true, true }), maskAt(SceneOps::compose(rendered)));
    EXPECT_EQ(expected, messageOf(node));

    // What was read is remembered with its warnings.
    node->clearPersistentMessage(false);
    const ScenePayload viewed = evaluate(node, SceneEvaluationContext(SceneEvaluationContext::makeId(), SceneLoadSetPtr()));
    EXPECT_EQ(topLayer(rendered), topLayer(viewed));
    EXPECT_EQ(expected, messageOf(node));
}

TEST_F(USDPruneInstancesTest, AnUnloadedInstancerIsNoMatchUntilItsPayloadLoads)
{
    NodePtr node = prune(readUsda("def Xform \"World\"\n{\n    def \"Lazy\" (\n        prepend payload = </Lib>\n    )\n    {\n    }\n}\n"
                                  "def Xform \"Lib\"\n{\n    def PointInstancer \"inst\"\n    {\n        int[] protoIndices = [0, 0]\n    }\n}\n"),
                         "/World/Lazy/inst<1>", kDeactivate);
    const SceneLoadSetPtr unloaded = std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>({ { "/World/Lazy", SceneLoadSet::eRuleNone } }));
    const SceneLoadReachPtr reach = std::make_shared<SceneLoadReach>();
    evaluate(node, SceneEvaluationContext(SceneEvaluationContext::makeId(), unloaded, reach));
    EXPECT_EQ(warning("No loaded prim is at /World/Lazy/inst, so none of its instances is selected.\nThe scene is passed through unchanged."), messageOf(node));
    const Texts prefixes = reach->getPrefixes();
    EXPECT_EQ(1, std::count(prefixes.begin(), prefixes.end(), "/World/Lazy"));

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Lazy/inst")));
    ASSERT_TRUE(bool(instancer));
    EXPECT_EQ(Mask({ true, false }), instancer.ComputeMaskAtTime(PXR_NS::UsdTimeCode(1.)));
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDPruneInstancesTest, IsolatingKeepsTheInstanceItsInstancerAndItsPrototypes)
{
    NodePtr input = readUsda(sceneOf(kFive));
    NodePtr node = prune(input, "/World/inst<2>", kDeactivate, true);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Mask({ false, false, true, false, false }), maskAt(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Protos/Unused" }), inactivePrims(stage));
    EXPECT_EQ(kNoMessage, messageOf(node));

    setBool(node, kUSDPruneParamKeepLights, false);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Key", "/World/Protos/Unused" }), inactivePrims(stage));

    stage = composed(prune(input, "/World/inst<2>", kHide, true));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 0, 1, 3, 4 }), invisibleAt(stage));
    EXPECT_FALSE(isVisible(stage, "/World/Box"));
    EXPECT_FALSE(isVisible(stage, "/World/Protos/Unused"));
    EXPECT_TRUE(isVisible(stage, "/World/Protos/Ball"));
    EXPECT_TRUE(isVisible(stage, "/World/Key"));
}

TEST_F(USDPruneInstancesTest, IsolatingUnitesPrimsAndInstances)
{
    NodePtr input = readUsda(sceneOf(kFive));
    PXR_NS::UsdStageRefPtr stage = composed(prune(input, "/World/Box /World/inst<2>", kDeactivate, true));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Mask({ false, false, true, false, false }), maskAt(stage));
    EXPECT_EQ(Texts({ "/World/Protos/Unused" }), inactivePrims(stage));

    // A plain match keeps the instancer with all its instances.
    for (const char* pattern : { "/World/inst /World/inst<2>", "/World /World/inst<2>", "/World/inst<*>" }) {
        stage = composed(prune(input, pattern, kDeactivate, true));
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Mask(), maskAt(stage)) << pattern;
        EXPECT_TRUE(instancerOf(stage).GetPrim().IsActive()) << pattern;
    }
}

TEST_F(USDPruneInstancesTest, IsolatingPrunesInstancesBornLater)
{
    setProjectRange(1, 3);
    NodePtr input = readUsda(sceneOf(kBorn));
    PXR_NS::UsdStageRefPtr stage = composed(prune(input, "/World/inst<0>", kHide, true));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 6 }), invisibleAt(stage, 1.));
    EXPECT_EQ(Ids({ 6, 7 }), invisibleAt(stage, 2.));

    stage = composed(prune(input, "/World/inst<0>", kDeactivate, true));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids({ 6, 7 }), inactiveIds(stage));
}

TEST_F(USDPruneInstancesTest, APlainMatchKeepsAnInstancerWholeWhateverTheProjectRange)
{
    setProjectRange(1, 1);
    NodePtr node = prune(readUsda(sceneOf(kBorn)), "/World/Box /World/inst /World/inst<0 1>", kDeactivate, true);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids(), inactiveIds(stage));

    // The instance born at frame 2 is unselected, and is there to prune only now.
    setProjectRange(1, 2);
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Ids(), inactiveIds(stage));
}

TEST_F(USDPruneInstancesTest, IsolatingAnInstanceTheInstancerLacksKeepsNothingOfIt)
{
    NodePtr node = prune(readUsda(sceneOf(kFive)), "/World/inst<9>", kDeactivate, true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Protos", "/World/inst" }), inactivePrims(stage));
    EXPECT_EQ(warning("/World/inst does not have these instances: 9. Its instances are numbered 0 to 4."), messageOf(node));
}

TEST_F(USDPruneInstancesTest, ASecondIsolateOfTheSameInputGivesTheSameLayer)
{
    NodePtr node = prune(readUsda(sceneOf(kFive)), "/World/Box /World/inst<2>", kDeactivate, true);
    const ScenePayload rendered = evaluate(node);
    const U64 queries = std::dynamic_pointer_cast<USDPrune>(node->getEffectInstance())->getPatternQueryCount();
    const ScenePayload viewed = evaluate(node, SceneEvaluationContext(SceneEvaluationContext::makeId(), SceneLoadSetPtr()));
    EXPECT_EQ(topLayer(rendered), topLayer(viewed));
    EXPECT_EQ(queries, std::dynamic_pointer_cast<USDPrune>(node->getEffectInstance())->getPatternQueryCount());
}

TEST_F(USDPruneInstancesTest, IsolatingFollowsAKeptPrototypesOwnPrototypes)
{
    NodePtr node = prune(readUsda(nestedScene("</World/Far/Leaf>")), "/World/outer<1>", kDeactivate, true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Far/Spare" }), inactivePrims(stage));
    EXPECT_EQ(Mask({ false, true, false }), maskAt(stage, "/World/outer"));
    EXPECT_EQ(Mask(), maskAt(stage, "/World/Protos/Holder/inner"));
    EXPECT_EQ(kNoMessage, messageOf(node));
}

TEST_F(USDPruneInstancesTest, IsolatingFollowsThreeLevels)
{
    const std::string extra = "    def Scope \"Deep\"\n    {\n        def Scope \"Holder\"\n        {\n"
        + instancerBody("innermost", "</World/Far/Leaf>", "            ")
        + "        }\n        def Sphere \"Spare\"\n        {\n        }\n    }\n";
    NodePtr node = prune(readUsda(nestedScene("</World/Deep/Holder>", extra)), "/World/outer<0>", kDeactivate, true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Deep/Spare", "/World/Far/Spare" }), inactivePrims(stage));
}

TEST_F(USDPruneInstancesTest, IsolatingEndsOnAPrototypeCycle)
{
    const std::string extra = "    def Scope \"Loop\"\n    {\n"
        + instancerBody("again", "</World/Protos/Holder>", "        ")
        + "    }\n";
    NodePtr node = prune(readUsda(nestedScene("</World/Loop>", extra)), "/World/outer<0>", kDeactivate, true);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Far" }), inactivePrims(stage));
}

TEST_F(USDPruneInstancesTest, IsolatingEndsOnAnInstancerDrawingItselfOrItsParent)
{
    const std::string rest = "    def Scope \"Far\"\n    {\n    }\n    def Mesh \"Box\"\n    {\n    }\n}\n";
    const std::string self = "def Xform \"World\"\n{\n    def Xform \"Sub\"\n    {\n" + instancerBody("up", "</World/Sub/up>", "        ") + "    }\n" + rest;
    const std::string parent = "def Xform \"World\"\n{\n    def Xform \"Sub\"\n    {\n" + instancerBody("up", "</World/Sub>", "        ") + "    }\n" + rest;
    for (const std::string& scene : { self, parent }) {
        NodePtr node = prune(readUsda(scene), "/World/Sub/up<0>", kDeactivate, true);
        const PXR_NS::UsdStageRefPtr stage = composed(node);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(Texts({ "/World/Box", "/World/Far" }), inactivePrims(stage));
        EXPECT_EQ(Mask({ true, false, false }), maskAt(stage, "/World/Sub/up"));
        EXPECT_EQ(kNoMessage, messageOf(node));
    }
}

TEST_F(USDPruneInstancesTest, IsolatingNoticesAChangedNestedPrototypesRelationship)
{
    NodePtr toLeaf = readUsda(nestedScene("</World/Far/Leaf>"));
    NodePtr toSpare = readUsda(nestedScene("</World/Far/Spare>"));
    NodePtr node = prune(toLeaf, "/World/outer<1>", kDeactivate, true);
    PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Far/Spare" }), inactivePrims(stage));

    node->disconnectInput(0);
    ASSERT_TRUE(node->connectInput(toSpare, 0));
    stage = composed(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(Texts({ "/World/Box", "/World/Far/Leaf" }), inactivePrims(stage));
}
