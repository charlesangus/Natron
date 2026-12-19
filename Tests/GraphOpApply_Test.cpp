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

#include "Global/Macros.h"

#include <algorithm>
#include <cstdio>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/GraphOpApply.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Project.h"
#include "Engine/UserKnobEdit.h"
#include "Engine/ViewerInstance.h"

#include "Serialization/GraphOpTestHelpers.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING
using namespace Serialization;
using GraphOpTest::nid;

class GraphOpApplyTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    std::vector<OpResult> apply(const std::vector<GraphOp>& ops)
    {
        return applyGraphOps(project(), ops);
    }

    void expectAllApplied(const std::vector<OpResult>& results)
    {
        for (std::size_t i = 0; i < results.size(); ++i) {
            EXPECT_TRUE(results[i].applied()) << "operation " << i << ": " << results[i].message;
        }
    }

    NodePtr createIn(const char* pluginID,
                     const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return getApp()->createNode(args);
    }

    // A node to create: the serialization of a node made and deleted here, renamed and with the ID id.
    NodeSerializationPtr serializedNode(const NodePtr& source,
                                        const std::string& scriptName,
                                        const std::string& id)
    {
        NodeSerializationPtr serialization = std::make_shared<NodeSerialization>();
        source->toSerialization(serialization.get());
        source->destroyNode(true, false);
        serialization->scriptName = scriptName;
        serialization->label = scriptName;
        serialization->id = id;

        return serialization;
    }

    static KnobDoublePtr blurSize(const NodePtr& blur)
    {
        return std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    }

    static const KnobSerialization* savedKnob(const NodeSerialization& node,
                                              const std::string& name)
    {
        for (const KnobSerialization& knob : node.knobs) {
            if (knob.name == name) {
                return &knob;
            }
        }

        return nullptr;
    }

    ProjectSerialization snapshot() const
    {
        ProjectSerialization serialization;
        project()->toSerialization(&serialization);

        return serialization;
    }

    KnobIPtr addUserKnob(KnobHolder* holder,
                         const std::string& typeName,
                         const std::string& name,
                         const std::string& parentName = std::string())
    {
        UserKnobSpec spec;
        spec.typeName = typeName;
        spec.name = name;
        spec.label = name;
        spec.parentName = parentName;
        std::string error;
        KnobIPtr knob = createUserKnob(holder, spec, &error);
        EXPECT_NE(knob, nullptr) << name << ": " << error;

        return knob;
    }

    KnobDoublePtr projectDouble(const std::string& name) const
    {
        return std::dynamic_pointer_cast<KnobDouble>(project()->getKnobByName(name));
    }

    SetUserKnobsOp projectUserKnobsOp() const
    {
        const ProjectSerialization saved = snapshot();

        return SetUserKnobsOp { std::nullopt, saved.userPages, saved.pagesOrder };
    }

    static GroupKnobSerialization* userPage(SetUserKnobsOp* op,
                                            const std::string& name)
    {
        for (GroupKnobSerialization& page : op->userPages) {
            if (page.name == name) {
                return &page;
            }
        }

        return nullptr;
    }

    bool appHas(const std::string& name) const
    {
        std::string error;
        std::string output;

        return interpretPythonScript("assert hasattr(" + getApp()->getAppIDString() + ", '" + name + "')\n", &error, &output);
    }
};

TEST_F(GraphOpApplyTest, SuppressNests)
{
    EXPECT_FALSE(GraphEditRecorder::isSuppressed());
    {
        GraphEditRecorder::Suppress outer;
        {
            GraphEditRecorder::Suppress inner;
            EXPECT_TRUE(GraphEditRecorder::isSuppressed());
        }
        EXPECT_TRUE(GraphEditRecorder::isSuppressed());
    }
    EXPECT_FALSE(GraphEditRecorder::isSuppressed());
}

TEST_F(GraphOpApplyTest, CreateNodeTakesItsIdNameAndKnobsThenDeleteRemovesIt)
{
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(blur, nullptr);
    ASSERT_NE(blurSize(blur), nullptr);
    blurSize(blur)->setValue(4., ViewSpec::all(), 0);
    blurSize(blur)->setValue(4., ViewSpec::all(), 1);
    NodeSerializationPtr serialization = serializedNode(blur, "Soft", nid(1));
    serialization->layout.hasPosition = true;
    serialization->layout.x = 30.;
    serialization->layout.y = 40.;

    expectAllApplied(apply({ CreateNodeOp { std::string(), serialization } }));
    NodePtr created = project()->findNodeById(nid(1));
    ASSERT_NE(created, nullptr);
    EXPECT_EQ(created->getScriptName(), "Soft");
    EXPECT_DOUBLE_EQ(blurSize(created)->getValue(0), 4.);
    double x = 0., y = 0.;
    created->getPosition(&x, &y);
    EXPECT_DOUBLE_EQ(x, 30.);
    EXPECT_DOUBLE_EQ(y, 40.);

    const std::vector<OpResult> again = apply({ CreateNodeOp { std::string(), serialization } });
    ASSERT_EQ(again.size(), 1u);
    EXPECT_EQ(again[0].status, OpStatus::eInvalid) << "the name and the ID are taken";

    expectAllApplied(apply({ DeleteNodeOp { nid(1) } }));
    EXPECT_EQ(project()->findNodeById(nid(1)), nullptr);
    EXPECT_EQ(project()->getNodeByName("Soft"), nullptr);
    const std::vector<OpResult> gone = apply({ DeleteNodeOp { nid(1) } });
    ASSERT_EQ(gone.size(), 1u);
    EXPECT_EQ(gone[0].status, OpStatus::eTargetMissing);
}

TEST_F(GraphOpApplyTest, CreateGroupGivesItsChildrenTheirIds)
{
    NodePtr group = createIn(PLUGINID_NATRON_GROUP, project());
    ASSERT_NE(group, nullptr);
    NodeGroupPtr collection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_NE(collection, nullptr);
    NodePtr child = createIn(PLUGINID_NATRON_DOT, collection);
    ASSERT_NE(child, nullptr);
    const std::string childName = child->getScriptName();
    NodeSerializationPtr serialization = serializedNode(group, "Look", nid(10));
    ASSERT_EQ(serialization->children.size(), 1u);
    serialization->children.front()->id = nid(11);

    expectAllApplied(apply({ CreateNodeOp { std::string(), serialization } }));
    NodePtr created = project()->findNodeById(nid(10));
    NodePtr createdChild = project()->findNodeById(nid(11));
    ASSERT_NE(created, nullptr);
    ASSERT_NE(createdChild, nullptr);
    EXPECT_EQ(createdChild->getScriptName(), childName);
    EXPECT_EQ(std::dynamic_pointer_cast<NodeGroup>(createdChild->getGroup()), std::dynamic_pointer_cast<NodeGroup>(created->getEffectInstance()));

    NodePtr dot = createIn(PLUGINID_NATRON_DOT, project());
    ASSERT_NE(dot, nullptr);
    expectAllApplied(apply({ CreateNodeOp { nid(10), serializedNode(dot, "Inner", nid(12)) } }));
    NodePtr inner = project()->findNodeById(nid(12));
    ASSERT_NE(inner, nullptr);
    EXPECT_EQ(std::dynamic_pointer_cast<NodeGroup>(inner->getGroup()), std::dynamic_pointer_cast<NodeGroup>(created->getEffectInstance()));
}

TEST_F(GraphOpApplyTest, SetKnobSetsAndResetsNodeAndProjectKnobs)
{
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(blur, nullptr);
    KnobDoublePtr size = blurSize(blur);
    ASSERT_NE(size, nullptr);
    const double defaultSize = size->getValue(0);
    size->setValue(defaultSize + 6., ViewSpec::all(), 0);
    NodeSerialization saved;
    blur->toSerialization(&saved);
    const KnobSerialization* savedSize = savedKnob(saved, kBlurParamSize);
    ASSERT_NE(savedSize, nullptr);
    const std::string id = blur->getNodeId();

    expectAllApplied(apply({ SetKnobOp { id, kBlurParamSize, std::nullopt } }));
    EXPECT_DOUBLE_EQ(size->getValue(0), defaultSize);
    expectAllApplied(apply({ SetKnobOp { id, kBlurParamSize, *savedSize } }));
    EXPECT_DOUBLE_EQ(size->getValue(0), defaultSize + 6.);

    KnobIPtr frameRate = project()->getKnobByName("frameRate");
    KnobDoublePtr rate = std::dynamic_pointer_cast<KnobDouble>(frameRate);
    ASSERT_NE(rate, nullptr);
    const double defaultRate = rate->getValue(0);
    rate->setValue(defaultRate + 1., ViewSpec::all(), 0);
    expectAllApplied(apply({ SetKnobOp { std::nullopt, "frameRate", std::nullopt } }));
    EXPECT_DOUBLE_EQ(rate->getValue(0), defaultRate);

    const std::vector<OpResult> refused = apply({ SetKnobOp { id, "noSuchKnob", std::nullopt }, SetKnobOp { nid(99), kBlurParamSize, std::nullopt } });
    ASSERT_EQ(refused.size(), 2u);
    EXPECT_EQ(refused[0].status, OpStatus::eInvalid);
    EXPECT_EQ(refused[1].status, OpStatus::eTargetMissing);
}

TEST_F(GraphOpApplyTest, SetInputRenameAndNodeUi)
{
    NodePtr dot = createIn(PLUGINID_NATRON_DOT, project());
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(blur, nullptr);
    const std::string label = blur->getInputLabel(0);
    const std::string blurId = blur->getNodeId();
    const std::string dotId = dot->getNodeId();

    expectAllApplied(apply({ SetInputOp { blurId, label, dotId } }));
    EXPECT_EQ(blur->getRealInput(0), dot);
    const std::vector<OpResult> refused = apply({ SetInputOp { blurId, "noSuchInput", dotId }, SetInputOp { blurId, label, blurId }, SetInputOp { blurId, label, nid(99) } });
    ASSERT_EQ(refused.size(), 3u);
    EXPECT_EQ(refused[0].status, OpStatus::eInvalid);
    EXPECT_EQ(refused[1].status, OpStatus::eInvalid);
    EXPECT_EQ(refused[2].status, OpStatus::eTargetMissing);
    EXPECT_EQ(blur->getRealInput(0), dot) << "a refused connection keeps the one there";
    expectAllApplied(apply({ SetInputOp { blurId, label, std::string() } }));
    EXPECT_EQ(blur->getRealInput(0), nullptr);

    expectAllApplied(apply({ RenameOp { dotId, "Feed", std::string("Feed in") } }));
    EXPECT_EQ(dot->getScriptName(), "Feed");
    EXPECT_EQ(dot->getLabel(), "Feed in");
    const std::vector<OpResult> taken = apply({ RenameOp { blurId, "Feed", std::nullopt } });
    ASSERT_EQ(taken.size(), 1u);
    EXPECT_EQ(taken[0].status, OpStatus::eInvalid);

    SetNodeUiOp ui;
    ui.nodeId = blurId;
    ui.position = std::make_pair(12., 34.);
    ui.color = NodeUiColor { 0.5f, 0.25f, 1.f };
    expectAllApplied(apply({ ui }));
    double x = 0., y = 0.;
    blur->getPosition(&x, &y);
    EXPECT_DOUBLE_EQ(x, 12.);
    EXPECT_DOUBLE_EQ(y, 34.);
    EXPECT_TRUE(blur->hasUserColor());
    SetNodeUiOp clear;
    clear.nodeId = blurId;
    clear.color.emplace(std::nullopt);
    expectAllApplied(apply({ clear }));
    EXPECT_FALSE(blur->hasUserColor());
}

// While a node renders its input edits are queued. An operation undoing a queued one must undo
// it, or the input becomes the queued one once the render ends while the peer that sent both
// keeps the first.
TEST_F(GraphOpApplyTest, SetInputUndoingAQueuedEditLeavesTheInputAsItWas)
{
    NodePtr a = createIn(PLUGINID_NATRON_CONSTANT, project());
    NodePtr b = createIn(PLUGINID_NATRON_CONSTANT, project());
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    ASSERT_NE(blur, nullptr);
    ASSERT_TRUE(blur->connectInput(a, 0));
    const std::string label = blur->getInputLabel(0);

    std::unique_ptr<RenderingFlagSetter> rendering(new RenderingFlagSetter(blur));
    expectAllApplied(apply({ SetInputOp { blur->getNodeId(), label, b->getNodeId() } }));
    EXPECT_EQ(blur->getRealInput(0), a) << "the edit is queued while the node renders";
    EXPECT_EQ(blur->getRealGuiInput(0), b);
    std::map<std::string, std::string> names;
    blur->getInputNames(names);
    EXPECT_EQ(names[label], b->getScriptName()) << "the project is saved with the queued input";

    expectAllApplied(apply({ SetInputOp { blur->getNodeId(), label, a->getNodeId() } }));
    EXPECT_EQ(blur->getRealGuiInput(0), a);

    // Ended off the main thread, as render threads end it, so the dequeue is posted.
    std::thread worker([&rendering]() { rendering.reset(); });
    worker.join();
    QCoreApplication::processEvents();
    EXPECT_EQ(blur->getRealInput(0), a);
    EXPECT_EQ(blur->getRealGuiInput(0), a);
}

TEST_F(GraphOpApplyTest, ApplyingTheDiffBackRestoresTheSnapshot)
{
    NodePtr dot = createIn(PLUGINID_NATRON_DOT, project());
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(blur, nullptr);
    ASSERT_TRUE(NodeCollection::connectNodes(0, dot, blur, false));
    dot->setPosition(0., 0.);
    blur->setPosition(0., 100.);
    const ProjectSerialization before = snapshot();

    blurSize(blur)->setValue(9., ViewSpec::all(), 0);
    blur->disconnectInput(0);
    blur->setPosition(50., 150.);
    dot->setScriptName("Renamed");
    NodePtr extra = createIn(PLUGINID_NATRON_DOT, project());
    ASSERT_NE(extra, nullptr);
    const ProjectSerialization edited = snapshot();

    const std::vector<GraphOp> ops = diffSnapshots(edited, before);
    EXPECT_FALSE(ops.empty());
    expectAllApplied(apply(ops));
    EXPECT_SAME_PROJECT(before, snapshot());
    EXPECT_TRUE(diffSnapshots(before, snapshot()).empty());
}

TEST_F(GraphOpApplyTest, LinksAreMadeAfterTheLastOperation)
{
    NodePtr first = createIn(PLUGINID_NATRON_BLUR, project());
    NodePtr second = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(blurSize(first)->linkTo(0, blurSize(second), 0));
    NodeSerializationPtr firstSaved = std::make_shared<NodeSerialization>();
    first->toSerialization(firstSaved.get());
    firstSaved->id = nid(1);
    NodeSerializationPtr secondSaved = std::make_shared<NodeSerialization>();
    second->toSerialization(secondSaved.get());
    secondSaved->id = nid(2);
    first->destroyNode(true, false);
    second->destroyNode(true, false);

    expectAllApplied(apply({ CreateNodeOp { std::string(), firstSaved }, CreateNodeOp { std::string(), secondSaved } }));
    NodePtr firstMade = project()->findNodeById(nid(1));
    NodePtr secondMade = project()->findNodeById(nid(2));
    ASSERT_NE(firstMade, nullptr);
    ASSERT_NE(secondMade, nullptr);
    EXPECT_TRUE(blurSize(firstMade)->isLinked(0));
    EXPECT_TRUE(blurSize(secondMade)->isLinked(0));
    blurSize(secondMade)->setValue(11., ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(blurSize(firstMade)->getValue(0), 11.);
}

TEST_F(GraphOpApplyTest, RefusedSetKnobKeepsLinksAndExpressions)
{
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    NodePtr other = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(blur, nullptr);
    ASSERT_NE(other, nullptr);
    KnobDoublePtr size = blurSize(blur);
    ASSERT_TRUE(size->linkTo(0, blurSize(other), 0));
    size->setExpression(1, "2 + 3", false, true);
    ASSERT_FALSE(size->getExpression(1).empty());
    NodeSerialization saved;
    blur->toSerialization(&saved);
    const KnobSerialization* savedSize = savedKnob(saved, kBlurParamSize);
    ASSERT_NE(savedSize, nullptr);
    KnobSerialization wrongType = *savedSize;
    wrongType.typeName = "String";

    const std::vector<OpResult> refused = apply({ SetKnobOp { blur->getNodeId(), kBlurParamSize, wrongType } });
    ASSERT_EQ(refused.size(), 1u);
    EXPECT_EQ(refused[0].status, OpStatus::eInvalid);
    EXPECT_TRUE(size->isLinked(0));
    EXPECT_FALSE(size->getExpression(1).empty());
}

TEST_F(GraphOpApplyTest, RefusedProjectDataChangesNothing)
{
    std::list<Format> formatsBefore;
    project()->getAdditionalFormats(&formatsBefore);
    const std::size_t layersBefore = project()->getLayerRegistrySnapshot()->size();

    SetProjectDataOp op;
    op.formats.emplace();
    for (const Format& format : formatsBefore) {
        FormatSerialization kept;
        kept.x1 = format.x1;
        kept.y1 = format.y1;
        kept.x2 = format.x2;
        kept.y2 = format.y2;
        kept.pixelAspectRatio = format.getPixelAspectRatio();
        kept.name = format.getName();
        op.formats->push_back(kept);
    }
    FormatSerialization added;
    added.x2 = 640;
    added.y2 = 480;
    added.name = "Probe";
    op.formats->push_back(added);
    LayerRegistryEntrySerialization tooWide;
    tooWide.layer.layerID = "wide";
    tooWide.layer.channels = { "A", "B", "C", "D", "E" };
    tooWide.origin = LayerRegistryEntry::eOriginUser;
    op.layers.emplace(1, tooWide);

    const std::vector<OpResult> refused = apply({ op });
    ASSERT_EQ(refused.size(), 1u);
    EXPECT_EQ(refused[0].status, OpStatus::eInvalid);
    std::list<Format> formatsAfter;
    project()->getAdditionalFormats(&formatsAfter);
    EXPECT_EQ(formatsAfter.size(), formatsBefore.size());
    EXPECT_EQ(project()->getLayerRegistrySnapshot()->size(), layersBefore);
}

namespace {
FormatSerialization
formatEntry(const Format& format,
            bool automatic)
{
    FormatSerialization entry;
    entry.x1 = format.x1;
    entry.y1 = format.y1;
    entry.x2 = format.x2;
    entry.y2 = format.y2;
    entry.pixelAspectRatio = format.getPixelAspectRatio();
    entry.name = format.getName();
    entry.automatic = automatic;

    return entry;
}
}

TEST_F(GraphOpApplyTest, ProjectDataPromotesTheAutomaticFormatTheOpListsAsRegular)
{
    project()->setProjectFormat(Format(0, 0, 777, 333, "Promoted", 1.));
    ASSERT_GE(project()->getAutomaticFormatIndex(), 0);
    std::list<Format> formats;
    project()->getAdditionalFormats(&formats);

    SetProjectDataOp keep;
    keep.formats.emplace();
    for (const Format& format : formats) {
        keep.formats->push_back(formatEntry(format, false));
    }
    expectAllApplied(apply({ keep }));

    EXPECT_EQ(project()->getAutomaticFormatIndex(), -1);
    std::list<Format> after;
    project()->getAdditionalFormats(&after);
    ASSERT_EQ(after.size(), formats.size());
    EXPECT_TRUE(std::equal(after.begin(), after.end(), formats.begin()));
}

TEST_F(GraphOpApplyTest, ProjectDataKeepsThePromotedFormatWhenItSetsANewAutomaticOne)
{
    project()->setProjectFormat(Format(0, 0, 777, 333, "Promoted", 1.));
    ASSERT_GE(project()->getAutomaticFormatIndex(), 0);
    std::list<Format> formats;
    project()->getAdditionalFormats(&formats);

    const Format replacement(0, 0, 555, 222, "Replacement", 1.);
    SetProjectDataOp op;
    op.formats.emplace();
    for (const Format& format : formats) {
        op.formats->push_back(formatEntry(format, false));
    }
    op.formats->push_back(formatEntry(replacement, true));
    expectAllApplied(apply({ op }));

    std::list<Format> after;
    project()->getAdditionalFormats(&after);
    ASSERT_EQ(after.size(), formats.size() + 1);
    std::list<Format>::const_iterator next = after.begin();
    for (const Format& format : formats) {
        EXPECT_TRUE(*next == format);
        ++next;
    }
    EXPECT_TRUE(*next == replacement);
    EXPECT_EQ(project()->getAutomaticFormatIndex(), (int)formats.size());
}

TEST_F(GraphOpApplyTest, ProjectDataSetsTheVariablesInOrder)
{
    KnobGroupPtr variables = project()->getRFVGroup();
    ASSERT_NE(variables, nullptr);
    KnobDoublePtr gain = project()->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(variables->addKnob(gain));
    KnobDoublePtr offset = project()->createDoubleKnob("rfvOffset", "Offset", 1);
    ASSERT_TRUE(variables->addKnob(offset));
    gain->setValue(2., ViewSpec::all(), 0);
    std::list<KnobSerialization> saved;
    for (const GroupKnobSerialization& page : snapshot().userPages) {
        for (const GroupKnobChildSerialization& child : page.children) {
            if (child.isGroup && child.group.isRFVGroup) {
                for (const GroupKnobChildSerialization& variable : child.group.children) {
                    saved.push_back(variable.knob);
                }
            }
        }
    }
    ASSERT_EQ(saved.size(), 2u);
    saved.reverse();

    SetProjectDataOp reorder;
    reorder.variables = saved;
    expectAllApplied(apply({ reorder }));
    std::vector<KnobIPtr> children = variables->getChildren();
    ASSERT_EQ(children.size(), 2u);
    EXPECT_EQ(children[0]->getName(), "rfvOffset");
    EXPECT_EQ(children[1]->getName(), "rfvGain");
    KnobDoublePtr gainAfter = std::dynamic_pointer_cast<KnobDouble>(project()->getKnobByName("rfvGain"));
    ASSERT_NE(gainAfter, nullptr);
    EXPECT_DOUBLE_EQ(gainAfter->getValue(0), 2.);

    SetProjectDataOp clear;
    clear.variables.emplace();
    expectAllApplied(apply({ clear }));
    EXPECT_TRUE(variables->getChildren().empty());
    EXPECT_EQ(project()->getKnobByName("rfvGain"), nullptr);
}

TEST_F(GraphOpApplyTest, NodeUiClearsTheSize)
{
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(blur, nullptr);
    blur->setSize(120., 40.);
    ASSERT_TRUE(blur->hasSize());

    SetNodeUiOp ui;
    ui.nodeId = blur->getNodeId();
    ui.size.emplace();
    expectAllApplied(apply({ ui }));
    EXPECT_FALSE(blur->hasSize());
}

// A received value runs the same knob-changed handling as a local edit: the viewer asks for a
// render, and the knobs the plug-in hides or shows from it follow.
TEST_F(GraphOpApplyTest, SetKnobRendersAndDerivesLikeALocalEdit)
{
    NodePtr viewerNode = createIn(PLUGINID_NATRON_VIEWER, project());
    ASSERT_NE(viewerNode, nullptr);
    ViewerInstance* viewer = dynamic_cast<ViewerInstance*>(viewerNode->getEffectInstance().get());
    ASSERT_TRUE(viewer != 0);
    KnobBoolPtr userRoI = std::dynamic_pointer_cast<KnobBool>(viewerNode->getKnobByName(kViewerParamEnableUserRoI));
    ASSERT_NE(userRoI, nullptr);
    userRoI->setValue(true);
    KnobSerialization roiOn;
    userRoI->toSerialization(&roiOn);
    userRoI->setValue(false);
    const unsigned int renders = viewer->getKnobRenderRequestCount();
    expectAllApplied(apply({ SetKnobOp { viewerNode->getNodeId(), kViewerParamEnableUserRoI, roiOn } }));
    EXPECT_TRUE(userRoI->getValue());
    EXPECT_EQ(viewer->getKnobRenderRequestCount(), renders + 1);

    NodePtr constant = createIn(PLUGINID_NATRON_CONSTANT, project());
    ASSERT_NE(constant, nullptr);
    KnobChoicePtr extent = std::dynamic_pointer_cast<KnobChoice>(constant->getKnobByName(kNativeGeneratorParamExtent));
    KnobIPtr size = constant->getKnobByName(kNativeGeneratorParamSize);
    ASSERT_TRUE(extent && size);
    extent->setValue((int)ExtentKnobs::eExtentSize);
    ASSERT_FALSE(size->getIsSecret());
    KnobSerialization bySize;
    extent->toSerialization(&bySize);
    extent->setValue((int)ExtentKnobs::eExtentFormat);
    ASSERT_TRUE(size->getIsSecret());
    expectAllApplied(apply({ SetKnobOp { constant->getNodeId(), kNativeGeneratorParamExtent, bySize } }));
    EXPECT_EQ(extent->getValue(), (int)ExtentKnobs::eExtentSize);
    EXPECT_FALSE(size->getIsSecret());
    EXPECT_TRUE(size->isEnabled(0));
}

TEST_F(GraphOpApplyTest, ProjectUserKnobsAddAPageAndAKnobWithoutRecording)
{
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "shotPage"), nullptr);
    KnobDoublePtr gain = std::dynamic_pointer_cast<KnobDouble>(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "shotGain", "shotPage"));
    ASSERT_NE(gain, nullptr);
    gain->setValue(3.5, ViewSpec::all(), 0);
    const SetUserKnobsOp op = projectUserKnobsOp();
    const std::list<std::string> order = getKnobPagesOrder(*project());
    project()->reset(false, true);
    ASSERT_EQ(project()->getKnobByName("shotGain"), nullptr);
    EXPECT_FALSE(appHas("shotGain"));

    GraphEditRecorder* recorder = project()->getGraphEditRecorder();
    std::vector<GraphOp> recorded;
    const int subscription = recorder->subscribe([&recorded](const std::vector<GraphOp>& ops) {
        recorded.insert(recorded.end(), ops.begin(), ops.end());
    });
    expectAllApplied(apply({ op }));
    recorder->flush();
    recorder->unsubscribe(subscription);
    EXPECT_TRUE(recorded.empty());

    KnobIPtr page = project()->getKnobByName("shotPage");
    ASSERT_NE(page, nullptr);
    EXPECT_NE(dynamic_cast<KnobPage*>(page.get()), nullptr);
    EXPECT_TRUE(page->isUserKnob());
    KnobDoublePtr made = projectDouble("shotGain");
    ASSERT_NE(made, nullptr);
    EXPECT_TRUE(made->isUserKnob());
    EXPECT_EQ(made->getParentKnob(), page);
    EXPECT_DOUBLE_EQ(made->getValue(0), 3.5);
    EXPECT_EQ(getKnobPagesOrder(*project()), order);
    EXPECT_TRUE(appHas("shotGain"));
}

TEST_F(GraphOpApplyTest, ProjectUserKnobsLeftOutAreRemovedWithTheirAppAttribute)
{
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "shotPage"), nullptr);
    ASSERT_NE(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "shotGain", "shotPage"), nullptr);
    SetUserKnobsOp op = projectUserKnobsOp();
    expectAllApplied(apply({ op }));
    ASSERT_NE(projectDouble("shotGain"), nullptr);
    EXPECT_TRUE(appHas("shotGain"));

    GroupKnobSerialization* page = userPage(&op, "shotPage");
    ASSERT_NE(page, nullptr);
    page->children.clear();
    expectAllApplied(apply({ op }));
    EXPECT_EQ(project()->getKnobByName("shotGain"), nullptr);
    EXPECT_NE(project()->getKnobByName("shotPage"), nullptr);
    EXPECT_FALSE(appHas("shotGain"));
}

TEST_F(GraphOpApplyTest, ProjectUserKnobsWithAClashingNameChangeNothing)
{
    KnobGroupPtr variables = project()->getRFVGroup();
    ASSERT_NE(variables, nullptr);
    KnobDoublePtr variable = project()->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(variables->addKnob(variable));
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "keepPage"), nullptr);
    KnobDoublePtr keep = std::dynamic_pointer_cast<KnobDouble>(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "keepGain", "keepPage"));
    ASSERT_NE(keep, nullptr);
    keep->setValue(2., ViewSpec::all(), 0);
    const SetUserKnobsOp base = projectUserKnobsOp();
    const std::list<std::string> order = getKnobPagesOrder(*project());
    std::string builtIn;
    for (const KnobIPtr& knob : project()->getKnobs()) {
        if (!knob->isUserKnob() && builtIn.empty()) {
            builtIn = knob->getName();
        }
    }
    ASSERT_FALSE(builtIn.empty());

    for (const std::string& name : { builtIn, std::string("rfvGain"), std::string("class"), std::string("getNode") }) {
        SetUserKnobsOp op = base;
        GroupKnobSerialization* keepPage = userPage(&op, "keepPage");
        ASSERT_NE(keepPage, nullptr);
        ASSERT_FALSE(keepPage->children.empty());
        GroupKnobSerialization clashPage;
        clashPage.name = "clashPage";
        clashPage.label = "clashPage";
        GroupKnobChildSerialization clashing = keepPage->children.front();
        clashing.knob.name = name;
        clashPage.children.push_back(clashing);
        keepPage->children.clear();
        op.userPages.push_back(clashPage);
        op.pagesOrder.push_back("clashPage");

        const std::vector<OpResult> refused = apply({ op });
        ASSERT_EQ(refused.size(), 1u);
        EXPECT_EQ(refused[0].status, OpStatus::eInvalid) << name;
        EXPECT_EQ(projectDouble("keepGain"), keep) << name;
        EXPECT_DOUBLE_EQ(keep->getValue(0), 2.) << name;
        EXPECT_EQ(project()->getKnobByName("clashPage"), nullptr) << name;
        EXPECT_EQ(projectDouble("rfvGain"), variable) << name;
        EXPECT_EQ(getKnobPagesOrder(*project()), order) << name;
    }
}

TEST_F(GraphOpApplyTest, ProjectAndNodeUserKnobsLeaveEachOtherAlone)
{
    NodePtr blur = createIn(PLUGINID_NATRON_BLUR, project());
    ASSERT_NE(blur, nullptr);
    KnobDoublePtr nodeGain = std::dynamic_pointer_cast<KnobDouble>(addUserKnob(blur->getEffectInstance().get(), KnobDouble::typeNameStatic(), "nodeGain"));
    ASSERT_NE(nodeGain, nullptr);
    nodeGain->setValue(4., ViewSpec::all(), 0);
    NodeSerialization saved;
    blur->toSerialization(&saved);
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "shotPage"), nullptr);
    ASSERT_NE(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "shotGain", "shotPage"), nullptr);
    const SetUserKnobsOp projectOp = projectUserKnobsOp();

    expectAllApplied(apply({ SetUserKnobsOp { blur->getNodeId(), saved.userPages, saved.pagesOrder }, projectOp }));
    KnobDoublePtr nodeAfter = std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName("nodeGain"));
    ASSERT_NE(nodeAfter, nullptr);
    EXPECT_TRUE(nodeAfter->isUserKnob());
    EXPECT_DOUBLE_EQ(nodeAfter->getValue(0), 4.);
    EXPECT_EQ(blur->getKnobByName("shotGain"), nullptr);
    EXPECT_NE(projectDouble("shotGain"), nullptr);
    EXPECT_EQ(project()->getKnobByName("nodeGain"), nullptr);

    expectAllApplied(apply({ SetUserKnobsOp { std::nullopt, {}, {} } }));
    EXPECT_EQ(project()->getKnobByName("shotGain"), nullptr);
    EXPECT_EQ(blur->getKnobByName("nodeGain"), nodeAfter);
}

TEST_F(GraphOpApplyTest, ProjectUserKnobsKeepTheLiveVariables)
{
    KnobGroupPtr variables = project()->getRFVGroup();
    ASSERT_NE(variables, nullptr);
    KnobIPtr variablesPage = variables->getParentKnob();
    ASSERT_NE(variablesPage, nullptr);
    KnobDoublePtr variable = project()->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(variables->addKnob(variable));
    variable->setValue(2., ViewSpec::all(), 0);
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "shotPage"), nullptr);
    ASSERT_NE(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "shotGain", "shotPage"), nullptr);
    SetUserKnobsOp op = projectUserKnobsOp();
    ASSERT_NE(userPage(&op, kProjectParamRFVPage), nullptr);
    variable->setValue(5., ViewSpec::all(), 0);

    expectAllApplied(apply({ op }));
    EXPECT_EQ(project()->getRFVGroup(), variables);
    EXPECT_EQ(variables->getParentKnob(), variablesPage);
    EXPECT_EQ(project()->getKnobByName(kProjectParamRFVPage), variablesPage);
    EXPECT_EQ(projectDouble("rfvGain"), variable);
    EXPECT_EQ(variable->getParentKnob(), variables);
    EXPECT_DOUBLE_EQ(variable->getValue(0), 5.);
    EXPECT_NE(projectDouble("shotGain"), nullptr);
    const std::list<std::string> order = getKnobPagesOrder(*project());
    EXPECT_NE(std::find(order.begin(), order.end(), std::string(kProjectParamRFVPage)), order.end());

    expectAllApplied(apply({ SetUserKnobsOp { std::nullopt, {}, {} } }));
    EXPECT_EQ(project()->getKnobByName("shotPage"), nullptr);
    EXPECT_EQ(project()->getKnobByName(kProjectParamRFVPage), variablesPage);
    EXPECT_EQ(projectDouble("rfvGain"), variable);
    EXPECT_DOUBLE_EQ(variable->getValue(0), 5.);
}

TEST_F(GraphOpApplyTest, ProjectUserKnobsOnTheVariablesPageLandBesideTheVariables)
{
    KnobGroupPtr variables = project()->getRFVGroup();
    ASSERT_NE(variables, nullptr);
    KnobIPtr variablesPage = variables->getParentKnob();
    ASSERT_NE(variablesPage, nullptr);
    KnobDoublePtr variable = project()->createDoubleKnob("rfvGain", "Gain", 1);
    ASSERT_TRUE(variables->addKnob(variable));
    variable->setValue(2., ViewSpec::all(), 0);
    ASSERT_NE(addUserKnob(project().get(), KnobPage::typeNameStatic(), "shotPage"), nullptr);
    ASSERT_NE(addUserKnob(project().get(), KnobDouble::typeNameStatic(), "besideVariables", "shotPage"), nullptr);
    SetUserKnobsOp op = projectUserKnobsOp();
    GroupKnobSerialization* shotPage = userPage(&op, "shotPage");
    GroupKnobSerialization* onVariablesPage = userPage(&op, kProjectParamRFVPage);
    ASSERT_NE(shotPage, nullptr);
    ASSERT_NE(onVariablesPage, nullptr);
    ASSERT_EQ(shotPage->children.size(), 1u);
    const GroupKnobChildSerialization beside = shotPage->children.front();
    onVariablesPage->children.push_back(beside);
    op.userPages.remove_if([](const GroupKnobSerialization& page) {
        return page.name == "shotPage";
    });
    op.pagesOrder.remove("shotPage");
    variable->setValue(5., ViewSpec::all(), 0);

    expectAllApplied(apply({ op }));
    EXPECT_EQ(project()->getKnobByName("shotPage"), nullptr);
    KnobDoublePtr made = projectDouble("besideVariables");
    ASSERT_NE(made, nullptr);
    EXPECT_TRUE(made->isUserKnob());
    EXPECT_EQ(made->getParentKnob(), variablesPage);
    EXPECT_EQ(project()->getKnobByName(kProjectParamRFVPage), variablesPage);
    EXPECT_EQ(project()->getRFVGroup(), variables);
    EXPECT_EQ(variables->getParentKnob(), variablesPage);
    EXPECT_EQ(projectDouble("rfvGain"), variable);
    EXPECT_EQ(variable->getParentKnob(), variables);
    EXPECT_DOUBLE_EQ(variable->getValue(0), 5.);
    EXPECT_TRUE(appHas("besideVariables"));

    onVariablesPage = userPage(&op, kProjectParamRFVPage);
    ASSERT_NE(onVariablesPage, nullptr);
    onVariablesPage->children.remove_if([](const GroupKnobChildSerialization& child) {
        return !child.isGroup && (child.knob.name == "besideVariables");
    });
    expectAllApplied(apply({ op }));
    EXPECT_EQ(project()->getKnobByName("besideVariables"), nullptr);
    EXPECT_FALSE(appHas("besideVariables"));
    EXPECT_EQ(project()->getKnobByName(kProjectParamRFVPage), variablesPage);
    EXPECT_EQ(project()->getRFVGroup(), variables);
    EXPECT_EQ(projectDouble("rfvGain"), variable);
    EXPECT_DOUBLE_EQ(variable->getValue(0), 5.);
}
