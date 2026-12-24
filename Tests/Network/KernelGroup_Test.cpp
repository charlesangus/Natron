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
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Project.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

class KernelGroupTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _graph = createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    }

    virtual void TearDown() OVERRIDE
    {
        _graph.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    static NodeGroupPtr collectionOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance()) : NodeGroupPtr();
    }

    static KernelGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<KernelGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    NodePtr createIn(const NodePtr& parent,
                     const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, collectionOf(parent));
    }

    NodePtr createGroup()
    {
        return createIn(_graph, PLUGINID_KERNEL_GROUP);
    }

    // The nodes of group built from pluginId, in the group's order.
    static std::vector<NodePtr> nodesOf(const NodePtr& group,
                                        const std::string& pluginId)
    {
        std::vector<NodePtr> ret;
        const NodeGroupPtr collection = collectionOf(group);
        if (collection) {
            for (const NodePtr& node : collection->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    ret.push_back(node);
                }
            }
        }

        return ret;
    }

    static void setPortName(const NodePtr& node,
                            const std::string& name)
    {
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kKernelGroupParamPortName));
        ASSERT_TRUE(bool(knob));
        knob->setValue(name);
    }

    // Sets the text of the list knob of a Code or block node, as editing it in the panel does.
    static void setList(const NodePtr& node,
                        const char* knobName,
                        const std::string& text)
    {
        const NetworkNode* effect = node ? dynamic_cast<const NetworkNode*>(node->getEffectInstance().get()) : nullptr;
        const KnobStringPtr knob = effect ? std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(knobName)) : KnobStringPtr();
        ASSERT_TRUE(bool(knob));
        knob->setValue(text);
    }

    static KernelCodeNode* codeOf(const NodePtr& node)
    {
        return node ? dynamic_cast<KernelCodeNode*>(node->getEffectInstance().get()) : nullptr;
    }

    // A Code node with the given lists, in the top graph.
    NodePtr createCode(const std::string& inputs,
                       const std::string& outputs)
    {
        NodePtr node = createIn(_graph, PLUGINID_KERNEL_CODE);
        EXPECT_TRUE(node != nullptr);
        if (node) {
            setList(node, kKernelCodeParamInputs, inputs);
            setList(node, kKernelCodeParamOutputs, outputs);
        }

        return node;
    }

    static void setType(const NodePtr& node,
                        const std::string& type)
    {
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kKernelGroupParamType));
        ASSERT_TRUE(bool(knob));
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&type](const ChoiceOption& entry) { return entry.id == type; });
        ASSERT_TRUE(it != entries.end()) << type;
        knob->setValue((int)(it - entries.begin()));
    }

    // A new Group whose only Group Output is typed type.
    NodePtr groupWithOutputType(const std::string& type)
    {
        NodePtr group = createGroup();
        const std::vector<NodePtr> outputs = nodesOf(group, PLUGINID_KERNEL_GROUPOUTPUT);
        EXPECT_EQ(1u, outputs.size());
        if (!outputs.empty()) {
            setType(outputs.front(), type);
        }

        return group;
    }

    static std::vector<std::string> outputNames(const NetworkPorts& ports)
    {
        std::vector<std::string> ret;
        for (const OutputPortDescriptor& output : ports.getOutputPorts()) {
            ret.push_back(output.name);
        }

        return ret;
    }

    NodePtr _graph;
};

TEST_F(KernelGroupTest, TheGraphPanelOpensOnTheControlsPageAndKeepsTheNodePage)
{
    ASSERT_TRUE(_graph != nullptr);
    const std::vector<KnobIPtr> knobs = _graph->getEffectInstance()->getKnobs_mt_safe();
    std::vector<std::string> pages;
    for (const KnobIPtr& knob : knobs) {
        // The panel skips a page with no children (the empty "Settings" page), so it never shows as a tab.
        KnobPage* page = dynamic_cast<KnobPage*>(knob.get());
        if (page && !page->getChildren().empty()) {
            pages.push_back(knob->getLabel());
        }
    }
    ASSERT_FALSE(pages.empty());
    EXPECT_EQ(std::string("Controls"), pages.front());
    EXPECT_NE(pages.end(), std::find(pages.begin(), pages.end(), std::string(NATRON_PARAMETER_PAGE_NAME_EXTRA)));
    EXPECT_TRUE(_graph->getKnobByName("exportAsPyPlug") != nullptr);
}

TEST_F(KernelGroupTest, ANewGroupPassesAFloatInputThroughToAFloatOutput)
{
    NodePtr node = createGroup();
    KernelGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);

    EXPECT_EQ((std::vector<std::string> { "in" }), group->getPorts());
    ASSERT_EQ(1, node->getNInputs());
    const std::optional<PortDescriptor> input = node->getInputPortDescriptor(0);
    ASSERT_TRUE(input.has_value());
    EXPECT_EQ(std::string("float"), input->type);
    ASSERT_EQ(1u, group->getOutputPorts().size());
    EXPECT_EQ(std::string("out"), group->getOutputPorts().front().name);
    EXPECT_EQ(std::string("float"), group->getOutputPorts().front().type);

    const std::vector<NodePtr> inputs = nodesOf(node, PLUGINID_KERNEL_GROUPINPUT);
    const std::vector<NodePtr> outputs = nodesOf(node, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_EQ(1u, inputs.size());
    ASSERT_EQ(1u, outputs.size());
    EXPECT_EQ(inputs.front(), outputs.front()->getRealInput(0));
    EXPECT_EQ((std::vector<NodePtr> { outputs.front() }), group->getGroupOutputNodes());
    EXPECT_EQ(outputs.front(), group->getResultNode());
}

TEST_F(KernelGroupTest, OutputsTypeCheckDownstream)
{
    NodePtr ints = groupWithOutputType("int");
    NodePtr strings = groupWithOutputType("string");
    NodePtr downstream = createGroup();
    KernelGroup* group = groupOf(downstream);
    ASSERT_TRUE(ints && strings && group);
    ASSERT_EQ(std::string("int"), groupOf(ints)->getOutputPorts().front().type);

    EXPECT_EQ(NetworkPorts::eConnectionOk, NetworkPorts::checkConnection(*groupOf(ints), "out", *group, "in"));
    EXPECT_EQ(NetworkPorts::eConnectionTypeMismatch, NetworkPorts::checkConnection(*groupOf(strings), "out", *group, "in"));
    EXPECT_EQ(NetworkPorts::eConnectionTypeMismatch, NetworkPorts::checkInputConnection(strings, *downstream, 0));

    std::string reason;
    EXPECT_FALSE(group->connectPort(0, strings, "out", &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(downstream->getRealInput(0));
    EXPECT_TRUE(group->connectPort(0, ints, "out", &reason)) << reason;
    EXPECT_EQ(ints, downstream->getRealInput(0));
}

TEST_F(KernelGroupTest, ChangingAGroupOutputTypeRetypesTheGroupsOutput)
{
    NodePtr node = createGroup();
    KernelGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    const std::vector<NodePtr> outputs = nodesOf(node, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_EQ(1u, outputs.size());

    setType(outputs.front(), "vector");
    ASSERT_EQ(1u, group->getOutputPorts().size());
    EXPECT_EQ(std::string("vector"), group->getOutputPorts().front().type);
    setPortName(outputs.front(), "renamed");
    EXPECT_EQ(std::string("renamed"), group->getOutputPorts().front().name);
}

TEST_F(KernelGroupTest, AChosenOutputNameSurvivesConnectSaveLoadAndPaste)
{
    NodePtr upstream = createGroup();
    NodePtr downstream = createGroup();
    ASSERT_TRUE(upstream && downstream);
    NodePtr second = createIn(upstream, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "second");
    EXPECT_EQ((std::vector<std::string> { "out", "second" }), outputNames(*groupOf(upstream)));

    ASSERT_TRUE(groupOf(downstream)->connectPort(0, upstream, "second"));
    EXPECT_EQ(std::string("second"), groupOf(downstream)->getOutputForInput("in"));
    EXPECT_EQ(upstream, downstream->getRealInput(0));

    Serialization::NodeSerializationPtr upstreamCopy = std::make_shared<Serialization::NodeSerialization>();
    Serialization::NodeSerializationPtr downstreamCopy = std::make_shared<Serialization::NodeSerialization>();
    upstream->toSerialization(upstreamCopy.get(), false);
    downstream->toSerialization(downstreamCopy.get(), false);
    NodePtr pasted[2];
    const Serialization::NodeSerializationPtr copies[2] = { upstreamCopy, downstreamCopy };
    for (int i = 0; i < 2; ++i) {
        CreateNodeArgs args(copies[i]->pluginID, collectionOf(_graph));
        args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, copies[i]);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        pasted[i] = getApp()->createNode(args);
        ASSERT_TRUE(pasted[i] != nullptr);
        // As a paste does, the Group's inner nodes are made after the Group itself.
        const NodeGroupPtr pastedGroup = std::dynamic_pointer_cast<NodeGroup>(pasted[i]->getEffectInstance());
        ASSERT_TRUE(bool(pastedGroup));
        std::map<std::string, bool> moduleUpdatesProcessed;
        EXPECT_TRUE(NodeCollection::restoreFromSerialization(copies[i]->children, pastedGroup, true, &moduleUpdatesProcessed));
    }
    ASSERT_TRUE(groupOf(pasted[0]) && groupOf(pasted[1]));
    EXPECT_EQ((std::vector<std::string> { "out", "second" }), outputNames(*groupOf(pasted[0])));
    EXPECT_EQ(std::string("second"), groupOf(pasted[1])->getOutputForInput("in"));
    ASSERT_TRUE(pasted[1]->connectInput(pasted[0], 0));
    EXPECT_EQ(std::string("second"), groupOf(pasted[1])->getOutputForInput("in"));

    const std::string upstreamName = upstream->getFullyQualifiedName();
    const std::string downstreamName = downstream->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("group.ntpz"), &yaml));

    upstream.reset();
    downstream.reset();
    second.reset();
    pasted[0].reset();
    pasted[1].reset();
    _graph.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("group.ntpz")));
    NodePtr loadedUpstream = app->getNodeByFullySpecifiedName(upstreamName);
    NodePtr loadedDownstream = app->getNodeByFullySpecifiedName(downstreamName);
    ASSERT_TRUE(loadedUpstream && loadedDownstream);
    ASSERT_TRUE(groupOf(loadedUpstream) && groupOf(loadedDownstream));
    EXPECT_EQ((std::vector<std::string> { "out", "second" }), outputNames(*groupOf(loadedUpstream)));
    EXPECT_EQ(loadedUpstream, loadedDownstream->getRealInput(0));
    EXPECT_EQ(std::string("second"), groupOf(loadedDownstream)->getOutputForInput("in"));
}

// Python's Effect.setOutputForInput() checks with acceptsOutputForInput() before it records the
// name.
TEST_F(KernelGroupTest, ThePythonOutputChoiceWorksOnAGroup)
{
    NodePtr upstream = createGroup();
    NodePtr downstream = createGroup();
    ASSERT_TRUE(upstream && downstream);
    NodePtr second = createIn(upstream, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "second");
    setType(second, "string");
    ASSERT_TRUE(downstream->connectInput(upstream, 0));

    NetworkPorts* ports = networkPortsOf(downstream);
    ASSERT_TRUE(ports != nullptr);
    EXPECT_TRUE(ports->acceptsOutputForInput("in", "out"));
    EXPECT_FALSE(ports->acceptsOutputForInput("in", "second"));
    EXPECT_FALSE(ports->acceptsOutputForInput("in", "missing"));
    EXPECT_FALSE(ports->acceptsOutputForInput("nosuchinput", "out"));
    EXPECT_TRUE(ports->acceptsOutputForInput("in", ""));

    setType(second, "int");
    ASSERT_TRUE(ports->acceptsOutputForInput("in", "second"));
    ports->setOutputForInput("in", "second");
    EXPECT_EQ(std::string("second"), ports->getOutputForInput("in"));
    EXPECT_EQ(NetworkPorts::eConnectionOk, NetworkPorts::checkInputConnection(upstream, *downstream, 0));
}

TEST_F(KernelGroupTest, InputsKeepTheirOrderAcrossSaveAndLoad)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(node != nullptr);
    // Loading restores a group's nodes in script-name order, which here is not the input order.
    const char* const nodeNames[2] = { "BInput", "AInput" };
    const char* const portNames[2] = { "zeta", "alpha" };
    for (int i = 0; i < 2; ++i) {
        CreateNodeArgs args(PLUGINID_KERNEL_GROUPINPUT, collectionOf(node));
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, nodeNames[i]);
        NodePtr connector = getApp()->createNode(args);
        ASSERT_TRUE(connector != nullptr);
        setPortName(connector, portNames[i]);
    }
    const std::vector<std::string> expected { "in", "zeta", "alpha" };
    ASSERT_EQ(expected, groupOf(node)->getPorts());
    ASSERT_EQ(3, node->getNInputs());
    EXPECT_EQ(std::string("alpha"), node->getInputLabel(2));

    const std::string name = node->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("order.ntpz"), &yaml));
    node.reset();
    _graph.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("order.ntpz")));
    NodePtr loaded = app->getNodeByFullySpecifiedName(name);
    ASSERT_TRUE(loaded != nullptr);
    ASSERT_TRUE(groupOf(loaded) != nullptr);
    EXPECT_EQ(expected, groupOf(loaded)->getPorts());
    ASSERT_EQ(3, loaded->getNInputs());
    EXPECT_EQ(std::string("zeta"), loaded->getInputLabel(1));
}

TEST_F(KernelGroupTest, AGroupTakesConnectorsAndNestedGroupsButNoStockInput)
{
    NodePtr node = createGroup();
    KernelGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);

    std::string reason;
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_NATRON_INPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(createIn(node, PLUGINID_NATRON_INPUT));
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_KERNEL_OUTPUT, nullptr));
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_KERNEL_GROUPINPUT, nullptr));
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_KERNEL_GROUPOUTPUT, nullptr));

    NodePtr nested = createIn(node, PLUGINID_KERNEL_GROUP);
    ASSERT_TRUE(nested != nullptr);
    ASSERT_TRUE(groupOf(nested) != nullptr);
    EXPECT_EQ((std::vector<std::string> { "in" }), groupOf(nested)->getPorts());
}

TEST_F(KernelGroupTest, ConnectorsStayOutsideOfGroups)
{
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(collectionOf(_graph).get());
    ASSERT_TRUE(builder != nullptr);

    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_KERNEL_GROUPINPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_KERNEL_GROUPOUTPUT, nullptr));
    EXPECT_FALSE(createIn(_graph, PLUGINID_KERNEL_GROUPINPUT));
    EXPECT_FALSE(createIn(_graph, PLUGINID_KERNEL_GROUPOUTPUT));
}

TEST_F(KernelGroupTest, OnlyGroupsNestInsideKernelBuilders)
{
    NodePtr node = createGroup();
    KernelGroup* group = groupOf(node);
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(collectionOf(_graph).get());
    ASSERT_TRUE(group != nullptr);
    ASSERT_TRUE(builder != nullptr);

    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_NATRON_GEOKERNELGRAPH, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_NATRON_GEOKERNELGRAPH, nullptr));
    EXPECT_FALSE(builder->refusesNewNode(PLUGINID_KERNEL_GROUP, nullptr));
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_KERNEL_GROUP, nullptr));
    EXPECT_FALSE(createIn(_graph, PLUGINID_NATRON_GEOKERNELGRAPH));
    EXPECT_FALSE(createIn(node, PLUGINID_NATRON_GEOKERNELGRAPH));
}

TEST_F(KernelGroupTest, ANodeFedByAGroupInputHasTheFedKnobDisabled)
{
    NodePtr group = createGroup();
    ASSERT_TRUE(group != nullptr);
    const std::vector<NodePtr> inputs = nodesOf(group, PLUGINID_KERNEL_GROUPINPUT);
    ASSERT_EQ(1u, inputs.size());
    NodePtr add = createIn(group, "kernel_Add");
    ASSERT_TRUE(add != nullptr);
    NetworkNode* network = dynamic_cast<NetworkNode*>(add->getEffectInstance().get());
    ASSERT_TRUE(network != nullptr);
    const std::vector<std::string> ports = network->getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), std::string("input1"));
    ASSERT_TRUE(port != ports.end());
    const int inputNb = (int)(port - ports.begin());
    const KnobIPtr knob = network->getAttributeKnob("input1");
    ASSERT_TRUE(bool(knob));
    EXPECT_TRUE(knob->isEnabled(0));

    // The Group's own input is left unconnected, so only the connector feeds the node.
    ASSERT_TRUE(add->connectInput(inputs.front(), inputNb));
    EXPECT_EQ(inputs.front(), add->getRealInput(inputNb));
    EXPECT_FALSE(knob->isEnabled(0));

    add->disconnectInput(inputNb);
    EXPECT_TRUE(knob->isEnabled(0));
}

TEST_F(KernelGroupTest, RelabellingAnUnnamedConnectorKeepsItsReadersWired)
{
    NodePtr feeder = createCode("float value", "float a\nfloat b");
    NodePtr upstream = createGroup();
    NodePtr downstream = createGroup();
    ASSERT_TRUE(feeder && upstream && downstream);
    const std::vector<NodePtr> inputs = nodesOf(upstream, PLUGINID_KERNEL_GROUPINPUT);
    const std::vector<NodePtr> outputs = nodesOf(upstream, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_EQ(1u, inputs.size());
    ASSERT_EQ(1u, outputs.size());

    setPortName(inputs.front(), "");
    setPortName(outputs.front(), "");
    inputs.front()->setScriptName("speed");
    outputs.front()->setScriptName("result");
    ASSERT_TRUE(groupOf(upstream)->connectPort(0, feeder, "b"));
    ASSERT_TRUE(groupOf(downstream)->connectPort(0, upstream, "result"));

    inputs.front()->setScriptName("velocity");
    EXPECT_EQ((std::vector<std::string> { "velocity" }), groupOf(upstream)->getPorts());
    EXPECT_EQ(feeder, upstream->getRealInput(0));
    EXPECT_EQ(std::string("b"), groupOf(upstream)->getOutputForInput("velocity"));

    outputs.front()->setScriptName("total");
    EXPECT_EQ((std::vector<std::string> { "total" }), outputNames(*groupOf(upstream)));
    EXPECT_EQ(upstream, downstream->getRealInput(0));
    EXPECT_EQ(std::string("total"), groupOf(downstream)->getOutputForInput("in"));

    // Undoing a rename sets the old name back.
    inputs.front()->setScriptName("speed");
    outputs.front()->setScriptName("result");
    EXPECT_EQ(std::string("b"), groupOf(upstream)->getOutputForInput("speed"));
    EXPECT_EQ(std::string("result"), groupOf(downstream)->getOutputForInput("in"));
}

TEST_F(KernelGroupTest, NoStockInputCanReachAGroup)
{
    // The graph's only Input nodes are its typed ones, so no stock Input is there to feed a Group.
    const NetworkBuilder* graph = dynamic_cast<const NetworkBuilder*>(_graph->getEffectInstance().get());
    ASSERT_TRUE(graph != nullptr);
    std::string reason;
    EXPECT_TRUE(graph->refusesNewNode(PLUGINID_NATRON_INPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(createIn(_graph, PLUGINID_NATRON_INPUT));
}

TEST(KernelPortRename, OneChangedNameInAnUnchangedCountIsARename)
{
    std::string from;
    std::string to;
    typedef std::vector<std::string> Names;

    EXPECT_TRUE(NetworkPorts::detectPortRename(Names { "a", "b", "c" }, Names { "a", "x", "c" }, &from, &to));
    EXPECT_EQ(std::string("b"), from);
    EXPECT_EQ(std::string("x"), to);
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a", "b" }, Names { "a", "b" }, &from, &to));
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a", "b" }, Names { "x", "y" }, &from, &to));
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a", "b" }, Names { "a" }, &from, &to));
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a" }, Names { "a", "b" }, &from, &to));
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a", "b" }, Names { "b", "a" }, &from, &to));
    EXPECT_FALSE(NetworkPorts::detectPortRename(Names { "a", "b" }, Names { "a", "a" }, &from, &to));
}

TEST_F(KernelGroupTest, RenamingACodeOutputKeepsTheDownstreamWiringThroughUndoAndSaveLoad)
{
    NodePtr upstream = createCode("float value", "float a\nfloat b");
    NodePtr downstream = createCode("float x", "float result");
    ASSERT_TRUE(upstream && downstream);
    NetworkPorts* reader = networkPortsOf(downstream);
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(reader->connectPort(0, upstream, "b"));

    setList(upstream, kKernelCodeParamOutputs, "float a\nfloat c");
    EXPECT_EQ(std::string("c"), reader->getOutputForInput("x"));
    EXPECT_EQ(upstream, downstream->getRealInput(0));

    // Undoing the knob edit sets the old text back, and redo sets the new one again.
    setList(upstream, kKernelCodeParamOutputs, "float a\nfloat b");
    EXPECT_EQ(std::string("b"), reader->getOutputForInput("x"));
    EXPECT_EQ(upstream, downstream->getRealInput(0));
    setList(upstream, kKernelCodeParamOutputs, "float a\nfloat c");
    EXPECT_EQ(std::string("c"), reader->getOutputForInput("x"));

    const std::string upstreamName = upstream->getFullyQualifiedName();
    const std::string downstreamName = downstream->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("rename.ntpz"), &yaml));
    upstream.reset();
    downstream.reset();
    _graph.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("rename.ntpz")));
    NodePtr loadedUpstream = app->getNodeByFullySpecifiedName(upstreamName);
    NodePtr loadedDownstream = app->getNodeByFullySpecifiedName(downstreamName);
    ASSERT_TRUE(loadedUpstream && loadedDownstream);
    EXPECT_EQ(loadedUpstream, loadedDownstream->getRealInput(0));
    ASSERT_TRUE(networkPortsOf(loadedDownstream) != nullptr);
    EXPECT_EQ(std::string("c"), networkPortsOf(loadedDownstream)->getOutputForInput("x"));
}

TEST_F(KernelGroupTest, RemovingACodeOutputDropsTheDownstreamChoice)
{
    NodePtr upstream = createCode("float value", "float a\nfloat b");
    NodePtr downstream = createCode("float x", "float result");
    ASSERT_TRUE(upstream && downstream);
    NetworkPorts* reader = networkPortsOf(downstream);
    ASSERT_TRUE(reader && reader->connectPort(0, upstream, "b"));

    setList(upstream, kKernelCodeParamOutputs, "float a");
    EXPECT_EQ(std::string(), reader->getOutputForInput("x"));
    EXPECT_EQ(upstream, downstream->getRealInput(0));
}

TEST_F(KernelGroupTest, RenamingACodeInputKeepsItsUpstreamAndOutputChoice)
{
    NodePtr feeder = createCode("float value", "float a\nfloat b");
    NodePtr node = createCode("float x\nfloat y", "float result");
    ASSERT_TRUE(feeder && node);
    NetworkPorts* ports = networkPortsOf(node);
    ASSERT_TRUE(ports && ports->connectPort(1, feeder, "b"));

    setList(node, kKernelCodeParamInputs, "float x\nfloat z");
    EXPECT_EQ((std::vector<std::string> { "x", "z" }), ports->getPorts());
    EXPECT_EQ(feeder, node->getRealInput(1));
    EXPECT_EQ(std::string("b"), ports->getOutputForInput("z"));
    EXPECT_EQ(std::string(), ports->getOutputForInput("y"));

    setList(node, kKernelCodeParamInputs, "float x\nfloat y");
    EXPECT_EQ(feeder, node->getRealInput(1));
    EXPECT_EQ(std::string("b"), ports->getOutputForInput("y"));
}

TEST_F(KernelGroupTest, RenamingABlockValueKeepsBothSidesWired)
{
    NodePtr feeder = createCode("float value", "float r");
    NodePtr begin = createIn(_graph, PLUGINID_KERNEL_FORLOOPBEGIN);
    NodePtr reader = createCode("float x", "float result");
    ASSERT_TRUE(feeder && begin && reader);
    setList(begin, kKernelBlockParamValues, "float a\nfloat b");
    NetworkPorts* beginPorts = networkPortsOf(begin);
    NetworkPorts* readerPorts = networkPortsOf(reader);
    ASSERT_TRUE(beginPorts && readerPorts);
    const std::vector<std::string> ports = beginPorts->getPorts();
    const std::vector<std::string>::const_iterator b = std::find(ports.begin(), ports.end(), "b");
    ASSERT_TRUE(b != ports.end());
    const int bIndex = (int)(b - ports.begin());
    ASSERT_TRUE(beginPorts->connectPort(bIndex, feeder, "r"));
    ASSERT_TRUE(readerPorts->connectPort(0, begin, "b"));

    setList(begin, kKernelBlockParamValues, "float a\nfloat c");
    EXPECT_EQ(feeder, begin->getRealInput(bIndex));
    EXPECT_EQ(std::string("r"), beginPorts->getOutputForInput("c"));
    EXPECT_EQ(begin, reader->getRealInput(0));
    EXPECT_EQ(std::string("c"), readerPorts->getOutputForInput("x"));

    setList(begin, kKernelBlockParamValues, "float a\nfloat b");
    EXPECT_EQ(feeder, begin->getRealInput(bIndex));
    EXPECT_EQ(std::string("r"), beginPorts->getOutputForInput("b"));
    EXPECT_EQ(std::string("b"), readerPorts->getOutputForInput("x"));
}

TEST_F(KernelGroupTest, RenamingAGroupOutputKeepsTheOuterWiringThroughUndoAndSaveLoad)
{
    NodePtr upstream = createGroup();
    NodePtr downstream = createGroup();
    ASSERT_TRUE(upstream && downstream);
    NodePtr second = createIn(upstream, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "second");
    ASSERT_TRUE(groupOf(downstream)->connectPort(0, upstream, "second"));

    setPortName(second, "renamed");
    EXPECT_EQ((std::vector<std::string> { "out", "renamed" }), outputNames(*groupOf(upstream)));
    EXPECT_EQ(std::string("renamed"), groupOf(downstream)->getOutputForInput("in"));
    EXPECT_EQ(upstream, downstream->getRealInput(0));

    setPortName(second, "second");
    EXPECT_EQ(std::string("second"), groupOf(downstream)->getOutputForInput("in"));
    setPortName(second, "renamed");
    EXPECT_EQ(std::string("renamed"), groupOf(downstream)->getOutputForInput("in"));

    const std::string upstreamName = upstream->getFullyQualifiedName();
    const std::string downstreamName = downstream->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("grouprename.ntpz"), &yaml));
    upstream.reset();
    downstream.reset();
    second.reset();
    _graph.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("grouprename.ntpz")));
    NodePtr loadedUpstream = app->getNodeByFullySpecifiedName(upstreamName);
    NodePtr loadedDownstream = app->getNodeByFullySpecifiedName(downstreamName);
    ASSERT_TRUE(loadedUpstream && loadedDownstream);
    ASSERT_TRUE(groupOf(loadedUpstream) && groupOf(loadedDownstream));
    EXPECT_EQ((std::vector<std::string> { "out", "renamed" }), outputNames(*groupOf(loadedUpstream)));
    EXPECT_EQ(loadedUpstream, loadedDownstream->getRealInput(0));
    EXPECT_EQ(std::string("renamed"), groupOf(loadedDownstream)->getOutputForInput("in"));
}

TEST_F(KernelGroupTest, RenamingAGroupInputKeepsItsUpstream)
{
    NodePtr feeder = createCode("float value", "float a\nfloat b");
    NodePtr group = createGroup();
    ASSERT_TRUE(feeder && group);
    ASSERT_TRUE(groupOf(group)->connectPort(0, feeder, "b"));
    const std::vector<NodePtr> inputs = nodesOf(group, PLUGINID_KERNEL_GROUPINPUT);
    ASSERT_EQ(1u, inputs.size());

    setPortName(inputs.front(), "renamed");
    EXPECT_EQ((std::vector<std::string> { "renamed" }), groupOf(group)->getPorts());
    EXPECT_EQ(feeder, group->getRealInput(0));
    EXPECT_EQ(std::string("b"), groupOf(group)->getOutputForInput("renamed"));

    setPortName(inputs.front(), "in");
    EXPECT_EQ(feeder, group->getRealInput(0));
    EXPECT_EQ(std::string("b"), groupOf(group)->getOutputForInput("in"));
}

TEST_F(KernelGroupTest, DuplicatePortNamesAreAProblem)
{
    NodePtr group = createGroup();
    ASSERT_TRUE(group != nullptr);
    EXPECT_TRUE(groupOf(group)->getProblem().empty());
    NodePtr second = createIn(group, PLUGINID_KERNEL_GROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "out");
    EXPECT_FALSE(groupOf(group)->getProblem().empty());
    setPortName(second, "other");
    EXPECT_TRUE(groupOf(group)->getProblem().empty());

    NodePtr extraInput = createIn(group, PLUGINID_KERNEL_GROUPINPUT);
    ASSERT_TRUE(extraInput != nullptr);
    setPortName(extraInput, "in");
    EXPECT_FALSE(groupOf(group)->getProblem().empty());

    NodePtr code = createCode("float a\nfloat a", "float r\nfloat r");
    ASSERT_TRUE(code != nullptr);
    EXPECT_FALSE(codeOf(code)->getProblem().empty());
}
