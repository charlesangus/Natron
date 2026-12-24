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

#include <pxr/usd/usd/primRange.h>

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

NATRON_NAMESPACE_USING

namespace {
KnobDouble*
getDoubleKnob(const NodePtr& node,
              const char* name)
{
    return dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
}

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
setOpinionOrder(const NodePtr& node,
                const char* id)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDMergeParamOpinionOrder).get());

    ASSERT_TRUE(knob != nullptr);
    knob->setValueFromID(id, 0);
}

PXR_NS::GfVec3d
worldTranslation(const PXR_NS::UsdStageRefPtr& stage,
                 const char* path)
{
    const PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    EXPECT_TRUE(bool(xformable)) << path;

    return xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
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

bool
isKnobEnabled(const NodePtr& node,
              const char* name)
{
    KnobIPtr knob = node->getKnobByName(name);

    EXPECT_TRUE(bool(knob)) << name;

    return knob && knob->isEnabled(0);
}

// The inactive prims of stage, sorted.
std::vector<std::string>
inactivePrims(const PXR_NS::UsdStageRefPtr& stage)
{
    std::vector<std::string> paths;

    for (const PXR_NS::UsdPrim& p : stage->TraverseAll()) {
        if (!p.IsActive()) {
            paths.push_back(p.GetPath().GetString());
        }
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}

PXR_NS::TfToken
visibilityOf(const PXR_NS::UsdStageRefPtr& stage,
             const char* path)
{
    const PXR_NS::UsdGeomImageable imageable(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    EXPECT_TRUE(bool(imageable)) << path;

    return imageable ? imageable.ComputeVisibility(PXR_NS::UsdTimeCode(1.)) : PXR_NS::TfToken();
}

// The layers of payload, weakest first.
std::vector<PXR_NS::SdfLayer*>
layersOf(const ScenePayload& payload)
{
    std::vector<PXR_NS::SdfLayer*> layers;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(payload)) {
        layers.push_back(entry.layer.operator->());
    }

    return layers;
}
// The context flags of payload's entries, weakest first.
std::vector<bool>
contextOf(const ScenePayload& payload)
{
    std::vector<bool> flags;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(payload)) {
        flags.push_back(entry.context);
    }

    return flags;
}

// payload with one fresh layer on top, defining a prim at path.
ScenePayload
stackPrim(const ScenePayload& payload,
          const char* path,
          U64 hash)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("context-test");

    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath(path))->SetSpecifier(PXR_NS::SdfSpecifierDef);

    return SceneOps::appendLayer(payload, layer, hash);
}
} // anonymous namespace

class USDMergePruneTest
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

    // A USDRead of a file holding body, below a header with the project's up axis and units.
    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_merge_prune_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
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

    // /World/{A/{a1,a2},B,C}
    NodePtr worldABC()
    {
        NodePtr a = prim("/A", PXR_NS::GfVec3d(0.), { prim("/a1", PXR_NS::GfVec3d(0.)), prim("/a2", PXR_NS::GfVec3d(0.)) });
        NodePtr b = prim("/B", PXR_NS::GfVec3d(0.));
        NodePtr c = prim("/C", PXR_NS::GfVec3d(0.));

        return prim("/World", PXR_NS::GfVec3d(0.), { a, b, c });
    }

    std::vector<std::filesystem::path> _files;

    static ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    // A USDXformPrim at path, moved by translate, with the roots of inputs grafted under it.
    NodePtr prim(const char* path,
                 const PXR_NS::GfVec3d& translate,
                 const std::vector<NodePtr>& inputs = std::vector<NodePtr>())
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kSceneParamPrimPath, path);
        for (int d = 0; d < 3; ++d) {
            getDoubleKnob(node, kSceneParamTranslate)->setValue(translate[d], ViewSpec::all(), d);
        }
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            EXPECT_TRUE(node->connectInput(inputs[i], (int)i)) << i;
        }

        return node;
    }

    NodePtr merge(const std::vector<NodePtr>& inputs)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));

        EXPECT_TRUE(bool(node));
        for (std::size_t i = 0; node && i < inputs.size(); ++i) {
            if (inputs[i]) {
                EXPECT_TRUE(node->connectInput(inputs[i], (int)i)) << i;
            }
        }

        return node;
    }

    NodePtr prune(const NodePtr& input,
                  const char* pattern,
                  const char* modeID)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDPruneParamPrimPattern, pattern);
        KnobChoice* mode = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDPruneParamMode).get());
        EXPECT_TRUE(mode != NULL);
        if (mode) {
            mode->setValueFromID(modeID, 0);
        }
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }
};

TEST_F(USDMergePruneTest, TheLastInputWinsAConflictingAttribute)
{
    NodePtr left = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    NodePtr right = prim("/Thing", PXR_NS::GfVec3d(0., 2., 0.));
    NodePtr other = prim("/Other", PXR_NS::GfVec3d(0., 0., 3.));
    ASSERT_TRUE(left && right && other);

    NodePtr leftThenRight = merge({ left, right, other });
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(leftThenRight));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 2., 0.), worldTranslation(stage, "/Thing"));
    // What only one input authors is there too.
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 3.), worldTranslation(stage, "/Other"));

    NodePtr rightThenLeft = merge({ right, left });
    stage = SceneOps::compose(evaluate(rightThenLeft));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslation(stage, "/Thing"));
}

// Two branches each move the same prim in Append mode, a merge joins them, and a third Append
// transform below the merge moves it again: its op order keeps both branches' ops, weakest
// first, so the prim lands where all three moves take it.
TEST_F(USDMergePruneTest, AnAppendTransformBelowAMergeKeepsBothBranchesOps)
{
    NodePtr source = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(source));
    auto transform = [this](const NodePtr& input, int dimension, double offset) {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDEditTransformParamPrimPattern, "/Thing");
            getDoubleKnob(node, kSceneParamTranslate)->setValue(offset, ViewSpec::all(), dimension);
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    };
    NodePtr up = transform(source, 1, 2.);
    NodePtr back = transform(source, 2, 3.);
    ASSERT_TRUE(up && back);
    NodePtr joined = merge({ up, back });
    ASSERT_TRUE(bool(joined));
    NodePtr along = transform(joined, 0, 10.);
    ASSERT_TRUE(bool(along));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(along));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(11., 2., 3.), worldTranslation(stage, "/Thing"));

    PXR_NS::VtTokenArray order;
    ASSERT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/Thing"))).GetXformOpOrderAttr().Get(&order));
    const auto indexOf = [&order](const NodePtr& node) {
        const PXR_NS::TfToken op("xformOp:transform:" + node->getScriptName_mt_safe());

        return std::find(order.begin(), order.end(), op) - order.begin();
    };
    const std::ptrdiff_t size = (std::ptrdiff_t)order.size();
    EXPECT_LT(indexOf(up), size);
    EXPECT_LT(indexOf(back), size);
    EXPECT_LT(indexOf(along), size);
    // The merge's weaker input's op comes first, and the node below the merge's last.
    EXPECT_LT(indexOf(up), indexOf(back));
    EXPECT_EQ(size - 1, indexOf(along));
}

TEST_F(USDMergePruneTest, ADiamondYieldsTheSharedSourceLayerOnce)
{
    NodePtr source = prim("/World", PXR_NS::GfVec3d(100., 0., 0.), { prim("/Child", PXR_NS::GfVec3d(0.)) });
    ASSERT_TRUE(bool(source));
    // Each branch moves a prim of its own: USD takes an op order from its strongest opinion alone,
    // so two branches moving the same prim would not both survive.
    auto move = [this, &source](const char* pattern, int dimension, double offset) {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDEditTransformParamPrimPattern, pattern);
            getDoubleKnob(node, kSceneParamTranslate)->setValue(offset, ViewSpec::all(), dimension);
            EXPECT_TRUE(node->connectInput(source, 0));
        }

        return node;
    };
    NodePtr lift = move("/World", 1, 5.);
    NodePtr push = move("/World/Child", 2, 1.);
    ASSERT_TRUE(lift && push);
    NodePtr node = merge({ lift, push });

    const ScenePayload sourceScene = evaluate(source);
    const ScenePayload output = evaluate(node);
    const std::vector<PXR_NS::SdfLayer*> sourceLayers = layersOf(sourceScene);
    const std::size_t shared = sourceLayers.size();
    ASSERT_LT(0u, shared);
    const std::vector<PXR_NS::SdfLayer*> layers = layersOf(output);
    ASSERT_EQ(shared + 2, layers.size());
    for (PXR_NS::SdfLayer* layer : sourceLayers) {
        EXPECT_EQ(1, std::count(layers.begin(), layers.end(), layer));
    }
    EXPECT_EQ(layersOf(evaluate(lift)).back(), layers[shared]);
    EXPECT_EQ(layersOf(evaluate(push)).back(), layers[shared + 1]);

    // The source stays under what each branch authored over it: both moves survive the union.
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(100., 5., 0.), worldTranslation(stage, "/World"));
    EXPECT_EQ(PXR_NS::GfVec3d(100., 5., 1.), worldTranslation(stage, "/World/Child"));

    // The same layers give the same stack.
    EXPECT_EQ(output.getStackHash(), evaluate(merge({ lift, push })).getStackHash());
}

TEST_F(USDMergePruneTest, OneInputPassesThroughAndNoneIsEmpty)
{
    NodePtr source = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(source));
    // Only input 2 is connected.
    NodePtr node = merge({ NodePtr(), NodePtr(), source });
    const ScenePayload input = evaluate(source);
    EXPECT_TRUE(evaluate(node).isSameStack(input));

    // The same source twice is the source.
    EXPECT_TRUE(evaluate(merge({ source, source })).isSameStack(input));

    EXPECT_TRUE(evaluate(merge({})).isEmpty());
    EXPECT_TRUE(USDMerge::mergeStacks({ ScenePayload(), ScenePayload() }).isEmpty());
}

// mergeStacks with lowerWins, called directly on evaluated payloads.
TEST_F(USDMergePruneTest, LowerWinsTakesAConflictingAttributeFromInputZero)
{
    NodePtr left = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    NodePtr right = prim("/Thing", PXR_NS::GfVec3d(0., 2., 0.));
    NodePtr other = prim("/Other", PXR_NS::GfVec3d(0., 0., 3.));
    ASSERT_TRUE(left && right && other);
    const std::vector<ScenePayload> inputs = { evaluate(left), evaluate(right), evaluate(other) };

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(USDMerge::mergeStacks(inputs, true));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslation(stage, "/Thing"));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 3.), worldTranslation(stage, "/Other"));

    // The default is the higher input winning.
    stage = SceneOps::compose(USDMerge::mergeStacks(inputs));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 2., 0.), worldTranslation(stage, "/Thing"));
}

TEST_F(USDMergePruneTest, LowerWinsKeepsADiamondsSharedLayerOnceUnderBothBranches)
{
    NodePtr source = prim("/World", PXR_NS::GfVec3d(100., 0., 0.), { prim("/Child", PXR_NS::GfVec3d(0.)) });
    ASSERT_TRUE(bool(source));
    auto move = [this, &source](const char* pattern, int dimension, double offset) {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDEditTransformParamPrimPattern, pattern);
            getDoubleKnob(node, kSceneParamTranslate)->setValue(offset, ViewSpec::all(), dimension);
            EXPECT_TRUE(node->connectInput(source, 0));
        }

        return node;
    };
    NodePtr lift = move("/World", 1, 5.);
    NodePtr push = move("/World/Child", 2, 1.);
    ASSERT_TRUE(lift && push);

    const std::vector<PXR_NS::SdfLayer*> sourceLayers = layersOf(evaluate(source));
    const std::size_t shared = sourceLayers.size();
    ASSERT_LT(0u, shared);
    const ScenePayload output = USDMerge::mergeStacks({ evaluate(lift), evaluate(push) }, true);
    const std::vector<PXR_NS::SdfLayer*> layers = layersOf(output);
    ASSERT_EQ(shared + 2, layers.size());
    for (PXR_NS::SdfLayer* layer : sourceLayers) {
        EXPECT_EQ(1, std::count(layers.begin(), layers.end(), layer));
    }
    // The walk starts at the last input, so its branch layer is the weaker of the two.
    EXPECT_EQ(layersOf(evaluate(push)).back(), layers[shared]);
    EXPECT_EQ(layersOf(evaluate(lift)).back(), layers[shared + 1]);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(100., 5., 0.), worldTranslation(stage, "/World"));
    EXPECT_EQ(PXR_NS::GfVec3d(100., 5., 1.), worldTranslation(stage, "/World/Child"));
}

TEST_F(USDMergePruneTest, LowerWinsPassesASingleInputThrough)
{
    NodePtr source = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(source));
    const ScenePayload input = evaluate(source);

    for (const bool lowerWins : { false, true }) {
        EXPECT_TRUE(USDMerge::mergeStacks({ input }, lowerWins).isSameStack(input)) << lowerWins;
        EXPECT_TRUE(USDMerge::mergeStacks({ ScenePayload(), input, ScenePayload() }, lowerWins).isSameStack(input)) << lowerWins;
        EXPECT_TRUE(USDMerge::mergeStacks({ input, input }, lowerWins).isSameStack(input)) << lowerWins;
        EXPECT_TRUE(USDMerge::mergeStacks({ ScenePayload() }, lowerWins).isEmpty()) << lowerWins;
    }
}

TEST_F(USDMergePruneTest, TheOpinionOrderKnobDefaultsToHigherInputsWinning)
{
    NodePtr node = merge({});
    ASSERT_TRUE(bool(node));
    KnobChoice* order = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDMergeParamOpinionOrder).get());
    ASSERT_TRUE(order != nullptr);
    EXPECT_EQ(0, order->getValue());
    EXPECT_EQ("Opinion Order", order->getLabel());
}

// A branch brought back next to the scene it was taken from: the scene's xform on /Group beats
// the branch's, and the branch's new prim still comes through.
TEST_F(USDMergePruneTest, LowerInputsWinKeepsTheExistingXformAndTheNewPrims)
{
    NodePtr source = prim("/Group", PXR_NS::GfVec3d(1., 0., 0.));
    NodePtr branch = prim("/Group", PXR_NS::GfVec3d(0., 5., 0.), { prim("/New", PXR_NS::GfVec3d(0., 0., 2.)) });
    ASSERT_TRUE(source && branch);
    NodePtr node = merge({ source, branch });
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 5., 0.), worldTranslation(stage, "/Group"));

    setOpinionOrder(node, "lower");
    stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 0.), worldTranslation(stage, "/Group"));
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath("/Group/New"))));
    EXPECT_EQ(PXR_NS::GfVec3d(1., 0., 2.), worldTranslation(stage, "/Group/New"));
}

TEST_F(USDMergePruneTest, LowerInputsWinOrdersAnAppendTransformsOpsByTheNewStrength)
{
    NodePtr source = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(source));
    auto transform = [this](const NodePtr& input, int dimension, double offset) {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDEditTransformParamPrimPattern, "/Thing");
            getDoubleKnob(node, kSceneParamTranslate)->setValue(offset, ViewSpec::all(), dimension);
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    };
    NodePtr up = transform(source, 1, 2.);
    NodePtr back = transform(source, 2, 3.);
    ASSERT_TRUE(up && back);
    NodePtr joined = merge({ up, back });
    ASSERT_TRUE(bool(joined));
    setOpinionOrder(joined, "lower");
    NodePtr along = transform(joined, 0, 10.);
    ASSERT_TRUE(bool(along));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(along));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::GfVec3d(11., 2., 3.), worldTranslation(stage, "/Thing"));

    PXR_NS::VtTokenArray order;
    ASSERT_TRUE(PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/Thing"))).GetXformOpOrderAttr().Get(&order));
    const auto indexOf = [&order](const NodePtr& node) {
        const PXR_NS::TfToken op("xformOp:transform:" + node->getScriptName_mt_safe());

        return std::find(order.begin(), order.end(), op) - order.begin();
    };
    const std::ptrdiff_t size = (std::ptrdiff_t)order.size();
    EXPECT_LT(indexOf(up), size);
    EXPECT_LT(indexOf(back), size);
    // Input 0 is now the strongest, so its op comes after the weaker input 1's.
    EXPECT_LT(indexOf(back), indexOf(up));
    EXPECT_EQ(size - 1, indexOf(along));
}

TEST_F(USDMergePruneTest, ChangingTheOpinionOrderRecooksToADifferentStage)
{
    NodePtr left = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    NodePtr right = prim("/Thing", PXR_NS::GfVec3d(0., 2., 0.));
    ASSERT_TRUE(left && right);
    NodePtr node = merge({ left, right });
    ASSERT_TRUE(bool(node));

    const ScenePayload higher = evaluate(node);
    const U64 higherHash = node->getEffectInstance()->getHash();
    setOpinionOrder(node, "lower");
    const ScenePayload lower = evaluate(node);
    EXPECT_NE(higher.getStackHash(), lower.getStackHash());
    EXPECT_NE(higherHash, node->getEffectInstance()->getHash());
    setOpinionOrder(node, "higher");
    EXPECT_EQ(higher.getStackHash(), evaluate(node).getStackHash());
    EXPECT_EQ(higherHash, node->getEffectInstance()->getHash());
}

TEST_F(USDMergePruneTest, PrunedPrimsAreInactiveOnTheComposedStage)
{
    NodePtr leaf = prim("/Leaf", PXR_NS::GfVec3d(0.));
    NodePtr a = prim("/A", PXR_NS::GfVec3d(0.), { leaf });
    NodePtr b = prim("/B", PXR_NS::GfVec3d(0.));
    NodePtr world = prim("/World", PXR_NS::GfVec3d(0.), { a, b });
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/World/A", "deactivate");

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim pruned = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A"));
    ASSERT_TRUE(bool(pruned));
    EXPECT_FALSE(pruned.IsActive());
    std::vector<std::string> traversed;
    for (const PXR_NS::UsdPrim& p : stage->Traverse()) {
        traversed.push_back(p.GetPath().GetString());
    }
    EXPECT_EQ(std::vector<std::string>({ "/World", "/World/B" }), traversed);
    // The input is not edited.
    PXR_NS::UsdStageRefPtr input = SceneOps::compose(evaluate(world));
    EXPECT_TRUE(input->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).IsActive());

    // Wildcards name several prims.
    setString(node, kUSDPruneParamPrimPattern, "/World/*");
    stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).IsActive());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/B")).IsActive());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).IsActive());
}

TEST_F(USDMergePruneTest, HiddenPrimsStayOnTheStageInvisible)
{
    NodePtr leaf = prim("/Leaf", PXR_NS::GfVec3d(0.));
    NodePtr a = prim("/A", PXR_NS::GfVec3d(0.), { leaf });
    NodePtr world = prim("/World", PXR_NS::GfVec3d(0.), { a });
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/World/A", "hide");

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomImageable hidden(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")));
    ASSERT_TRUE(bool(hidden));
    EXPECT_TRUE(hidden.GetPrim().IsActive());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, hidden.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
    const PXR_NS::UsdGeomImageable leafPrim(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/Leaf")));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, leafPrim.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
    const PXR_NS::UsdGeomImageable shown(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, shown.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
}

TEST_F(USDMergePruneTest, ZeroMatchesWarnAndPassTheSceneThrough)
{
    NodePtr world = prim("/World", PXR_NS::GfVec3d(0.));
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/Nowhere", "deactivate");

    const ScenePayload input = evaluate(world);
    EXPECT_TRUE(evaluate(node).isSameStack(input));
    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Nowhere"))) << message.toStdString();

    setString(node, kUSDPruneParamPrimPattern, "/World");
    EXPECT_FALSE(evaluate(node).isSameStack(input));
    EXPECT_FALSE(node->hasPersistentMessage());

    // An empty pattern passes the scene through quietly.
    setString(node, kUSDPruneParamPrimPattern, " ");
    EXPECT_TRUE(evaluate(node).isSameStack(input));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDMergePruneTest, MarkContextFlagsEveryEntryAndMovesTheHash)
{
    PXR_NS::SdfLayerRefPtr base = SceneOps::createNodeLayer("context-base");
    base->SetDefaultPrim(PXR_NS::TfToken("World"));
    PXR_NS::SdfCreatePrimInLayer(base, PXR_NS::SdfPath("/World"))->SetSpecifier(PXR_NS::SdfSpecifierDef);
    const ScenePayload input = stackPrim(SceneOps::appendLayer(ScenePayload(), base, 0xba5eULL), "/World/Edit", 0xed17ULL);
    EXPECT_FALSE(SceneOps::hasContext(input));

    const ScenePayload marked = SceneOps::markContext(input);
    EXPECT_EQ(std::vector<bool>({ true, true }), contextOf(marked));
    EXPECT_TRUE(SceneOps::hasContext(marked));
    EXPECT_TRUE(marked.isSameStack(input));
    EXPECT_NE(input.getStackHash(), marked.getStackHash());
    EXPECT_TRUE(marked.getMetadata() == input.getMetadata());
    EXPECT_EQ(std::string("World"), marked.getMetadata().defaultPrim);

    // Marking twice changes nothing more.
    EXPECT_EQ(marked.getStackHash(), SceneOps::markContext(marked).getStackHash());

    EXPECT_TRUE(SceneOps::stripContext(marked).isEmpty());
    const ScenePayload edited = stackPrim(marked, "/World/After", 0xaf7eULL);
    EXPECT_EQ(std::vector<bool>({ true, true, false }), contextOf(edited));
    const ScenePayload stripped = SceneOps::stripContext(edited);
    ASSERT_EQ(1u, stripped.getNumLayers());
    EXPECT_EQ(SceneOps::getLayers(edited).back().layer, SceneOps::getLayers(stripped).front().layer);
}

TEST_F(USDMergePruneTest, AMergeKeepsAnUnbrokenBranchUnflagged)
{
    const ScenePayload broken = stackPrim(SceneOps::markContext(stackPrim(ScenePayload(), "/A", 0xaULL)), "/A/Edit", 0xaeULL);
    const ScenePayload unbroken = stackPrim(stackPrim(ScenePayload(), "/B", 0xbULL), "/B/Edit", 0xbeULL);

    EXPECT_EQ(std::vector<bool>({ true, false, false, false }), contextOf(USDMerge::mergeStacks({ broken, unbroken })));
    EXPECT_EQ(std::vector<bool>({ false, false, true, false }), contextOf(USDMerge::mergeStacks({ unbroken, broken })));
}

TEST_F(USDMergePruneTest, ALayerSharedWithAnUnbrokenInputComesOutUnflagged)
{
    const ScenePayload source = stackPrim(ScenePayload(), "/World", 0x5ULL);
    const ScenePayload broken = stackPrim(SceneOps::markContext(source), "/World/Lights", 0x1ULL);
    const ScenePayload unbroken = stackPrim(source, "/World/Props", 0x2ULL);

    for (const ScenePayload& merged : { USDMerge::mergeStacks({ broken, unbroken }), USDMerge::mergeStacks({ unbroken, broken }) }) {
        ASSERT_EQ(3u, merged.getNumLayers());
        EXPECT_EQ(std::vector<bool>({ false, false, false }), contextOf(merged));
        EXPECT_EQ(SceneOps::getLayers(source).front().layer, SceneOps::getLayers(merged).front().layer);
    }

    // Reached only through breaks, it stays context.
    const ScenePayload alsoBroken = stackPrim(SceneOps::markContext(source), "/World/Props", 0x2ULL);
    EXPECT_EQ(std::vector<bool>({ true, false, false }), contextOf(USDMerge::mergeStacks({ broken, alsoBroken })));
}

namespace {
SceneComponentPart
componentPart(SceneComponentPart::Part part,
              const char* variantSet = "",
              const char* variantName = "")
{
    SceneComponentPart result;

    result.part = part;
    result.variantSet = variantSet;
    result.variantName = variantName;

    return result;
}

std::vector<SceneComponentPart>
componentPartsOf(const ScenePayload& payload)
{
    std::vector<SceneComponentPart> parts;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(payload)) {
        parts.push_back(entry.componentPart);
    }

    return parts;
}
} // anonymous namespace

TEST_F(USDMergePruneTest, ComponentPartSurvivesMergeAndReparent)
{
    const SceneComponentPart geometry = componentPart(SceneComponentPart::eComponentPartGeometry, "lod", "high");
    const SceneComponentPart material = componentPart(SceneComponentPart::eComponentPartMaterial);
    const ScenePayload none;
    const ScenePayload a = SceneOps::tagComponentPart(stackPrim(stackPrim(none, "/A", 0xaULL), "/A/Geo", 0xa1ULL), geometry);
    const ScenePayload b = SceneOps::tagComponentPart(stackPrim(stackPrim(none, "/B", 0xbULL), "/B/Mat", 0xb1ULL), material);

    EXPECT_EQ(std::vector<SceneComponentPart>({ SceneComponentPart(), geometry }), componentPartsOf(a));

    const std::vector<SceneComponentPart> expected = { SceneComponentPart(), geometry, SceneComponentPart(), material };
    EXPECT_EQ(expected, componentPartsOf(USDMerge::mergeStacks({ a, b })));
    EXPECT_EQ(std::vector<SceneComponentPart>({ SceneComponentPart(), material, SceneComponentPart(), geometry }), componentPartsOf(USDMerge::mergeStacks({ a, b }, true)));

    EXPECT_EQ(componentPartsOf(SceneOps::markContext(a)), componentPartsOf(a));

    SceneReparentArgs args;
    args.inputs = { a, b };
    args.destinationPath = "/T1";
    args.destinationType = "Xform";
    args.ancestorType = "Xform";
    args.layerTag = "ComponentPartTest";
    SceneGraftMemo memo;
    ScenePayload grafted;
    std::string error;
    ASSERT_TRUE(SceneOps::reparentRoots(args, &memo, &grafted, NULL, NULL, &error)) << error;
    const std::vector<SceneComponentPart> untagged = componentPartsOf(grafted);
    for (const SceneComponentPart& part : untagged) {
        EXPECT_TRUE(part == SceneComponentPart());
    }

    const ScenePayload tagged = SceneOps::tagComponentPart(grafted, material);
    const std::vector<SceneComponentPart> parts = componentPartsOf(tagged);
    ASSERT_EQ(untagged.size(), parts.size());
    EXPECT_TRUE(parts.back() == material);
    EXPECT_TRUE(tagged.getMetadata() == grafted.getMetadata());
    ScenePayload again;
    ASSERT_TRUE(SceneOps::reparentRoots(args, &memo, &again, NULL, NULL, &error)) << error;
    EXPECT_TRUE(componentPartsOf(again).back() == SceneComponentPart());
}

TEST_F(USDMergePruneTest, ComponentPartChangesHash)
{
    const ScenePayload input = stackPrim(stackPrim(ScenePayload(), "/A", 0xaULL), "/A/Edit", 0xaeULL);
    const ScenePayload geometry = SceneOps::tagComponentPart(input, componentPart(SceneComponentPart::eComponentPartGeometry));
    const ScenePayload material = SceneOps::tagComponentPart(input, componentPart(SceneComponentPart::eComponentPartMaterial));
    const ScenePayload variant = SceneOps::tagComponentPart(input, componentPart(SceneComponentPart::eComponentPartGeometry, "lod", "high"));
    const ScenePayload otherVariant = SceneOps::tagComponentPart(input, componentPart(SceneComponentPart::eComponentPartGeometry, "lod", "low"));

    EXPECT_TRUE(geometry.isSameStack(input));
    const std::vector<U64> hashes = { input.getStackHash(), geometry.getStackHash(), material.getStackHash(), variant.getStackHash(), otherVariant.getStackHash() };
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        for (std::size_t j = i + 1; j < hashes.size(); ++j) {
            EXPECT_NE(hashes[i], hashes[j]) << i << " " << j;
        }
    }
    EXPECT_EQ(geometry.getStackHash(), SceneOps::tagComponentPart(geometry, componentPart(SceneComponentPart::eComponentPartGeometry)).getStackHash());
    EXPECT_EQ(input.getStackHash(), SceneOps::tagComponentPart(geometry, SceneComponentPart()).getStackHash());
}

TEST_F(USDMergePruneTest, EveryStackEntryNamesTheNodeThatAuthoredIt)
{
    NodePtr source = prim("/Thing", PXR_NS::GfVec3d(1., 0., 0.));
    ASSERT_TRUE(bool(source));
    NodePtr pruned = prune(source, "/Thing", "hide");
    ASSERT_TRUE(bool(pruned));
    NodePtr edit = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(bool(edit));
    setString(edit, kUSDEditTransformParamPrimPattern, "/Thing");
    ASSERT_TRUE(edit->connectInput(pruned, 0));

    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(evaluate(edit));
    ASSERT_GE(layers.size(), 3u);
    const std::vector<NodePtr> top = { source, pruned, edit };
    for (std::size_t i = 0; i < top.size(); ++i) {
        const SceneLayerEntry& entry = layers[layers.size() - top.size() + i];
        EXPECT_EQ(top[i], entry.author.lock()) << i;
        EXPECT_EQ(top[i]->getFullyQualifiedName(), entry.authorName) << i;
    }

    NodePtr other = prim("/Other", PXR_NS::GfVec3d(0., 1., 0.));
    ASSERT_TRUE(bool(other));
    NodePtr joined = merge({ edit, other });
    ASSERT_TRUE(bool(joined));
    const std::vector<SceneLayerEntry> merged = SceneOps::getLayers(evaluate(joined));
    for (const NodePtr& node : { source, pruned, edit, other }) {
        bool found = false;
        for (const SceneLayerEntry& entry : merged) {
            if (entry.author.lock() == node) {
                found = true;
                EXPECT_EQ(node->getFullyQualifiedName(), entry.authorName);
            }
        }
        EXPECT_TRUE(found) << node->getScriptName_mt_safe();
    }
}

TEST_F(USDMergePruneTest, PruneUnselectedDeactivatesTheHighestPrimsOffTheMatches)
{
    NodePtr world = worldABC();
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/World/A/a1", "deactivate");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    const ScenePayload output = evaluate(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World/A/a2", "/World/B", "/World/C" }), inactivePrims(stage));
    std::vector<std::string> traversed;
    for (const PXR_NS::UsdPrim& p : stage->Traverse()) {
        traversed.push_back(p.GetPath().GetString());
    }
    EXPECT_EQ(std::vector<std::string>({ "/World", "/World/A", "/World/A/a1" }), traversed);
    // Nothing is authored on the kept path.
    const std::vector<PXR_NS::SdfLayer*> layers = layersOf(output);
    ASSERT_FALSE(layers.empty());
    for (const char* path : { "/World", "/World/A", "/World/A/a1" }) {
        const PXR_NS::SdfPrimSpecHandle spec = layers.back()->GetPrimAtPath(PXR_NS::SdfPath(path));
        EXPECT_TRUE(!spec || !spec->HasActive()) << path;
    }

    // Off, the node prunes the match again.
    setBool(node, kUSDPruneParamPruneUnselected, false);
    stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World/A/a1" }), inactivePrims(stage));
}

TEST_F(USDMergePruneTest, PruneUnselectedInHideModeHidesTheHighestPrimsOffTheMatches)
{
    NodePtr world = worldABC();
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/World/A/a1", "hide");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    const ScenePayload output = evaluate(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(inactivePrims(stage).empty());
    for (const char* path : { "/World/A/a2", "/World/B", "/World/C" }) {
        EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, path)) << path;
    }
    for (const char* path : { "/World", "/World/A", "/World/A/a1" }) {
        EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, path)) << path;
    }
    const std::vector<PXR_NS::SdfLayer*> layers = layersOf(output);
    ASSERT_FALSE(layers.empty());
    for (const char* path : { "/World", "/World/A", "/World/A/a1" }) {
        EXPECT_FALSE(bool(layers.back()->GetAttributeAtPath(PXR_NS::SdfPath(path).AppendProperty(PXR_NS::UsdGeomTokens->visibility)))) << path;
    }

    setBool(node, kUSDPruneParamPruneUnselected, false);
    stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/A/a1"));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/A/a2"));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/B"));
}

TEST_F(USDMergePruneTest, PruneUnselectedKeepsTheInstanceHoldingAMatchWhole)
{
    NodePtr source = readUsda("class Xform \"Proto\"\n{\n    def Cube \"part\"\n    {\n    }\n    def Cube \"other\"\n    {\n    }\n}\n"
                              "def Xform \"World\"\n{\n"
                              "    def Xform \"Inst\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                              "    def Xform \"Other\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                              "    def Xform \"Plain\"\n    {\n    }\n}\n");
    ASSERT_TRUE(bool(source));
    NodePtr node = prune(source, "/World/Inst/part", "deactivate");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    // A plain path names a prim inside an instance in an evaluation that loads by rules.
    const SceneLoadSetPtr loadSet = std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>({ { "/World", SceneLoadSet::eRuleAll } }));
    ScenePayload output;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), SceneEvaluationContext(SceneEvaluationContext::makeId(), loadSet)), &output, &error))
        << error;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World/Other", "/World/Plain" }), inactivePrims(stage));
    const PXR_NS::UsdPrim instance = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Inst"));
    ASSERT_TRUE(bool(instance));
    EXPECT_TRUE(instance.IsInstance());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Inst/other")).IsActive());
}

TEST_F(USDMergePruneTest, PruneUnselectedKeepsTheInstanceHoldingAMatchWholeInARender)
{
    NodePtr source = readUsda("class Xform \"Proto\"\n{\n    def Cube \"part\"\n    {\n    }\n    def Cube \"other\"\n    {\n    }\n}\n"
                              "class Xform \"Rig\"\n{\n    def Camera \"cam\"\n    {\n    }\n}\n"
                              "def Xform \"World\"\n{\n"
                              "    def Xform \"Inst\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                              "    def Xform \"Other\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                              "    def Xform \"CamRig\" (\n        instanceable = true\n        prepend references = </Rig>\n    )\n    {\n    }\n"
                              "    def Xform \"Plain\"\n    {\n    }\n}\n");
    ASSERT_TRUE(bool(source));

    // A render searches inside instances, by a plain path and by a wildcard alike, and keeps the
    // instance holding a kept camera whole.
    for (const char* pattern : { "/World/Inst/part", "/World/Inst/p*" }) {
        NodePtr node = prune(source, pattern, "deactivate");
        ASSERT_TRUE(bool(node)) << pattern;
        setBool(node, kUSDPruneParamPruneUnselected, true);

        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
        ASSERT_TRUE(bool(stage)) << pattern;
        EXPECT_EQ(std::vector<std::string>({ "/World/Other", "/World/Plain" }), inactivePrims(stage)) << pattern;
        const PXR_NS::UsdPrim instance = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Inst"));
        ASSERT_TRUE(bool(instance)) << pattern;
        EXPECT_TRUE(instance.IsInstance()) << pattern;
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Inst/other")).IsActive()) << pattern;
        EXPECT_FALSE(node->hasPersistentMessage()) << pattern;

        setBool(node, kUSDPruneParamKeepCameras, false);
        stage = SceneOps::compose(evaluate(node));
        ASSERT_TRUE(bool(stage)) << pattern;
        EXPECT_EQ(std::vector<std::string>({ "/World/CamRig", "/World/Other", "/World/Plain" }), inactivePrims(stage)) << pattern;
    }
}

TEST_F(USDMergePruneTest, PruneUnselectedInHideModeHidesAPruneRootThatCannotBeDrawnOrWhatItHolds)
{
    NodePtr source = readUsda("class Xform \"Proto\"\n{\n    def Cube \"part\"\n    {\n    }\n}\n"
                              "def Xform \"World\"\n{\n"
                              "    def Cube \"keep\"\n    {\n    }\n"
                              "    def \"Typeless\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                              "    def \"Group\"\n    {\n        def Cube \"c\"\n        {\n        }\n    }\n"
                              "    def \"Bare\"\n    {\n    }\n}\n");
    ASSERT_TRUE(bool(source));
    NodePtr node = prune(source, "/World/keep", "hide");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    const ScenePayload output = evaluate(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(inactivePrims(stage).empty());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World/Group/c"));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, visibilityOf(stage, "/World/keep"));
    const std::vector<PXR_NS::SdfLayer*> layers = layersOf(output);
    ASSERT_FALSE(layers.empty());
    const auto authorsVisibility = [&layers](const char* path) {
        return bool(layers.back()->GetAttributeAtPath(PXR_NS::SdfPath(path).AppendProperty(PXR_NS::UsdGeomTokens->visibility)));
    };
    // An instance cannot be authored inside, so the instance itself is hidden.
    EXPECT_TRUE(authorsVisibility("/World/Typeless"));
    EXPECT_TRUE(authorsVisibility("/World/Group/c"));
    for (const char* path : { "/World", "/World/keep", "/World/Group", "/World/Bare" }) {
        EXPECT_FALSE(authorsVisibility(path)) << path;
    }
}

TEST_F(USDMergePruneTest, PruneUnselectedWithNoMatchPrunesEverythingQuietly)
{
    NodePtr world = worldABC();
    ASSERT_TRUE(bool(world));
    NodePtr node = prune(world, "/Nowhere", "deactivate");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    const ScenePayload input = evaluate(world);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World" }), inactivePrims(stage));
    EXPECT_FALSE(node->hasPersistentMessage());

    NodePtr hide = prune(world, "/Nowhere", "hide");
    ASSERT_TRUE(bool(hide));
    setBool(hide, kUSDPruneParamPruneUnselected, true);
    stage = SceneOps::compose(evaluate(hide));
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(inactivePrims(stage).empty());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, visibilityOf(stage, "/World"));
    EXPECT_FALSE(hide->hasPersistentMessage());

    // An empty pattern still passes the scene through quietly.
    setString(node, kUSDPruneParamPrimPattern, " ");
    EXPECT_TRUE(evaluate(node).isSameStack(input));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDMergePruneTest, PruneUnselectedWithNoMatchKeepsTheKeptTypes)
{
    NodePtr source = readUsda("def Xform \"World\"\n{\n"
                              "    def Xform \"Geo\"\n    {\n        def Cube \"a\"\n        {\n        }\n    }\n"
                              "    def Xform \"Lights\"\n    {\n        def SphereLight \"key\"\n        {\n        }\n    }\n"
                              "    def Camera \"Cam\"\n    {\n    }\n"
                              "    def Scope \"Looks\"\n    {\n        def Material \"mat\"\n        {\n        }\n    }\n}\n"
                              "def Scope \"Render\"\n{\n    def RenderSettings \"settings\"\n    {\n    }\n}\n");
    ASSERT_TRUE(bool(source));
    NodePtr node = prune(source, "/Nowhere", "deactivate");
    ASSERT_TRUE(bool(node));
    setBool(node, kUSDPruneParamPruneUnselected, true);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World/Geo" }), inactivePrims(stage));
    EXPECT_FALSE(node->hasPersistentMessage());

    for (const char* keep : { kUSDPruneParamKeepLights, kUSDPruneParamKeepCameras, kUSDPruneParamKeepMaterials, kUSDPruneParamKeepRenderSettings }) {
        setBool(node, keep, false);
    }
    stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/Render", "/World" }), inactivePrims(stage));
}

TEST_F(USDMergePruneTest, PruneUnselectedKeepsLightsCamerasMaterialsAndRenderSettings)
{
    NodePtr source = readUsda("def Xform \"World\"\n{\n"
                              "    def Xform \"Geo\"\n    {\n"
                              "        def Cube \"a\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                              "            rel material:binding = </World/Looks/mat>\n        }\n"
                              "        def Cube \"b\"\n        {\n        }\n    }\n"
                              "    def Xform \"Lights\"\n    {\n        def SphereLight \"key\"\n        {\n        }\n    }\n"
                              "    def Camera \"Cam\"\n    {\n    }\n"
                              "    def Scope \"Looks\"\n    {\n        def Material \"mat\"\n        {\n"
                              "            def Shader \"surface\"\n            {\n                uniform token info:id = \"UsdPreviewSurface\"\n            }\n"
                              "        }\n    }\n}\n"
                              "def Scope \"Render\"\n{\n    def RenderSettings \"settings\"\n    {\n    }\n}\n");
    ASSERT_TRUE(bool(source));
    NodePtr node = prune(source, "/World/Geo/a", "deactivate");
    ASSERT_TRUE(bool(node));

    const char* const keeps[] = { kUSDPruneParamKeepLights, kUSDPruneParamKeepCameras, kUSDPruneParamKeepMaterials, kUSDPruneParamKeepRenderSettings };
    for (const char* keep : keeps) {
        EXPECT_FALSE(isKnobEnabled(node, keep)) << keep;
    }
    setBool(node, kUSDPruneParamPruneUnselected, true);
    for (const char* keep : keeps) {
        EXPECT_TRUE(isKnobEnabled(node, keep)) << keep;
    }

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "/World/Geo/b" }), inactivePrims(stage));
    const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Geo/a"))).ComputeBoundMaterial();
    ASSERT_TRUE(bool(bound));
    EXPECT_EQ(PXR_NS::SdfPath("/World/Looks/mat"), bound.GetPath());
    EXPECT_TRUE(bound.GetPrim().IsActive());

    const char* const branches[] = { "/World/Lights", "/World/Cam", "/World/Looks", "/Render" };
    for (std::size_t i = 0; i < 4; ++i) {
        setBool(node, keeps[i], false);
        stage = SceneOps::compose(evaluate(node));
        ASSERT_TRUE(bool(stage));
        std::vector<std::string> expected({ "/World/Geo/b", branches[i] });
        std::sort(expected.begin(), expected.end());
        EXPECT_EQ(expected, inactivePrims(stage)) << keeps[i];
        setBool(node, keeps[i], true);
    }

    setBool(node, kUSDPruneParamPruneUnselected, false);
    for (const char* keep : keeps) {
        EXPECT_FALSE(isKnobEnabled(node, keep)) << keep;
    }
}
