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

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/ProjectBundleTestHelpers.h"
#include "Serialization/ProjectSerialization.h"

NATRON_NAMESPACE_USING

namespace {

MtlxShaderNode*
mtlxEffect(const NodePtr& node)
{
    return node ? dynamic_cast<MtlxShaderNode*>(node->getEffectInstance().get()) : nullptr;
}

KnobChoicePtr
typeKnobOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kMtlxShaderNodeParamType)) : KnobChoicePtr();
}

// The index of type among the variants of node's plug-in, -1 when it has none.
int
variantIndex(const NodePtr& node,
             const std::string& type)
{
    MtlxShaderNode* effect = mtlxEffect(node);
    const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;

    for (std::size_t i = 0; variants && (i < variants->size()); ++i) {
        if ((*variants)[i].type == type) {
            return (int)i;
        }
    }

    return -1;
}

std::string
currentType(const NodePtr& node)
{
    MtlxShaderNode* effect = mtlxEffect(node);
    const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;

    if (!variants || (effect->getVariantIndex() < 0) || (effect->getVariantIndex() >= (int)variants->size())) {
        return std::string();
    }

    return (*variants)[effect->getVariantIndex()].type;
}

std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = 0;

    if (!node || !node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
}

// The node of pluginID in nodes or in the groups below them, null when there is none.
Serialization::NodeSerializationPtr
findNestedSerializedNode(const std::list<Serialization::NodeSerializationPtr>& nodes,
                         const std::string& pluginID)
{
    for (const Serialization::NodeSerializationPtr& node : nodes) {
        if (node->pluginID == pluginID) {
            return node;
        }
        const Serialization::NodeSerializationPtr inner = findNestedSerializedNode(node->children, pluginID);
        if (inner) {
            return inner;
        }
    }

    return Serialization::NodeSerializationPtr();
}

// The values of the knob called name, one per dimension, empty when the knob is absent or holds
// no double.
std::vector<double>
serializedDoubles(const Serialization::NodeSerialization& node,
                  const std::string& name)
{
    std::vector<double> values;

    for (const Serialization::KnobSerialization& knob : node.knobs) {
        if (knob.name != name) {
            continue;
        }
        for (const Serialization::KnobDimensionSerialization& dimension : knob.dimensions) {
            const double* value = dimension.value ? std::get_if<double>(&*dimension.value) : nullptr;
            if (!value) {
                return std::vector<double>();
            }
            values.push_back(*value);
        }
    }

    return values;
}

// Keeps what is recorded inside an open step.
class StepRecorder
    : public UndoRecorderI {
public:
    StepRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
    {
    }

    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
};

// Connects a port as the graph's connect command does, so that its undo runs after the undo of
// what the connection recorded.
class ConnectPortCommand
    : public UndoCommand {
public:
    ConnectPortCommand(const NodePtr& upstream,
                       const NodePtr& downstream,
                       const std::string& port,
                       int inputNb)
        : UndoCommand("connect")
        , _upstream(upstream)
        , _downstream(downstream)
        , _port(port)
        , _inputNb(inputNb)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        NodePtr upstream = _upstream.lock();
        NodePtr downstream = _downstream.lock();
        if (upstream && downstream) {
            (void)connectShaderPort(upstream, downstream, _port);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        if (NodePtr downstream = _downstream.lock()) {
            (void)downstream->disconnectInput(_inputNb);
        }
    }

private:
    NodeWPtr _upstream;
    NodeWPtr _downstream;
    std::string _port;
    int _inputNb;
};

class MtlxShaderNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_recorder) {
            _recorder->commands.clear();
            getApp()->setUndoRecorder(UndoRecorderPtr());
            _recorder.reset();
        }
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& node)
    {
        return createShaderNode(getApp(), mtlxPluginId(std::string(), node), _graph);
    }

    // A node of MaterialX node name node, set by hand to type.
    NodePtr createTyped(const std::string& node,
                        const std::string& type)
    {
        NodePtr created = create(node);
        KnobChoicePtr typeKnob = typeKnobOf(created);
        const int index = variantIndex(created, type);
        if (!typeKnob || (index < 0)) {
            return NodePtr();
        }
        typeKnob->setValue(index);

        return created;
    }

    void startRecording()
    {
        _recorder = std::make_shared<StepRecorder>();
        getApp()->setUndoRecorder(_recorder);
    }

    // Undoes what was recorded, newest first, as the undo history undoes one entry.
    void undoRecorded()
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = _recorder->commands.rbegin(); it != _recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }

    void redoRecorded()
    {
        UndoReplayGuard replaying(getApp());
        for (const UndoCommandPtr& command : _recorder->commands) {
            command->redo();
        }
    }

    std::shared_ptr<StepRecorder> _recorder;
    NodePtr _builder;
    NodeCollectionPtr _graph;
};

} // anon namespace

TEST_F(MtlxShaderNodeTest, ConnectingAColor3OutputTypesANewAdd)
{
    NodePtr constant = createTyped("constant", "color3");
    NodePtr add = create("add");
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(0, effect->getVariantIndex());
    EXPECT_FALSE(effect->isTypeSet());

    ASSERT_TRUE(connectShaderPort(constant, add, "in1"));

    EXPECT_EQ(std::string("color3"), currentType(add));
    EXPECT_EQ(std::string("ND_add_color3"), effect->getShaderId());
    EXPECT_FALSE(effect->isTypeSet());
    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);
    EXPECT_EQ(variantIndex(add, "color3"), typeKnob->getValue());
    EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"))));
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(constant, add, "in1"));
    EXPECT_EQ(constant, add->getInput(0));
}

TEST_F(MtlxShaderNodeTest, SwitchingAColor3AddToFloatCarriesTheFirstChannel)
{
    NodePtr add = createTyped("add", "color3");
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_TRUE(effect->isTypeSet());
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.2, ViewSpec::all(), 0);
    colour->setValue(0.4, ViewSpec::all(), 1);
    colour->setValue(0.6, ViewSpec::all(), 2);

    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);
    typeKnob->setValue(variantIndex(add, "float"));

    EXPECT_EQ(std::string("float"), currentType(add));
    KnobDoublePtr scalar = std::dynamic_pointer_cast<KnobDouble>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(scalar != nullptr);
    EXPECT_EQ(1, scalar->getDimension());
    EXPECT_DOUBLE_EQ(0.2, scalar->getValue());
    EXPECT_EQ(KnobIPtr(scalar), add->getKnobByName("in1"));

    scalar->setValue(0.7, ViewSpec::all(), 0);
    typeKnob->setValue(variantIndex(add, "color3"));
    KnobColorPtr broadcast = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(broadcast != nullptr);
    for (int d = 0; d < 3; ++d) {
        EXPECT_DOUBLE_EQ(0.7, broadcast->getValue(d));
    }
}

TEST_F(MtlxShaderNodeTest, AnIncompatibleDownstreamLinkIsCutWithAWarning)
{
    NodePtr upstream = createTyped("add", "color3");
    NodePtr downstream = createTyped("add", "color3");
    ASSERT_TRUE(bool(upstream));
    ASSERT_TRUE(bool(downstream));
    ASSERT_TRUE(connectShaderPort(upstream, downstream, "in1"));
    ASSERT_EQ(upstream, downstream->getInput(0));
    EXPECT_TRUE(warningOf(upstream).empty());

    KnobChoicePtr typeKnob = typeKnobOf(upstream);
    ASSERT_TRUE(typeKnob != nullptr);
    typeKnob->setValue(variantIndex(upstream, "float"));

    EXPECT_EQ(std::string("float"), currentType(upstream));
    EXPECT_FALSE(bool(downstream->getInput(0)));
    const std::string warning = warningOf(upstream);
    const std::string link = upstream->getScriptName_mt_safe() + ".out -> " + downstream->getScriptName_mt_safe() + ".in1";
    EXPECT_NE(std::string::npos, warning.find(link)) << warning;
    EXPECT_EQ(std::string("color3"), currentType(downstream));
}

TEST_F(MtlxShaderNodeTest, ANonDefaultTypeSurvivesSaveAndLoad)
{
    NodePtr add = createTyped("add", "color3");
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.3, ViewSpec::all(), 1);

    const std::string addName = add->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("mtlx.ntpz"), &yaml));

    colour.reset();
    effect = nullptr;
    add.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("mtlx.ntpz")));
    NodePtr loaded = project->getNodeByFullySpecifiedName(addName);
    ASSERT_TRUE(bool(loaded));
    MtlxShaderNode* reloaded = mtlxEffect(loaded);
    ASSERT_TRUE(reloaded != nullptr);
    EXPECT_EQ(std::string("color3"), currentType(loaded));
    EXPECT_EQ(std::string("ND_add_color3"), reloaded->getShaderId());
    EXPECT_TRUE(reloaded->isTypeSet());
    KnobChoicePtr typeKnob = typeKnobOf(loaded);
    ASSERT_TRUE(typeKnob != nullptr);
    EXPECT_EQ(variantIndex(loaded, "color3"), typeKnob->getValue());
    KnobColorPtr in2 = std::dynamic_pointer_cast<KnobColor>(reloaded->getAttributeKnob("in2"));
    ASSERT_TRUE(in2 != nullptr);
    EXPECT_DOUBLE_EQ(0.3, in2->getValue(1));
}

TEST_F(MtlxShaderNodeTest, APipeFromAColor3OutputIsTakenByTheColor3VariantOfAdd)
{
    NodePtr constant = createTyped("constant", "color3");
    ASSERT_TRUE(bool(constant));
    MtlxShaderNode* effect = mtlxEffect(constant);
    ASSERT_TRUE(effect != nullptr);
    const OutputPortDescriptor* output = effect->findOutput(std::string());
    ASSERT_TRUE(output != nullptr);
    const NetworkNodeLayout* add = NetworkNode::findLayout(mtlxPluginId(std::string(), "add"));
    ASSERT_TRUE(add != nullptr);
    const NetworkAttribute* in1 = nullptr;
    for (const NetworkAttribute& attribute : add->attributes) {
        if (attribute.name == "in1") {
            in1 = &attribute;
        }
    }
    ASSERT_TRUE(in1 != nullptr);
    // The plug-in's own layout, its first variant, does not take the pipe: only another variant does.
    EXPECT_FALSE(canConnectPorts(effect->layout().targets, *output, add->targets, in1->port));

    const std::vector<const NetworkNodeLayout*> taking = NetworkNode::layoutsTakingOutput(*add, "in1", effect->layout().targets, *output);
    ASSERT_FALSE(taking.empty());
    EXPECT_EQ(std::string("ND_add_color3"), taking.front()->getShaderId());
    EXPECT_TRUE(NetworkNode::layoutsTakingOutput(*add, "nonexistent", effect->layout().targets, *output).empty());
}

TEST_F(MtlxShaderNodeTest, UndoingATypeChangeRestoresTheTypeValuesAndCutLinks)
{
    NodePtr constant = createTyped("constant", "color3");
    NodePtr add = createTyped("add", "color3");
    NodePtr downstream = createTyped("add", "color3");
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(add));
    ASSERT_TRUE(bool(downstream));
    ASSERT_TRUE(connectShaderPort(constant, add, "in1"));
    ASSERT_TRUE(connectShaderPort(add, downstream, "in1"));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.2, ViewSpec::all(), 0);
    colour->setValue(0.4, ViewSpec::all(), 1);
    colour->setValue(0.6, ViewSpec::all(), 2);
    colour.reset();
    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);

    startRecording();
    {
        UndoStepGuard step(getApp(), "type");
        typeKnob->setValue(variantIndex(add, "float"));
    }
    ASSERT_FALSE(_recorder->commands.empty());
    EXPECT_EQ(std::string("float"), currentType(add));
    EXPECT_FALSE(bool(add->getInput(0)));
    EXPECT_FALSE(bool(downstream->getInput(0)));
    EXPECT_FALSE(warningOf(add).empty());

    undoRecorded();
    EXPECT_EQ(std::string("color3"), currentType(add));
    EXPECT_EQ(variantIndex(add, "color3"), typeKnob->getValue());
    EXPECT_TRUE(effect->isTypeSet());
    KnobColorPtr restored = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(restored != nullptr);
    EXPECT_DOUBLE_EQ(0.2, restored->getValue(0));
    EXPECT_DOUBLE_EQ(0.4, restored->getValue(1));
    EXPECT_DOUBLE_EQ(0.6, restored->getValue(2));
    EXPECT_EQ(constant, add->getInput(0));
    EXPECT_EQ(add, downstream->getInput(0));
    EXPECT_TRUE(warningOf(add).empty());

    redoRecorded();
    EXPECT_EQ(std::string("float"), currentType(add));
    EXPECT_EQ(variantIndex(add, "float"), typeKnob->getValue());
    EXPECT_FALSE(bool(add->getInput(0)));
    EXPECT_FALSE(bool(downstream->getInput(0)));
    KnobDoublePtr scalar = std::dynamic_pointer_cast<KnobDouble>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(scalar != nullptr);
    EXPECT_DOUBLE_EQ(0.2, scalar->getValue());
}

TEST_F(MtlxShaderNodeTest, UndoingTheConnectionThatTypedANodeLeavesItUntyped)
{
    NodePtr constant = createTyped("constant", "color3");
    NodePtr add = create("add");
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);

    startRecording();
    {
        UndoStepGuard step(getApp(), "connect");
        ASSERT_TRUE(connectShaderPort(constant, add, "in1"));
    }
    EXPECT_EQ(std::string("color3"), currentType(add));
    ASSERT_FALSE(_recorder->commands.empty());
    _recorder->commands.insert(_recorder->commands.begin(), std::make_shared<ConnectPortCommand>(constant, add, "in1", 0));

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = _recorder->commands.rbegin(); it != _recorder->commands.rend(); ++it) {
            (*it)->undo();
            if (add->getInput(0)) {
                EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(constant, add, "in1")) << "after undoing " << (*it)->getText();
            }
        }
    }
    EXPECT_FALSE(bool(add->getInput(0)));
    EXPECT_EQ(0, effect->getVariantIndex());
    EXPECT_EQ(0, typeKnob->getValue());
    EXPECT_FALSE(effect->isTypeSet());
    EXPECT_FALSE(bool(std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"))));

    // Untyped again, the node takes the next connection's type.
    ASSERT_TRUE(connectShaderPort(constant, add, "in1"));
    EXPECT_EQ(std::string("color3"), currentType(add));
}

TEST_F(MtlxShaderNodeTest, PickingTheCurrentTypeByHandKeepsTheNextConnectionFromRetyping)
{
    NodePtr add = create("add");
    NodePtr constant = createTyped("constant", "color3");
    ASSERT_TRUE(bool(add));
    ASSERT_TRUE(bool(constant));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);
    EXPECT_TRUE(typeKnob->getNotifiesOnReselect());
    const std::string picked = currentType(add);
    ASSERT_NE(std::string("color3"), picked);
    ASSERT_FALSE(effect->isTypeSet());

    // As the panel's menu reports picking the entry already selected.
    ignore_result(typeKnob->setValue(typeKnob->getValue(), ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL, true));
    EXPECT_TRUE(effect->isTypeSet());

    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(constant, add, "in1"));
    (void)connectShaderPort(constant, add, "in1");
    EXPECT_EQ(picked, currentType(add));
}

TEST_F(MtlxShaderNodeTest, ANodeOfAnUnregisteredLibraryLoadsAsAPlaceholderThatKeepsItsValuesAndLinks)
{
    const std::string missingId = "mtlx_probe_missing";
    NodePtr constant = createTyped("constant", "color3");
    NodePtr add = createTyped("add", "color3");
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(add));
    ASSERT_TRUE(connectShaderPort(constant, add, "in1"));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.2, ViewSpec::all(), 0);
    colour->setValue(0.3, ViewSpec::all(), 1);
    colour->setValue(0.4, ViewSpec::all(), 2);
    colour.reset();
    effect = nullptr;

    const std::string constantName = constant->getFullyQualifiedName();
    const std::string addName = add->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    Serialization::ProjectSerialization saved;
    project->toSerialization(&saved);
    const Serialization::NodeSerializationPtr serializedAdd = findNestedSerializedNode(saved.nodes.nodes, mtlxPluginId(std::string(), "add"));
    ASSERT_TRUE(bool(serializedAdd));
    ASSERT_EQ(1u, serializedAdd->inputs.size());
    const std::string inputLabel = serializedAdd->inputs.begin()->first;
    const std::string linkedName = serializedAdd->inputs.begin()->second;
    ASSERT_EQ(3u, serializedDoubles(*serializedAdd, "in2").size());
    // The serialization of the saved node stands in for a file written while the library was registered.
    serializedAdd->pluginID = missingId;

    constant.reset();
    add.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(loadProjectBundle(project, tmp, QString::fromUtf8("mtlx-missing.ntpz"), saved));

    NodePtr placeholder = project->getNodeByFullySpecifiedName(addName);
    NodePtr loadedConstant = project->getNodeByFullySpecifiedName(constantName);
    ASSERT_TRUE(bool(placeholder));
    ASSERT_TRUE(bool(loadedConstant));
    EXPECT_EQ(std::string(PLUGINID_NATRON_MISSING_PLUGIN), placeholder->getPluginID());
    MissingPluginNode* missing = dynamic_cast<MissingPluginNode*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(missing != nullptr);
    const Serialization::NodeSerializationPtr stored = missing->getStoredSerialization();
    ASSERT_TRUE(bool(stored));
    EXPECT_EQ(missingId, stored->pluginID);
    const std::vector<double> storedValues = serializedDoubles(*stored, "in2");
    ASSERT_EQ(3u, storedValues.size());
    EXPECT_DOUBLE_EQ(0.2, storedValues[0]);
    EXPECT_DOUBLE_EQ(0.3, storedValues[1]);
    EXPECT_DOUBLE_EQ(0.4, storedValues[2]);
    EXPECT_EQ(inputLabel, placeholder->getInputLabel(0));
    EXPECT_EQ(loadedConstant, placeholder->getInput(0));

    Serialization::ProjectSerialization resaved;
    project->toSerialization(&resaved);
    const Serialization::NodeSerializationPtr again = findNestedSerializedNode(resaved.nodes.nodes, missingId);
    ASSERT_TRUE(bool(again));
    EXPECT_EQ(missingId, again->pluginID);
    EXPECT_EQ(serializedDoubles(*serializedAdd, "in2"), serializedDoubles(*again, "in2"));
    ASSERT_EQ(1u, again->inputs.size());
    EXPECT_EQ(inputLabel, again->inputs.begin()->first);
    EXPECT_EQ(linkedName, again->inputs.begin()->second);
}
