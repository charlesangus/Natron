/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

namespace {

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

// Connects a port as the graph's connect command does.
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

class ShaderGroupTest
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

    static NodeCollectionPtr collectionOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
    }

    static ShaderGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ShaderGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    NodePtr createIn(const NodeCollectionPtr& collection,
                     const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, collection);
    }

    NodePtr createGroup()
    {
        return createIn(_graph, PLUGINID_NATRON_SHADERGROUP);
    }

    // Creates as the Tab menu does, without the flag that lets a script create any plug-in.
    NodePtr createAsUser(const NodeCollectionPtr& collection,
                         const std::string& pluginId)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);

        return getApp()->createNode(args);
    }

    static std::vector<NodePtr> nodesOf(const NodePtr& group,
                                        const std::string& pluginId)
    {
        std::vector<NodePtr> ret;
        const NodeCollectionPtr collection = collectionOf(group);
        if (collection) {
            for (const NodePtr& node : collection->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    ret.push_back(node);
                }
            }
        }

        return ret;
    }

    static NodePtr onlyNodeOf(const NodePtr& group,
                              const std::string& pluginId)
    {
        const std::vector<NodePtr> nodes = nodesOf(group, pluginId);

        return (nodes.size() == 1) ? nodes.front() : NodePtr();
    }

    static void setPortName(const NodePtr& node,
                            const std::string& name)
    {
        const KnobStringPtr knob = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kShaderGroupParamPortName)) : KnobStringPtr();
        ASSERT_TRUE(bool(knob));
        knob->setValue(name);
    }

    static void setType(const NodePtr& node,
                        const std::string& id)
    {
        const KnobChoicePtr knob = node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kShaderGroupParamType)) : KnobChoicePtr();
        ASSERT_TRUE(bool(knob));
        const int index = shaderGroupPortTypeIndex(id);
        ASSERT_GE(index, 0) << id;
        knob->setValue(index);
    }

    static std::string typeOf(const NodePtr& node)
    {
        const ShaderGroupConnectorNode* connector = node ? dynamic_cast<const ShaderGroupConnectorNode*>(node->getEffectInstance().get()) : nullptr;

        return connector ? connector->getPortType() : std::string();
    }

    static std::vector<std::string> outputNames(const NetworkPorts& ports)
    {
        std::vector<std::string> ret;
        for (const OutputPortDescriptor& output : ports.getOutputPorts()) {
            ret.push_back(output.name);
        }

        return ret;
    }

    static const OutputPortDescriptor* findOutput(const NetworkPorts& ports,
                                                  const std::string& name)
    {
        for (const OutputPortDescriptor& output : ports.getOutputPorts()) {
            if (output.name == name) {
                return &output;
            }
        }

        return nullptr;
    }

    // A MaterialX node of node name node in collection, set by hand to type when type is not empty.
    NodePtr createMtlx(const NodeCollectionPtr& collection,
                       const std::string& node,
                       const std::string& type = std::string())
    {
        NodePtr created = createIn(collection, mtlxPluginId(std::string(), node));
        if (!created || type.empty()) {
            return created;
        }
        MtlxShaderNode* effect = dynamic_cast<MtlxShaderNode*>(created->getEffectInstance().get());
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }

        return NodePtr();
    }

    void startRecording()
    {
        _recorder = std::make_shared<StepRecorder>();
        getApp()->setUndoRecorder(_recorder);
    }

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

TEST_F(ShaderGroupTest, PortTypesCoverEveryShaderTargetsClosureTypes)
{
    for (const char* type : { "BSDF", "EDF", "VDF", "surfaceshader", "displacementshader", "volumeshader", "color3", "filename" }) {
        EXPECT_GE(shaderGroupPortTypeIndex(type), 0) << type;
    }
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    for (const char* target : { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetMaterialX, kShaderTargetPreview }) {
        for (const std::pair<const std::string, PortTypeClass>& entry : shaderTargetPortTypeTable(target)) {
            const bool covered = std::any_of(types.begin(), types.end(), [&](const ShaderGroupPortType& type) {
                return (type.type == entry.first) && (std::find(type.targets.begin(), type.targets.end(), target) != type.targets.end());
            });
            EXPECT_TRUE(covered) << target << " " << entry.first;
        }
    }
}

TEST_F(ShaderGroupTest, ANewGroupHasOneInputAndOneOutput)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);

    EXPECT_EQ((std::vector<std::string> { "in" }), group->getPorts());
    EXPECT_EQ((std::vector<std::string> { "out" }), outputNames(*group));
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    const NodePtr output = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_TRUE(input && output);
    EXPECT_EQ(input, output->getRealInput(0));
    EXPECT_EQ(std::string("float"), typeOf(input));
    EXPECT_EQ(std::string("float"), typeOf(output));
    EXPECT_TRUE(group->getProblem().empty()) << group->getProblem();
}

TEST_F(ShaderGroupTest, AGroupIsCreatedInABuilderAndInAGroupButNotInTheMainGraph)
{
    NodePtr node = createAsUser(_graph, PLUGINID_NATRON_SHADERGROUP);
    ASSERT_TRUE(groupOf(node) != nullptr);
    NodePtr nested = createAsUser(collectionOf(node), PLUGINID_NATRON_SHADERGROUP);
    ASSERT_TRUE(groupOf(nested) != nullptr);
    NodePtr deeper = createAsUser(collectionOf(nested), PLUGINID_NATRON_SHADERGROUP);
    ASSERT_TRUE(groupOf(deeper) != nullptr);
    EXPECT_EQ((std::vector<std::string> { "in" }), groupOf(deeper)->getPorts());

    EXPECT_FALSE(createAsUser(getApp()->getProject(), PLUGINID_NATRON_SHADERGROUP));

    const std::vector<std::pair<std::string, std::vector<std::string>>> menu = NetworkBuilder::networkMenuPlugins();
    EXPECT_TRUE(std::any_of(menu.begin(), menu.end(), [](const std::pair<std::string, std::vector<std::string>>& entry) {
        return entry.first == PLUGINID_NATRON_SHADERGROUP;
    }));
}

TEST_F(ShaderGroupTest, ConnectorsStayInsideGroups)
{
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_graph.get());
    ASSERT_TRUE(builder != nullptr);

    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_NATRON_SHADERGROUPINPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_NATRON_SHADERGROUPOUTPUT, nullptr));
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_NATRON_SHADERGROUPINPUT, nullptr));
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_NATRON_SHADERGROUPOUTPUT, nullptr));
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_NATRON_SHADEROUTPUT, nullptr));
}

TEST_F(ShaderGroupTest, AGroupRefusesEveryBuilderButGroups)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);

    std::string reason;
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_NATRON_USDMATERIALBUILDER, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(group->refusesNewNode(PLUGINID_NATRON_SHADERGROUP, nullptr));
    EXPECT_FALSE(createAsUser(collectionOf(node), PLUGINID_NATRON_USDMATERIALBUILDER));
}

TEST_F(ShaderGroupTest, AFileGroupInputFeedsAnInnerImagePortAndOtherTypesDoNot)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr texture = createIn(collectionOf(node), "preview_UsdUVTexture");
    ASSERT_TRUE(input && texture);
    ASSERT_TRUE(shaderEffect(texture)->showPort("file"));

    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    int stringType = -1;
    for (std::size_t i = 0; (stringType < 0) && (i < types.size()); ++i) {
        const std::vector<std::string>& targets = types[i].targets;
        if ((types[i].type == "string") && (std::find(targets.begin(), targets.end(), kShaderTargetPreview) != targets.end())) {
            stringType = (int)i;
        }
    }
    ASSERT_GE(stringType, 0);
    setType(input, types[stringType].id);
    EXPECT_EQ(NetworkNode::eConnectionImageOnly, checkShaderConnection(input, texture, "file"));
    EXPECT_FALSE(connectShaderPort(input, texture, "file"));

    setType(input, "color3");
    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(input, texture, "file"));
    EXPECT_FALSE(connectShaderPort(input, texture, "file"));

    setType(input, "asset");
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(input, texture, "file"));
    EXPECT_TRUE(connectShaderPort(input, texture, "file"));
}

TEST_F(ShaderGroupTest, AnImageInputStaysOutsideGroups)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    ASSERT_TRUE(input != nullptr);

    std::string reason;
    EXPECT_TRUE(group->refusesNewNode(PLUGINID_NATRON_INPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(createAsUser(collectionOf(node), PLUGINID_NATRON_INPUT));

    NodePtr image = createIn(_graph, PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(image != nullptr);
    EXPECT_EQ(NetworkPorts::eConnectionNotAnImage, NetworkPorts::checkInputConnection(image, *node, 0));
    setType(input, "asset");
    EXPECT_EQ(NetworkPorts::eConnectionOk, NetworkPorts::checkInputConnection(image, *node, 0));
}

TEST_F(ShaderGroupTest, AColor3PipeTypesANewGroupInput)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    NodePtr input = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPINPUT);
    ShaderGroupInputNode* connector = input ? dynamic_cast<ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(connector != nullptr);
    setPortName(input, "tint");

    PortDescriptor port;
    port.attribute = "in1";
    port.type = "color3";
    port.typeClass = PortTypeClass::Color;
    connector->followPipeInput(port, { kShaderTargetMaterialX });

    EXPECT_EQ(std::string("color3"), typeOf(input));
    ASSERT_EQ(1u, connector->getOutputPorts().size());
    EXPECT_EQ(std::string("color3"), connector->getOutputPorts().front().type);
    ASSERT_EQ(2, node->getNInputs());
    const std::optional<PortDescriptor> outer = node->getInputPortDescriptor(1);
    ASSERT_TRUE(outer.has_value());
    EXPECT_EQ(std::string("color3"), outer->type);
    EXPECT_EQ(PortTypeClass::Color, outer->typeClass);
    EXPECT_TRUE(std::dynamic_pointer_cast<KnobColor>(connector->getValueKnob()) != nullptr);
}

TEST_F(ShaderGroupTest, AGroupOutputTakesTheTypeOfItsFirstConnection)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    NodePtr output = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr constant = createMtlx(collectionOf(node), "constant", "color3");
    ASSERT_TRUE(output && constant);
    setPortName(output, "tint");

    ASSERT_TRUE(connectShaderPort(constant, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("color3"), typeOf(output));
    const OutputPortDescriptor* outer = findOutput(*group, "tint");
    ASSERT_TRUE(outer != nullptr);
    EXPECT_EQ(std::string("color3"), outer->type);
    EXPECT_EQ(PortTypeClass::Color, outer->typeClass);
}

TEST_F(ShaderGroupTest, ABsdfOutputRefusesAColor3)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr output = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr colour = createMtlx(inside, "constant", "color3");
    NodePtr bsdf = createMtlx(inside, "burley_diffuse_bsdf");
    ASSERT_TRUE(output && colour && bsdf);
    setPortName(output, "shading");
    setType(output, "BSDF");

    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, checkShaderConnection(colour, output, kShaderGroupValuePort));
    EXPECT_FALSE(connectShaderPort(colour, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("BSDF"), typeOf(output));
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(bsdf, output, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(bsdf, output, kShaderGroupValuePort));

    NodePtr surface = createMtlx(_graph, "surface");
    ASSERT_TRUE(surface != nullptr);
    NetworkNode* reader = shaderEffect(surface);
    ASSERT_TRUE(reader != nullptr);
    EXPECT_EQ(NetworkNode::eConnectionOk, NetworkNode::checkConnection(*group, "shading", *reader, "bsdf"));
    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, NetworkNode::checkConnection(*group, "out", *reader, "bsdf"));
}

TEST_F(ShaderGroupTest, PortNamesAreSanitizedAndDuplicatesAreAProblem)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    ASSERT_TRUE(group && input);

    setPortName(input, "base colour");
    EXPECT_EQ((std::vector<std::string> { "base_colour" }), group->getPorts());
    const KnobStringPtr portName = std::dynamic_pointer_cast<KnobString>(input->getKnobByName(kShaderGroupParamPortName));
    ASSERT_TRUE(portName != nullptr);
    EXPECT_EQ(std::string("base colour"), portName->getValue());

    NodePtr second = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "out");
    EXPECT_FALSE(group->getProblem().empty());
    EXPECT_FALSE(warningOf(node).empty());
    setPortName(second, "other");
    EXPECT_TRUE(group->getProblem().empty()) << group->getProblem();
}

TEST_F(ShaderGroupTest, AnUnconnectedGroupOutputWarnsNamingTheGroupAndOutput)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    EXPECT_TRUE(warningOf(node).empty()) << warningOf(node);
    NodePtr second = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "spare");

    const std::string warning = warningOf(node);
    EXPECT_NE(std::string::npos, warning.find(node->getLabel())) << warning;
    EXPECT_NE(std::string::npos, warning.find("spare")) << warning;
}

TEST_F(ShaderGroupTest, PortsSurviveSaveAndLoad)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr output = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr constant = createMtlx(collectionOf(node), "constant", "color3");
    ASSERT_TRUE(input && output && constant);
    setPortName(input, "base");
    setType(input, "color3");
    setPortName(output, "tint");
    ASSERT_TRUE(connectShaderPort(constant, output, kShaderGroupValuePort));
    ASSERT_EQ(std::string("color3"), typeOf(output));

    const std::string name = node->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("shadergroup.ntpz"), &yaml));
    node.reset();
    output.reset();
    constant.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("shadergroup.ntpz")));
    NodePtr loaded = app->getNodeByFullySpecifiedName(name);
    ShaderGroup* group = groupOf(loaded);
    ASSERT_TRUE(group != nullptr);
    EXPECT_EQ((std::vector<std::string> { "base" }), group->getPorts());
    const std::optional<PortDescriptor> port = loaded->getInputPortDescriptor(0);
    ASSERT_TRUE(port.has_value());
    EXPECT_EQ(std::string("color3"), port->type);
    EXPECT_EQ((std::vector<std::string> { "out", "tint" }), outputNames(*group));
    const OutputPortDescriptor* tint = findOutput(*group, "tint");
    ASSERT_TRUE(tint != nullptr);
    EXPECT_EQ(std::string("color3"), tint->type);
    const std::vector<NodePtr> outputs = nodesOf(loaded, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_EQ(2u, outputs.size());
    EXPECT_TRUE(std::any_of(outputs.begin(), outputs.end(), [](const NodePtr& out) { return out->getRealInput(0) && (typeOf(out) == "color3"); }));
    EXPECT_TRUE(bool(group->getInputControl(0)));
}

TEST_F(ShaderGroupTest, RenamingPortsKeepsTheirConnections)
{
    NodePtr upstream = createGroup();
    NodePtr downstream = createGroup();
    ASSERT_TRUE(groupOf(upstream) && groupOf(downstream));
    ASSERT_TRUE(groupOf(downstream)->connectPort(0, upstream, "out"));
    const NodePtr output = onlyNodeOf(upstream, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    const NodePtr input = onlyNodeOf(downstream, PLUGINID_NATRON_SHADERGROUPINPUT);
    ASSERT_TRUE(output && input);

    setPortName(output, "result");
    EXPECT_EQ((std::vector<std::string> { "result" }), outputNames(*groupOf(upstream)));
    EXPECT_EQ(upstream, downstream->getRealInput(0));
    EXPECT_EQ(std::string("result"), groupOf(downstream)->getOutputForInput("in"));

    setPortName(input, "source");
    EXPECT_EQ((std::vector<std::string> { "source" }), groupOf(downstream)->getPorts());
    EXPECT_EQ(upstream, downstream->getRealInput(0));
    EXPECT_EQ(std::string("result"), groupOf(downstream)->getOutputForInput("source"));
}

TEST_F(ShaderGroupTest, TheGroupPanelEditsAnInputsValue)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    ShaderGroupInputNode* connector = input ? dynamic_cast<ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(group && connector);
    const KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(connector->getValueKnob());
    const KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("in"));
    ASSERT_TRUE(value && control);
    EXPECT_EQ(KnobIPtr(control), value->getAliasMaster());
    EXPECT_EQ(KnobIPtr(control), group->getInputControl(0));
    EXPECT_EQ(std::string("In"), control->getLabel());

    control->setValue(0.35, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.35, value->getValue());

    setPortName(input, "roughnessAmount");
    EXPECT_FALSE(bool(node->getKnobByName("in")));
    const KnobDoublePtr renamed = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("roughnessAmount"));
    ASSERT_TRUE(renamed != nullptr);
    EXPECT_EQ(std::string("Roughness Amount"), renamed->getLabel());
    EXPECT_DOUBLE_EQ(0.35, renamed->getValue());
}

TEST_F(ShaderGroupTest, ControlsFollowPortOrder)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    NodePtr second = createIn(collectionOf(node), PLUGINID_NATRON_SHADERGROUPINPUT);
    ASSERT_TRUE(second != nullptr);
    setPortName(second, "gain");
    ASSERT_EQ((std::vector<std::string> { "in", "gain" }), group->getPorts());

    const KnobIPtr first = group->getInputControl(0);
    const KnobIPtr gain = group->getInputControl(1);
    ASSERT_TRUE(first && gain);
    const KnobsVec& knobs = node->getKnobs();
    const KnobsVec::const_iterator firstAt = std::find(knobs.begin(), knobs.end(), first);
    const KnobsVec::const_iterator gainAt = std::find(knobs.begin(), knobs.end(), gain);
    ASSERT_TRUE((firstAt != knobs.end()) && (gainAt != knobs.end()));
    EXPECT_TRUE(firstAt < gainAt);
}

TEST_F(ShaderGroupTest, ConnectingAnInputDisablesItsControlAndUndoRestoresBoth)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    ShaderGroupInputNode* connector = input ? dynamic_cast<ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    NodePtr feeder = createMtlx(_graph, "constant", "float");
    ASSERT_TRUE(group && connector && feeder);
    const KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(connector->getValueKnob());
    const KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(group->getInputControl(0));
    ASSERT_TRUE(value && control);
    control->setValue(0.2, ViewSpec::all(), 0);
    EXPECT_TRUE(control->isEnabled(0));
    EXPECT_TRUE(value->isEnabled(0));

    startRecording();
    {
        UndoStepGuard step(getApp(), "edit");
        recordKnobEdit(control);
        control->setValue(0.8, ViewSpec::all(), 0);
    }
    {
        UndoStepGuard step(getApp(), "connect");
        ASSERT_TRUE(connectShaderPort(feeder, node, "in"));
    }
    _recorder->commands.push_back(std::make_shared<ConnectPortCommand>(feeder, node, "in", 0));
    EXPECT_DOUBLE_EQ(0.8, value->getValue());
    EXPECT_EQ(feeder, node->getRealInput(0));
    EXPECT_FALSE(control->isEnabled(0));
    EXPECT_FALSE(value->isEnabled(0));

    undoRecorded();
    EXPECT_FALSE(bool(node->getRealInput(0)));
    EXPECT_TRUE(control->isEnabled(0));
    EXPECT_TRUE(value->isEnabled(0));
    EXPECT_DOUBLE_EQ(0.2, control->getValue());
    EXPECT_DOUBLE_EQ(0.2, value->getValue());

    redoRecorded();
    EXPECT_EQ(feeder, node->getRealInput(0));
    EXPECT_FALSE(control->isEnabled(0));
    EXPECT_DOUBLE_EQ(0.8, value->getValue());
}

TEST_F(ShaderGroupTest, ASurfaceShaderInputAddsNoControl)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    const NodePtr input = onlyNodeOf(node, PLUGINID_NATRON_SHADERGROUPINPUT);
    ShaderGroupInputNode* connector = input ? dynamic_cast<ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(group && connector);
    ASSERT_TRUE(bool(group->getInputControl(0)));

    setType(input, "surfaceshader");
    EXPECT_FALSE(bool(connector->getValueKnob()));
    EXPECT_FALSE(bool(group->getInputControl(0)));
    EXPECT_FALSE(bool(node->getKnobByName("in")));

    setType(input, "color3");
    EXPECT_TRUE(std::dynamic_pointer_cast<KnobColor>(group->getInputControl(0)) != nullptr);
}

// The id of the port type named type that target has; empty when there is none.
std::string
portTypeIdOf(const std::string& type,
             const std::string& target)
{
    for (const ShaderGroupPortType& entry : shaderGroupPortTypes()) {
        if ((entry.type == type) && (std::find(entry.targets.begin(), entry.targets.end(), target) != entry.targets.end())) {
            return entry.id;
        }
    }

    return std::string();
}

TEST_F(ShaderGroupTest, CyclesAndMoonRayImagePortsTakeAStringGroupInput)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr cycles = createIn(inside, "cycles_image_texture");
    NodePtr moonRay = createIn(inside, "ImageMap");
    ASSERT_TRUE(input && cycles && moonRay);
    ASSERT_TRUE(shaderEffect(cycles)->showPort("filename"));
    ASSERT_TRUE(shaderEffect(moonRay)->showPort("texture"));
    const std::string cyclesString = portTypeIdOf("string", kShaderTargetCycles);
    const std::string moonRayString = portTypeIdOf("String", kShaderTargetMoonRay);
    ASSERT_FALSE(cyclesString.empty());
    ASSERT_FALSE(moonRayString.empty());

    setType(input, "color3");
    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(input, cycles, "filename"));
    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(input, moonRay, "texture"));
    setType(input, "color");
    EXPECT_EQ(NetworkNode::eConnectionImageOnly, checkShaderConnection(input, cycles, "filename"));

    setType(input, cyclesString);
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(input, cycles, "filename"));
    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(input, moonRay, "texture"));
    setType(input, moonRayString);
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(input, moonRay, "texture"));
    EXPECT_TRUE(connectShaderPort(input, moonRay, "texture"));

    NodePtr image = createIn(_graph, PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(image != nullptr);
    setPortName(input, "texture");
    const int inputNb = node->getInputNumberFromLabel("texture");
    ASSERT_GE(inputNb, 0);
    EXPECT_EQ(NetworkPorts::eConnectionOk, NetworkPorts::checkInputConnection(image, *node, inputNb));
}

TEST_F(ShaderGroupTest, AFreshGroupInputTakesTheTypeOfACyclesImagePort)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr cycles = createIn(inside, "cycles_image_texture");
    ASSERT_TRUE(input && cycles);
    ASSERT_TRUE(shaderEffect(cycles)->showPort("filename"));

    ASSERT_TRUE(connectShaderPort(input, cycles, "filename"));
    EXPECT_EQ(std::string("string"), typeOf(input));
}

TEST_F(ShaderGroupTest, AColor3ReaderTypesAFreshGroupInputAndUndoRestoresIt)
{
    NodePtr node = createGroup();
    ShaderGroup* group = groupOf(node);
    ASSERT_TRUE(group != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr output = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ShaderGroupInputNode* connector = input ? dynamic_cast<ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(connector && output);
    setPortName(input, "tint");
    setType(output, "color3");
    ASSERT_EQ(std::string("float"), typeOf(input));

    startRecording();
    {
        UndoStepGuard step(getApp(), "connect");
        ASSERT_TRUE(connectShaderPort(input, output, kShaderGroupValuePort));
    }
    _recorder->commands.push_back(std::make_shared<ConnectPortCommand>(input, output, kShaderGroupValuePort, 0));
    EXPECT_EQ(std::string("color3"), typeOf(input));
    EXPECT_FALSE(connector->isTypeSet());
    ASSERT_EQ(1u, connector->getOutputPorts().size());
    EXPECT_EQ(std::string("color3"), connector->getOutputPorts().front().type);
    const int inputNb = node->getInputNumberFromLabel("tint");
    ASSERT_GE(inputNb, 0);
    std::optional<PortDescriptor> outer = node->getInputPortDescriptor(inputNb);
    ASSERT_TRUE(outer.has_value());
    EXPECT_EQ(std::string("color3"), outer->type);
    EXPECT_TRUE(std::dynamic_pointer_cast<KnobColor>(group->getInputControl(inputNb)) != nullptr);

    undoRecorded();
    EXPECT_FALSE(bool(output->getRealInput(0)));
    EXPECT_EQ(std::string("float"), typeOf(input));
    EXPECT_FALSE(connector->isTypeSet());
    outer = node->getInputPortDescriptor(inputNb);
    ASSERT_TRUE(outer.has_value());
    EXPECT_EQ(std::string("float"), outer->type);

    redoRecorded();
    EXPECT_EQ(input, output->getRealInput(0));
    EXPECT_EQ(std::string("color3"), typeOf(input));
}

TEST_F(ShaderGroupTest, AHandSetGroupInputTypeSurvivesAConnection)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr output = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    const ShaderGroupInputNode* connector = input ? dynamic_cast<const ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(connector && output);
    setType(input, "color");
    EXPECT_TRUE(connector->isTypeSet());
    setType(output, "float");

    ASSERT_TRUE(connectShaderPort(input, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("color"), typeOf(input));
    EXPECT_TRUE(connector->isTypeSet());
}

TEST_F(ShaderGroupTest, AGroupInputWithAReaderKeepsItsType)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr first = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr second = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_TRUE(input && first && second);
    setType(first, "color3");
    setType(second, "BSDF");

    ASSERT_TRUE(connectShaderPort(input, first, kShaderGroupValuePort));
    ASSERT_EQ(std::string("color3"), typeOf(input));
    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(input, second, kShaderGroupValuePort));
    EXPECT_FALSE(connectShaderPort(input, second, kShaderGroupValuePort));
    EXPECT_EQ(std::string("color3"), typeOf(input));
    EXPECT_EQ(input, first->getRealInput(0));
}

TEST_F(ShaderGroupTest, AShaderInputTakesAGroup)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    NodePtr surface = createMtlx(_graph, "open_pbr_surface");
    ASSERT_TRUE(surface != nullptr);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_color"));
    const int inputNb = surface->getInputNumberFromLabel("base_color");
    ASSERT_GE(inputNb, 0);

    std::string reason;
    EXPECT_FALSE(surface->refusesInputNode(node, inputNb, &reason)) << reason;
    EXPECT_NE(Node::eCanConnectInput_refusedNode, surface->canConnectInput(node, inputNb));
}

TEST_F(ShaderGroupTest, AGroupOutputReadOutsideKeepsItsType)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr output = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr colour = createMtlx(inside, "constant", "color3");
    NodePtr bsdf = createMtlx(inside, "burley_diffuse_bsdf");
    NodePtr surface = createMtlx(_graph, "open_pbr_surface");
    const ShaderGroupOutputNode* connector = output ? dynamic_cast<const ShaderGroupOutputNode*>(output->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(connector && colour && bsdf && surface);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_color"));
    setPortName(output, "tint");
    ASSERT_TRUE(connectShaderPort(colour, output, kShaderGroupValuePort));
    ASSERT_EQ(std::string("color3"), typeOf(output));
    ASSERT_TRUE(connectShaderPort(node, surface, "base_color", "tint"));

    EXPECT_NE(NetworkNode::eConnectionOk, checkShaderConnection(bsdf, output, kShaderGroupValuePort));
    EXPECT_FALSE(connectShaderPort(bsdf, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("color3"), typeOf(output));
    EXPECT_FALSE(connector->isTypeSet());
    const int inputNb = surface->getInputNumberFromLabel("base_color");
    ASSERT_GE(inputNb, 0);
    EXPECT_EQ(node, surface->getRealInput(inputNb));

    surface->disconnectInput(inputNb);
    ASSERT_TRUE(connectShaderPort(bsdf, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("BSDF"), typeOf(output));
}

TEST_F(ShaderGroupTest, UndoingAHandSetTypeLetsAConnectionPickItAgain)
{
    NodePtr node = createGroup();
    ASSERT_TRUE(groupOf(node) != nullptr);
    const NodeCollectionPtr inside = collectionOf(node);
    NodePtr input = createIn(inside, PLUGINID_NATRON_SHADERGROUPINPUT);
    NodePtr output = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    const ShaderGroupInputNode* inputConnector = input ? dynamic_cast<const ShaderGroupInputNode*>(input->getEffectInstance().get()) : nullptr;
    const ShaderGroupOutputNode* outputConnector = output ? dynamic_cast<const ShaderGroupOutputNode*>(output->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(inputConnector && outputConnector);
    ASSERT_EQ(std::string("float"), typeOf(input));
    ASSERT_EQ(std::string("float"), typeOf(output));
    ASSERT_FALSE(inputConnector->isTypeSet());
    ASSERT_FALSE(outputConnector->isTypeSet());

    startRecording();
    {
        UndoStepGuard step(getApp(), "type");
        recordKnobEdit(input->getKnobByName(kShaderGroupParamType));
        setType(input, "color");
        recordKnobEdit(output->getKnobByName(kShaderGroupParamType));
        setType(output, "BSDF");
    }
    EXPECT_TRUE(inputConnector->isTypeSet());
    EXPECT_TRUE(outputConnector->isTypeSet());

    undoRecorded();
    EXPECT_EQ(std::string("float"), typeOf(input));
    EXPECT_EQ(std::string("float"), typeOf(output));
    EXPECT_FALSE(inputConnector->isTypeSet());
    EXPECT_FALSE(outputConnector->isTypeSet());

    redoRecorded();
    EXPECT_EQ(std::string("color"), typeOf(input));
    EXPECT_EQ(std::string("BSDF"), typeOf(output));
    EXPECT_TRUE(inputConnector->isTypeSet());
    EXPECT_TRUE(outputConnector->isTypeSet());

    undoRecorded();
    NodePtr colour = createMtlx(inside, "constant", "color3");
    ASSERT_TRUE(colour != nullptr);
    ASSERT_TRUE(connectShaderPort(colour, output, kShaderGroupValuePort));
    EXPECT_EQ(std::string("color3"), typeOf(output));
}

} // anon namespace
