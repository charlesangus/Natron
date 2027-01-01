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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "CacheStress.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"

#include "Serialization/Ops/GraphOp.h"

NATRON_NAMESPACE_USING

namespace {

using namespace CacheStress;

const RectI kWindow(0, 0, 16, 16);

NodeGroupPtr
groupOf(const NodePtr& groupNode)
{
    return groupNode ? std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance()) : NodeGroupPtr();
}

// A Python keyword as the initial name makes Node::load throw while naming the node, right after
// its effect is made and before its data, inputs and knobs are.
class NodeLoadFailureTest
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

    NodePtr createNamed(const NodeCollectionPtr& parent,
                        const std::string& pluginID,
                        const std::string& name)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);

        return getApp()->createNode(args);
    }

    // A Constant made and rendered after the failure, so the app is known to still work.
    void expectConstantRenders()
    {
        const NodePtr constant = createConstantIn(getApp(), project(), kWindow, { 0.25, 0.5, 0.75, 1. });
        ASSERT_TRUE(constant != nullptr);
        std::string error;
        RenderedPlane plane;
        EXPECT_TRUE(renderProbeDirect(constant, 1., 0, kWindow, true, &plane, &error)) << error;
    }
};

} // namespace

TEST_F(NodeLoadFailureTest, TopLevelNodeFailsCleanly)
{
    const std::size_t before = project()->getNodes().size();

    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_DOT, "class") == nullptr);
    EXPECT_EQ(before, project()->getNodes().size());
    EXPECT_TRUE(project()->getNodeByName("class") == nullptr);

    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_CONSTANT, "in") == nullptr);
    EXPECT_EQ(before, project()->getNodes().size());

    const NodePtr dot = createNamed(project(), PLUGINID_NATRON_DOT, "Kept");
    ASSERT_TRUE(dot != nullptr);
    EXPECT_EQ(std::string("Kept"), dot->getScriptName());
    expectConstantRenders();
}

TEST_F(NodeLoadFailureTest, GroupFailsCleanly)
{
    const std::size_t before = project()->getNodes().size();

    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_GROUP, "class") == nullptr);
    EXPECT_EQ(before, project()->getNodes().size());

    const NodePtr groupNode = createEmptyGroupIn(getApp(), project());
    ASSERT_TRUE(groupOf(groupNode) != nullptr);
    expectConstantRenders();
}

// The failing node is a group input, which its group tracks once it is announced, made inside a
// group whose existing input is connected and rendered through.
TEST_F(NodeLoadFailureTest, NodeInsideConnectedGroupFailsCleanly)
{
    const AppInstancePtr app = getApp();
    const NodePtr groupNode = createEmptyGroupIn(app, project());
    const NodeGroupPtr group = groupOf(groupNode);
    ASSERT_TRUE(group != nullptr);
    const NodePtr source = createConstantIn(app, project(), kWindow, { 0.125, 0.75, 0.5, 1. });
    const NodePtr input = createIn(app, group, PLUGINID_NATRON_INPUT);
    const NodePtr output = createIn(app, group, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(source && input && output);
    ASSERT_TRUE(output->connectInput(input, 0));
    ASSERT_TRUE(groupNode->connectInput(source, 0));
    const std::size_t inside = group->getNodes().size();
    const std::size_t topLevel = project()->getNodes().size();

    EXPECT_TRUE(createNamed(group, PLUGINID_NATRON_INPUT, "in") == nullptr);
    EXPECT_TRUE(createNamed(group, PLUGINID_NATRON_DOT, "class") == nullptr);
    EXPECT_EQ(inside, group->getNodes().size());
    EXPECT_EQ(topLevel, project()->getNodes().size());
    EXPECT_EQ(1, groupNode->getNInputs());
    EXPECT_EQ(input, group->getGroupInputNode(0));
    EXPECT_EQ(source, groupNode->getInput(0));

    std::string error;
    RenderedPlane throughGroup;
    RenderedPlane direct;
    ASSERT_TRUE(renderProbeDirect(groupNode, 1., 0, kWindow, true, &throughGroup, &error)) << error;
    ASSERT_TRUE(renderProbeDirect(source, 1., 0, kWindow, true, &direct, &error)) << error;
    EXPECT_EQ(std::string(), compareExact(direct, throughGroup));

    const NodePtr second = createIn(app, group, PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(second != nullptr);
    EXPECT_EQ(2, groupNode->getNInputs());
    expectConstantRenders();
}

// Their roto context is made after naming, so the teardown runs without one.
TEST_F(NodeLoadFailureTest, RotoNodesFailCleanly)
{
    const std::size_t before = project()->getNodes().size();

    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_ROTOPAINT, "class") == nullptr);
    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_ROTO, "in") == nullptr);
    EXPECT_EQ(before, project()->getNodes().size());

    const NodePtr paint = createNamed(project(), PLUGINID_NATRON_ROTOPAINT, "Paint");
    ASSERT_TRUE(paint != nullptr);
    EXPECT_TRUE(paint->getRotoContext() != nullptr);
    expectConstantRenders();
}

// A peer never got the failed node, so no edit may name it.
TEST_F(NodeLoadFailureTest, FailedNodeRecordsNoEdit)
{
    const NodePtr groupNode = createEmptyGroupIn(getApp(), project());
    const NodeGroupPtr group = groupOf(groupNode);
    ASSERT_TRUE(group != nullptr);

    GraphEditRecorder* recorder = project()->getGraphEditRecorder();
    ASSERT_TRUE(recorder != nullptr);
    std::vector<Serialization::GraphOp> ops;
    const int subscription = recorder->subscribe([&ops](const std::vector<Serialization::GraphOp>& delivered) {
        ops.insert(ops.end(), delivered.begin(), delivered.end());
    });

    EXPECT_TRUE(createNamed(project(), PLUGINID_NATRON_DOT, "class") == nullptr);
    EXPECT_TRUE(createNamed(group, PLUGINID_NATRON_ROTOPAINT, "in") == nullptr);
    recorder->flush();
    recorder->unsubscribe(subscription);

    EXPECT_EQ(0u, ops.size());
}
