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
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleForce.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<float, 3> Vec3;

// The named float point attribute's first component of every live point, in point order.
std::vector<float>
scalars(const GeoDetail& detail,
        const char* name)
{
    std::vector<float> out;
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        out.push_back(a ? a->get<float>(std::size_t(offset)) : 0.f);
    });

    return out;
}

// The named float vector of every live point, in point order; P is the position.
std::vector<Vec3>
vectors(const GeoDetail& detail,
        const char* name)
{
    std::vector<Vec3> out;
    const GeoAttribute* a = (std::string(name) == "P") ? &detail.position() : detail.findAttribute(eGeoAttribClassPoint, name);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        Vec3 value = { 0.f, 0.f, 0.f };
        for (int c = 0; a && c < 3; ++c) {
            value[(std::size_t)c] = a->get<float>(std::size_t(offset), c);
        }
        out.push_back(value);
    });

    return out;
}

std::vector<std::string>
outputNames(const NetworkNode& node)
{
    std::vector<std::string> names;
    for (const OutputPortDescriptor& port : node.getOutputPorts()) {
        names.push_back(port.name);
    }

    return names;
}

bool
contains(const std::vector<std::string>& names,
         const std::string& name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

const KernelContextPlugin kContextPlugins[] = {
    KernelContextPlugin::Context,
    KernelContextPlugin::GraphInput,
    KernelContextPlugin::Output,
    KernelContextPlugin::ReadFromInput,
};
} // namespace

class ParticleKernelGraphTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr createGraph()
    {
        NodePtr node = createShaderNode(getApp(), PLUGINID_NATRON_PARTICLEKERNELGRAPH, getApp()->getProject());

        EXPECT_TRUE(node != NULL);
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    static NodeGroupPtr groupOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance()) : NodeGroupPtr();
    }

    static NetworkNode* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    }

    // A node of pluginId inside graph, null when graph refuses it.
    NodePtr createInner(const NodePtr& graph,
                        const std::string& pluginId)
    {
        const NodeGroupPtr group = groupOf(graph);

        return group ? createShaderNode(getApp(), pluginId, group) : NodePtr();
    }

    static NodePtr innerOf(const NodePtr& graph,
                           const std::string& pluginId)
    {
        const NodeGroupPtr group = groupOf(graph);
        if (group) {
            for (const NodePtr& node : group->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    return node;
                }
            }
        }

        return NodePtr();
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
        ASSERT_TRUE(knob != NULL) << attribute;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& entry) { return entry.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        knob->setValue((int)(it - entries.begin()));
    }

    // A Write Attribute of name and type inside graph.
    NodePtr createWriteAttribute(const NodePtr& graph,
                                 const std::string& name,
                                 const std::string& type)
    {
        const NodePtr node = createInner(graph, PLUGINID_KERNEL_WRITEATTRIBUTE);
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

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    NodePtr cube()
    {
        NodePtr node = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (node) {
            setChoice(node, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        }

        return node;
    }

    /**
     * @brief No particles -> ParticleSolverBegin -> ParticleEmit on a grid -> body ->
     * ParticleForce with its default gravity -> ParticleSolverEnd, solving two substeps a frame.
     * gravityOut, when given, receives the ParticleForce.
     **/
    NodePtr solverAround(const NodePtr& body,
                         NodePtr* gravityOut = nullptr)
    {
        NodePtr empty = add(PLUGINID_NATRON_GEOWRANGLE);
        NodePtr source = cube();
        NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
        NodePtr gravity = add(PLUGINID_NATRON_PARTICLEFORCE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);

        if (!empty || !source || !grid || !begin || !emitter || !gravity || !end) {
            return NodePtr();
        }
        connectNodes(source, empty, 0, true);
        setString(empty, kGeoWrangleParamSnippet, "int r = removepoint(0, @ptnum);");
        setChoice(empty, kGeoWrangleParamRunOver, 0);
        setChoice(grid, kGeoPrimitiveParamType, (int)eGeoShapeGrid);
        connectNodes(empty, begin, 0, true);
        connectNodes(begin, emitter, 0, true);
        connectNodes(grid, emitter, 1, true);
        setDouble(emitter, kParticleEmitParamBirthRate, 2000.);
        setDouble(emitter, kParticleEmitParamLife, 0.5);
        setDouble(emitter, kParticleEmitParamLifeVariance, 0.2);
        connectNodes(emitter, body, 0, true);
        connectNodes(body, gravity, 0, true);
        connectNodes(gravity, end, 0, true);
        setInt(end, kGeoSolverEndParamSubsteps, 2);
        if (gravityOut) {
            *gravityOut = gravity;
        }

        return end;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleKernelGraphTest, IsAParticleKernelGraphWithTwoInputs)
{
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    EXPECT_EQ("Particle Kernel Graph", graph->getEffectInstance()->getPluginLabel());
    std::list<std::string> grouping;
    graph->getEffectInstance()->getPluginGrouping(&grouping);
    EXPECT_EQ(std::list<std::string>({ PLUGIN_GROUP_PARTICLES }), grouping);
    EXPECT_TRUE(dynamic_cast<ParticleGpuForm*>(graph->getEffectInstance().get()) != nullptr);
    EXPECT_EQ(2, graph->getNInputs());

    const NodeGroupPtr group = groupOf(graph);
    ASSERT_TRUE(group != NULL);
    for (int i = 0; i < 2; ++i) {
        const NodePtr input = group->getGroupInputNode(i);
        ASSERT_TRUE(input != NULL) << i;
        EXPECT_EQ(kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::GraphInput), input->getPluginID());
    }
    const NodePtr output = innerOf(graph, kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Output));
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(findKernelContext(*output) == &ParticleKernelContext::instance());
}

TEST_F(ParticleKernelGraphTest, RunOverIsHiddenAndTheGraphRunsOverPoints)
{
    const NodePtr source = cube();
    ASSERT_TRUE(source != NULL);
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const KnobChoicePtr runOver = std::dynamic_pointer_cast<KnobChoice>(graph->getKnobByName(kGeoKernelGraphParamRunOver));
    ASSERT_TRUE(runOver != NULL);
    EXPECT_TRUE(runOver->getIsSecret());

    const NodePtr input = groupOf(graph)->getGroupInputNode(0);
    const NodePtr output = innerOf(graph, kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Output));
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(connect(output, kGeoParticleAttrForce, input, "P"));
    connectNodes(source, graph, 0, true);

    GeoDetailConstPtr expected;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(source, 1., &expected, &error)) << error;
    ASSERT_TRUE(expected != NULL);
    const std::vector<Vec3> positions = vectors(*expected, "P");
    ASSERT_FALSE(positions.empty());

    const int count = (int)runOver->getEntries_mt_safe().size();
    ASSERT_GT(count, 1);
    for (int value = 0; value < count; ++value) {
        runOver->setValue(value);
        GeoDetailConstPtr actual;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(graph, 1., &actual, &error)) << value << ": " << error;
        ASSERT_TRUE(actual != NULL);
        ASSERT_TRUE(actual->findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce) != nullptr) << value;
        EXPECT_EQ(positions, vectors(*actual, kGeoParticleAttrForce)) << value;
    }
}

TEST_F(ParticleKernelGraphTest, ContextAndInputsListTheParticleAttributes)
{
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const std::string contextId = kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Context);
    EXPECT_EQ("kernel_particle_Context", contextId);
    const NodePtr context = createInner(graph, contextId);
    ASSERT_TRUE(context != NULL);
    const NetworkNode* contextEffect = networkOf(context);
    ASSERT_TRUE(contextEffect != nullptr);
    const std::vector<std::string> names = outputNames(*contextEffect);

    const NodePtr input = groupOf(graph)->getGroupInputNode(0);
    const NetworkNode* inputEffect = networkOf(input);
    ASSERT_TRUE(inputEffect != nullptr);
    const std::vector<std::string> inputNames = outputNames(*inputEffect);
    for (const char* name : { "P", "v", "force", "id", "age", "life", "mass", "pscale", "dead", "Cd", "Alpha", "ptnum", "numpt", "Frame", "Time", "TimeInc" }) {
        EXPECT_TRUE(contains(names, name)) << name;
        EXPECT_TRUE(contains(inputNames, name)) << name;
    }
    for (const char* name : { "N", "primnum", "vtxnum", "numprim" }) {
        EXPECT_FALSE(contains(names, name)) << name;
    }

    const NetworkNodeLayout* output = NetworkNode::findLayout(kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Output));
    ASSERT_TRUE(output != nullptr);
    EXPECT_EQ(ParticleKernelContext::instance().getStandardAttributes().size(), output->attributes.size());
}

TEST_F(ParticleKernelGraphTest, TheGraphAndItsGroupsHostOnlyParticleContextNodes)
{
    const ParticleKernelContext& particle = ParticleKernelContext::instance();
    const GeoKernelContext& geo = GeoKernelContext::instance();
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(graph->getEffectInstance().get());
    ASSERT_TRUE(builder != nullptr);
    const NodePtr groupNode = createInner(graph, PLUGINID_KERNEL_GROUP);
    ASSERT_TRUE(groupNode != NULL);
    const NetworkBuilder* nested = dynamic_cast<NetworkBuilder*>(groupNode->getEffectInstance().get());
    ASSERT_TRUE(nested != nullptr);
    EXPECT_TRUE(findKernelContext(groupNode->getGroup()) == &particle);

    for (const KernelContextPlugin kind : kContextPlugins) {
        const std::string own = kernelContextPluginId(particle, kind);
        const std::string other = kernelContextPluginId(geo, kind);
        EXPECT_TRUE(builder->hostsPlugin(own)) << own;
        EXPECT_FALSE(builder->hostsPlugin(other)) << other;
        EXPECT_TRUE(nested->hostsPlugin(own)) << own;
        EXPECT_FALSE(nested->hostsPlugin(other)) << other;
        std::string reason;
        EXPECT_TRUE(builder->refusesNewNode(other, &reason)) << other;
        EXPECT_FALSE(reason.empty()) << other;
    }
    for (const KernelContextPlugin kind : { KernelContextPlugin::Context, KernelContextPlugin::ReadFromInput }) {
        const std::string own = kernelContextPluginId(particle, kind);
        EXPECT_FALSE(builder->refusesNewNode(own, nullptr)) << own;
        EXPECT_FALSE(nested->refusesNewNode(own, nullptr)) << own;
    }
    for (const char* shared : { PLUGINID_KERNEL_READATTRIBUTE, PLUGINID_KERNEL_WRITEATTRIBUTE }) {
        EXPECT_TRUE(builder->hostsPlugin(shared)) << shared;
        EXPECT_TRUE(nested->hostsPlugin(shared)) << shared;
    }

    EXPECT_TRUE(createInner(graph, PLUGINID_KERNEL_CONTEXT) == nullptr);
    EXPECT_TRUE(createShaderNode(getApp(), PLUGINID_KERNEL_READFROMINPUT, groupOf(groupNode)) == nullptr);
    EXPECT_TRUE(createInner(graph, kernelContextPluginId(particle, KernelContextPlugin::ReadFromInput)) != nullptr);

    const NodePtr geoGraph = createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    ASSERT_TRUE(geoGraph != NULL);
    _nodes.push_back(geoGraph);
    EXPECT_TRUE(createInner(geoGraph, kernelContextPluginId(particle, KernelContextPlugin::Context)) == nullptr);
    EXPECT_TRUE(createInner(geoGraph, PLUGINID_KERNEL_CONTEXT) != nullptr);
}

/*
 * Input 0 P -> Curl Noise -> Add with Input 0 force -> Output force, and Input 0 TimeInc -> a Write
 * Attribute dt, against a Particle Wrangle running the Curl Noise node's code at its default controls:
 * the same solver with either body must give the same particles, bit for bit, on every frame.
 */
TEST_F(ParticleKernelGraphTest, InASolverMatchesTheWrangleSnippet)
{
    const NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr input = groupOf(graph)->getGroupInputNode(0);
    const NodePtr output = innerOf(graph, kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Output));
    const NodePtr curl = createInner(graph, "kernel_CurlNoise");
    const NodePtr sum = createInner(graph, "kernel_Add");
    const NodePtr dt = createWriteAttribute(graph, "dt", "float");
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(curl != NULL);
    ASSERT_TRUE(sum != NULL);
    ASSERT_TRUE(dt != NULL);
    choose(sum, kKernelNodeParamSignature, "vector");
    ASSERT_TRUE(connect(curl, "position", input, "P"));
    ASSERT_TRUE(connect(sum, "input1", input, kGeoParticleAttrForce));
    ASSERT_TRUE(networkOf(sum)->showPort("input2"));
    ASSERT_TRUE(connect(sum, "input2", curl, "value"));
    ASSERT_TRUE(connect(output, kGeoParticleAttrForce, sum, "sum"));
    ASSERT_TRUE(connect(dt, kKernelWriteAttributeValuePort, input, "TimeInc"));

    const NodePtr wrangle = add(PLUGINID_NATRON_PARTICLEWRANGLE);
    ASSERT_TRUE(wrangle != NULL);
    setString(wrangle, kGeoWrangleParamSnippet,
              "v@force += curlnoise(vector4(@P * {1, 1, 1} + {0, 0, 0}) + set(0, 0, 0, 0), 4, 2, 0.5) * 1;\n"
              "f@dt = @TimeInc;");

    // Births are seeded by the emitter's node name, so a second solver would emit other particles:
    // both bodies run in the one solver, the wrangle replacing the graph once its frames are kept.
    NodePtr gravity;
    const NodePtr sim = solverAround(graph, &gravity);
    ASSERT_TRUE(sim != NULL);
    ASSERT_TRUE(gravity != NULL);
    const NodePtr emitter = graph->getInput(0);
    ASSERT_TRUE(emitter != NULL);

    const int firstFrame = 2;
    const int lastFrame = 25;
    std::vector<GeoDetailConstPtr> solved;
    for (int frame = firstFrame; frame <= lastFrame; ++frame) {
        GeoDetailConstPtr actual;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &actual, &error)) << "frame " << frame << ": " << error;
        ASSERT_TRUE(actual != NULL);
        solved.push_back(actual);
    }

    disconnectNodes(graph, gravity, true);
    disconnectNodes(emitter, graph, true);
    connectNodes(emitter, wrangle, 0, true);
    connectNodes(wrangle, gravity, 0, true);

    const float substep = (float)(1. / (getApp()->getProjectFrameRate() * 2.));
    for (int frame = firstFrame; frame <= lastFrame; ++frame) {
        const std::string what = "frame " + std::to_string(frame);
        const GeoDetailConstPtr actual = solved[(std::size_t)(frame - firstFrame)];
        GeoDetailConstPtr expected;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &expected, &error)) << what << ": " << error;
        ASSERT_TRUE(expected != NULL);
        ASSERT_TRUE(expected != actual) << what;
        ASSERT_EQ(expected->pointCount(), actual->pointCount()) << what;
        for (const char* name : { "P", kGeoParticleAttrVelocity, kGeoParticleAttrForce }) {
            EXPECT_EQ(vectors(*expected, name), vectors(*actual, name)) << what << ", " << name;
        }
        const std::vector<float> steps = scalars(*actual, "dt");
        EXPECT_EQ(scalars(*expected, "dt"), steps) << what;
        EXPECT_EQ(scalars(*expected, kGeoParticleAttrAge), scalars(*actual, kGeoParticleAttrAge)) << what;
        if (frame == lastFrame) {
            ASSERT_FALSE(steps.empty());
            EXPECT_TRUE(actual->findAttribute(eGeoAttribClassPoint, "dt") != nullptr);
            for (const float step : steps) {
                EXPECT_NEAR(substep, step, 1e-8);
            }
        }
    }
}
