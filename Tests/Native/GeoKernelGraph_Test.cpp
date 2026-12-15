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
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/Kernel/KernelCodegen.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<float>
positions(const GeoDetail& detail)
{
    const GeoAttribute& p = detail.position();
    std::vector<float> out(p.size() * 3);
    p.copyDense<float>(0, p.size(), std::span<float>(out));

    return out;
}

// Every component of class's name attribute, empty when there is none.
std::vector<float>
attributeValues(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                const char* name)
{
    const GeoAttribute* a = detail.findAttribute(cls, name);
    if (!a) {
        return std::vector<float>();
    }
    const std::size_t count = a->size() * a->tupleSize();
    std::vector<float> out(count);
    switch (a->storage()) {
    case eGeoStorageInt32: {
        std::vector<std::int32_t> values(count);
        a->copyDense<std::int32_t>(0, a->size(), std::span<std::int32_t>(values));
        std::transform(values.begin(), values.end(), out.begin(), [](std::int32_t v) { return (float)v; });
        break;
    }
    case eGeoStorageInt64: {
        std::vector<std::int64_t> values(count);
        a->copyDense<std::int64_t>(0, a->size(), std::span<std::int64_t>(values));
        std::transform(values.begin(), values.end(), out.begin(), [](std::int64_t v) { return (float)v; });
        break;
    }
    case eGeoStorageFloat64: {
        std::vector<double> values(count);
        a->copyDense<double>(0, a->size(), std::span<double>(values));
        std::transform(values.begin(), values.end(), out.begin(), [](double v) { return (float)v; });
        break;
    }
    default:
        a->copyDense<float>(0, a->size(), std::span<float>(out));
        break;
    }

    return out;
}

KnobChoicePtr
choiceKnob(const NodePtr& node,
           const char* name)
{
    return std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
}

} // namespace

class GeoKernelGraphTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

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

    NodePtr createGraph()
    {
        return createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    }

    static NodeGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NodeGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    NodePtr cube()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        EXPECT_TRUE(node != NULL);
        if (node) {
            KnobChoicePtr type = choiceKnob(node, kGeoPrimitiveParamType);
            EXPECT_TRUE(type != NULL);
            if (type) {
                type->setValue((int)eGeoShapeCube);
            }
        }

        return node;
    }

    NodePtr wrangle(const NodePtr& input,
                    const std::string& snippet,
                    int runOver = 0,
                    const std::string& group = std::string())
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOWRANGLE));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoWrangleParamSnippet, snippet);
        setString(node, kGeoWrangleParamGroup, group);
        KnobChoicePtr runOverKnob = choiceKnob(node, kGeoWrangleParamRunOver);
        EXPECT_TRUE(runOverKnob != NULL);
        if (runOverKnob) {
            runOverKnob->setValue(runOver);
        }

        return node;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time, ViewIdx(0), true, false, abortInfo, node, 0,
                                                 getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), detail, error);
    }

    // A node of pluginId inside graph.
    NodePtr createInner(const NodePtr& graph,
                        const std::string& pluginId)
    {
        NodeGroup* group = groupOf(graph);
        if (!group) {
            return NodePtr();
        }

        return createShaderNode(getApp(), pluginId, std::dynamic_pointer_cast<NodeGroup>(graph->getEffectInstance()));
    }

    static NodePtr innerOf(const NodePtr& graph,
                           const std::string& pluginId)
    {
        NodeGroup* group = groupOf(graph);
        if (group) {
            for (const NodePtr& node : group->getNodes()) {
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

    // A Read Attribute, Write Attribute or Read From Input of name and type inside graph.
    NodePtr createAttributeNode(const NodePtr& graph,
                                const std::string& pluginId,
                                const std::string& name,
                                const std::string& type)
    {
        const NodePtr node = createInner(graph, pluginId);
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

    NodePtr createFloatParameter(const NodePtr& graph,
                                 const std::string& name)
    {
        const NodePtr node = createInner(graph, PLUGINID_KERNEL_PARAMETER);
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

    // The knob a Float Parameter reads: the graph's control when it has one.
    static KnobDoublePtr parameterValue(const NodePtr& parameter)
    {
        KernelParameterNode* effect = parameter ? dynamic_cast<KernelParameterNode*>(parameter->getEffectInstance().get()) : nullptr;
        if (!effect) {
            return KnobDoublePtr();
        }
        KnobIPtr knob = effect->getBuilderControl();
        if (!knob) {
            knob = effect->getValueKnob();
        }

        return std::dynamic_pointer_cast<KnobDouble>(knob);
    }

    /**
     * @brief Builds P + Noise(P) * amp inside graph, returning the Parameter node. Each node's
     * signature is the one the snippet's overloads resolve to, so both run the same arithmetic.
     **/
    NodePtr buildNoiseNetwork(const NodePtr& graph,
                              double amp)
    {
        const NodePtr read = createAttributeNode(graph, PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
        const NodePtr noise = createInner(graph, "kernel_Noise");
        const NodePtr multiply = createInner(graph, "kernel_Multiply");
        const NodePtr add = createInner(graph, "kernel_Add");
        const NodePtr amplitude = createFloatParameter(graph, "amp");
        const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
        EXPECT_TRUE(read && noise && multiply && add && amplitude && output);
        if (!read || !noise || !multiply || !add || !amplitude || !output) {
            return NodePtr();
        }
        choose(noise, kKernelNodeParamSignature, "vector_to_vector");
        choose(multiply, kKernelNodeParamSignature, "vector_float");
        choose(add, kKernelNodeParamSignature, "vector");
        EXPECT_TRUE(connect(noise, "position", read, kKernelValueOutput));
        EXPECT_TRUE(connect(multiply, "input1", noise, "value"));
        EXPECT_TRUE(networkOf(multiply)->showPort("input2"));
        EXPECT_TRUE(connect(multiply, "input2", amplitude, kKernelParameterValueOutput));
        EXPECT_TRUE(connect(add, "input1", read, kKernelValueOutput));
        EXPECT_TRUE(networkOf(add)->showPort("input2"));
        EXPECT_TRUE(connect(add, "input2", multiply, "product"));
        EXPECT_TRUE(connect(output, "P", add, "sum"));
        const KnobDoublePtr value = parameterValue(amplitude);
        EXPECT_TRUE(value != NULL);
        if (value) {
            value->setValue(amp);
        }

        return amplitude;
    }

    NodePtr wrangleWithAmp(const NodePtr& input,
                           int runOver,
                           const std::string& group,
                           double amp)
    {
        // The Noise node's code at its default controls, spelled as the snippet.
        NodePtr node = wrangle(input,
                               "@P += fullnoise(vector4(@P * {1, 1, 1} + {0, 0, 0}) + set(0, 0, 0, 0), "
                               "0, 0, 1, 4, 2, 0.5, 0, 0, 0, 1, 0.1, 0, 0.5, 1) * 1 * ch(\"amp\");",
                               runOver, group);
        GeoWrangle* effect = node ? dynamic_cast<GeoWrangle*>(node->getEffectInstance().get()) : nullptr;
        EXPECT_TRUE(effect != nullptr);
        if (!effect) {
            return node;
        }
        effect->createParameters();
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("amp"));
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(amp);
        }

        return node;
    }

    // Pulls both and expects every class's P to match bit for bit.
    void expectSameOutput(const NodePtr& graph,
                          const NodePtr& reference,
                          const std::string& what)
    {
        GeoDetailConstPtr actual;
        GeoDetailConstPtr expected;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << what << ": " << error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(reference, 1., &expected, &error)) << what << ": " << error;
        ASSERT_TRUE(actual != NULL);
        ASSERT_TRUE(expected != NULL);
        EXPECT_EQ(positions(*expected), positions(*actual)) << what;
        for (GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassVertex, eGeoAttribClassDetail }) {
            EXPECT_EQ(attributeValues(*expected, cls, "P"), attributeValues(*actual, cls, "P")) << what << ", class " << (int)cls;
        }
    }

    void expectSameRefusal(const NodePtr& graph,
                           const NodePtr& reference,
                           const std::string& reason,
                           const std::string& what)
    {
        GeoDetailConstPtr detail;
        std::string graphError;
        std::string referenceError;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &detail, &graphError)) << what;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(reference, 1., &detail, &referenceError)) << what;
        EXPECT_NE(std::string::npos, graphError.find(reason)) << what << ": " << graphError;
        EXPECT_NE(std::string::npos, referenceError.find(reason)) << what << ": " << referenceError;
    }

    static bool hasMessage(const NodePtr& node,
                           int type)
    {
        QString message;
        int actual = -1;
        node->getPersistentMessage(&message, &actual, false);

        return !message.isEmpty() && (actual == type);
    }

    static void expectShell(const NodePtr& graph)
    {
        NodeGroup* group = groupOf(graph);
        ASSERT_TRUE(group != nullptr);
        EXPECT_EQ(2, group->getNInputs());
        EXPECT_EQ("Input 0", group->getInputLabel(0));
        EXPECT_EQ("Input 1", group->getInputLabel(1));
        for (int i = 0; i < 2; ++i) {
            const NodePtr input = group->getGroupInputNode(i);
            ASSERT_TRUE(input != NULL) << i;
            EXPECT_EQ(PLUGINID_KERNEL_GRAPHINPUT, input->getPluginID());
        }
        EXPECT_EQ(eDataKindGeometry, group->getOutputDataKind());
        EXPECT_EQ(eDataKindGeometry, group->getInputDataKind(0));
        EXPECT_EQ(eDataKindGeometry, group->getInputDataKind(1));
    }
};

TEST_F(GeoKernelGraphTest, Shell)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    expectShell(graph);

    NodePtr wrangle = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOWRANGLE));
    ASSERT_TRUE(wrangle != NULL);
    KnobChoicePtr runOver = choiceKnob(graph, kGeoKernelGraphParamRunOver);
    KnobChoicePtr reference = choiceKnob(wrangle, kGeoWrangleParamRunOver);
    ASSERT_TRUE(runOver != NULL);
    ASSERT_TRUE(reference != NULL);
    EXPECT_EQ("Run Over", runOver->getLabel());
    const std::vector<ChoiceOption> entries = runOver->getEntries_mt_safe();
    const std::vector<ChoiceOption> wrangleEntries = reference->getEntries_mt_safe();
    ASSERT_EQ(wrangleEntries.size(), entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_EQ(wrangleEntries[i].id, entries[i].id);
        EXPECT_EQ(wrangleEntries[i].label, entries[i].label);
        EXPECT_EQ(wrangleEntries[i].tooltip, entries[i].tooltip);
    }
    EXPECT_EQ(reference->getValue(), runOver->getValue());

    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(graph->getKnobByName(kGeoKernelGraphParamGroup));
    ASSERT_TRUE(group != NULL);
    EXPECT_EQ("Group", group->getLabel());

    NodePtr cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    ASSERT_TRUE(cube != NULL);
    KnobChoicePtr type = choiceKnob(cube, kGeoPrimitiveParamType);
    ASSERT_TRUE(type != NULL);
    type->setValue((int)eGeoShapeCube);
    connectNodes(cube, graph, 0, true);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    GeoDetailConstPtr passed;
    GeoDetailConstPtr expected;
    std::string error;
    {
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, graph, 0,
                                                 getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  graph->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &passed, &error))
            << error;
    }
    {
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, cube, 0,
                                                 getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  cube->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &expected, &error))
            << error;
    }
    ASSERT_TRUE(passed != NULL);
    ASSERT_TRUE(expected != NULL);
    EXPECT_EQ(positions(*expected), positions(*passed));

    wrangle->destroyNode(false, false);
}

TEST_F(GeoKernelGraphTest, ShellSurvivesSaveLoad)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const std::string name = graph->getScriptName();
    NodeGroup* group = groupOf(graph);
    ASSERT_TRUE(group != nullptr);
    const std::size_t innerCount = group->getNodes().size();
    EXPECT_EQ(3u, innerCount);
    choiceKnob(graph, kGeoKernelGraphParamRunOver)->setValue(3);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("geokernelgraph.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    expectShell(loaded);
    EXPECT_EQ(innerCount, groupOf(loaded)->getNodes().size());
    for (int i = 0; i < 2; ++i) {
        const NodePtr input = groupOf(loaded)->getGroupInputNode(i);
        ASSERT_TRUE(input != NULL) << i;
        EXPECT_EQ("Input" + std::to_string(i), input->getScriptName());
    }
    EXPECT_EQ(3, choiceKnob(loaded, kGeoKernelGraphParamRunOver)->getValue());
}

TEST_F(GeoKernelGraphTest, ContextReachableFromInnerNodes)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    NodeGroup* group = groupOf(graph);
    ASSERT_TRUE(group != nullptr);
    const NodePtr inner = group->getGroupInputNode(0);
    ASSERT_TRUE(bool(inner));

    const KernelContext* context = findKernelContext(*inner);
    ASSERT_TRUE(context != nullptr);
    EXPECT_EQ(&GeoKernelContext::instance(), context);
    EXPECT_EQ(nullptr, findKernelContext(*graph));

    const std::unique_ptr<KernelBinding> binding = context->createBinding(eGeoAttribClassPoint);
    ASSERT_TRUE(binding != nullptr);
    for (const KernelContextBuiltin& builtin : context->getBuiltins()) {
        EXPECT_TRUE(binding->builtinVariable(builtin.name).has_value()) << builtin.name;
    }
    std::vector<std::string> attributes;
    for (const KernelContextAttribute& attribute : context->getStandardAttributes()) {
        attributes.push_back(attribute.name);
    }
    EXPECT_EQ((std::vector<std::string> { "P", "N", "Cd", "v", "force", "id" }), attributes);
    EXPECT_EQ(2, context->getInputCount());
}

TEST_F(GeoKernelGraphTest, MatchesTheWrangleSnippetOverEveryRunOver)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const char* names[] = { "points", "primitives", "vertices", "detail" };
    for (int runOver = 0; runOver < 4; ++runOver) {
        const NodePtr graph = createGraph();
        ASSERT_TRUE(graph != NULL);
        ASSERT_TRUE(buildNoiseNetwork(graph, 0.5) != NULL);
        choiceKnob(graph, kGeoKernelGraphParamRunOver)->setValue(runOver);
        connectNodes(source, graph, 0, true);
        const NodePtr reference = wrangleWithAmp(source, runOver, std::string(), 0.5);
        ASSERT_TRUE(reference != NULL);
        if (runOver == 2) {
            // The cube's P is a point attribute, which a vertex kernel may read but not write.
            expectSameRefusal(graph, reference, "a vertex kernel writes vertex attributes", names[runOver]);
        } else {
            expectSameOutput(graph, reference, names[runOver]);
        }
    }
}

TEST_F(GeoKernelGraphTest, MatchesTheWrangleSnippetWithAGroup)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr pointGroup = wrangle(source, "int r = setpointgroup(0, \"picked\", @ptnum, @ptnum % 2 == 0);", 0);
    // A primitive kernel's P starts at zero, where gradient noise is zero too, so the primitives get positions
    // off the noise lattice for the grouped and ungrouped outputs to differ.
    const NodePtr primitiveGroup = wrangle(source,
                                           "int r = setprimgroup(0, \"picked\", @primnum, @primnum == 1 || @primnum == 4); "
                                           "@P = set(@primnum * 0.37 + 0.11, @primnum * 0.23 + 0.29, 0.43);",
                                           1);
    ASSERT_TRUE(pointGroup != NULL);
    ASSERT_TRUE(primitiveGroup != NULL);
    const NodePtr grouped[] = { pointGroup, primitiveGroup };
    for (int runOver = 0; runOver < 2; ++runOver) {
        const NodePtr graph = createGraph();
        ASSERT_TRUE(graph != NULL);
        ASSERT_TRUE(buildNoiseNetwork(graph, 0.5) != NULL);
        choiceKnob(graph, kGeoKernelGraphParamRunOver)->setValue(runOver);
        setString(graph, kGeoKernelGraphParamGroup, "picked");
        connectNodes(grouped[runOver], graph, 0, true);
        const NodePtr reference = wrangleWithAmp(grouped[runOver], runOver, "picked", 0.5);
        ASSERT_TRUE(reference != NULL);
        expectSameOutput(graph, reference, runOver == 0 ? "point group" : "primitive group");

        GeoDetailConstPtr whole;
        GeoDetailConstPtr picked;
        std::string error;
        const NodePtr everything = wrangleWithAmp(grouped[runOver], runOver, std::string(), 0.5);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(everything, 1., &whole, &error)) << error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &picked, &error)) << error;
        // A primitive kernel writes a primitive P and leaves the point positions alone.
        const GeoAttribClassEnum written = runOver == 0 ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
        EXPECT_NE(attributeValues(*whole, written, "P"), attributeValues(*picked, written, "P"));
    }
}

TEST_F(GeoKernelGraphTest, ReadFromInputMatchesPointOfTheSecondInput)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr second = wrangle(source, "@P *= 2;");
    ASSERT_TRUE(second != NULL);

    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr read = createAttributeNode(graph, PLUGINID_KERNEL_READFROMINPUT, "P", "vector");
    const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(read != NULL);
    ASSERT_TRUE(output != NULL);
    choose(read, kKernelReadFromInputParamInput, "1");
    ASSERT_TRUE(connect(output, "P", read, kKernelValueOutput));
    connectNodes(source, graph, 0, true);
    connectNodes(second, graph, 1, true);

    const NodePtr reference = wrangle(source, "@P = point(1, \"P\", @ptnum);");
    ASSERT_TRUE(reference != NULL);
    connectNodes(second, reference, 1, true);
    expectSameOutput(graph, reference, "Read From Input");

    GeoDetailConstPtr doubled;
    GeoDetailConstPtr actual;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(second, 1., &doubled, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << error;
    EXPECT_EQ(positions(*doubled), positions(*actual));
}

TEST_F(GeoKernelGraphTest, InputOneMatchesPointOfTheSecondInput)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr second = wrangle(source, "@P *= 2;");
    ASSERT_TRUE(second != NULL);

    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr input = groupOf(graph)->getGroupInputNode(1);
    const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(connect(output, "P", input, "P"));
    // The inner nodes read kernel values from the Input node, which must not refuse the geometry feeding the graph.
    EXPECT_EQ(Node::eCanConnectInput_ok, graph->canConnectInput(source, 0));
    EXPECT_EQ(Node::eCanConnectInput_ok, graph->canConnectInput(second, 1));
    connectNodes(source, graph, 0, true);
    connectNodes(second, graph, 1, true);

    const NodePtr reference = wrangle(source, "@P = point(1, \"P\", @ptnum);");
    ASSERT_TRUE(reference != NULL);
    connectNodes(second, reference, 1, true);
    expectSameOutput(graph, reference, "Input 1");

    GeoDetailConstPtr doubled;
    GeoDetailConstPtr actual;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(second, 1., &doubled, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << error;
    EXPECT_EQ(positions(*doubled), positions(*actual));
}

TEST_F(GeoKernelGraphTest, InputOneCountsTheSecondInput)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    ASSERT_TRUE(second != NULL);
    choiceKnob(second, kGeoPrimitiveParamType)->setValue((int)eGeoShapeSphere);

    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr input = groupOf(graph)->getGroupInputNode(1);
    const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(connect(output, "id", input, "numelem"));
    connectNodes(source, graph, 0, true);
    connectNodes(second, graph, 1, true);

    GeoDetailConstPtr sphere;
    GeoDetailConstPtr actual;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(second, 1., &sphere, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << error;
    ASSERT_TRUE(sphere != NULL);
    ASSERT_TRUE(actual != NULL);
    const std::vector<float> ids = attributeValues(*actual, eGeoAttribClassPoint, "id");
    ASSERT_FALSE(ids.empty());
    for (const float id : ids) {
        EXPECT_EQ((float)sphere->pointCount(), id);
    }
}

TEST_F(GeoKernelGraphTest, InputZeroPassesTheSourceThrough)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr input = groupOf(graph)->getGroupInputNode(0);
    const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(connect(output, "P", input, "P"));
    ASSERT_TRUE(connect(output, "id", input, "ptnum"));
    EXPECT_EQ(Node::eCanConnectInput_ok, graph->canConnectInput(source, 0));
    connectNodes(source, graph, 0, true);

    GeoDetailConstPtr expected;
    GeoDetailConstPtr actual;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(source, 1., &expected, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << error;
    ASSERT_TRUE(expected != NULL);
    ASSERT_TRUE(actual != NULL);
    EXPECT_EQ(positions(*expected), positions(*actual));
    const std::vector<float> ids = attributeValues(*actual, eGeoAttribClassPoint, "id");
    ASSERT_EQ((std::size_t)expected->pointCount(), ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        EXPECT_EQ((float)i, ids[i]);
    }
}

TEST_F(GeoKernelGraphTest, ATypeErrorLandsOnTheOffendingNode)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr read = createAttributeNode(graph, PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
    const NodePtr add = createInner(graph, "kernel_Add");
    const NodePtr output = innerOf(graph, PLUGINID_KERNEL_OUTPUT);
    ASSERT_TRUE(read != NULL);
    ASSERT_TRUE(add != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(connect(add, "input1", read, kKernelValueOutput));
    ASSERT_TRUE(connect(output, "P", add, "sum"));
    // Connecting refuses a vector into an int port, so the mismatch comes from a later signature change.
    choose(add, kKernelNodeParamSignature, "int");
    connectNodes(source, graph, 0, true);

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &detail, &error));
    EXPECT_TRUE(hasMessage(add, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(read, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(output, (int)eMessageTypeError));
    EXPECT_TRUE(hasMessage(graph, (int)eMessageTypeError));

    choose(add, kKernelNodeParamSignature, "vector");
    detail.reset();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    EXPECT_FALSE(hasMessage(add, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(graph, (int)eMessageTypeError));
}

TEST_F(GeoKernelGraphTest, AnAnimatedParameterChangesTheOutputPerFrame)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr amplitude = buildNoiseNetwork(graph, 0.);
    ASSERT_TRUE(amplitude != NULL);
    connectNodes(source, graph, 0, true);
    const KnobDoublePtr amp = parameterValue(amplitude);
    ASSERT_TRUE(amp != NULL);
    amp->setValueAtTime(1, 0., ViewSpec::all(), 0);
    amp->setValueAtTime(5, 2., ViewSpec::all(), 0);

    GeoDetailConstPtr original;
    GeoDetailConstPtr first;
    GeoDetailConstPtr third;
    GeoDetailConstPtr fifth;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(source, 1., &original, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &first, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 3., &third, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 5., &fifth, &error)) << error;
    ASSERT_TRUE(original != NULL);
    ASSERT_TRUE(first != NULL);
    ASSERT_TRUE(third != NULL);
    ASSERT_TRUE(fifth != NULL);
    EXPECT_EQ(positions(*original), positions(*first));
    EXPECT_NE(positions(*first), positions(*third));
    EXPECT_NE(positions(*third), positions(*fifth));
}

class KernelCodegenGroupTest
    : public GeoKernelGraphTest {
protected:
    // The noise network of buildNoiseNetwork() inside a Group inside a Group, between Read P and the Output.
    struct Wrapped {
        NodePtr graph;
        NodePtr outer;
        NodePtr inner;
        NodePtr add;
        NodePtr multiply;
        NodePtr amplitude;
    };

    // Connects port of downstream to output of upstream, Groups included.
    static bool connectPorts(const NodePtr& downstream,
                             const std::string& port,
                             const NodePtr& upstream,
                             const std::string& output)
    {
        NetworkPorts* ports = networkPortsOf(downstream);
        if (!ports) {
            return false;
        }
        const std::vector<std::string> names = ports->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(names.begin(), names.end(), port);

        return (it != names.end()) && ports->connectPort((int)(it - names.begin()), upstream, output);
    }

    static void setConnectorType(const NodePtr& connector,
                                 const std::string& type)
    {
        ASSERT_TRUE(bool(connector));
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(connector->getKnobByName(kKernelGroupParamType));
        ASSERT_TRUE(bool(knob));
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&type](const ChoiceOption& entry) { return entry.id == type; });
        ASSERT_TRUE(it != entries.end()) << type;
        knob->setValue((int)(it - entries.begin()));
    }

    // A new Group in parent whose one input "in" and one output "out" are vectors.
    NodePtr createVectorGroup(const NodePtr& parent)
    {
        const NodePtr group = createInner(parent, PLUGINID_KERNEL_GROUP);
        if (!group) {
            return NodePtr();
        }
        setConnectorType(innerOf(group, PLUGINID_KERNEL_GROUPINPUT), "vector");
        setConnectorType(innerOf(group, PLUGINID_KERNEL_GROUPOUTPUT), "vector");

        return group;
    }

    Wrapped buildWrappedNoiseNetwork(double amp)
    {
        Wrapped w;
        w.graph = createGraph();
        const NodePtr read = createAttributeNode(w.graph, PLUGINID_KERNEL_READATTRIBUTE, "P", "vector");
        const NodePtr output = innerOf(w.graph, PLUGINID_KERNEL_OUTPUT);
        w.outer = createVectorGroup(w.graph);
        w.inner = createVectorGroup(w.outer);
        EXPECT_TRUE(read && output && w.outer && w.inner);
        if (!read || !output || !w.outer || !w.inner) {
            return Wrapped();
        }
        EXPECT_TRUE(connectPorts(w.outer, "in", read, kKernelValueOutput));
        EXPECT_TRUE(connectPorts(output, "P", w.outer, "out"));
        EXPECT_TRUE(connectPorts(w.inner, "in", innerOf(w.outer, PLUGINID_KERNEL_GROUPINPUT), kKernelValueOutput));
        EXPECT_TRUE(connectPorts(innerOf(w.outer, PLUGINID_KERNEL_GROUPOUTPUT), kKernelWriteAttributeValuePort, w.inner, "out"));

        const NodePtr position = innerOf(w.inner, PLUGINID_KERNEL_GROUPINPUT);
        const NodePtr result = innerOf(w.inner, PLUGINID_KERNEL_GROUPOUTPUT);
        const NodePtr noise = createInner(w.inner, "kernel_Noise");
        w.multiply = createInner(w.inner, "kernel_Multiply");
        w.add = createInner(w.inner, "kernel_Add");
        w.amplitude = createFloatParameter(w.inner, "amp");
        EXPECT_TRUE(position && result && noise && w.multiply && w.add && w.amplitude);
        if (!position || !result || !noise || !w.multiply || !w.add || !w.amplitude) {
            return Wrapped();
        }
        choose(noise, kKernelNodeParamSignature, "vector_to_vector");
        choose(w.multiply, kKernelNodeParamSignature, "vector_float");
        choose(w.add, kKernelNodeParamSignature, "vector");
        EXPECT_TRUE(connectPorts(noise, "position", position, kKernelValueOutput));
        EXPECT_TRUE(connectPorts(w.multiply, "input1", noise, "value"));
        EXPECT_TRUE(networkOf(w.multiply)->showPort("input2"));
        EXPECT_TRUE(connectPorts(w.multiply, "input2", w.amplitude, kKernelParameterValueOutput));
        EXPECT_TRUE(connectPorts(w.add, "input1", position, kKernelValueOutput));
        EXPECT_TRUE(networkOf(w.add)->showPort("input2"));
        EXPECT_TRUE(connectPorts(w.add, "input2", w.multiply, "product"));
        EXPECT_TRUE(connectPorts(result, kKernelWriteAttributeValuePort, w.add, "sum"));
        const KnobDoublePtr value = parameterValue(w.amplitude);
        EXPECT_TRUE(value != NULL);
        if (value) {
            value->setValue(amp);
        }

        return w;
    }

    static KernelGenResult generate(const NodePtr& graph)
    {
        const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(graph->getEffectInstance().get());
        EXPECT_TRUE(builder != nullptr);

        return builder ? generateKernelCode(*builder, GeoKernelContext::instance(), KernelGenOptions()) : KernelGenResult();
    }
};

TEST_F(KernelCodegenGroupTest, GroupInsideAGroupMatchesTheUnwrappedNetwork)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr reference = createGraph();
    ASSERT_TRUE(reference != NULL);
    ASSERT_TRUE(buildNoiseNetwork(reference, 0.5) != NULL);
    connectNodes(source, reference, 0, true);
    const Wrapped wrapped = buildWrappedNoiseNetwork(0.5);
    ASSERT_TRUE(wrapped.graph != NULL);
    connectNodes(source, wrapped.graph, 0, true);

    const KernelGenResult result = generate(wrapped.graph);
    EXPECT_TRUE(result.errors.empty()) << result.source;
    const std::size_t lines = (std::size_t)std::count(result.source.begin(), result.source.end(), '\n');
    ASSERT_EQ(lines, result.lineToNode.size()) << result.source;
    for (std::size_t i = 0; i < lines; ++i) {
        EXPECT_TRUE(bool(result.lineToNode[i])) << "line " << i + 1 << "\n"
                                                << result.source;
    }
    for (const NodePtr& node : { wrapped.add, wrapped.multiply, wrapped.amplitude }) {
        ASSERT_EQ(1u, result.nodeLines.count(node)) << node->getScriptName_mt_safe() << "\n"
                                                    << result.source;
        for (const int line : result.nodeLines.at(node)) {
            EXPECT_EQ(node, result.nodeAtLine(line));
        }
    }

    for (int runOver = 0; runOver < 2; ++runOver) {
        choiceKnob(reference, kGeoKernelGraphParamRunOver)->setValue(runOver);
        choiceKnob(wrapped.graph, kGeoKernelGraphParamRunOver)->setValue(runOver);
        expectSameOutput(wrapped.graph, reference, runOver == 0 ? "points" : "primitives");
    }
}

TEST_F(KernelCodegenGroupTest, GroupWritesInsideAGroupAreEmitted)
{
    const Wrapped wrapped = buildWrappedNoiseNetwork(0.5);
    ASSERT_TRUE(wrapped.graph != NULL);
    const NodePtr write = createAttributeNode(wrapped.inner, PLUGINID_KERNEL_WRITEATTRIBUTE, "mass", "float");
    ASSERT_TRUE(write != NULL);
    ASSERT_TRUE(connectPorts(write, kKernelWriteAttributeValuePort, wrapped.amplitude, kKernelParameterValueOutput));

    const KernelGenResult result = generate(wrapped.graph);
    EXPECT_TRUE(result.errors.empty()) << result.source;
    EXPECT_EQ(1u, result.nodeLines.count(write)) << result.source;
    EXPECT_NE(std::string::npos, result.source.find("f@mass = ")) << result.source;
}

TEST_F(KernelCodegenGroupTest, GroupInnerTypeErrorLandsOnTheInnerNode)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const Wrapped wrapped = buildWrappedNoiseNetwork(0.5);
    ASSERT_TRUE(wrapped.graph != NULL);
    connectNodes(source, wrapped.graph, 0, true);
    // Connecting refuses a vector into an int port, so the mismatch comes from a later signature change.
    choose(wrapped.add, kKernelNodeParamSignature, "int");

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(wrapped.graph, 1., &detail, &error));
    EXPECT_TRUE(hasMessage(wrapped.add, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(wrapped.multiply, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(wrapped.inner, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(wrapped.outer, (int)eMessageTypeError));
    EXPECT_TRUE(hasMessage(wrapped.graph, (int)eMessageTypeError));
    const std::string path = wrapped.outer->getLabel() + " / " + wrapped.inner->getLabel() + " / " + wrapped.add->getLabel() + ": ";
    EXPECT_NE(std::string::npos, error.find(path)) << error;

    choose(wrapped.add, kKernelNodeParamSignature, "vector");
    detail.reset();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(wrapped.graph, 1., &detail, &error)) << error;
    EXPECT_FALSE(hasMessage(wrapped.add, (int)eMessageTypeError));
    EXPECT_FALSE(hasMessage(wrapped.graph, (int)eMessageTypeError));
}

TEST_F(KernelCodegenGroupTest, GroupInnerEditChangesTheGraphHash)
{
    const Wrapped wrapped = buildWrappedNoiseNetwork(0.5);
    ASSERT_TRUE(wrapped.graph != NULL);
    const U64 before = wrapped.graph->getHashValue();

    NetworkNode* multiply = networkOf(wrapped.multiply);
    ASSERT_TRUE(multiply != nullptr);
    const KnobDoublePtr input2 = std::dynamic_pointer_cast<KnobDouble>(multiply->getAttributeKnob("input2"));
    ASSERT_TRUE(bool(input2));
    input2->setValue(3.);
    const U64 afterValue = wrapped.graph->getHashValue();
    EXPECT_NE(before, afterValue);

    const NodePtr inputConnector = innerOf(wrapped.inner, PLUGINID_KERNEL_GROUPINPUT);
    ASSERT_TRUE(inputConnector != NULL);
    const KnobStringPtr portName = std::dynamic_pointer_cast<KnobString>(inputConnector->getKnobByName(kKernelGroupParamPortName));
    ASSERT_TRUE(bool(portName));
    portName->setValue("position");
    EXPECT_NE(afterValue, wrapped.graph->getHashValue());
}

TEST_F(KernelCodegenGroupTest, GroupParameterPromotesToTheTopGraph)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const Wrapped wrapped = buildWrappedNoiseNetwork(0.);
    ASSERT_TRUE(wrapped.graph != NULL);
    connectNodes(source, wrapped.graph, 0, true);
    const KnobDoublePtr amp = parameterValue(wrapped.amplitude);
    ASSERT_TRUE(amp != NULL);
    EXPECT_EQ(amp, std::dynamic_pointer_cast<KnobDouble>(wrapped.graph->getKnobByName("amp")));
    EXPECT_FALSE(bool(wrapped.inner->getKnobByName("amp")));
    EXPECT_FALSE(bool(wrapped.outer->getKnobByName("amp")));
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(wrapped.graph->getEffectInstance().get());
    ASSERT_TRUE(builder != nullptr);
    EXPECT_EQ(1u, KernelParameterNode::readParameters(*builder, 1., ViewIdx(0)).count("amp"));

    amp->setValueAtTime(1, 0., ViewSpec::all(), 0);
    amp->setValueAtTime(5, 2., ViewSpec::all(), 0);
    GeoDetailConstPtr original;
    GeoDetailConstPtr first;
    GeoDetailConstPtr third;
    GeoDetailConstPtr fifth;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(source, 1., &original, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(wrapped.graph, 1., &first, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(wrapped.graph, 3., &third, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(wrapped.graph, 5., &fifth, &error)) << error;
    ASSERT_TRUE(original != NULL);
    ASSERT_TRUE(first != NULL);
    ASSERT_TRUE(third != NULL);
    ASSERT_TRUE(fifth != NULL);
    EXPECT_EQ(positions(*original), positions(*first));
    EXPECT_NE(positions(*first), positions(*third));
    EXPECT_NE(positions(*third), positions(*fifth));
}
