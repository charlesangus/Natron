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

#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "CacheStress.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphOpApply.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LiveSession/SessionShared.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/PrecompNode.h"
#include "Engine/Project.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/Yaml/ClipboardYaml.h"
#include "Serialization/Yaml/GraphOpYaml.h"
#include "Serialization/Yaml/PresetYaml.h"

NATRON_NAMESPACE_USING

namespace {

using namespace CacheStress;

const RectI kWindow(0, 0, 16, 16);

typedef std::vector<std::string> Names;

NodeGroupPtr
groupOf(const NodePtr& groupNode)
{
    return groupNode ? std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance()) : NodeGroupPtr();
}

std::string
nameOf(const NodePtr& node)
{
    return node ? node->getScriptName() : std::string();
}

// A top-level group holding one stock Input per name, made in that order so that names[i] feeds
// slot i, with the Constant sources[i] connected to slot i outside.
struct NamedGroup {
    NodePtr groupNode;
    std::vector<NodePtr> inputs;
    std::vector<NodePtr> sources;
};

class GroupInputOrderTest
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

    bool buildGroup(const std::string& groupName,
                    const Names& names,
                    NamedGroup* g)
    {
        const AppInstancePtr app = getApp();

        g->groupNode = createEmptyGroupIn(app, project());
        const NodeGroupPtr group = groupOf(g->groupNode);
        if (!group) {
            return false;
        }
        g->groupNode->setScriptName(groupName);
        for (std::size_t i = 0; i < names.size(); ++i) {
            const NodePtr source = createConstantIn(app, project(), kWindow, { 0.125 * (i + 1), 0.75 - 0.125 * i, 0.5, 1. });
            const NodePtr input = createIn(app, group, PLUGINID_NATRON_INPUT);
            if (!source || !input) {
                return false;
            }
            input->setScriptName(names[i]);
            g->sources.push_back(source);
            g->inputs.push_back(input);
        }
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (!g->groupNode->connectInput(g->sources[i], (int)i)) {
                return false;
            }
        }

        return true;
    }

    // Adds an Output that reads the group input in slot inputNb, so that the group renders what
    // that slot is fed.
    bool passThrough(const NamedGroup& g,
                     int inputNb)
    {
        const NodeGroupPtr group = groupOf(g.groupNode);
        const NodePtr output = createIn(getApp(), group, PLUGINID_NATRON_OUTPUT);

        return output && output->connectInput(group->getGroupInputNode(inputNb), 0);
    }

    bool saveAndReload(const QTemporaryDir& tmp)
    {
        const QString dirPath = tmp.path() + QLatin1Char('/');
        const QString fileName = QString::fromUtf8("group-input-order.ntpz");
        QString savedFilePath;

        if (!project()->saveProject(dirPath, fileName, &savedFilePath) || !QFile::exists(savedFilePath)) {
            return false;
        }
        project()->reset(false, true);

        return project()->loadProject(dirPath, fileName);
    }

    static Serialization::NodeSerializationPtr serialize(const NodePtr& node,
                                                         bool serializeInputs = true)
    {
        Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
        node->toSerialization(serialization.get(), serializeInputs);

        return serialization;
    }

    // The node graph's paste at engine level: each copied node, and each child of a copied group, is
    // made from its serialization under the same tree, naming and Python declaration batches, then
    // the copied nodes of each level are connected among themselves by input label. Knob links,
    // node positions and missing-plugin placeholders are left out: the input order reads none of
    // them. pastedByName maps the copied names to the pasted nodes.
    NodePtr pasteNode(const Serialization::NodeSerializationPtr& serialization,
                      const NodeCollectionPtr& parent,
                      std::map<std::string, NodePtr>* pastedByName)
    {
        CreateNodeArgs args(serialization->pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropFreshAnchorId, true);
        args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        bool isPlaceholder = false;
        const NodePtr node = getApp()->createNodeOrMissingPluginPlaceholder(args, &isPlaceholder);
        if (!node || isPlaceholder) {
            return NodePtr();
        }
        (*pastedByName)[serialization->scriptName] = node;
        const NodeGroupPtr group = groupOf(node);
        if (group && !serialization->children.empty()) {
            const NodeCollection::NamingBatch namingBatch(group);
            std::map<std::string, NodePtr> children;
            for (const Serialization::NodeSerializationPtr& child : serialization->children) {
                pasteNode(child, group, &children);
            }
            connectPasted(serialization->children, children);
        }

        return node;
    }

    static void connectPasted(const std::list<Serialization::NodeSerializationPtr>& nodes,
                              const std::map<std::string, NodePtr>& pasted)
    {
        for (const Serialization::NodeSerializationPtr& serialization : nodes) {
            const std::map<std::string, NodePtr>::const_iterator node = pasted.find(serialization->scriptName);
            if (node == pasted.end()) {
                continue;
            }
            for (const std::pair<const std::string, std::string>& input : serialization->inputs) {
                const std::map<std::string, NodePtr>::const_iterator source = pasted.find(input.second);
                const int inputNb = node->second->getInputNumberFromLabel(input.first);
                if ((source != pasted.end()) && (inputNb >= 0)) {
                    ignore_result(NodeCollection::connectNodes(inputNb, source->second, node->second));
                }
            }
        }
    }

    void pasteNodes(const std::list<Serialization::NodeSerializationPtr>& nodes,
                    const NodeCollectionPtr& parent,
                    std::map<std::string, NodePtr>* pastedByName)
    {
        std::map<std::string, NodePtr> pasted;
        {
            CreatingNodeTreeFlag_RAII creatingTree(getApp());
            const NodeCollection::NamingBatch namingBatch(parent);
            {
                const Node::PythonDeclarationBatch pythonDeclarationBatch;
                for (const Serialization::NodeSerializationPtr& serialization : nodes) {
                    pasteNode(serialization, parent, &pasted);
                }
            }
            connectPasted(nodes, pasted);
        }
        *pastedByName = pasted;
    }

    // The group and its sources as the node graph copies them to the system clipboard, read back
    // from the clipboard document.
    static std::list<Serialization::NodeSerializationPtr> clipboardOf(const NamedGroup& g)
    {
        Serialization::ClipboardSerialization clipboard;
        for (const NodePtr& source : g.sources) {
            clipboard.nodes.push_back(serialize(source));
        }
        clipboard.nodes.push_back(serialize(g.groupNode));

        return Serialization::decodeClipboardYaml(Serialization::encodeClipboardYaml(clipboard)).nodes;
    }

    // What a preset file made from node holds, read back the way Import presets reads it.
    static Serialization::NodeSerialization presetOf(const Serialization::NodeSerializationPtr& serialization)
    {
        std::list<Serialization::NodeSerializationPtr> nodes(1, serialization);
        const std::list<Serialization::NodeSerializationPtr> decoded = Serialization::decodePresetYaml(Serialization::encodePresetYaml(nodes));
        EXPECT_FALSE(decoded.empty());

        return decoded.empty() ? Serialization::NodeSerialization() : *decoded.front();
    }

    // The group's inputs are named names, in that order, each fed from outside by the node named
    // the same position of sources, and no two share an order key.
    static void expectOrder(const NodePtr& groupNode,
                            const Names& names,
                            const Names& sources)
    {
        const NodeGroupPtr group = groupOf(groupNode);
        ASSERT_TRUE(bool(group));
        ASSERT_EQ((int)names.size(), group->getNInputs());
        std::set<int> keys;
        for (std::size_t i = 0; i < names.size(); ++i) {
            SCOPED_TRACE(i);
            const NodePtr input = group->getGroupInputNode((int)i);
            ASSERT_TRUE(bool(input));
            EXPECT_EQ(names[i], input->getScriptName());
            EXPECT_EQ(names[i], group->getInputLabel((int)i));
            EXPECT_EQ(sources[i], nameOf(groupNode->getRealInput((int)i)));
            const int key = input->getEffectInstance()->getGroupInputOrder();
            EXPECT_GE(key, 0);
            keys.insert(key);
        }
        EXPECT_EQ(names.size(), keys.size());
    }

    static std::vector<Serialization::GraphOp> throughDocument(const std::vector<Serialization::GraphOp>& ops)
    {
        std::vector<Serialization::GraphOp> read;
        for (const Serialization::DecodedGraphOp& decoded : Serialization::decodeGraphOpsYaml(Serialization::encodeGraphOpsYaml(ops))) {
            EXPECT_TRUE(bool(decoded.op)) << decoded.error;
            if (decoded.op) {
                read.push_back(*decoded.op);
            }
        }

        return read;
    }

    static Names sourceNames(const NamedGroup& g)
    {
        Names names;
        for (const NodePtr& source : g.sources) {
            names.push_back(source->getScriptName());
        }

        return names;
    }
};

} // namespace

TEST_F(GroupInputOrderTest, InputsNamedOutOfOrderSurviveSaveAndLoad)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Switcher", { "Source", "Second" }, &g));
    ASSERT_TRUE(passThrough(g, 1));
    const Names sources = sourceNames(g);
    expectOrder(g.groupNode, { "Source", "Second" }, sources);

    std::string error;
    RenderedPlane before;
    RenderedPlane second;
    RenderedPlane first;
    ASSERT_TRUE(renderProbeDirect(g.groupNode, 1., 0, kWindow, true, &before, &error)) << error;
    ASSERT_TRUE(renderProbeDirect(g.sources[1], 1., 0, kWindow, true, &second, &error)) << error;
    ASSERT_TRUE(renderProbeDirect(g.sources[0], 1., 0, kWindow, true, &first, &error)) << error;
    EXPECT_EQ(std::string(), compareExact(second, before));
    EXPECT_NE(std::string(), compareExact(first, before));

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));

    const NodePtr loaded = project()->getNodeByName("Switcher");
    expectOrder(loaded, { "Source", "Second" }, sources);
    EXPECT_EQ(project()->getNodeByName(sources[0]), loaded->getRealInput(0));
    EXPECT_EQ(project()->getNodeByName(sources[1]), loaded->getRealInput(1));

    RenderedPlane after;
    ASSERT_TRUE(renderProbeDirect(loaded, 1., 0, kWindow, true, &after, &error)) << error;
    EXPECT_EQ(std::string(), compareExact(before, after));
}

TEST_F(GroupInputOrderTest, ThreeInputsNamedOutOfOrderSurviveSaveAndLoad)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Three", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);
    expectOrder(g.groupNode, { "C", "A", "B" }, sources);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("Three"), { "C", "A", "B" }, sources);
}

TEST_F(GroupInputOrderTest, RenamingAnInputKeepsItsSlot)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Renamed", { "Source", "Second" }, &g));
    const Names sources = sourceNames(g);
    g.inputs[1]->setScriptName("Alpha");
    expectOrder(g.groupNode, { "Source", "Alpha" }, sources);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("Renamed"), { "Source", "Alpha" }, sources);
}

TEST_F(GroupInputOrderTest, DeletingAMiddleInputShiftsTheConnectionsAndTheGapLoadsInOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Gap", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);
    g.inputs[1]->destroyNode(true, false);
    expectOrder(g.groupNode, { "C", "B" }, { sources[0], sources[2] });

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("Gap"), { "C", "B" }, { sources[0], sources[2] });
}

TEST_F(GroupInputOrderTest, APastedGroupKeepsItsInputOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Copied", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);

    std::map<std::string, NodePtr> pasted;
    pasteNodes(clipboardOf(g), project(), &pasted);
    ASSERT_EQ((std::size_t)4, pasted.size());
    const NodePtr copy = pasted["Copied"];
    ASSERT_TRUE(bool(copy));
    EXPECT_NE(g.groupNode, copy);
    const Names pastedSources = { nameOf(pasted[sources[0]]), nameOf(pasted[sources[1]]), nameOf(pasted[sources[2]]) };
    for (std::size_t i = 0; i < sources.size(); ++i) {
        EXPECT_NE(sources[i], pastedSources[i]);
    }
    expectOrder(copy, { "C", "A", "B" }, pastedSources);
    expectOrder(g.groupNode, { "C", "A", "B" }, sources);

    const std::string copyName = copy->getScriptName();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName(copyName), { "C", "A", "B" }, pastedSources);
}

TEST_F(GroupInputOrderTest, AGroupPastedIntoAnotherProjectKeepsItsInputOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Carried", { "Source", "Second" }, &g));
    const Names sources = sourceNames(g);
    const std::list<Serialization::NodeSerializationPtr> clipboard = clipboardOf(g);
    g = NamedGroup();
    project()->reset(false, true);
    ASSERT_FALSE(bool(project()->getNodeByName("Carried")));

    std::map<std::string, NodePtr> pasted;
    pasteNodes(clipboard, project(), &pasted);
    const NodePtr copy = pasted["Carried"];
    ASSERT_TRUE(bool(copy));
    EXPECT_EQ(std::string("Carried"), copy->getScriptName());
    expectOrder(copy, { "Source", "Second" }, sources);
}

TEST_F(GroupInputOrderTest, AnInputPastedIntoItsOwnGroupGoesLast)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Extended", { "Source", "Second" }, &g));
    const Names sources = sourceNames(g);
    const NodeGroupPtr group = groupOf(g.groupNode);

    std::map<std::string, NodePtr> pasted;
    pasteNodes(std::list<Serialization::NodeSerializationPtr>(1, serialize(g.inputs[0])), group, &pasted);
    const NodePtr copy = pasted["Source"];
    ASSERT_TRUE(bool(copy));
    ASSERT_NE(g.inputs[0], copy);
    expectOrder(g.groupNode, { "Source", "Second", copy->getScriptName() }, { sources[0], sources[1], std::string() });
    EXPECT_EQ(copy, group->getGroupInputNode(2));
}

TEST_F(GroupInputOrderTest, AGroupPresetKeepsItsInputOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Preset", { "Source", "Second" }, &g));
    const Names sources = sourceNames(g);

    // A preset sets the group's own knobs and leaves its nodes alone, so this guards against a
    // preset starting to rebuild its Inputs rather than testing a path that does.
    const Serialization::NodeSerialization preset = presetOf(serialize(g.groupNode, false));
    g.groupNode->applyPresetSerialization(preset, Node::ePresetApplyModePreset, NULL);
    expectOrder(g.groupNode, { "Source", "Second" }, sources);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("Preset"), { "Source", "Second" }, sources);
}

TEST_F(GroupInputOrderTest, APresetOnAnInputKeepsItsSlot)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("InputPreset", { "Source", "Second" }, &g));
    const Names sources = sourceNames(g);

    // From the other input: its order key would repeat that input's.
    const Serialization::NodeSerialization fromSecond = presetOf(serialize(g.inputs[1], false));
    g.inputs[0]->applyPresetSerialization(fromSecond, Node::ePresetApplyModePreset, NULL);
    expectOrder(g.groupNode, { "Source", "Second" }, sources);

    // A preset without the key would reset it.
    Serialization::NodeSerialization withoutKey = presetOf(serialize(g.inputs[0], false));
    withoutKey.knobs.remove_if([](const Serialization::KnobSerialization& knob) {
        return knob.name == kNatronGroupInputOrderParamName;
    });
    g.inputs[1]->applyPresetSerialization(withoutKey, Node::ePresetApplyModePreset, NULL);
    expectOrder(g.groupNode, { "Source", "Second" }, sources);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("InputPreset"), { "Source", "Second" }, sources);
}

TEST_F(GroupInputOrderTest, UndoAndRedoOfAGroupDeleteKeepItsInputOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Deleted", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);

    // As the node graph's Remove node(s) command does it, for a single node with no outputs.
    for (int pass = 0; pass < 2; ++pass) {
        SCOPED_TRACE(pass);
        g.groupNode->deactivate(std::list<NodePtr>(), false, true, true, false);
        EXPECT_FALSE(g.groupNode->isActivated());
        g.groupNode->activate(std::list<NodePtr>(), false, false);
        ASSERT_TRUE(g.groupNode->isActivated());
        expectOrder(g.groupNode, { "C", "A", "B" }, sources);
    }

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("Deleted"), { "C", "A", "B" }, sources);
}

TEST_F(GroupInputOrderTest, GraphOpsUndoingAndRedoingAGroupDeleteKeepItsInputOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Replayed", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);
    const Names labels = { "C", "A", "B" };
    const std::string groupId = g.groupNode->getNodeId();
    ASSERT_FALSE(groupId.empty());

    // A recorded delete and its inverse, the operations that make the group again with every
    // connection of it and of its nodes, both read back from their document.
    const std::vector<Serialization::GraphOp> forward = throughDocument(std::vector<Serialization::GraphOp>(1, Serialization::DeleteNodeOp { groupId }));
    const std::vector<Serialization::GraphOp> undo = throughDocument(LiveSession::nodeStateOps(g.groupNode));
    ASSERT_EQ((std::size_t)1, forward.size());
    ASSERT_LT(labels.size(), undo.size());
    g = NamedGroup();

    for (int pass = 0; pass < 2; ++pass) {
        SCOPED_TRACE(pass);
        for (const Serialization::OpResult& result : applyGraphOps(project(), forward)) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        EXPECT_FALSE(bool(project()->findNodeById(groupId)));
        for (const Serialization::OpResult& result : applyGraphOps(project(), undo)) {
            EXPECT_TRUE(result.applied()) << result.message;
        }
        const NodePtr restored = project()->findNodeById(groupId);
        ASSERT_TRUE(bool(restored));
        expectOrder(restored, labels, sources);
    }
}

TEST_F(GroupInputOrderTest, AGraphOpDeletingAMiddleInputShiftsTheConnectionsAndTheGapLoadsInOrder)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("OpGap", { "C", "A", "B" }, &g));
    const Names sources = sourceNames(g);
    const std::string inputId = g.inputs[1]->getNodeId();
    ASSERT_FALSE(inputId.empty());

    const std::vector<Serialization::GraphOp> forward = throughDocument(std::vector<Serialization::GraphOp>(1, Serialization::DeleteNodeOp { inputId }));
    ASSERT_EQ((std::size_t)1, forward.size());
    for (const Serialization::OpResult& result : applyGraphOps(project(), forward)) {
        EXPECT_TRUE(result.applied()) << result.message;
    }
    EXPECT_FALSE(bool(project()->findNodeById(inputId)));
    expectOrder(g.groupNode, { "C", "B" }, { sources[0], sources[2] });

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));
    expectOrder(project()->getNodeByName("OpGap"), { "C", "B" }, { sources[0], sources[2] });
}

TEST_F(GroupInputOrderTest, ADestroyedOutputLeavesItsGroup)
{
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Outputless", { "Source" }, &g));
    const NodeGroupPtr group = groupOf(g.groupNode);
    const NodePtr output = createIn(getApp(), group, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(bool(output));
    ASSERT_EQ(output, group->getOutputNode(false));

    output->destroyNode(true, false);
    EXPECT_FALSE(bool(group->getOutputNode(false)));
    EXPECT_FALSE(bool(group->getOutputNode(true)));
}

TEST_F(GroupInputOrderTest, AGroupInsideAPrecompKeepsItsSlotsWhileTheOuterProjectResets)
{
    const int baselineInstances = appPTR->getNumInstances();
    NamedGroup g;
    ASSERT_TRUE(buildGroup("Nested", { "C", "A", "B" }, &g));
    g = NamedGroup();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QString savedPath;
    ASSERT_TRUE(project()->saveProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("nested.ntpz"), &savedPath));
    project()->reset(false, true);

    NodePtr precomp = createNode(QString::fromUtf8(PLUGINID_NATRON_PRECOMP));
    ASSERT_TRUE(bool(precomp));
    KnobFile* file = dynamic_cast<KnobFile*>(precomp->getKnobByName(kPrecompParamProjectFilename).get());
    ASSERT_TRUE(file != NULL);
    file->setValue(savedPath.toStdString(), ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    PrecompNode* precompEffect = dynamic_cast<PrecompNode*>(precomp->getEffectInstance().get());
    ASSERT_TRUE(precompEffect != NULL);
    const AppInstancePtr subApp = precompEffect->getPrecompApp();
    ASSERT_TRUE(bool(subApp));

    // The group's effect is held past the teardown: its slots then show whether it was told of
    // its Inputs going while the sub-project was emptied.
    NodeGroupPtr nested = groupOf(subApp->getProject()->getNodeByName("Nested"));
    ASSERT_TRUE(bool(nested));
    ASSERT_EQ(3, nested->getNInputs());
    precompEffect = NULL;
    precomp.reset();

    project()->reset(false, true);
    EXPECT_EQ(3, nested->getNInputs());
    nested.reset();

    // The sub-app quits from a queued signal, which must not fire in a later test.
    QElapsedTimer timer;
    timer.start();
    while ((appPTR->getNumInstances() > baselineInstances) && (timer.elapsed() < 10000)) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    EXPECT_EQ(baselineInstances, appPTR->getNumInstances());
}
