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

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWrangle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include "CurveNetOperatorTestFixture.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using CurveNetOperatorTest::namesOf;

namespace {

std::string
curvePluginId(KernelContextPlugin kind)
{
    return kernelContextPluginId(CurveKernelContext::instance(), kind);
}

} // namespace

class CurveKernelGraphTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobDouble* const frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
        _container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject());
        ASSERT_TRUE(bool(_container));
        _graph = createInContainer(PLUGINID_CURVE_KERNELGRAPH);
        ASSERT_TRUE(graph() != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        _graph.reset();
        _container.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    NodePtr createInContainer(const std::string& pluginId)
    {
        return create(pluginId, std::dynamic_pointer_cast<NodeCollection>(_container->getEffectInstance()));
    }

    NodePtr createInner(const std::string& pluginId)
    {
        return create(pluginId, std::dynamic_pointer_cast<NodeCollection>(_graph->getEffectInstance()));
    }

    CurveKernelGraph* graph() const
    {
        return _graph ? dynamic_cast<CurveKernelGraph*>(_graph->getEffectInstance().get()) : nullptr;
    }

    NodePtr innerOf(const std::string& pluginId) const
    {
        for (const NodePtr& node : graph()->getNodes()) {
            if (node->getPluginID() == pluginId) {
                return node;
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
        NetworkNode* const effect = networkOf(downstream);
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
        NetworkNode* const effect = networkOf(node);
        ASSERT_TRUE(effect != nullptr);
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(effect->getAttributeKnob(attribute));
        ASSERT_TRUE(bool(knob)) << attribute;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& entry) { return entry.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        knob->setValue((int)(it - entries.begin()));
    }

    // A float Read Attribute or Write Attribute of name inside the graph.
    NodePtr createAttributeNode(const std::string& pluginId,
                                const std::string& name)
    {
        const NodePtr node = createInner(pluginId);
        NetworkNode* const effect = networkOf(node);
        if (!effect) {
            return NodePtr();
        }
        const KnobStringPtr nameKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelContextNodeParamName));
        if (!nameKnob) {
            return NodePtr();
        }
        nameKnob->setValue(name);
        choose(node, kKernelContextNodeParamType, "float");

        return node;
    }

    static KnobDoublePtr multiplierKnob(const NodePtr& multiply)
    {
        const KernelNode* const effect = multiply ? dynamic_cast<const KernelNode*>(multiply->getEffectInstance().get()) : nullptr;

        return effect ? std::dynamic_pointer_cast<KnobDouble>(effect->getInputKnob("input2")) : KnobDoublePtr();
    }

    // Write V = Read V * input2 of Multiply, returning the Multiply node.
    NodePtr buildMultiply(double multiplier)
    {
        const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "V");
        const NodePtr multiply = createInner("kernel_Multiply");
        const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "V");
        EXPECT_TRUE(read && multiply && write);
        if (!read || !multiply || !write) {
            return NodePtr();
        }
        choose(multiply, kKernelNodeParamSignature, "float");
        EXPECT_TRUE(connect(multiply, "input1", read, kKernelValueOutput));
        EXPECT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));
        const KnobDoublePtr knob = multiplierKnob(multiply);
        EXPECT_TRUE(bool(knob));
        if (knob) {
            knob->setValue(multiplier);
        }

        return multiply;
    }

    static bool cookNode(CurveNetCookable* cookable,
                         const std::vector<CurveNetSampleSetConstPtr>& inputs,
                         CurveNetSampleSet* out,
                         std::string* error)
    {
        CurveNetCookSettings settings;
        if (!cookable->resolveCookSettings(&settings, error)) {
            return false;
        }

        return cookable->cook(CurveNetCookContext(settings, inputs), out, error);
    }

    bool cookGraph(const std::vector<CurveNetSampleSetConstPtr>& inputs,
                   CurveNetSampleSet* out,
                   std::string* error)
    {
        return cookNode(graph(), inputs, out, error);
    }

    static void expectBitwiseEqual(const CurveNetSampleSet& expected,
                                   const CurveNetSampleSet& actual)
    {
        ASSERT_EQ(namesOf(expected), namesOf(actual));
        for (std::size_t c = 0; c < expected.curveCount(); ++c) {
            const std::vector<double>& e = expected.curve(c).samples();
            const std::vector<double>& a = actual.curve(c).samples();
            ASSERT_EQ(e.size(), a.size());
            for (std::size_t i = 0; i < e.size(); ++i) {
                EXPECT_EQ(0, std::memcmp(&e[i], &a[i], sizeof(double))) << c << " " << i;
            }
            EXPECT_EQ(expected.curve(c).sampleRate(), actual.curve(c).sampleRate());
            EXPECT_EQ(expected.curve(c).startFrame(), actual.curve(c).startFrame());
        }
    }

    static bool hasMessage(const NodePtr& node,
                           MessageTypeEnum messageType)
    {
        QString message;
        int type = -1;
        node->getPersistentMessage(&message, &type, false);

        return !message.isEmpty() && (type == (int)messageType);
    }

    static bool hasError(const NodePtr& node)
    {
        return hasMessage(node, eMessageTypeError);
    }

    static std::vector<std::string> outputPortsOf(const NodePtr& output)
    {
        const NetworkNode* const effect = networkOf(output);

        return effect ? effect->getPorts() : std::vector<std::string>();
    }

    NodePtr _container;
    NodePtr _graph;
};

TEST_F(CurveKernelGraphTest, Shell)
{
    EXPECT_EQ(2, _graph->getNInputs());
    EXPECT_EQ(std::vector<std::string>({ "in", "in1" }), graph()->getPorts());
    EXPECT_TRUE(bool(innerOf(curvePluginId(KernelContextPlugin::GraphInput))));
    EXPECT_TRUE(bool(innerOf(curvePluginId(KernelContextPlugin::Output))));
    EXPECT_FALSE(bool(innerOf(PLUGINID_KERNEL_OUTPUT)));
    EXPECT_EQ(innerOf(curvePluginId(KernelContextPlugin::Output)), graph()->getResultNode());
    EXPECT_EQ(&CurveKernelContext::instance(), &graph()->getKernelContext());

    const KnobStringPtr scope = std::dynamic_pointer_cast<KnobString>(_graph->getKnobByName(kCurveKernelGraphParamScope));
    ASSERT_TRUE(bool(scope));
    EXPECT_EQ("*", scope->getValue());
    EXPECT_EQ("Scope", scope->getLabel());
}

TEST_F(CurveKernelGraphTest, InnerContextNodesOfferTheCurveBuiltins)
{
    const std::vector<std::string> expected = { "I", "C", "NumSamples", "NumCurves", "Frame", "Time", "V" };
    const std::vector<std::string> expectedInput1 = { "Frame", "Time", "V" };
    const NodePtr contextNode = createInner(curvePluginId(KernelContextPlugin::Context));
    ASSERT_TRUE(bool(contextNode));
    const std::vector<NodePtr> nodes = { contextNode, graph()->getGroupInputNode(0), graph()->getGroupInputNode(1) };
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const NodePtr& node = nodes[i];
        ASSERT_TRUE(bool(node));
        const NetworkNode* const effect = networkOf(node);
        ASSERT_TRUE(effect != nullptr) << node->getScriptName();
        std::vector<std::string> names;
        for (const OutputPortDescriptor& output : effect->getOutputPorts()) {
            names.push_back(output.name);
        }
        const bool isInput1 = (i == 2);
        EXPECT_EQ(isInput1 ? expectedInput1 : expected, names) << node->getScriptName();
        EXPECT_TRUE(effect->findOutput("ptnum") == nullptr) << node->getScriptName();
        EXPECT_TRUE(effect->findOutput("P") == nullptr) << node->getScriptName();
        if (isInput1) {
            EXPECT_TRUE(effect->findOutput("I") == nullptr);
            EXPECT_TRUE(effect->findOutput("NumCurves") == nullptr);
        } else {
            ASSERT_TRUE(effect->findOutput("I") != nullptr);
            EXPECT_EQ("int", effect->findOutput("I")->type);
        }
        ASSERT_TRUE(effect->findOutput("V") != nullptr);
        EXPECT_EQ("float", effect->findOutput("V")->type);
    }

    const auto local = [](const std::string& name) { return "OUT_" + name; };
    const KernelContextNode* const input0 = dynamic_cast<const KernelContextNode*>(nodes[1]->getEffectInstance().get());
    const KernelContextNode* const input1 = dynamic_cast<const KernelContextNode*>(nodes[2]->getEffectInstance().get());
    ASSERT_TRUE(input0 != nullptr);
    ASSERT_TRUE(input1 != nullptr);
    const std::string code0 = input0->expandCode(local, local);
    EXPECT_NE(std::string::npos, code0.find("OUT_I = @I;\n")) << code0;
    EXPECT_NE(std::string::npos, code0.find("OUT_NumCurves = @NumCurves;\n")) << code0;
    EXPECT_NE(std::string::npos, code0.find("OUT_V = f@V;\n")) << code0;
    const std::string code1 = input1->expandCode(local, local);
    EXPECT_NE(std::string::npos, code1.find("OUT_V = f@opinput1_V;\n")) << code1;
    EXPECT_EQ(std::string::npos, code1.find("OUT_I")) << code1;
}

TEST_F(CurveKernelGraphTest, InputVFeedsTheKernel)
{
    const std::vector<double> samples = { 0.15625, -3.75, 65536.5, -7. };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", samples) });
    const NodePtr multiply = createInner("kernel_Multiply");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "V");
    ASSERT_TRUE(bool(multiply) && bool(write));
    choose(multiply, kKernelNodeParamSignature, "float");
    ASSERT_TRUE(connect(multiply, "input1", graph()->getGroupInputNode(0), "V"));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));
    const KnobDoublePtr knob = multiplierKnob(multiply);
    ASSERT_TRUE(bool(knob));
    knob->setValue(2.);

    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    const std::vector<double>& got = out.curve(0).samples();
    ASSERT_EQ(samples.size(), got.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(2. * samples[i], got[i]) << i;
    }
}

TEST_F(CurveKernelGraphTest, ContextFrameFeedsTheKernel)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", { 0., 0., 0., 0. }, 24., 3.) });
    const NodePtr contextNode = createInner(curvePluginId(KernelContextPlugin::Context));
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "V");
    ASSERT_TRUE(bool(contextNode) && bool(write));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, contextNode, "Frame"));

    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    ASSERT_EQ(4u, curve.sampleCount());
    for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
        EXPECT_EQ((double)(float)curve.frameAtIndex((double)i), curve.samples()[i]) << i;
    }
    EXPECT_EQ(3., curve.samples()[0]);
}

// Samples a float holds exactly, so that the network computes what the snippet does.
TEST_F(CurveKernelGraphTest, ReadMultiplyWriteEqualsWrangleBitwise)
{
    const std::vector<double> samples = { 0.15625, -0., -3.75, 65536.5, (double)(1.f / 3.f), 1e-30f, -7. };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", samples, 48., 3.), makeCurve("ty", samples) });

    ASSERT_TRUE(bool(buildMultiply(2.)));
    CurveNetSampleSet built;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &built, &error)) << error;

    const NodePtr wrangleNode = createInContainer(PLUGINID_CURVE_WRANGLE);
    CurveNetNode* const wrangle = wrangleNode ? dynamic_cast<CurveNetNode*>(wrangleNode->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(wrangle != nullptr);
    const KnobStringPtr snippet = std::dynamic_pointer_cast<KnobString>(wrangle->getAttributeKnob(kCurveNetWrangleParamSnippet));
    ASSERT_TRUE(bool(snippet));
    snippet->setValue("@V *= 2;");
    CurveNetSampleSet wrangled;
    ASSERT_TRUE(cookNode(wrangle, { input }, &wrangled, &error)) << error;

    expectBitwiseEqual(wrangled, built);
}

TEST_F(CurveKernelGraphTest, AnimatedParameterPerSample)
{
    const NodePtr multiply = buildMultiply(1.);
    ASSERT_TRUE(bool(multiply));
    const NodePtr parameter = createInner(PLUGINID_KERNEL_PARAMETER);
    NetworkNode* const parameterEffect = networkOf(parameter);
    ASSERT_TRUE(parameterEffect != nullptr);
    const KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(parameterEffect->getAttributeKnob(kKernelParameterParamType));
    const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(parameterEffect->getAttributeKnob(kKernelParameterParamName));
    ASSERT_TRUE(type && name);
    type->setValue((int)KernelParameterType::Float);
    name->setValue("gain");
    const KernelParameterNode* const kernelParameter = dynamic_cast<const KernelParameterNode*>(parameter->getEffectInstance().get());
    ASSERT_TRUE(kernelParameter != nullptr);
    const KnobDoublePtr gain = std::dynamic_pointer_cast<KnobDouble>(kernelParameter->getValueKnob());
    ASSERT_TRUE(bool(gain));
    gain->setValueAtTime(0., 1., ViewSpec::all(), 0);
    gain->setValueAtTime(5., 6., ViewSpec::all(), 0);
    ASSERT_TRUE(gain->isAnimated(0));
    ASSERT_TRUE(networkOf(multiply)->showPort("input2"));
    ASSERT_TRUE(connect(multiply, "input2", parameter, kKernelParameterValueOutput));

    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., 1., 1., 1., 1., 1. }), makeCurve("b", { 1., 1. }, 24., 3.) });
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(2u, out.curveCount());
    for (std::size_t c = 0; c < out.curveCount(); ++c) {
        const CurveNetSampleSet::SampledCurve& curve = out.curve(c);
        for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
            const double frame = curve.frameAtIndex((double)i);
            EXPECT_EQ((double)(float)gain->getValueAtTime(frame, 0), curve.samples()[i]) << curve.name() << " " << frame;
        }
    }
    EXPECT_EQ(1., out.curve(0).samples()[0]);
    EXPECT_EQ(6., out.curve(0).samples()[5]);
}

TEST_F(CurveKernelGraphTest, AnimatedInputKnobPerSample)
{
    const NodePtr multiply = buildMultiply(1.);
    const KnobDoublePtr multiplier = multiplierKnob(multiply);
    ASSERT_TRUE(bool(multiplier));
    multiplier->setValueAtTime(0., 1., ViewSpec::all(), 0);
    multiplier->setValueAtTime(5., 6., ViewSpec::all(), 0);
    ASSERT_TRUE(multiplier->isAnimated(0));

    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., 1., 1., 1., 1., 1. }) });
    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
        const double frame = curve.frameAtIndex((double)i);
        EXPECT_EQ((double)(float)multiplier->getValueAtTime(frame, 0), curve.samples()[i]) << frame;
    }
    EXPECT_NE(curve.samples()[0], curve.samples()[5]);
}

TEST_F(CurveKernelGraphTest, InnerErrorOnNode)
{
    const NodePtr read = createAttributeNode(PLUGINID_KERNEL_READATTRIBUTE, "P");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "V");
    ASSERT_TRUE(read && write);
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, read, kKernelValueOutput));

    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., 2. }) });
    CurveNetSampleSet out;
    std::string error;
    EXPECT_FALSE(cookGraph({ input }, &out, &error));
    EXPECT_NE(std::string::npos, error.find(read->getLabel())) << error;
    EXPECT_TRUE(hasError(read));
    EXPECT_FALSE(hasError(write));

    const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(networkOf(read)->getAttributeKnob(kKernelContextNodeParamName));
    ASSERT_TRUE(bool(name));
    name->setValue("V");
    CurveNetSampleSet fixed;
    error.clear();
    EXPECT_TRUE(cookGraph({ input }, &fixed, &error)) << error;
    EXPECT_FALSE(hasError(read));
}

TEST_F(CurveKernelGraphTest, EditInsideRecooks)
{
    const NodePtr multiply = buildMultiply(2.);
    const KnobDoublePtr multiplier = multiplierKnob(multiply);
    ASSERT_TRUE(bool(multiplier));
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., 2., 4. }) });

    CurveNetSampleSet doubled;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &doubled, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 2., 4., 8. }), doubled.curve(0).samples());
    const U64 before = _graph->getContentHash();

    multiplier->setValue(3.);
    EXPECT_NE(before, _graph->getContentHash());
    CurveNetSampleSet tripled;
    ASSERT_TRUE(cookGraph({ input }, &tripled, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 3., 6., 12. }), tripled.curve(0).samples());
}

TEST_F(CurveKernelGraphTest, SaveLoadRoundTrip)
{
    ASSERT_TRUE(bool(buildMultiply(3.)));
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., -2., 0.5 }), makeCurve("b", { 7. }, 12., 2.) });
    CurveNetSampleSet saved;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &saved, &error)) << error;

    const std::string containerName = _container->getScriptName();
    const std::string graphName = _graph->getScriptName();
    const ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fileName = QString::fromUtf8("curvekernelgraph.ntpz");
    ASSERT_TRUE(saveProjectBundle(project, tmp, fileName, nullptr));
    _graph.reset();
    _container.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), fileName));

    _container = project->getNodeByName(containerName);
    ASSERT_TRUE(bool(_container));
    const NodeGroupPtr container = std::dynamic_pointer_cast<NodeGroup>(_container->getEffectInstance());
    ASSERT_TRUE(bool(container));
    _graph = container->getNodeByName(graphName);
    ASSERT_TRUE(graph() != nullptr);
    EXPECT_EQ(2, _graph->getNInputs());
    EXPECT_TRUE(bool(innerOf("kernel_Multiply")));

    CurveNetSampleSet loaded;
    ASSERT_TRUE(cookGraph({ input }, &loaded, &error)) << error;
    expectBitwiseEqual(saved, loaded);
}

TEST_F(CurveKernelGraphTest, OutputHasOnlyV)
{
    const NodePtr output = innerOf(curvePluginId(KernelContextPlugin::Output));
    ASSERT_TRUE(bool(output));
    const NetworkNode* const effect = networkOf(output);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(std::vector<std::string>({ "V" }), outputPortsOf(output));
    EXPECT_EQ("Output", output->getPluginLabel());
    const NetworkAttribute* const v = effect->findAttribute("V");
    ASSERT_TRUE(v != nullptr);
    EXPECT_EQ("V", v->label);
    EXPECT_EQ("float", v->port.type);
    EXPECT_TRUE(effect->getOutputPorts().empty());

    std::string reason;
    EXPECT_TRUE(graph()->refusesNewNode(curvePluginId(KernelContextPlugin::Output), &reason));
    EXPECT_FALSE(reason.empty());
    reason.clear();
    EXPECT_TRUE(graph()->refusesNewNode(PLUGINID_KERNEL_OUTPUT, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bool(createInner(PLUGINID_KERNEL_OUTPUT)));
}

TEST_F(CurveKernelGraphTest, GeometryKernelGraphOutputUnchanged)
{
    const NodePtr geometry = create(PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    ASSERT_TRUE(bool(geometry));
    const NodeGroupPtr inner = std::dynamic_pointer_cast<NodeGroup>(geometry->getEffectInstance());
    const NetworkBuilder* const builder = dynamic_cast<const NetworkBuilder*>(geometry->getEffectInstance().get());
    ASSERT_TRUE(inner && builder);
    NodePtr output;
    for (const NodePtr& node : inner->getNodes()) {
        EXPECT_NE(curvePluginId(KernelContextPlugin::Output), node->getPluginID());
        if (node->getPluginID() == PLUGINID_KERNEL_OUTPUT) {
            output = node;
        }
    }
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(output, builder->getResultNode());
    EXPECT_EQ(std::vector<std::string>({ "P", "N", "Cd", "v", "force", "id" }), outputPortsOf(output));

    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(curvePluginId(KernelContextPlugin::Output), &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bool(create(curvePluginId(KernelContextPlugin::Output), inner)));
}

TEST_F(CurveKernelGraphTest, OutputVDoublesEachSample)
{
    const std::vector<double> samples = { 0.15625, -3.75, 65536.5, -7., 0. };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", samples) });
    const NodePtr multiply = createInner("kernel_Multiply");
    const NodePtr output = innerOf(curvePluginId(KernelContextPlugin::Output));
    ASSERT_TRUE(bool(multiply) && bool(output));
    choose(multiply, kKernelNodeParamSignature, "float");
    ASSERT_TRUE(connect(multiply, "input1", graph()->getGroupInputNode(0), "V"));
    ASSERT_TRUE(connect(output, "V", multiply, "product"));
    const KnobDoublePtr knob = multiplierKnob(multiply);
    ASSERT_TRUE(bool(knob));
    knob->setValue(2.);

    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    const std::vector<double>& got = out.curve(0).samples();
    ASSERT_EQ(samples.size(), got.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(2. * samples[i], got[i]) << i;
    }
    EXPECT_FALSE(hasError(output));
}

TEST_F(CurveKernelGraphTest, UnconnectedOutputLeavesV)
{
    // Values a float cannot hold, so that a sample sent through the kernel would come back changed.
    const std::vector<double> samples = { 0.1, -3.3, 123.456, 2. / 3. };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", samples, 48., 3.), makeCurve("ty", { 7. }) });
    const NodePtr output = innerOf(curvePluginId(KernelContextPlugin::Output));
    ASSERT_TRUE(bool(output));
    ASSERT_EQ(std::vector<std::string>({ "V" }), outputPortsOf(output));
    ASSERT_FALSE(bool(networkInputOf(*output, 0)));

    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    expectBitwiseEqual(*input, out);
}

TEST_F(CurveKernelGraphTest, OutputWinsOverWriteAttributeV)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("tx", { 1., 2., 4., 8. }, 24., 3.) });
    const NodePtr multiply = createInner("kernel_Multiply");
    const NodePtr write = createAttributeNode(PLUGINID_KERNEL_WRITEATTRIBUTE, "V");
    const NodePtr contextNode = createInner(curvePluginId(KernelContextPlugin::Context));
    const NodePtr output = innerOf(curvePluginId(KernelContextPlugin::Output));
    ASSERT_TRUE(multiply && write && contextNode && output);
    choose(multiply, kKernelNodeParamSignature, "float");
    ASSERT_TRUE(connect(multiply, "input1", graph()->getGroupInputNode(0), "V"));
    ASSERT_TRUE(connect(write, kKernelWriteAttributeValuePort, multiply, "product"));
    const KnobDoublePtr knob = multiplierKnob(multiply);
    ASSERT_TRUE(bool(knob));
    knob->setValue(3.);
    ASSERT_TRUE(connect(output, "V", contextNode, "Frame"));

    CurveNetSampleSet out;
    std::string error;
    ASSERT_TRUE(cookGraph({ input }, &out, &error)) << error;
    ASSERT_EQ(1u, out.curveCount());
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    ASSERT_EQ(4u, curve.sampleCount());
    for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
        EXPECT_EQ((double)(float)curve.frameAtIndex((double)i), curve.samples()[i]) << i;
    }
    EXPECT_TRUE(hasMessage(output, eMessageTypeWarning));
    EXPECT_FALSE(hasError(write));

    // With the Output's V disconnected, the Write Attribute's value is the result again.
    NetworkNode* const outputEffect = networkOf(output);
    ASSERT_TRUE(outputEffect != nullptr);
    ASSERT_TRUE(outputEffect->connectPort(0, NodePtr(), std::string()));
    CurveNetSampleSet written;
    ASSERT_TRUE(cookGraph({ input }, &written, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 3., 6., 12., 24. }), written.curve(0).samples());
    EXPECT_FALSE(hasMessage(output, eMessageTypeWarning));
}

TEST_F(CurveKernelGraphTest, CurveViewerTakesAKernelGraph)
{
    CurveNetwork* const network = dynamic_cast<CurveNetwork*>(_container->getEffectInstance().get());
    ASSERT_TRUE(network != nullptr);
    const NodePtr viewer = network->getCurveViewerNode();
    ASSERT_TRUE(bool(viewer));
    viewer->disconnectInput(0);

    EXPECT_EQ(Node::eCanConnectInput_ok, viewer->canConnectInput(_graph, 0));
    ASSERT_TRUE(viewer->connectInput(_graph, 0));
    EXPECT_EQ(_graph, viewer->getInput(0));
}
