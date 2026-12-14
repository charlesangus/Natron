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
#include <array>
#include <chrono>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelCodegen.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

class KernelCodegenTest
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

    const NetworkBuilder* builder() const
    {
        return _graph ? dynamic_cast<const NetworkBuilder*>(_graph->getEffectInstance().get()) : nullptr;
    }

    NodePtr create(const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, group());
    }

    NodePtr nodeOf(const std::string& pluginId) const
    {
        const NodeGroupPtr g = group();
        if (g) {
            for (const NodePtr& node : g->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    return node;
                }
            }
        }

        return NodePtr();
    }

    static NetworkNode* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    }

    // Connects port of downstream to output of upstream.
    static bool connect(const NodePtr& downstream,
                        const std::string& port,
                        const NodePtr& upstream,
                        const std::string& output)
    {
        NetworkNode* effect = networkOf(downstream);
        if (!effect) {
            return false;
        }
        const std::vector<std::string> ports = effect->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);

        return (it != ports.end()) && effect->connectPort((int)(it - ports.begin()), upstream, output);
    }

    static void choose(const NodePtr& node,
                       const char* attribute,
                       const std::string& id)
    {
        NetworkNode* effect = networkOf(node);
        ASSERT_TRUE(effect != nullptr);
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(effect->getAttributeKnob(attribute));
        ASSERT_TRUE(bool(knob)) << attribute;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& entry) { return entry.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        knob->setValue((int)(it - entries.begin()));
    }

    // A Read or Write Attribute of name and type.
    NodePtr createAttributeNode(const std::string& pluginId,
                                const std::string& name,
                                const std::string& type)
    {
        const NodePtr node = create(pluginId);
        NetworkNode* effect = networkOf(node);
        if (!effect) {
            return NodePtr();
        }
        const KnobStringPtr nameKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelContextNodeParamName));
        if (!nameKnob) {
            return NodePtr();
        }
        nameKnob->setValue(name);
        choose(node, kKernelContextNodeParamType, type);

        return node;
    }

    NodePtr createFloatParameter(const std::string& name)
    {
        const NodePtr node = create(PLUGINID_KERNEL_PARAMETER);
        NetworkNode* effect = networkOf(node);
        if (!effect) {
            return NodePtr();
        }
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(effect->getAttributeKnob(kKernelParameterParamType));
        const KnobStringPtr nameKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelParameterParamName));
        if (!typeKnob || !nameKnob) {
            return NodePtr();
        }
        typeKnob->setValue((int)KernelParameterType::Float);
        nameKnob->setValue(name);

        return node;
    }

    KernelGenResult generate(const KernelGenOptions& options = KernelGenOptions()) const
    {
        return generateKernelCode(*builder(), GeoKernelContext::instance(), options);
    }

    // Empty when result's source compiles over points with the builder's and the nodes' parameters.
    std::string compileError(const KernelGenResult& result) const
    {
        GeoKernelParameters parameters = KernelParameterNode::readParameters(*builder(), 0., ViewIdx(0));
        for (const std::pair<const std::string, GeoKernelParameter>& parameter : result.nodeParameters) {
            parameters[parameter.first] = parameter.second;
        }
        const GeoKernelBinding binding(eGeoAttribClassPoint, &parameters);
        KernelProgram program;
        KernelCompileError error;
        if (kernelCompile(result.source, binding, program, error)) {
            return std::string();
        }
        const NodePtr node = result.nodeAtLine(error.line);

        return std::to_string(error.line) + ":" + std::to_string(error.column) + ": " + error.message + " (node " + (node ? node->getScriptName_mt_safe() : std::string("none")) + ")\n" + result.source;
    }

    static bool hasMessageOn(const std::vector<KernelGenMessage>& messages,
                             const NodePtr& node)
    {
        return std::any_of(messages.begin(), messages.end(), [&node](const KernelGenMessage& message) { return message.node == node; });
    }

    static std::string messagesOf(const std::vector<KernelGenMessage>& messages)
    {
        std::string ret;
        for (const KernelGenMessage& message : messages) {
            ret += (message.node ? message.node->getScriptName_mt_safe() : std::string()) + ": " + message.message + "\n";
        }

        return ret;
    }

    // A Code node of the given lists and code.
    NodePtr createCodeNode(const std::string& inputs,
                           const std::string& outputs,
                           const std::string& code)
    {
        const NodePtr node = create(PLUGINID_KERNEL_CODE);
        NetworkNode* effect = networkOf(node);
        if (!effect) {
            return NodePtr();
        }
        const KnobStringPtr inputsKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelCodeParamInputs));
        const KnobStringPtr outputsKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelCodeParamOutputs));
        const KnobStringPtr codeKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelCodeParamCode));
        if (!inputsKnob || !outputsKnob || !codeKnob) {
            return NodePtr();
        }
        inputsKnob->setValue(inputs);
        outputsKnob->setValue(outputs);
        codeKnob->setValue(code);

        return node;
    }

    // The positions of three points after running result over them with the builder's parameters.
    std::vector<float> runOverPoints(const KernelGenResult& result) const
    {
        GeoDetailBuilder points;
        points.appendPoints(3);
        points.setPointPosition(0, 1., 2., 3.);
        points.setPointPosition(1, 4., 5., 6.);
        points.setPointPosition(2, -1., 0., 2.);
        const GeoDetail input = points.finish();
        GeoKernelParameters parameters = KernelParameterNode::readParameters(*builder(), 0., ViewIdx(0));
        for (const std::pair<const std::string, GeoKernelParameter>& parameter : result.nodeParameters) {
            parameters[parameter.first] = parameter.second;
        }
        GeoKernelRunOptions options;
        options.parameters = &parameters;
        const std::array<const GeoDetail*, 2> inputs = { &input, nullptr };
        const GeoKernelRunResult run = geoKernelRun(result.source, eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs), options);
        EXPECT_EQ(KernelRunStatus::eDone, run.status) << run.error << "\n"
                                                      << result.source;
        const GeoAttribute& position = run.detail.position();
        std::vector<float> out(position.size() * 3);
        position.copyDense<float>(0, position.size(), std::span<float>(out));

        return out;
    }

    NodePtr _graph;
};

TEST_F(KernelCodegenTest, NoisedPositionScaledByAParameterCompiles)
{
    ASSERT_TRUE(builder() != nullptr);
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr noise = create("kernel_Noise");
    const NodePtr multiply = create("kernel_Multiply");
    const NodePtr amplitude = createFloatParameter("amp");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(read && noise && multiply && amplitude && write);
    choose(noise, kKernelNodeParamSignature, "vector_to_vector");
    ASSERT_TRUE(connect(noise, "position", read, kKernelValueOutput));
    ASSERT_TRUE(connect(multiply, "input1", noise, "value"));
    ASSERT_TRUE(connect(multiply, "input2", amplitude, kKernelParameterValueOutput));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));

    const KernelGenResult result = generate();
    EXPECT_TRUE(result.errors.empty()) << messagesOf(result.errors);
    EXPECT_EQ(std::string(), compileError(result));
    EXPECT_NE(std::string::npos, result.source.find("v@P = ")) << result.source;
    EXPECT_NE(std::string::npos, result.source.find("chf(\"amp\")")) << result.source;
    for (const NodePtr& node : { read, noise, multiply, amplitude, write }) {
        EXPECT_EQ(1u, result.nodeLines.count(node)) << node->getScriptName_mt_safe();
    }
    // Nothing reads the Context, so it binds no attribute.
    EXPECT_EQ(0u, result.nodeLines.count(nodeOf(PLUGINID_KERNEL_CONTEXT)));

    const std::size_t lines = (std::size_t)std::count(result.source.begin(), result.source.end(), '\n');
    ASSERT_EQ(lines, result.lineToNode.size());
    for (std::size_t i = 0; i < result.lineToNode.size(); ++i) {
        ASSERT_TRUE(bool(result.lineToNode[i])) << "line " << i + 1;
        const std::vector<int>& nodeLines = result.nodeLines.at(result.lineToNode[i]);
        EXPECT_TRUE(std::find(nodeLines.begin(), nodeLines.end(), (int)i + 1) != nodeLines.end()) << "line " << i + 1;
    }
    std::size_t mapped = 0;
    for (const std::pair<const NodePtr, std::vector<int>>& entry : result.nodeLines) {
        mapped += entry.second.size();
    }
    EXPECT_EQ(lines, mapped);
    EXPECT_EQ(result.lineToNode.front(), result.nodeAtLine(1));
    EXPECT_FALSE(bool(result.nodeAtLine(0)));
    EXPECT_FALSE(bool(result.nodeAtLine((int)lines + 1)));

    // Upstream first: the write comes after everything it reads.
    EXPECT_LT(result.nodeLines.at(read).back(), result.nodeLines.at(noise).front());
    EXPECT_LT(result.nodeLines.at(noise).back(), result.nodeLines.at(multiply).front());
    EXPECT_LT(result.nodeLines.at(multiply).back(), result.nodeLines.at(write).front());
}

TEST_F(KernelCodegenTest, AnUnconnectedInputReadsItsValue)
{
    const NodePtr amplitude = createFloatParameter("amp");
    const NodePtr multiply = create("kernel_Multiply");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(amplitude && multiply && write);
    ASSERT_TRUE(connect(multiply, "input1", amplitude, kKernelParameterValueOutput));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));

    KernelGenResult result = generate();
    EXPECT_NE(std::string::npos, result.source.find(" * 1.0;")) << result.source;
    EXPECT_EQ(std::string(), compileError(result));

    const KnobDoublePtr input2 = std::dynamic_pointer_cast<KnobDouble>(networkOf(multiply)->getAttributeKnob("input2"));
    ASSERT_TRUE(bool(input2));
    input2->setValue(-2.5);
    result = generate();
    EXPECT_NE(std::string::npos, result.source.find(" * (-2.5);")) << result.source;
    EXPECT_EQ(std::string(), compileError(result));

    // An animated value is read at the time the source is generated for.
    input2->setValueAtTime(1., 3., ViewSpec::all(), 0);
    input2->setValueAtTime(11., 5., ViewSpec::all(), 0);
    KernelGenOptions options;
    options.time = 11.;
    EXPECT_NE(std::string::npos, generate(options).source.find(" * 5.0;"));
}

TEST_F(KernelCodegenTest, TheLaterOfTwoWritesOfOneAttributeWinsWithAWarning)
{
    const NodePtr amplitude = createFloatParameter("amp");
    const NodePtr first = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    const NodePtr second = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(amplitude && first && second);
    ASSERT_TRUE(connect(first, kKernelWriteAttributeValuePort, amplitude, kKernelParameterValueOutput));
    ASSERT_TRUE(connect(second, kKernelWriteAttributeValuePort, amplitude, kKernelParameterValueOutput));

    const KernelGenResult result = generate();
    ASSERT_EQ(1u, result.warnings.size()) << messagesOf(result.warnings);
    EXPECT_EQ(second, result.warnings.front().node);
    EXPECT_TRUE(result.errors.empty()) << messagesOf(result.errors);
    EXPECT_LT(result.nodeLines.at(first).back(), result.nodeLines.at(second).front());
    EXPECT_EQ(std::string(), compileError(result));
}

TEST_F(KernelCodegenTest, AProblemReportsOnItsNode)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "9lives", "float");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(read && write);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, read, kKernelValueOutput));

    const KernelGenResult result = generate();
    EXPECT_TRUE(result.hasErrors());
    EXPECT_TRUE(hasMessageOn(result.errors, read)) << messagesOf(result.errors);
    EXPECT_FALSE(hasMessageOn(result.errors, write)) << messagesOf(result.errors);
    EXPECT_EQ(std::string::npos, result.source.find("@9lives")) << result.source;
}

TEST_F(KernelCodegenTest, AMissingAttributeReadsTheDefault)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "rest", "vector");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(read && write);
    const KnobDoublePtr defaultValue = std::dynamic_pointer_cast<KnobDouble>(networkOf(read)->getAttributeKnob(kKernelReadAttributeParamDefaultValue));
    ASSERT_TRUE(bool(defaultValue));
    defaultValue->setValue(1., ViewSpec::all(), 0);
    defaultValue->setValue(2., ViewSpec::all(), 1);
    defaultValue->setValue(3., ViewSpec::all(), 2);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, read, kKernelValueOutput));

    EXPECT_NE(std::string::npos, generate().source.find("v@rest;"));

    KernelGenOptions options;
    options.attributeExists = [](const std::string& name) { return name != "rest"; };
    const KernelGenResult missing = generate(options);
    EXPECT_EQ(std::string::npos, missing.source.find("v@rest")) << missing.source;
    EXPECT_NE(std::string::npos, missing.source.find(" = {1.0, 2.0, 3.0};")) << missing.source;
    EXPECT_EQ(std::string(), compileError(missing));

    options.attributeExists = [](const std::string&) { return true; };
    EXPECT_NE(std::string::npos, generate(options).source.find("v@rest;"));
}

TEST_F(KernelCodegenTest, GeometryTellsWhichAttributesAReadFinds)
{
    GeoDetailBuilder builder;
    builder.appendPoints(3);
    const std::vector<GeoOffset> triangle { 0, 1, 2 };
    builder.appendPrimitive(eGeoPrimitivePolygon, triangle);
    GeoAttributeDesc piece;
    piece.name = "piece";
    piece.storage = eGeoStorageInt32;
    builder.addAttribute(eGeoAttribClassPrimitive, piece);
    GeoAttributeDesc scale;
    scale.name = "scale";
    scale.storage = eGeoStorageFloat32;
    builder.addAttribute(eGeoAttribClassDetail, scale);
    const GeoDetail detail = builder.finish();

    EXPECT_TRUE(geoKernelFindsAttribute(detail, eGeoAttribClassPrimitive, "piece"));
    EXPECT_FALSE(geoKernelFindsAttribute(detail, eGeoAttribClassPoint, "piece"));
    EXPECT_TRUE(geoKernelFindsAttribute(detail, eGeoAttribClassVertex, "piece"));
    EXPECT_TRUE(geoKernelFindsAttribute(detail, eGeoAttribClassPoint, "scale"));
    EXPECT_FALSE(geoKernelFindsAttribute(detail, eGeoAttribClassPoint, "rest"));
}

TEST_F(KernelCodegenTest, ARampReadsItsCurveAsANodeParameter)
{
    const NodePtr ramp = create(PLUGINID_KERNEL_RAMP);
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(ramp && write);
    const KnobDoublePtr position = std::dynamic_pointer_cast<KnobDouble>(networkOf(ramp)->getAttributeKnob(kKernelRampPositionPort));
    ASSERT_TRUE(bool(position));
    position->setValue(0.25);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, ramp, kKernelRampValueOutput));

    const KernelGenResult result = generate();
    EXPECT_TRUE(result.errors.empty()) << messagesOf(result.errors);
    const std::string name = ramp->getScriptName_mt_safe() + "." + kKernelRampParamRamp;
    ASSERT_EQ(1u, result.nodeParameters.count(name)) << result.source;
    const GeoKernelParameter& parameter = result.nodeParameters.at(name);
    EXPECT_EQ(GeoKernelParameterKind::eRamp, parameter.kind);
    ASSERT_TRUE(bool(parameter.ramp));
    EXPECT_NEAR(0., parameter.ramp(0.), 1e-6);
    EXPECT_NEAR(1., parameter.ramp(1.), 1e-6);
    EXPECT_NE(std::string::npos, result.source.find("chramp(\"" + name + "\", 0.25)")) << result.source;
    EXPECT_EQ(std::string(), compileError(result));
}

TEST_F(KernelCodegenTest, AContextBindsOnlyTheOutputsRead)
{
    const NodePtr context = nodeOf(PLUGINID_KERNEL_CONTEXT);
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "age", "float");
    ASSERT_TRUE(context && write);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, context, "Frame"));

    const KernelGenResult result = generate();
    EXPECT_NE(std::string::npos, result.source.find(" = Frame;")) << result.source;
    EXPECT_EQ(std::string::npos, result.source.find("v@P")) << result.source;
    EXPECT_EQ(std::string(), compileError(result));
}

TEST_F(KernelCodegenTest, GenerateAndCompileTimeOverAThousandEdits)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr noise = create("kernel_Noise");
    const NodePtr multiply = create("kernel_Multiply");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(read && noise && multiply && write);
    choose(noise, kKernelNodeParamSignature, "vector_to_vector");
    ASSERT_TRUE(connect(noise, "position", read, kKernelValueOutput));
    ASSERT_TRUE(connect(multiply, "input1", noise, "value"));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));
    const KnobDoublePtr input2 = std::dynamic_pointer_cast<KnobDouble>(networkOf(multiply)->getAttributeKnob("input2"));
    ASSERT_TRUE(bool(input2));

    const GeoKernelBinding binding(eGeoAttribClassPoint);
    const int edits = 1000;
    double generating = 0.;
    double compiling = 0.;
    int failures = 0;
    for (int i = 0; i < edits; ++i) {
        input2->setValue(0.001 * i);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const KernelGenResult result = generate();
        const std::chrono::steady_clock::time_point generated = std::chrono::steady_clock::now();
        KernelProgram program;
        KernelCompileError error;
        if (!kernelCompile(result.source, binding, program, error)) {
            ++failures;
        }
        const std::chrono::steady_clock::time_point compiled = std::chrono::steady_clock::now();
        generating += std::chrono::duration<double, std::milli>(generated - start).count();
        compiling += std::chrono::duration<double, std::milli>(compiled - generated).count();
    }
    EXPECT_EQ(0, failures);
    std::cout << "[ KernelCodegen ] " << edits << " edits: generate " << generating << " ms (" << generating / edits
              << " ms each), compile " << compiling << " ms (" << compiling / edits << " ms each)" << std::endl;
}

TEST_F(KernelCodegenTest, CodeMatchesTheInlineEquivalentNetwork)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr multiply = create("kernel_Multiply");
    const NodePtr amplitude = createFloatParameter("amp");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(read && multiply && amplitude && write);
    const KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(networkOf(amplitude)->getAttributeKnob(kKernelParameterParamFloatValue));
    ASSERT_TRUE(bool(value));
    value->setValue(2.5);
    ASSERT_TRUE(connect(multiply, "input1", read, kKernelValueOutput));
    ASSERT_TRUE(connect(multiply, "input2", amplitude, kKernelParameterValueOutput));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));

    const KernelGenResult inlined = generate();
    EXPECT_TRUE(inlined.errors.empty()) << messagesOf(inlined.errors);
    EXPECT_EQ(std::string(), compileError(inlined));
    const std::vector<float> expected = runOverPoints(inlined);
    ASSERT_EQ(9u, expected.size());
    EXPECT_FLOAT_EQ(2.5f, expected[0]);
    EXPECT_FLOAT_EQ(12.5f, expected[4]);

    const NodePtr code = createCodeNode("vector p\nfloat amp", "vector q", "q = p * amp;");
    ASSERT_TRUE(bool(code));
    ASSERT_EQ((std::vector<std::string> { "p", "amp" }), networkOf(code)->getPorts());
    ASSERT_TRUE(connect(code, "p", read, kKernelValueOutput));
    ASSERT_TRUE(connect(code, "amp", amplitude, kKernelParameterValueOutput));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, code, "q"));

    const KernelGenResult coded = generate();
    EXPECT_TRUE(coded.errors.empty()) << messagesOf(coded.errors);
    EXPECT_EQ(std::string(), compileError(coded));
    EXPECT_EQ(1u, coded.nodeLines.count(code));
    EXPECT_EQ(0u, coded.nodeLines.count(multiply));
    EXPECT_EQ(expected, runOverPoints(coded));
}

TEST_F(KernelCodegenTest, CodeUnconnectedInputsAndOutputsStartAtZero)
{
    const NodePtr code = createCodeNode("float x", "float sum\nvector offset", "sum = sum + x + 1.0;");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(code && write);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, code, "offset"));

    const KernelGenResult result = generate();
    EXPECT_TRUE(result.errors.empty()) << messagesOf(result.errors);
    EXPECT_EQ(std::string(), compileError(result));
    EXPECT_NE(std::string::npos, result.source.find("float x = 0.0;")) << result.source;
    const std::vector<float> positions = runOverPoints(result);
    ASSERT_EQ(9u, positions.size());
    EXPECT_FLOAT_EQ(0.f, positions[0]);
    EXPECT_FLOAT_EQ(0.f, positions[8]);
}

TEST_F(KernelCodegenTest, CodeErrorReportsOnTheCodeNodeWithItsOwnLine)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr code = createCodeNode("vector p", "vector q", "q = p;\n\nq = missing_name;\n");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "P", "vector");
    ASSERT_TRUE(read && code && write);
    ASSERT_TRUE(connect(code, "p", read, kKernelValueOutput));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, code, "q"));

    const KernelGenResult result = generate();
    EXPECT_TRUE(result.errors.empty()) << messagesOf(result.errors);
    const GeoKernelParameters parameters = KernelParameterNode::readParameters(*builder(), 0., ViewIdx(0));
    const GeoKernelBinding binding(eGeoAttribClassPoint, &parameters);
    KernelProgram program;
    KernelCompileError error;
    ASSERT_FALSE(kernelCompile(result.source, binding, program, error)) << result.source;
    EXPECT_EQ(code, result.nodeAtLine(error.line));
    EXPECT_EQ(3, result.userLineAt(error.line)) << result.source;
    EXPECT_GT(error.line, 3);

    // Lines of the node's own scaffolding are not the user's.
    const std::vector<int>& lines = result.nodeLines.at(code);
    EXPECT_EQ(0, result.userLineAt(lines.front()));
    EXPECT_EQ(0, result.userLineAt(lines.back()));
    EXPECT_EQ(0, result.userLineAt(0));
}

TEST_F(KernelCodegenTest, CodePortListsWithProblemsReportOnTheNode)
{
    const NodePtr code = createCodeNode("vector p\nfloat 9bad\nbogus x\nint p", "float mass\nfloat code", "");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(code && write);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, code, "mass"));

    EXPECT_EQ((std::vector<std::string> { "p" }), networkOf(code)->getPorts());
    const KernelGenResult result = generate();
    EXPECT_TRUE(hasMessageOn(result.errors, code)) << messagesOf(result.errors);
}

TEST_F(KernelCodegenTest, CodePortsSurviveASaveAndLoad)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr code = createCodeNode("vector p\nint n\nstring label", "float a\nvector4 b", "a = 1.0;");
    ASSERT_TRUE(read && code);
    ASSERT_TRUE(connect(code, "p", read, kKernelValueOutput));
    ASSERT_EQ((std::vector<std::string> { "p", "n", "label" }), networkOf(code)->getPorts());

    const std::string graphName = _graph->getScriptName();
    const std::string codeName = code->getScriptName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("kernelcode.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    _graph.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    _graph = project->getNodeByName(graphName);
    ASSERT_TRUE(bool(_graph));
    const NodePtr loaded = nodeOf(PLUGINID_KERNEL_CODE);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(codeName, loaded->getScriptName());
    KernelCodeNode* effect = dynamic_cast<KernelCodeNode*>(loaded->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ((std::vector<std::string> { "p", "n", "label" }), effect->getPorts());
    ASSERT_EQ(3, loaded->getNInputs());
    EXPECT_EQ(nodeOf(PLUGINID_KERNEL_READATTRIBUTE), loaded->getInput(0));
    const std::optional<PortDescriptor> label = loaded->getInputPortDescriptor(2);
    ASSERT_TRUE(label.has_value());
    EXPECT_EQ(std::string("string"), label->type);
    EXPECT_EQ(std::string("a = 1.0;"), effect->getCode());
    ASSERT_EQ(2u, effect->getOutputPorts().size());
    EXPECT_EQ(std::string("vector4"), effect->findOutput("b")->type);
    EXPECT_EQ(std::string(), effect->getProblem());
    EXPECT_TRUE(generate().errors.empty());
}
