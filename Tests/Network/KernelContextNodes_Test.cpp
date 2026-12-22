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
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {

std::string
inName(const std::string& name)
{
    return "IN_" + name;
}

std::string
outName(const std::string& name)
{
    return "OUT_" + name;
}

// A context registered beside geometry, with ports of its own, to tell the two apart.
class TestKernelContext
    : public KernelContext {
public:
    static const TestKernelContext& instance()
    {
        static const TestKernelContext context;

        return context;
    }

    virtual std::string getName() const OVERRIDE
    {
        return "test";
    }

    virtual std::string getId() const OVERRIDE
    {
        return "test";
    }

    virtual std::unique_ptr<KernelBinding> createBinding(int domain) const OVERRIDE
    {
        return GeoKernelContext::instance().createBinding(domain);
    }

    virtual const std::vector<KernelContextBuiltin>& getBuiltins() const OVERRIDE
    {
        static const std::vector<KernelContextBuiltin> builtins = { { "ptnum", "int" } };

        return builtins;
    }

    virtual const std::vector<KernelContextAttribute>& getStandardAttributes() const OVERRIDE
    {
        static const std::vector<KernelContextAttribute> attributes = { { "P", "vector" }, { "weight", "float" } };

        return attributes;
    }

    virtual int getInputCount() const OVERRIDE
    {
        return 1;
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE
    {
        return (inputNb == 0) ? "Input 0" : std::string();
    }
};

const KernelContextPlugin kContextPlugins[] = {
    KernelContextPlugin::Context,
    KernelContextPlugin::GraphInput,
    KernelContextPlugin::Output,
    KernelContextPlugin::ReadFromInput,
};

} // namespace

class KernelContextNodesTest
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

    NodeGroupPtr group() const
    {
        return _graph ? std::dynamic_pointer_cast<NodeGroup>(_graph->getEffectInstance()) : NodeGroupPtr();
    }

    NodePtr create(const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, group());
    }

    // The nodes of the graph built from pluginId.
    std::vector<NodePtr> nodesOf(const std::string& pluginId) const
    {
        std::vector<NodePtr> ret;
        const NodeGroupPtr g = group();
        if (g) {
            for (const NodePtr& node : g->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    ret.push_back(node);
                }
            }
        }

        return ret;
    }

    template <class T>
    static T* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<T*>(node->getEffectInstance().get()) : nullptr;
    }

    static void choose(const NodePtr& node,
                       const char* knobName,
                       const std::string& id)
    {
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(knobName));
        ASSERT_TRUE(bool(knob)) << knobName;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& entry) { return entry.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        knob->setValue((int)(it - entries.begin()));
    }

    static void setName(const NodePtr& node,
                        const std::string& name)
    {
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kKernelContextNodeParamName));
        ASSERT_TRUE(bool(knob));
        knob->setValue(name);
    }

    NodePtr _graph;
};

TEST_F(KernelContextNodesTest, ANewGraphHoldsItsInputsAndOutput)
{
    ASSERT_TRUE(bool(_graph));
    EXPECT_EQ(0u, nodesOf(PLUGINID_KERNEL_CONTEXT).size());
    EXPECT_EQ(2u, nodesOf(PLUGINID_KERNEL_GRAPHINPUT).size());
    EXPECT_EQ(1u, nodesOf(PLUGINID_KERNEL_OUTPUT).size());
}

TEST_F(KernelContextNodesTest, ContextListsTheBuiltinsAndStandardAttributes)
{
    ASSERT_TRUE(create(PLUGINID_KERNEL_CONTEXT) != NULL);
    const std::vector<NodePtr> contexts = nodesOf(PLUGINID_KERNEL_CONTEXT);
    ASSERT_EQ(1u, contexts.size());
    KernelContextNode* context = effectOf<KernelContextNode>(contexts[0]);
    ASSERT_TRUE(context != nullptr);
    const KernelContext* kernelContext = findKernelContext(*contexts[0]);
    ASSERT_TRUE(kernelContext != nullptr);
    EXPECT_EQ("geometry", kernelContext->getName());

    const std::vector<OutputPortDescriptor>& outputs = context->getOutputPorts();
    EXPECT_EQ(kernelContext->getBuiltins().size() + kernelContext->getStandardAttributes().size(), outputs.size());
    for (const KernelContextBuiltin& builtin : kernelContext->getBuiltins()) {
        const OutputPortDescriptor* output = context->findOutput(builtin.name);
        ASSERT_TRUE(output != nullptr) << builtin.name;
        EXPECT_EQ(builtin.type, output->type) << builtin.name;
    }
    for (const KernelContextAttribute& attribute : kernelContext->getStandardAttributes()) {
        const OutputPortDescriptor* output = context->findOutput(attribute.name);
        ASSERT_TRUE(output != nullptr) << attribute.name;
        EXPECT_EQ(attribute.type, output->type) << attribute.name;
    }
    ASSERT_TRUE(context->findOutput("ptnum") != nullptr);
    EXPECT_EQ("int", context->findOutput("ptnum")->type);
    ASSERT_TRUE(context->findOutput("Frame") != nullptr);
    EXPECT_EQ("float", context->findOutput("Frame")->type);
    ASSERT_TRUE(context->findOutput("TimeInc") != nullptr);
    ASSERT_TRUE(context->findOutput("P") != nullptr);
    EXPECT_EQ("vector", context->findOutput("P")->type);

    const std::string code = context->expandCode(inName, outName);
    EXPECT_NE(std::string::npos, code.find("OUT_ptnum = @ptnum;\n"));
    EXPECT_NE(std::string::npos, code.find("OUT_TimeInc = @TimeInc;\n"));
    EXPECT_NE(std::string::npos, code.find("OUT_P = v@P;\n"));
    EXPECT_NE(std::string::npos, code.find("OUT_id = i@id;\n"));
}

TEST_F(KernelContextNodesTest, GraphInputsCarryTheContextOutputs)
{
    const NodePtr contextNode = create(PLUGINID_KERNEL_CONTEXT);
    KernelContextNode* context = effectOf<KernelContextNode>(contextNode);
    ASSERT_TRUE(context != nullptr);
    const NodeGroupPtr g = group();
    ASSERT_TRUE(g != NULL);
    ASSERT_EQ(2, g->getNInputs());

    for (int i = 0; i < 2; ++i) {
        const NodePtr node = g->getGroupInputNode(i);
        ASSERT_TRUE(node != NULL) << i;
        EXPECT_EQ(std::string(PLUGINID_KERNEL_GRAPHINPUT), node->getPluginID());
        EXPECT_EQ("Input " + std::to_string(i), node->getLabel());
        EXPECT_EQ("Input " + std::to_string(i), g->getInputLabel(i));
        KernelGraphInputNode* input = effectOf<KernelGraphInputNode>(node);
        ASSERT_TRUE(input != nullptr) << i;
        EXPECT_EQ(i, input->getInputIndex());
        EXPECT_TRUE(input->isGroupInputConnector());
        EXPECT_FALSE(input->isUserDeletable());

        const std::vector<OutputPortDescriptor>& expected = context->getOutputPorts();
        const std::vector<OutputPortDescriptor>& outputs = input->getOutputPorts();
        ASSERT_EQ(expected.size(), outputs.size()) << i;
        for (std::size_t j = 0; j < expected.size(); ++j) {
            EXPECT_EQ(expected[j].name, outputs[j].name) << i;
            EXPECT_EQ(expected[j].type, outputs[j].type) << expected[j].name;
        }
    }
}

TEST_F(KernelContextNodesTest, InputZeroReadsTheCurrentElement)
{
    KernelGraphInputNode* input = effectOf<KernelGraphInputNode>(group()->getGroupInputNode(0));
    ASSERT_TRUE(input != nullptr);
    const std::string code = input->expandCode(inName, outName);
    EXPECT_NE(std::string::npos, code.find("OUT_ptnum = @ptnum;\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_numpt = @numpt;\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_P = v@P;\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_id = i@id;\n")) << code;
    EXPECT_EQ(std::string::npos, code.find("opinput")) << code;
}

TEST_F(KernelContextNodesTest, InputOneReadsTheMatchingElementOfTheSecondInput)
{
    KernelGraphInputNode* input = effectOf<KernelGraphInputNode>(group()->getGroupInputNode(1));
    ASSERT_TRUE(input != nullptr);
    const std::string code = input->expandCode(inName, outName);
    EXPECT_NE(std::string::npos, code.find("OUT_ptnum = @ptnum;\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_numpt = npoints(1);\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_numprim = nprimitives(1);\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_numvtx = nvertices(1);\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_numelem = (@vtxnum >= 0 ? nvertices(1) :")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_P = v@opinput1_P;\n")) << code;
    EXPECT_NE(std::string::npos, code.find("OUT_id = i@opinput1_id;\n")) << code;
}

TEST_F(KernelContextNodesTest, TheGraphRefusesAThirdInput)
{
    const NetworkBuilder* builder = effectOf<NetworkBuilder>(_graph);
    ASSERT_TRUE(builder != nullptr);
    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_KERNEL_GRAPHINPUT, &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_NATRON_INPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(create(PLUGINID_KERNEL_GRAPHINPUT));
    EXPECT_FALSE(create(PLUGINID_NATRON_INPUT));
    EXPECT_EQ(2u, nodesOf(PLUGINID_KERNEL_GRAPHINPUT).size());
    EXPECT_FALSE(builder->refusesNewNode(PLUGINID_KERNEL_CONTEXT, nullptr));
}

TEST_F(KernelContextNodesTest, OutputIsUndeletableAndUnique)
{
    const std::vector<NodePtr> outputs = nodesOf(PLUGINID_KERNEL_OUTPUT);
    ASSERT_EQ(1u, outputs.size());
    KernelOutputNode* output = effectOf<KernelOutputNode>(outputs[0]);
    ASSERT_TRUE(output != nullptr);
    EXPECT_FALSE(output->isUserDeletable());
    EXPECT_TRUE(output->layout().builderResult);
    EXPECT_TRUE(output->getOutputPorts().empty());

    const NetworkBuilder* builder = effectOf<NetworkBuilder>(_graph);
    ASSERT_TRUE(builder != nullptr);
    EXPECT_EQ(outputs[0], builder->getResultNode());
    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_KERNEL_OUTPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(builder->refusesNewNode(PLUGINID_KERNEL_READATTRIBUTE, nullptr));

    const KernelContext* kernelContext = findKernelContext(*outputs[0]);
    ASSERT_TRUE(kernelContext != nullptr);
    std::vector<std::string> expected;
    for (const KernelContextAttribute& attribute : kernelContext->getStandardAttributes()) {
        expected.push_back(attribute.name);
    }
    EXPECT_EQ(expected, output->getPorts());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const std::optional<PortDescriptor> port = output->getInputPortDescriptor((int)i);
        ASSERT_TRUE(port.has_value());
        EXPECT_EQ(kernelContext->getStandardAttributes()[i].type, port->type) << expected[i];
    }
}

TEST_F(KernelContextNodesTest, OutputWritesOnlyWhatIsConnected)
{
    const NodePtr output = nodesOf(PLUGINID_KERNEL_OUTPUT).front();
    const NodePtr context = create(PLUGINID_KERNEL_CONTEXT);
    ASSERT_TRUE(context != NULL);
    KernelOutputNode* outputEffect = effectOf<KernelOutputNode>(output);
    ASSERT_TRUE(outputEffect != nullptr);
    EXPECT_EQ("", outputEffect->expandCode(inName, outName));

    ASSERT_TRUE(outputEffect->connectPort(0, context, "P"));
    EXPECT_EQ("v@P = IN_P;\n", outputEffect->expandCode(inName, outName));
}

TEST_F(KernelContextNodesTest, ReadAttributeOutputFollowsItsType)
{
    const NodePtr node = create(PLUGINID_KERNEL_READATTRIBUTE);
    KernelReadAttributeNode* read = effectOf<KernelReadAttributeNode>(node);
    ASSERT_TRUE(read != nullptr);
    EXPECT_TRUE(read->hasVaryingOutputs());
    ASSERT_EQ(1u, read->getOutputPorts().size());
    EXPECT_EQ("float", read->getOutputPorts()[0].type);

    for (const std::string& type : kernelAttributeTypes()) {
        choose(node, kKernelContextNodeParamType, type);
        ASSERT_EQ(1u, read->getOutputPorts().size()) << type;
        EXPECT_EQ(kKernelValueOutput, read->getOutputPorts()[0].name);
        EXPECT_EQ(type, read->getOutputPorts()[0].type);
        EXPECT_EQ(type, read->getValueType());
    }
    choose(node, kKernelContextNodeParamType, "vector");
    EXPECT_EQ(PortTypeClass::Vector3, read->getOutputPorts()[0].typeClass);
}

TEST_F(KernelContextNodesTest, ReadAttributeEmitsATypedReadOfItsName)
{
    const NodePtr node = create(PLUGINID_KERNEL_READATTRIBUTE);
    KernelReadAttributeNode* read = effectOf<KernelReadAttributeNode>(node);
    ASSERT_TRUE(read != nullptr);
    EXPECT_FALSE(read->getProblem().empty());
    EXPECT_EQ("", read->expandCode(inName, outName));

    setName(node, "mass");
    choose(node, kKernelContextNodeParamType, "int");
    EXPECT_EQ("", read->getProblem());
    EXPECT_EQ("OUT_value = i@mass;\n", read->expandCode(inName, outName));
    choose(node, kKernelContextNodeParamType, "vector4");
    EXPECT_EQ("OUT_value = p@mass;\n", read->expandCode(inName, outName));

    setName(node, "9lives");
    EXPECT_FALSE(read->getProblem().empty());
    EXPECT_EQ("", read->expandCode(inName, outName));
}

TEST_F(KernelContextNodesTest, WriteAttributeInputFollowsItsType)
{
    const NodePtr node = create(PLUGINID_KERNEL_WRITEATTRIBUTE);
    KernelWriteAttributeNode* write = effectOf<KernelWriteAttributeNode>(node);
    ASSERT_TRUE(write != nullptr);
    EXPECT_TRUE(write->hasVaryingInputs());
    EXPECT_TRUE(write->getOutputPorts().empty());
    ASSERT_EQ(std::vector<std::string>({ kKernelWriteAttributeValuePort }), write->getPorts());

    for (const std::string& type : kernelAttributeTypes()) {
        choose(node, kKernelContextNodeParamType, type);
        const std::optional<PortDescriptor> port = write->getInputPortDescriptor(0);
        ASSERT_TRUE(port.has_value()) << type;
        EXPECT_EQ(type, port->type);
    }
}

TEST_F(KernelContextNodesTest, WriteAttributeExportsByItsChoice)
{
    const NodePtr node = create(PLUGINID_KERNEL_WRITEATTRIBUTE);
    const NodePtr context = create(PLUGINID_KERNEL_CONTEXT);
    ASSERT_TRUE(context != NULL);
    KernelWriteAttributeNode* write = effectOf<KernelWriteAttributeNode>(node);
    ASSERT_TRUE(write != nullptr);
    setName(node, "mass");
    choose(node, kKernelContextNodeParamType, "float");

    EXPECT_EQ(KernelExportMode::WhenInputConnected, write->getExportMode());
    EXPECT_FALSE(write->isExported());
    EXPECT_EQ("", write->expandCode(inName, outName));

    choose(node, kKernelWriteAttributeParamExport, "always");
    EXPECT_TRUE(write->isExported());
    EXPECT_EQ("f@mass = 0.0;\n", write->expandCode(inName, outName));

    choose(node, kKernelWriteAttributeParamExport, "whenInputConnected");
    ASSERT_TRUE(write->connectPort(0, context, "Frame"));
    EXPECT_TRUE(write->isExported());
    EXPECT_EQ("f@mass = IN_value;\n", write->expandCode(inName, outName));

    choose(node, kKernelWriteAttributeParamExport, "never");
    EXPECT_FALSE(write->isExported());
    EXPECT_EQ("", write->expandCode(inName, outName));
}

TEST_F(KernelContextNodesTest, ReadFromInputReadsTheSecondInputByClass)
{
    const NodePtr node = create(PLUGINID_KERNEL_READFROMINPUT);
    KernelReadFromInputNode* read = effectOf<KernelReadFromInputNode>(node);
    ASSERT_TRUE(read != nullptr);
    setName(node, "P");
    choose(node, kKernelContextNodeParamType, "vector");
    EXPECT_EQ(1, read->getInputIndex());
    ASSERT_EQ(1u, read->getOutputPorts().size());
    EXPECT_EQ("vector", read->getOutputPorts()[0].type);

    EXPECT_EQ("OUT_value = point(1, \"P\", @elemnum);\n", read->expandCode(inName, outName));
    choose(node, kKernelReadFromInputParamClass, "primitive");
    EXPECT_EQ("OUT_value = prim(1, \"P\", @elemnum);\n", read->expandCode(inName, outName));
    choose(node, kKernelReadFromInputParamClass, "vertex");
    EXPECT_EQ("OUT_value = vertex(1, \"P\", @elemnum);\n", read->expandCode(inName, outName));
    choose(node, kKernelReadFromInputParamClass, "detail");
    EXPECT_EQ("OUT_value = detail(1, \"P\");\n", read->expandCode(inName, outName));

    choose(node, kKernelReadFromInputParamClass, "point");
    choose(node, kKernelReadFromInputParamInput, "0");
    EXPECT_EQ("OUT_value = point(0, \"P\", @elemnum);\n", read->expandCode(inName, outName));
    const KnobIntPtr element = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kKernelReadFromInputParamElement));
    ASSERT_TRUE(bool(element));
    element->setValue(7);
    EXPECT_EQ("OUT_value = point(0, \"P\", 7);\n", read->expandCode(inName, outName));
}

TEST_F(KernelContextNodesTest, EachContextRegistersItsOwnContextNodes)
{
    registerKernelContextPlugins(TestKernelContext::instance());
    const GeoKernelContext& geo = GeoKernelContext::instance();
    const TestKernelContext& test = TestKernelContext::instance();

    EXPECT_EQ(std::string(PLUGINID_KERNEL_CONTEXT), kernelContextPluginId(geo, KernelContextPlugin::Context));
    EXPECT_EQ(std::string(PLUGINID_KERNEL_GRAPHINPUT), kernelContextPluginId(geo, KernelContextPlugin::GraphInput));
    EXPECT_EQ(std::string(PLUGINID_KERNEL_OUTPUT), kernelContextPluginId(geo, KernelContextPlugin::Output));
    EXPECT_EQ(std::string(PLUGINID_KERNEL_READFROMINPUT), kernelContextPluginId(geo, KernelContextPlugin::ReadFromInput));
    EXPECT_EQ("kernel_test_Context", kernelContextPluginId(test, KernelContextPlugin::Context));
    EXPECT_EQ("kernel_test_GraphInput", kernelContextPluginId(test, KernelContextPlugin::GraphInput));
    EXPECT_EQ("kernel_test_Output", kernelContextPluginId(test, KernelContextPlugin::Output));
    EXPECT_EQ("kernel_test_ReadFromInput", kernelContextPluginId(test, KernelContextPlugin::ReadFromInput));

    for (const KernelContextPlugin kind : kContextPlugins) {
        EXPECT_EQ(kKernelContextIdGeometry, kernelContextIdOfPlugin(kernelContextPluginId(geo, kind)));
        EXPECT_EQ("test", kernelContextIdOfPlugin(kernelContextPluginId(test, kind)));
        const NetworkNodeLayout* geoLayout = NetworkNode::findLayout(kernelContextPluginId(geo, kind));
        const NetworkNodeLayout* testLayout = NetworkNode::findLayout(kernelContextPluginId(test, kind));
        ASSERT_TRUE(geoLayout != nullptr);
        ASSERT_TRUE(testLayout != nullptr);
        EXPECT_EQ(geoLayout->label, testLayout->label);
    }
    EXPECT_EQ("", kernelContextIdOfPlugin(PLUGINID_KERNEL_READATTRIBUTE));
    EXPECT_EQ("", kernelContextIdOfPlugin(PLUGINID_KERNEL_WRITEATTRIBUTE));

    const NetworkNodeLayout* context = NetworkNode::findLayout("kernel_test_Context");
    ASSERT_TRUE(context != nullptr);
    ASSERT_EQ(3u, context->outputs.size());
    EXPECT_EQ("ptnum", context->outputs[0].name);
    EXPECT_EQ("weight", context->outputs[2].name);
    const NetworkNodeLayout* input = NetworkNode::findLayout("kernel_test_GraphInput");
    ASSERT_TRUE(input != nullptr);
    EXPECT_TRUE(input->graphInput);
    EXPECT_EQ(3u, input->outputs.size());
    const NetworkNodeLayout* output = NetworkNode::findLayout("kernel_test_Output");
    ASSERT_TRUE(output != nullptr);
    EXPECT_TRUE(output->builderResult);
    ASSERT_EQ(2u, output->attributes.size());
    EXPECT_EQ("weight", output->attributes[1].name);
    const NetworkNodeLayout* geoOutput = NetworkNode::findLayout(PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(geoOutput != nullptr);
    EXPECT_EQ(geo.getStandardAttributes().size(), geoOutput->attributes.size());

    // A second registration of the same context changes nothing.
    const std::size_t registered = NetworkNode::registeredPlugins().size();
    registerKernelContextPlugins(TestKernelContext::instance());
    EXPECT_EQ(registered, NetworkNode::registeredPlugins().size());
}

TEST_F(KernelContextNodesTest, AGraphAndTheGroupsInsideItHostOnlyTheirOwnContextNodes)
{
    registerKernelContextPlugins(TestKernelContext::instance());
    const GeoKernelContext& geo = GeoKernelContext::instance();
    const TestKernelContext& test = TestKernelContext::instance();
    const NetworkBuilder* builder = effectOf<NetworkBuilder>(_graph);
    ASSERT_TRUE(builder != nullptr);
    const NodePtr groupNode = create(PLUGINID_KERNEL_GROUP);
    ASSERT_TRUE(groupNode != nullptr);
    const NetworkBuilder* nested = effectOf<NetworkBuilder>(groupNode);
    ASSERT_TRUE(nested != nullptr);
    ASSERT_TRUE(findKernelContext(groupNode->getGroup()) == &geo);

    for (const KernelContextPlugin kind : kContextPlugins) {
        const std::string own = kernelContextPluginId(geo, kind);
        const std::string other = kernelContextPluginId(test, kind);
        EXPECT_TRUE(builder->hostsPlugin(own)) << own;
        EXPECT_FALSE(builder->hostsPlugin(other)) << other;
        EXPECT_TRUE(nested->hostsPlugin(own)) << own;
        EXPECT_FALSE(nested->hostsPlugin(other)) << other;
        std::string reason;
        EXPECT_TRUE(builder->refusesNewNode(other, &reason)) << other;
        EXPECT_FALSE(reason.empty()) << other;
        reason.clear();
        EXPECT_TRUE(nested->refusesNewNode(other, &reason)) << other;
        EXPECT_FALSE(reason.empty()) << other;

        EXPECT_TRUE(kernelContextHostsPlugin(&test, other)) << other;
        EXPECT_FALSE(kernelContextHostsPlugin(&test, own)) << own;
        EXPECT_TRUE(kernelContextHostsPlugin(nullptr, other)) << other;
    }
    for (const char* shared : { PLUGINID_KERNEL_READATTRIBUTE, PLUGINID_KERNEL_WRITEATTRIBUTE }) {
        EXPECT_TRUE(builder->hostsPlugin(shared)) << shared;
        EXPECT_TRUE(nested->hostsPlugin(shared)) << shared;
        EXPECT_TRUE(kernelContextHostsPlugin(&test, shared)) << shared;
    }
    EXPECT_FALSE(builder->refusesNewNode(PLUGINID_KERNEL_CONTEXT, nullptr));
    EXPECT_FALSE(nested->refusesNewNode(PLUGINID_KERNEL_CONTEXT, nullptr));
    EXPECT_FALSE(nested->refusesNewNode(PLUGINID_KERNEL_READFROMINPUT, nullptr));

    EXPECT_TRUE(create("kernel_test_Context") == nullptr);
    EXPECT_TRUE(nodesOf("kernel_test_Context").empty());
    EXPECT_TRUE(createShaderNode(getApp(), "kernel_test_ReadFromInput", std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance())) == nullptr);
}
