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

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"
#include "Engine/RenderCatalogueState.h"
#include "Engine/ViewerInstance.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_USING

class RenderCatalogueStateTest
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

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, project());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    Serialization::ProjectSerialization state() const
    {
        Serialization::ProjectSerialization live;
        project()->toSerialization(&live);

        return Serialization::editableState(live);
    }

    static KnobDoublePtr doubleKnob(const NodePtr& node,
                                    const char* name)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
    }

    // Constant -> Blur -> Viewer.
    void buildGraph(NodePtr* constant,
                    NodePtr* blur,
                    NodePtr* viewer)
    {
        *constant = create(PLUGINID_NATRON_CONSTANT);
        *blur = create(PLUGINID_NATRON_BLUR);
        *viewer = create(PLUGINID_NATRON_VIEWER);
        ASSERT_NE(*constant, nullptr);
        ASSERT_NE(*blur, nullptr);
        ASSERT_NE(*viewer, nullptr);
        connectNodes(*constant, *blur, 0, true);
        connectNodes(*blur, *viewer, 0, true);
    }

    static void setBlurSize(const NodePtr& blur,
                            double value)
    {
        KnobDoublePtr size = doubleKnob(blur, kBlurParamSize);
        ASSERT_NE(size, nullptr);
        size->setValue(value, ViewSpec::all(), 0);
        size->setValue(value, ViewSpec::all(), 1);
    }
};

TEST_F(RenderCatalogueStateTest, RestoreBringsBackTheGraphButNotTheViewer)
{
    NodePtr constant, blur, viewer;
    buildGraph(&constant, &blur, &viewer);
    if (HasFatalFailure()) {
        return;
    }
    setBlurSize(blur, 3.);
    const std::string constantId = constant->getNodeId();
    const std::string blurId = blur->getNodeId();
    const std::string viewerId = viewer->getNodeId();
    const Serialization::ProjectSerialization captured = state();
    const std::vector<std::byte> bytes = RenderCatalogueState::captureGraphState(project());
    ASSERT_FALSE(bytes.empty());

    setBlurSize(blur, 9.);
    NodePtr grade = create(PLUGINID_NATRON_GRADE);
    ASSERT_NE(grade, nullptr);
    constant->destroyNode(true, false);
    constant.reset();
    KnobDoublePtr gain = doubleKnob(viewer, kViewerParamGain);
    ASSERT_NE(gain, nullptr);
    gain->setValue(1.75);
    EXPECT_FALSE(RenderCatalogueState::matchesGraphState(project(), bytes));

    std::vector<Serialization::GraphOp> ops;
    std::string error;
    ASSERT_TRUE(RenderCatalogueState::restoreOperations(project(), bytes, &ops, &error)) << error;
    ASSERT_FALSE(ops.empty());
    bool restored = false;
    for (const Serialization::OpResult& result : ProjectMerge::applyAllOrNothing(project(), ops, &restored)) {
        EXPECT_TRUE(result.applied()) << result.message;
    }

    EXPECT_TRUE(RenderCatalogueState::matchesGraphState(project(), bytes));
    NodePtr restoredConstant = project()->findNodeById(constantId);
    ASSERT_NE(restoredConstant, nullptr);
    EXPECT_DOUBLE_EQ(doubleKnob(project()->findNodeById(blurId), kBlurParamSize)->getValue(0), 3.);
    EXPECT_DOUBLE_EQ(gain->getValue(), 1.75);
    // What is left between the captured state and the project is the Viewer's gain alone.
    const std::vector<Serialization::GraphOp> remaining = Serialization::diffSnapshots(state(), captured);
    ASSERT_EQ(remaining.size(), 1u);
    const Serialization::SetKnobOp* knobOp = std::get_if<Serialization::SetKnobOp>(&remaining[0]);
    ASSERT_NE(knobOp, nullptr);
    ASSERT_TRUE(bool(knobOp->nodeId));
    EXPECT_EQ(*knobOp->nodeId, viewerId);
    EXPECT_EQ(knobOp->knobName, std::string(kViewerParamGain));
}

TEST_F(RenderCatalogueStateTest, UnchangedProjectGivesNoOperations)
{
    NodePtr constant, blur, viewer;
    buildGraph(&constant, &blur, &viewer);
    if (HasFatalFailure()) {
        return;
    }
    const std::vector<std::byte> bytes = RenderCatalogueState::captureGraphState(project());
    std::vector<Serialization::GraphOp> ops;
    std::string error;
    ASSERT_TRUE(RenderCatalogueState::restoreOperations(project(), bytes, &ops, &error)) << error;
    EXPECT_TRUE(ops.empty());

    doubleKnob(viewer, kViewerParamGain)->setValue(2.);
    ASSERT_TRUE(RenderCatalogueState::restoreOperations(project(), bytes, &ops, &error)) << error;
    EXPECT_TRUE(ops.empty());
}

TEST_F(RenderCatalogueStateTest, UnknownPluginFailsAndChangesNothing)
{
    NodePtr constant, blur, viewer;
    buildGraph(&constant, &blur, &viewer);
    if (HasFatalFailure()) {
        return;
    }
    const std::string constantId = constant->getNodeId();
    Serialization::ProjectSerialization captured = state();
    bool renamed = false;
    for (Serialization::NodeSerializationPtr& node : captured.nodes.nodes) {
        if (node && (node->id == constantId)) {
            node = std::make_shared<Serialization::NodeSerialization>(*node);
            node->pluginID = "net.natron.test.NoSuchPlugin";
            renamed = true;
        }
    }
    ASSERT_TRUE(renamed);
    const std::vector<std::byte> bytes = RenderCatalogueState::encodeGraphState(captured);
    constant->destroyNode(true, false);
    constant.reset();
    setBlurSize(blur, 5.);
    const Serialization::ProjectSerialization before = state();

    std::vector<Serialization::GraphOp> ops;
    std::string error;
    if (RenderCatalogueState::restoreOperations(project(), bytes, &ops, &error)) {
        bool restored = false;
        bool failed = false;
        for (const Serialization::OpResult& result : ProjectMerge::applyAllOrNothing(project(), ops, &restored)) {
            failed |= !result.applied();
        }
        EXPECT_TRUE(failed);
        EXPECT_TRUE(restored);
    } else {
        EXPECT_FALSE(error.empty());
    }
    EXPECT_TRUE(Serialization::diffSnapshots(state(), before).empty());
    EXPECT_EQ(project()->findNodeById(constantId), nullptr);
}

TEST_F(RenderCatalogueStateTest, UnreadableBytesFail)
{
    const std::vector<std::byte> bytes(16, std::byte { 7 });
    std::vector<Serialization::GraphOp> ops;
    std::string error;
    EXPECT_FALSE(RenderCatalogueState::restoreOperations(project(), bytes, &ops, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(ops.empty());
}

TEST_F(RenderCatalogueStateTest, ComparisonListsTheGraphChangesButNoViewer)
{
    NodePtr constant, blur, viewer;
    buildGraph(&constant, &blur, &viewer);
    if (HasFatalFailure()) {
        return;
    }
    NodePtr untouched = create(PLUGINID_NATRON_BLUR);
    ASSERT_NE(untouched, nullptr);
    setBlurSize(blur, 3.);
    const std::string constantId = constant->getNodeId();
    const std::string blurId = blur->getNodeId();
    const std::vector<std::byte> bytes = RenderCatalogueState::captureGraphState(project());

    setBlurSize(blur, 9.);
    NodePtr grade = create(PLUGINID_NATRON_GRADE);
    ASSERT_NE(grade, nullptr);
    NodePtr secondViewer = create(PLUGINID_NATRON_VIEWER);
    ASSERT_NE(secondViewer, nullptr);
    doubleKnob(viewer, kViewerParamGain)->setValue(1.75);
    constant->destroyNode(true, false);
    constant.reset();

    ProjectMerge::ChangeSummary summary;
    std::string error;
    ASSERT_TRUE(RenderCatalogueState::compareWithGraphState(project(), bytes, &summary, &error)) << error;
    EXPECT_TRUE(summary.viewersLeftOut);
    ASSERT_NE(summary.other, nullptr);
    ASSERT_NE(summary.source, nullptr);
    const ProjectMerge::NodeChange* changed = summary.find(blurId);
    ASSERT_NE(changed, nullptr);
    EXPECT_EQ(changed->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_FALSE(changed->knobChanges.empty());
    EXPECT_FALSE(changed->inputs.empty());
    const ProjectMerge::NodeChange* removed = summary.find(constantId);
    ASSERT_NE(removed, nullptr);
    EXPECT_EQ(removed->kind, ProjectMerge::NodeChange::eRemoved);
    const ProjectMerge::NodeChange* added = summary.find(grade->getNodeId());
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(added->kind, ProjectMerge::NodeChange::eAdded);
    // The bundle encoding the snapshot went through must not show an untouched node as changed.
    EXPECT_EQ(summary.find(untouched->getNodeId()), nullptr);
    EXPECT_EQ(summary.find(viewer->getNodeId()), nullptr);
    EXPECT_EQ(summary.find(secondViewer->getNodeId()), nullptr);
    EXPECT_EQ(summary.nodes.size(), 3u);

    setBlurSize(blur, 3.);
    const ProjectMerge::ChangeSummary again = ProjectMerge::recompare(project(), summary);
    EXPECT_TRUE(again.viewersLeftOut);
    // Deleting the Constant disconnected the Blur's input, so with its size back the Blur still
    // differs from the snapshot by that input alone.
    const ProjectMerge::NodeChange* rewired = again.find(blurId);
    ASSERT_NE(rewired, nullptr);
    EXPECT_EQ(rewired->kind, ProjectMerge::NodeChange::eChanged);
    EXPECT_TRUE(rewired->knobChanges.empty());
    EXPECT_FALSE(rewired->inputs.empty());
    EXPECT_NE(again.find(constantId), nullptr);
    EXPECT_NE(again.find(grade->getNodeId()), nullptr);
    EXPECT_EQ(again.find(viewer->getNodeId()), nullptr);
    EXPECT_EQ(again.find(secondViewer->getNodeId()), nullptr);
    EXPECT_EQ(again.nodes.size(), 3u);
}

TEST_F(RenderCatalogueStateTest, ComparisonWithUnreadableBytesFails)
{
    const std::vector<std::byte> bytes(16, std::byte { 7 });
    ProjectMerge::ChangeSummary summary;
    std::string error;
    EXPECT_FALSE(RenderCatalogueState::compareWithGraphState(project(), bytes, &summary, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(summary.nodes.empty());
}
