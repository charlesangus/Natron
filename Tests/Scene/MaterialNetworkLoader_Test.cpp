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

#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kBlenderScene = NATRON_TESTS_FIXTURES_DIR "/material-edit/blender-shape.usda";
const char* const kEdgeScene = NATRON_TESTS_FIXTURES_DIR "/material-edit/edge-cases.usda";
const char* const kGraph = "/Looks/Body/NodeGraphs";

template <typename T>
T*
effectOf(const NodePtr& node)
{
    return node ? dynamic_cast<T*>(node->getEffectInstance().get()) : nullptr;
}

std::string
warningsText(const MaterialNetworkLoader::LoadResult& result)
{
    std::string text;
    for (const std::string& warning : result.warnings) {
        text += warning + "\n";
    }

    return text;
}

// The node connected to port of node; null when the port is missing or free.
NodePtr
inputAt(const NodePtr& node,
        const std::string& port)
{
    const NetworkPorts* ports = networkPortsOf(node);
    if (!ports) {
        return NodePtr();
    }
    const std::vector<std::string> labels = ports->getPorts();
    const std::vector<std::string>::const_iterator found = std::find(labels.begin(), labels.end(), port);

    return (found == labels.end()) ? NodePtr() : node->getInput((int)(found - labels.begin()));
}

double
doubleKnob(const NodePtr& node,
           const char* name,
           int dimension = 0)
{
    const NetworkNode* network = effectOf<NetworkNode>(node);
    const KnobDoubleBasePtr knob = network ? std::dynamic_pointer_cast<KnobDoubleBase>(network->getAttributeKnob(name)) : KnobDoubleBasePtr();

    return knob ? knob->getValue(dimension) : -1.;
}

// A material whose surface reads the end of a chain of count float additions.
UsdStageRefPtr
chainStage(int count)
{
    std::ostringstream text;
    text << "#usda 1.0\n"
         << "def Material \"Chain\"\n{\n"
         << "    token outputs:mtlx:surface.connect = </Chain/Surface.outputs:out>\n"
         << "    def Shader \"Surface\"\n    {\n"
         << "        uniform token info:id = \"ND_surface\"\n"
         << "        float inputs:opacity.connect = </Chain/Add" << (count - 1) << ".outputs:out>\n"
         << "        token outputs:out\n    }\n";
    for (int i = 0; i < count; ++i) {
        text << "    def Shader \"Add" << i << "\"\n    {\n"
             << "        uniform token info:id = \"ND_add_float\"\n";
        if (i > 0) {
            text << "        float inputs:in1.connect = </Chain/Add" << (i - 1) << ".outputs:out>\n";
        }
        text << "        float inputs:in2 = 1\n"
             << "        float outputs:out\n    }\n";
    }
    text << "}\n";
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    if (!stage->GetRootLayer()->ImportFromString(text.str())) {
        return UsdStageRefPtr();
    }

    return stage;
}

// A material whose surface reads the end of a chain of count float additions inside one nodegraph.
UsdStageRefPtr
groupStage(int count)
{
    std::ostringstream text;
    text << "#usda 1.0\n"
         << "def Material \"Chain\"\n{\n"
         << "    token outputs:mtlx:surface.connect = </Chain/Surface.outputs:out>\n"
         << "    def Shader \"Surface\"\n    {\n"
         << "        uniform token info:id = \"ND_surface\"\n"
         << "        float inputs:opacity.connect = </Chain/Graph.outputs:result>\n"
         << "        token outputs:out\n    }\n"
         << "    def NodeGraph \"Graph\"\n    {\n"
         << "        float outputs:result.connect = </Chain/Graph/Add" << (count - 1) << ".outputs:out>\n";
    for (int i = 0; i < count; ++i) {
        text << "        def Shader \"Add" << i << "\"\n        {\n"
             << "            uniform token info:id = \"ND_add_float\"\n";
        if (i > 0) {
            text << "            float inputs:in1.connect = </Chain/Graph/Add" << (i - 1) << ".outputs:out>\n";
        }
        text << "            float inputs:in2 = 1\n"
             << "            float outputs:out\n        }\n";
    }
    text << "    }\n}\n";
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    if (!stage->GetRootLayer()->ImportFromString(text.str())) {
        return UsdStageRefPtr();
    }

    return stage;
}

UsdStageRefPtr
inlineStage(const std::string& text)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    if (!stage->GetRootLayer()->ImportFromString(text)) {
        return UsdStageRefPtr();
    }

    return stage;
}

// Two layers with generic prim names, a Mix, a named dielectric and a shader no nodedef makes.
const char* const kNamesStage = "#usda 1.0\n"
                                "def Material \"Names\"\n{\n"
                                "    token outputs:mtlx:surface.connect = </Names/Surface.outputs:out>\n"
                                "    def Shader \"Surface\"\n    {\n"
                                "        uniform token info:id = \"ND_surface\"\n"
                                "        token inputs:bsdf.connect = </Names/Mix.outputs:out>\n"
                                "        float inputs:opacity.connect = </Names/node_031.outputs:out>\n"
                                "        token outputs:out\n    }\n"
                                "    def Shader \"Mix\"\n    {\n"
                                "        uniform token info:id = \"ND_mix_bsdf\"\n"
                                "        token inputs:fg.connect = </Names/node_029.outputs:out>\n"
                                "        token inputs:bg.connect = </Names/node_030.outputs:out>\n"
                                "        token outputs:out\n    }\n"
                                "    def Shader \"node_029\"\n    {\n"
                                "        uniform token info:id = \"ND_layer_vdf\"\n"
                                "        token inputs:top.connect = </Names/Glossy.outputs:out>\n"
                                "        token outputs:out\n    }\n"
                                "    def Shader \"node_030\"\n    {\n"
                                "        uniform token info:id = \"ND_layer_vdf\"\n"
                                "        token inputs:top.connect = </Names/Glossy.outputs:out>\n"
                                "        token outputs:out\n    }\n"
                                "    def Shader \"Glossy\"\n    {\n"
                                "        uniform token info:id = \"ND_dielectric_bsdf\"\n"
                                "        token outputs:out\n    }\n"
                                "    def Shader \"node_031\"\n    {\n"
                                "        uniform token info:id = \"ND_studio_custom_float\"\n"
                                "        float outputs:out\n    }\n"
                                "}\n";

// Shared is read by the Mix and the Graph Group, one step from the Surface, and by the Chain,
// three steps from it: a layout by shortest path puts it right of the Chain. The Diffuse reads
// one Parameter directly and the other through the Chain, and the Graph Group nests the Inner one.
const char* const kFlowStage = "#usda 1.0\n"
                               "def Material \"Flow\"\n{\n"
                               "    float inputs:gain = 0.5\n"
                               "    float inputs:bias = 0.2\n"
                               "    token outputs:mtlx:surface.connect = </Flow/Surface.outputs:out>\n"
                               "    def Shader \"Surface\"\n    {\n"
                               "        uniform token info:id = \"ND_surface\"\n"
                               "        token inputs:bsdf.connect = </Flow/Mix.outputs:out>\n"
                               "        float inputs:opacity.connect = </Flow/Graph.outputs:result>\n"
                               "        token outputs:out\n    }\n"
                               "    def Shader \"Mix\"\n    {\n"
                               "        uniform token info:id = \"ND_mix_bsdf\"\n"
                               "        token inputs:fg.connect = </Flow/Diffuse.outputs:out>\n"
                               "        token inputs:bg.connect = </Flow/Glossy.outputs:out>\n"
                               "        float inputs:mix.connect = </Flow/Shared.outputs:out>\n"
                               "        token outputs:out\n    }\n"
                               "    def Shader \"Diffuse\"\n    {\n"
                               "        uniform token info:id = \"ND_oren_nayar_diffuse_bsdf\"\n"
                               "        float inputs:weight.connect = </Flow/Chain.outputs:out>\n"
                               "        float inputs:roughness.connect = </Flow.inputs:gain>\n"
                               "        token outputs:out\n    }\n"
                               "    def Shader \"Glossy\"\n    {\n"
                               "        uniform token info:id = \"ND_dielectric_bsdf\"\n"
                               "        token outputs:out\n    }\n"
                               "    def Shader \"Chain\"\n    {\n"
                               "        uniform token info:id = \"ND_multiply_float\"\n"
                               "        float inputs:in1.connect = </Flow/Shared.outputs:out>\n"
                               "        float inputs:in2.connect = </Flow.inputs:bias>\n"
                               "        float outputs:out\n    }\n"
                               "    def Shader \"Shared\"\n    {\n"
                               "        uniform token info:id = \"ND_constant_float\"\n"
                               "        float inputs:value = 0.5\n"
                               "        float outputs:out\n    }\n"
                               "    def NodeGraph \"Graph\"\n    {\n"
                               "        float inputs:in.connect = </Flow/Shared.outputs:out>\n"
                               "        float outputs:result.connect = </Flow/Graph/Add.outputs:out>\n"
                               "        def Shader \"Scale\"\n        {\n"
                               "            uniform token info:id = \"ND_multiply_float\"\n"
                               "            float inputs:in1.connect = </Flow/Graph.inputs:in>\n"
                               "            float inputs:in2 = 2\n"
                               "            float outputs:out\n        }\n"
                               "        def Shader \"Add\"\n        {\n"
                               "            uniform token info:id = \"ND_add_float\"\n"
                               "            float inputs:in1.connect = </Flow/Graph/Scale.outputs:out>\n"
                               "            float inputs:in2.connect = </Flow/Graph/Inner.outputs:result>\n"
                               "            float outputs:out\n        }\n"
                               "        def NodeGraph \"Inner\"\n        {\n"
                               "            float inputs:in.connect = </Flow/Graph/Scale.outputs:out>\n"
                               "            float outputs:result.connect = </Flow/Graph/Inner/Twice.outputs:out>\n"
                               "            def Shader \"Twice\"\n            {\n"
                               "                uniform token info:id = \"ND_multiply_float\"\n"
                               "                float inputs:in1.connect = </Flow/Graph/Inner.inputs:in>\n"
                               "                float inputs:in2 = 2\n"
                               "                float outputs:out\n            }\n"
                               "        }\n"
                               "    }\n"
                               "}\n";

// The builder's graph and the graph of each Group the load made.
std::vector<NodeCollectionPtr>
loadedCollections(const NodeCollectionPtr& graph,
                  const MaterialNetworkLoader::LoadResult& result)
{
    std::vector<NodeCollectionPtr> ret(1, graph);
    for (const NodePtr& node : result.created) {
        if (effectOf<ShaderGroup>(node)) {
            ret.push_back(std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()));
        }
    }

    return ret;
}

struct Segment {
    const Node* source;
    const Node* target;
    double x0, y0, x1, y1;
};

// Each wire between two nodes of collection, Viewers left out, from the source's right middle to the target's left middle.
std::vector<Segment>
wireSegments(const NodeCollectionPtr& collection)
{
    std::vector<Segment> ret;
    const NodesList nodes = collection->getNodes();
    for (const NodePtr& target : nodes) {
        if (target->isEffectViewer()) {
            continue;
        }
        double tx = 0., ty = 0., tw = 0., th = 0.;
        target->getPosition(&tx, &ty);
        MaterialNetworkLoader::nodeFootprint(target, &tw, &th);
        for (int i = 0; i < target->getNInputs(); ++i) {
            const NodePtr source = target->getInput(i);
            if (!source || source->isEffectViewer() || (source->getGroup() != collection)) {
                continue;
            }
            double sx = 0., sy = 0., sw = 0., sh = 0.;
            source->getPosition(&sx, &sy);
            MaterialNetworkLoader::nodeFootprint(source, &sw, &sh);
            ret.push_back(Segment { source.get(), target.get(), sx + sw, sy + sh / 2., tx, ty + th / 2. });
        }
    }

    return ret;
}

int
orientation(double ax, double ay, double bx, double by, double cx, double cy)
{
    const double v = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);

    return (v > 1e-9) ? 1 : ((v < -1e-9) ? -1 : 0);
}

int
segmentCrossings(const std::vector<Segment>& segments)
{
    int count = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Segment& a = segments[i];
        for (std::size_t j = i + 1; j < segments.size(); ++j) {
            const Segment& b = segments[j];
            if ((a.source == b.source) || (a.target == b.target)) {
                continue;
            }
            const bool apart = (orientation(a.x0, a.y0, a.x1, a.y1, b.x0, b.y0) * orientation(a.x0, a.y0, a.x1, a.y1, b.x1, b.y1) >= 0) || (orientation(b.x0, b.y0, b.x1, b.y1, a.x0, a.y0) * orientation(b.x0, b.y0, b.x1, b.y1, a.x1, a.y1) >= 0);
            if (!apart) {
                ++count;
            }
        }
    }

    return count;
}

// Expects every wire of each collection to run left to right; returns how many pairs of wires cross.
int
expectLeftToRightFlow(const std::vector<NodeCollectionPtr>& collections)
{
    int crossings = 0;
    for (const NodeCollectionPtr& collection : collections) {
        EXPECT_TRUE(collection != nullptr);
        if (!collection) {
            continue;
        }
        const std::vector<Segment> segments = wireSegments(collection);
        for (const Segment& segment : segments) {
            EXPECT_LE(segment.x0, segment.x1) << segment.source->getScriptName_mt_safe() << " -> " << segment.target->getScriptName_mt_safe();
        }
        crossings += segmentCrossings(segments);
    }

    return crossings;
}

// What a loaded node was read from, by kind; empty for a node the loader does not make.
std::string
loadedSource(const NodePtr& node)
{
    const EffectInstance* effect = node ? node->getEffectInstance().get() : nullptr;
    if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect)) {
        return "shader " + mtlx->getSourcePrim();
    }
    if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect)) {
        return "group " + group->getSourcePrim();
    }
    if (const ShaderGroupConnectorNode* connector = dynamic_cast<const ShaderGroupConnectorNode*>(effect)) {
        return "connector " + connector->getSourceProperty();
    }
    if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect)) {
        return "parameter " + parameter->getSourceProperty();
    }
    if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect)) {
        return "placeholder " + placeholder->getPrimPath();
    }

    return std::string();
}

// loadedSource() of every node under builder that has one.
std::multiset<std::string>
loadedSources(const NodePtr& builder)
{
    std::multiset<std::string> ret;
    const NodeCollectionPtr graph = builderGraph(builder);
    if (!graph) {
        return ret;
    }
    NodesList nodes;
    graph->getNodes_recursive(nodes, true);
    for (const NodePtr& node : nodes) {
        const std::string source = loadedSource(node);
        if (!source.empty()) {
            ret.insert(source);
        }
    }

    return ret;
}

std::string
baselineText(const NodePtr& builder)
{
    const KnobStringBasePtr knob = builder ? std::dynamic_pointer_cast<KnobStringBase>(builder->getKnobByName(kMaterialNetworkLoaderParamBaseline)) : KnobStringBasePtr();

    return knob ? knob->getValue() : std::string();
}

// The property the connected attribute reads; empty when it reads none or several.
SdfPath
connectedSource(const UsdAttribute& attribute)
{
    SdfPathVector connections;
    if (!attribute || !attribute.GetConnections(&connections) || (connections.size() != 1)) {
        return SdfPath();
    }

    return connections.front();
}

class MaterialNetworkLoaderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        resetBuilder();
    }

    virtual void TearDown() OVERRIDE
    {
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    void resetBuilder()
    {
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
    }

    MaterialNetworkLoader::LoadResult load(const char* scene,
                                           const char* material)
    {
        return loadInto(_builder, scene, material);
    }

    MaterialNetworkLoader::LoadResult loadInto(const NodePtr& builder,
                                               const char* scene,
                                               const char* material)
    {
        const UsdStageRefPtr stage = UsdStage::Open(std::string(scene), UsdStage::LoadAll);
        EXPECT_TRUE((bool)stage);
        if (!stage) {
            return MaterialNetworkLoader::LoadResult();
        }
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, material);
        EXPECT_TRUE(description.read);

        return MaterialNetworkLoader::loadMaterialNetwork(description, builder);
    }

    NodePtr createEdit()
    {
        return createShaderNode(getApp(), PLUGINID_NATRON_USDEDITMATERIAL, getApp()->getProject());
    }

    // Authors the network of builder as the material at materialPath of a new stage.
    UsdStageRefPtr author(const NodePtr& builder,
                          const char* materialPath,
                          std::vector<std::string>* warnings)
    {
        _edit = SceneLayerEdit();
        _edit.layer = SdfLayer::CreateAnonymous();
        std::string error;
        const UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(_edit, &error);
        EXPECT_TRUE((bool)stage) << error;
        if (!stage) {
            return stage;
        }
        EXPECT_TRUE(ShaderAuthoring::authorShaderNetwork(builderOutput(builder), stage, SdfPath(materialPath), &_edit, ShaderAuthoring::InputTextures(), warnings, &error)) << error;

        return stage;
    }

    SceneLayerEdit _edit;
    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

TEST_F(MaterialNetworkLoaderTest, LoadsTheBlenderShape)
{
    ASSERT_TRUE(_builder && _graph && _output);
    const MaterialNetworkLoader::LoadResult result = load(kBlenderScene, "/Looks/Body");
    ASSERT_TRUE(result.loaded) << warningsText(result);

    // One Group, eight shaders, the Group's three outputs and the roughness Parameter.
    EXPECT_EQ(13u, result.created.size()) << warningsText(result);
    const std::map<std::string, NodePtr>& nodes = result.nodes;
    ASSERT_EQ(9u, nodes.size());
    const NodePtr group = nodes.at(kGraph);
    ASSERT_TRUE(effectOf<ShaderGroup>(group));
    const NodeCollectionPtr inner = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(inner != nullptr);
    EXPECT_EQ(_graph.get(), group->getGroup().get());

    const NodePtr surface = nodes.at("/Looks/Body/Surface");
    const NodePtr image = nodes.at("/Looks/Body/NodeGraphs/Image");
    const NodePtr diffuse = nodes.at("/Looks/Body/NodeGraphs/Diffuse");
    const NodePtr glossy = nodes.at("/Looks/Body/NodeGraphs/Glossy");
    const NodePtr mix = nodes.at("/Looks/Body/NodeGraphs/Mix");
    const NodePtr height = nodes.at("/Looks/Body/NodeGraphs/Height");
    ASSERT_TRUE(surface && image && diffuse && glossy && mix && height);
    EXPECT_EQ(_graph.get(), surface->getGroup().get());
    EXPECT_EQ(inner.get(), mix->getGroup().get());
    for (const std::pair<const std::string, NodePtr>& entry : nodes) {
        if (const MtlxShaderNode* mtlx = effectOf<MtlxShaderNode>(entry.second)) {
            EXPECT_EQ(entry.first, mtlx->getSourcePrim());
        }
    }

    // Values, an animation and a colour space.
    EXPECT_NEAR(0.3, doubleKnob(mix, "mix"), 1e-6);
    EXPECT_NEAR(0.5, doubleKnob(height, "in"), 1e-6);
    const MtlxShaderNode* glossyNode = effectOf<MtlxShaderNode>(glossy);
    ASSERT_TRUE(glossyNode);
    const KnobDoubleBasePtr weight = std::dynamic_pointer_cast<KnobDoubleBase>(glossyNode->getAttributeKnob("weight"));
    ASSERT_TRUE(weight != nullptr);
    EXPECT_EQ(2, weight->getKeyFramesCount(ViewSpec(0), 0));
    EXPECT_NEAR(0.25, weight->getValueAtTime(1., 0), 1e-6);
    EXPECT_NEAR(0.75, weight->getValueAtTime(10., 0), 1e-6);
    const MtlxShaderNode* imageNode = effectOf<MtlxShaderNode>(image);
    ASSERT_TRUE(imageNode);
    const std::map<std::string, std::string> colorSpaces = imageNode->getInputColorSpaces();
    ASSERT_EQ(1u, colorSpaces.count("file"));
    EXPECT_EQ("srgb_texture", colorSpaces.at("file"));
    const KnobStringBasePtr file = std::dynamic_pointer_cast<KnobStringBase>(imageNode->getAttributeKnob("file"));
    ASSERT_TRUE(file != nullptr);
    EXPECT_NE(std::string::npos, file->getValue().find("plaster.png"));

    // Links inside the Group, across it and to the Output.
    EXPECT_EQ(glossy.get(), inputAt(mix, "bg").get());
    EXPECT_EQ(diffuse.get(), inputAt(mix, "fg").get());
    EXPECT_EQ(image.get(), inputAt(diffuse, "color").get());
    EXPECT_EQ(height.get(), inputAt(diffuse, "normal").get());
    const NodePtr roughness = inputAt(diffuse, "roughness");
    const ShaderParameter* parameter = effectOf<ShaderParameter>(roughness);
    ASSERT_TRUE(parameter);
    EXPECT_EQ(inner.get(), roughness->getGroup().get());
    EXPECT_EQ("roughness", parameter->getParameterName());
    EXPECT_EQ(ShaderParameterType::Float, parameter->getType());
    const KnobDoubleBasePtr roughnessValue = std::dynamic_pointer_cast<KnobDoubleBase>(parameter->getValueKnob());
    ASSERT_TRUE(roughnessValue != nullptr);
    EXPECT_NEAR(0.4, roughnessValue->getValue(), 1e-6);
    EXPECT_EQ(group.get(), inputAt(surface, "bsdf").get());
    EXPECT_EQ(group.get(), inputAt(surface, "edf").get());
    EXPECT_EQ(group.get(), inputAt(surface, "opacity").get());
    EXPECT_EQ(surface.get(), inputAt(_output, "mtlx_surface").get());

    int groupOutputs = 0;
    for (const NodePtr& node : inner->getNodes()) {
        if (effectOf<ShaderGroupOutputNode>(node)) {
            ++groupOutputs;
            ASSERT_GT(node->getNInputs(), 0);
            EXPECT_TRUE(node->getInput(0) != nullptr) << node->getScriptName_mt_safe();
        }
    }
    EXPECT_EQ(3, groupOutputs);
    const NodePtr groupViewer = effectOf<ShaderGroup>(group)->getGraphViewer();
    ASSERT_TRUE(groupViewer != nullptr);
    EXPECT_TRUE(effectOf<ShaderGroupOutputNode>(groupViewer->getInput(0)) != nullptr);

    // The baseline holds the loaded values and links, and survives a round trip.
    const MaterialNetworkLoader::MaterialBaseline& baseline = result.baseline;
    EXPECT_EQ("/Looks/Body", baseline.material);
    const MaterialNetworkLoader::BaselineEntry* mixValue = baseline.findInput("/Looks/Body/NodeGraphs/Mix", "mix");
    ASSERT_TRUE(mixValue);
    EXPECT_TRUE(mixValue->hasValue);
    EXPECT_NEAR(0.3, MaterialNetworkLoader::decodeValue(mixValue->value, SdfValueTypeNames->Float).Get<float>(), 1e-6);
    const MaterialNetworkLoader::BaselineEntry* weightValue = baseline.findInput("/Looks/Body/NodeGraphs/Glossy", "weight");
    ASSERT_TRUE(weightValue);
    EXPECT_EQ(2u, weightValue->samples.size());
    const MaterialNetworkLoader::BaselineEntry* bg = baseline.findInput("/Looks/Body/NodeGraphs/Mix", "bg");
    ASSERT_TRUE(bg);
    EXPECT_EQ("/Looks/Body/NodeGraphs/Glossy.outputs:out", bg->source);
    const MaterialNetworkLoader::BaselineEntry* imageFile = baseline.findInput("/Looks/Body/NodeGraphs/Image", "file");
    ASSERT_TRUE(imageFile);
    EXPECT_EQ("srgb_texture", imageFile->colorSpace);
    const MaterialNetworkLoader::BaselineEntry* terminal = baseline.findOutput("/Looks/Body", "mtlx:surface");
    ASSERT_TRUE(terminal);
    EXPECT_EQ("/Looks/Body/Surface.outputs:surface", terminal->source);
    EXPECT_EQ(mix->getFullyQualifiedName(), baseline.nodes.at("/Looks/Body/NodeGraphs/Mix"));
    MaterialNetworkLoader::MaterialBaseline restored;
    ASSERT_TRUE(MaterialNetworkLoader::MaterialBaseline::fromString(baseline.toString(), &restored));
    EXPECT_TRUE(restored == baseline);
}

TEST(MaterialNetworkLoaderNames, NamesFromTheBase)
{
    EXPECT_EQ("mtlx_layer", MaterialNetworkLoader::loadedShaderName("mtlx_layer", "layer", "node_029", false));
    EXPECT_EQ("mtlx_layer_node_029", MaterialNetworkLoader::loadedShaderName("mtlx_layer", "layer", "node_029", true));
    EXPECT_EQ("mtlx_mix", MaterialNetworkLoader::loadedShaderName("mtlx_mix", "mix", "Mix1", false));
    EXPECT_EQ("mtlx_surface", MaterialNetworkLoader::loadedShaderName("mtlx_surface", "surface", "Shader", false));
    EXPECT_EQ("mtlx_dielectric_bsdf_Glossy", MaterialNetworkLoader::loadedShaderName("mtlx_dielectric_bsdf", "dielectric_bsdf", "Glossy", false));
    EXPECT_EQ("mtlx_studio_ramp", MaterialNetworkLoader::loadedShaderName("mtlx_studio.ramp", "ramp", "ramp_2", false));
    EXPECT_EQ("my_shader_v2", MaterialNetworkLoader::loadedShaderName("my:shader.v2", "my:shader.v2", "my_shader_v2", false));
    EXPECT_EQ("Blank", MaterialNetworkLoader::loadedShaderName("", "", "Blank", false));
}

TEST_F(MaterialNetworkLoaderTest, NamesShadersByType)
{
    std::vector<std::string> first;
    for (int pass = 0; pass < 2; ++pass) {
        resetBuilder();
        ASSERT_TRUE(_builder && _graph && _output);
        const UsdStageRefPtr stage = inlineStage(kNamesStage);
        ASSERT_TRUE((bool)stage);
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Names");
        ASSERT_TRUE(description.read);
        const MaterialNetworkLoader::LoadResult result = MaterialNetworkLoader::loadMaterialNetwork(description, _builder);
        ASSERT_TRUE(result.loaded) << warningsText(result);

        const std::vector<std::string> paths = {
            "/Names/node_029",
            "/Names/node_030",
            "/Names/Mix",
            "/Names/Glossy",
            "/Names/node_031",
            "/Names/Surface",
        };
        std::vector<std::string> names;
        for (const std::string& path : paths) {
            const std::map<std::string, NodePtr>::const_iterator found = result.nodes.find(path);
            ASSERT_TRUE((found != result.nodes.end()) && (found->second != nullptr)) << path;
            names.push_back(found->second->getScriptName_mt_safe());
            EXPECT_EQ(names.back(), found->second->getLabel()) << path;
        }
        EXPECT_EQ("mtlx_layer_node_029", names[0]);
        EXPECT_EQ("mtlx_layer_node_030", names[1]);
        EXPECT_EQ("mtlx_mix", names[2]);
        EXPECT_EQ("mtlx_dielectric_bsdf_Glossy", names[3]);
        EXPECT_EQ("ND_studio_custom_float", names[4]);
        EXPECT_EQ("mtlx_surface", names[5]);
        EXPECT_TRUE(effectOf<ShaderPlaceholder>(result.nodes.at("/Names/node_031")) != nullptr);
        if (pass == 0) {
            first = names;
        } else {
            EXPECT_TRUE(first == names);
        }
    }

    resetBuilder();
    const MaterialNetworkLoader::LoadResult exported = load(kBlenderScene, "/Looks/Body");
    ASSERT_TRUE(exported.loaded) << warningsText(exported);
    EXPECT_EQ("mtlx_dielectric_bsdf_Glossy", exported.nodes.at("/Looks/Body/NodeGraphs/Glossy")->getScriptName_mt_safe());
    EXPECT_EQ("mtlx_mix", exported.nodes.at("/Looks/Body/NodeGraphs/Mix")->getScriptName_mt_safe());
    EXPECT_EQ("NodeGraphs", exported.nodes.at(kGraph)->getScriptName_mt_safe());
}

TEST_F(MaterialNetworkLoaderTest, LaysOutWithoutOverlaps)
{
    const MaterialNetworkLoader::LoadResult result = load(kBlenderScene, "/Looks/Body");
    ASSERT_TRUE(result.loaded) << warningsText(result);

    std::vector<NodeCollectionPtr> collections(1, _graph);
    for (const NodePtr& node : result.created) {
        if (effectOf<ShaderGroup>(node)) {
            collections.push_back(std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()));
        }
    }
    for (const NodeCollectionPtr& collection : collections) {
        ASSERT_TRUE(collection != nullptr);
        struct Box {
            std::string name;
            double x0, y0, x1, y1;
        };
        std::vector<Box> boxes;
        for (const NodePtr& node : collection->getNodes()) {
            Box box;
            box.name = node->getScriptName_mt_safe();
            double w = 0.;
            double h = 0.;
            node->getPosition(&box.x0, &box.y0);
            MaterialNetworkLoader::nodeFootprint(node, &w, &h);
            box.x1 = box.x0 + w;
            box.y1 = box.y0 + h;
            boxes.push_back(box);
        }
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            for (std::size_t j = i + 1; j < boxes.size(); ++j) {
                const Box& a = boxes[i];
                const Box& b = boxes[j];
                const bool apart = (a.x1 <= b.x0) || (b.x1 <= a.x0) || (a.y1 <= b.y0) || (b.y1 <= a.y0);
                EXPECT_TRUE(apart) << a.name << " overlaps " << b.name;
            }
        }
    }

    // Left to right towards the Output.
    const NodePtr surface = result.nodes.at("/Looks/Body/Surface");
    const NodePtr group = result.nodes.at(kGraph);
    double outputX = 0., surfaceX = 0., groupX = 0., y = 0.;
    _output->getPosition(&outputX, &y);
    surface->getPosition(&surfaceX, &y);
    group->getPosition(&groupX, &y);
    EXPECT_LT(surfaceX, outputX);
    EXPECT_LT(groupX, surfaceX);
}

TEST_F(MaterialNetworkLoaderTest, WiresRunLeftToRight)
{
    const MaterialNetworkLoader::LoadResult exported = load(kBlenderScene, "/Looks/Body");
    ASSERT_TRUE(exported.loaded) << warningsText(exported);
    EXPECT_EQ(0, expectLeftToRightFlow(loadedCollections(_graph, exported)));

    resetBuilder();
    const UsdStageRefPtr stage = inlineStage(kFlowStage);
    ASSERT_TRUE((bool)stage);
    const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Flow");
    ASSERT_TRUE(description.read);
    const MaterialNetworkLoader::LoadResult result = MaterialNetworkLoader::loadMaterialNetwork(description, _builder);
    ASSERT_TRUE(result.loaded) << warningsText(result);
    ASSERT_TRUE(result.nodes.count("/Flow/Graph") && result.nodes.count("/Flow/Shared") && result.nodes.count("/Flow/Chain"));
    EXPECT_EQ(result.nodes.at("/Flow/Shared").get(), inputAt(result.nodes.at("/Flow/Chain"), "in1").get());
    int parameters = 0;
    std::set<std::string> groupInputs;
    for (const NodePtr& node : result.created) {
        parameters += effectOf<ShaderParameter>(node) ? 1 : 0;
        if (const ShaderGroupInputNode* connector = effectOf<ShaderGroupInputNode>(node)) {
            groupInputs.insert(connector->getSourceProperty() + " " + connector->getEffectivePortName());
        }
    }
    EXPECT_EQ(2, parameters);
    const std::set<std::string> expectedInputs = { "/Flow/Graph.inputs:in in", "/Flow/Graph/Inner.inputs:in in" };
    EXPECT_TRUE(groupInputs == expectedInputs) << warningsText(result);
    const std::vector<NodeCollectionPtr> collections = loadedCollections(_graph, result);
    EXPECT_EQ(3u, collections.size());
    // Wires are drawn straight across the columns they skip, so they can cross where the layered
    // order has no crossing; the bound allows for that.
    const int kFlowCrossings = 2;
    const int crossings = expectLeftToRightFlow(collections);
    EXPECT_LE(crossings, kFlowCrossings);
    std::cout << "[ INFO     ] WiresRunLeftToRight: " << crossings << " crossings in the inline stage\n";
}

TEST_F(MaterialNetworkLoaderTest, KeepsWhatTheNodesCannotShow)
{
    const MaterialNetworkLoader::LoadResult result = load(kEdgeScene, "/Looks/Shaders");
    ASSERT_TRUE(result.loaded) << warningsText(result);

    const NodePtr surface = result.nodes.at("/Looks/Shaders/Surface");
    const MtlxShaderNode* mtlx = effectOf<MtlxShaderNode>(surface);
    ASSERT_TRUE(mtlx) << warningsText(result);
    EXPECT_EQ("ND_standard_surface_surfaceshader_100", mtlx->getShaderId());
    EXPECT_EQ("ND_standard_surface_surfaceshader_100", mtlx->getAuthoredShaderId());
    EXPECT_NEAR(1., doubleKnob(surface, "base"), 1e-6);
    bool keptSheen = false;
    for (const MtlxShaderNode::KeptInput& input : mtlx->getKeptInputs()) {
        if (input.name == "legacy_sheen") {
            keptSheen = true;
            EXPECT_NEAR(0.5, MaterialNetworkLoader::decodeValue(input.value, SdfValueTypeNames->Float).Get<float>(), 1e-6);
        }
    }
    EXPECT_TRUE(keptSheen);
    bool warned = false;
    for (const std::string& warning : result.warnings) {
        warned = warned || (warning.find("legacy_sheen") != std::string::npos);
    }
    EXPECT_TRUE(warned) << warningsText(result);

    const NodePtr custom = result.nodes.at("/Looks/Shaders/Custom");
    const NodePtr blank = result.nodes.at("/Looks/Shaders/Blank");
    const ShaderPlaceholder* customPlaceholder = effectOf<ShaderPlaceholder>(custom);
    const ShaderPlaceholder* blankPlaceholder = effectOf<ShaderPlaceholder>(blank);
    ASSERT_TRUE(customPlaceholder && blankPlaceholder);
    EXPECT_EQ("/Looks/Shaders/Custom", customPlaceholder->getPrimPath());
    EXPECT_EQ("ND_studio_custom_color3", customPlaceholder->getPlaceholderShaderId());
    EXPECT_EQ(2u, customPlaceholder->getOutputPorts().size());
    EXPECT_EQ(custom.get(), inputAt(surface, "base_color").get());
    EXPECT_EQ(blank.get(), inputAt(surface, "specular_roughness").get());
    EXPECT_EQ(surface.get(), inputAt(_output, "mtlx_surface").get());
}

TEST_F(MaterialNetworkLoaderTest, LoadsInLinearWork)
{
    struct Work {
        std::size_t created = 0;
        U64 refreshes = 0;
        U64 cycleChecks = 0;
        U64 downstreamWalks = 0;
        U64 stampWalks = 0;
    };
    const auto measure = [this](int count) {
        resetBuilder();
        Work work;
        const UsdStageRefPtr stage = chainStage(count);
        EXPECT_TRUE((bool)stage);
        if (!stage || !_builder) {
            return work;
        }
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Chain");
        EXPECT_TRUE(description.read);
        EXPECT_EQ((std::size_t)count + 1, description.shaders.size());
        const U64 refreshes = Node::getInputRelatedDataRefreshCount();
        const U64 cycleChecks = Node::getCycleCheckVisitCount();
        const U64 downstreamWalks = Node::getDownstreamWalkVisitCount();
        const U64 stampWalks = Node::getUpstreamStampWalkVisitCount();
        const MaterialNetworkLoader::LoadResult result = MaterialNetworkLoader::loadMaterialNetwork(description, _builder);
        EXPECT_TRUE(result.loaded) << warningsText(result);
        // count wires along the chain and into the surface, plus the surface terminal into the Output.
        EXPECT_EQ(count + 1, result.connections) << warningsText(result);
        work.created = result.created.size();
        work.refreshes = Node::getInputRelatedDataRefreshCount() - refreshes;
        work.cycleChecks = Node::getCycleCheckVisitCount() - cycleChecks;
        work.downstreamWalks = Node::getDownstreamWalkVisitCount() - downstreamWalks;
        work.stampWalks = Node::getUpstreamStampWalkVisitCount() - stampWalks;

        return work;
    };

    const Work small = measure(50);
    const Work large = measure(200);
    EXPECT_EQ(51u, small.created);
    EXPECT_EQ(201u, large.created);
    // Four times the shaders; quadratic work would be sixteen times.
    const auto linear = [](U64 smallWork, U64 largeWork) {
        return largeWork <= 6 * smallWork + 64;
    };
    EXPECT_TRUE(linear(small.refreshes, large.refreshes)) << small.refreshes << " -> " << large.refreshes;
    EXPECT_TRUE(linear(small.cycleChecks, large.cycleChecks)) << small.cycleChecks << " -> " << large.cycleChecks;
    EXPECT_TRUE(linear(small.downstreamWalks, large.downstreamWalks)) << small.downstreamWalks << " -> " << large.downstreamWalks;
    EXPECT_TRUE(linear(small.stampWalks, large.stampWalks)) << small.stampWalks << " -> " << large.stampWalks;
    EXPECT_LE(large.refreshes, (U64)(4 * large.created + 16));
}

TEST_F(MaterialNetworkLoaderTest, LoadsAGroupInLinearWork)
{
    struct Work {
        std::size_t created = 0;
        U64 refreshes = 0;
        U64 cycleChecks = 0;
        U64 downstreamWalks = 0;
        U64 stampWalks = 0;
        U64 connectorScans = 0;
        U64 nameScans = 0;
    };
    const auto measure = [this](int count) {
        resetBuilder();
        Work work;
        const UsdStageRefPtr stage = groupStage(count);
        EXPECT_TRUE((bool)stage);
        if (!stage || !_builder) {
            return work;
        }
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Chain");
        EXPECT_TRUE(description.read);
        const U64 refreshes = Node::getInputRelatedDataRefreshCount();
        const U64 cycleChecks = Node::getCycleCheckVisitCount();
        const U64 downstreamWalks = Node::getDownstreamWalkVisitCount();
        const U64 stampWalks = Node::getUpstreamStampWalkVisitCount();
        const U64 connectorScans = NetworkGroup::getConnectorScanVisitCount();
        const U64 nameScans = NodeCollection::getNodeNameScanCount();
        const MaterialNetworkLoader::LoadResult result = MaterialNetworkLoader::loadMaterialNetwork(description, _builder);
        EXPECT_TRUE(result.loaded) << warningsText(result);
        work.created = result.created.size();
        work.refreshes = Node::getInputRelatedDataRefreshCount() - refreshes;
        work.cycleChecks = Node::getCycleCheckVisitCount() - cycleChecks;
        work.downstreamWalks = Node::getDownstreamWalkVisitCount() - downstreamWalks;
        work.stampWalks = Node::getUpstreamStampWalkVisitCount() - stampWalks;
        work.connectorScans = NetworkGroup::getConnectorScanVisitCount() - connectorScans;
        work.nameScans = NodeCollection::getNodeNameScanCount() - nameScans;

        const NodePtr group = result.nodes.count("/Chain/Graph") ? result.nodes.at("/Chain/Graph") : NodePtr();
        const NodePtr surface = result.nodes.count("/Chain/Surface") ? result.nodes.at("/Chain/Surface") : NodePtr();
        EXPECT_TRUE(effectOf<ShaderGroup>(group));
        EXPECT_TRUE(surface && (inputAt(surface, "opacity") == group));
        const NodeCollectionPtr inner = group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr();
        const NodePtr last = result.nodes.count("/Chain/Graph/Add" + std::to_string(count - 1)) ? result.nodes.at("/Chain/Graph/Add" + std::to_string(count - 1)) : NodePtr();
        EXPECT_TRUE(inner && last && (last->getGroup() == inner));

        return work;
    };

    const Work small = measure(50);
    const Work large = measure(200);
    // The shaders, the surface, the Group and its Group Output.
    EXPECT_EQ(53u, small.created);
    EXPECT_EQ(203u, large.created);
    // Four times the shaders; quadratic work would be sixteen times.
    const auto linear = [](U64 smallWork, U64 largeWork) {
        return largeWork <= 6 * smallWork + 64;
    };
    EXPECT_TRUE(linear(small.refreshes, large.refreshes)) << small.refreshes << " -> " << large.refreshes;
    EXPECT_TRUE(linear(small.cycleChecks, large.cycleChecks)) << small.cycleChecks << " -> " << large.cycleChecks;
    EXPECT_TRUE(linear(small.downstreamWalks, large.downstreamWalks)) << small.downstreamWalks << " -> " << large.downstreamWalks;
    EXPECT_TRUE(linear(small.stampWalks, large.stampWalks)) << small.stampWalks << " -> " << large.stampWalks;
    EXPECT_TRUE(linear(small.connectorScans, large.connectorScans)) << small.connectorScans << " -> " << large.connectorScans;
    EXPECT_TRUE(linear(small.nameScans, large.nameScans)) << small.nameScans << " -> " << large.nameScans;
}

TEST_F(MaterialNetworkLoaderTest, KnowsItsPrimsAfterRenameAndSaveLoad)
{
    NodePtr edit = createEdit();
    ASSERT_TRUE(edit != nullptr);
    const MaterialNetworkLoader::LoadResult result = loadInto(edit, kBlenderScene, "/Looks/Body");
    ASSERT_TRUE(result.loaded) << warningsText(result);

    std::multiset<std::string> expected;
    for (const NodePtr& node : result.created) {
        const std::string source = loadedSource(node);
        EXPECT_FALSE(source.empty()) << node->getScriptName_mt_safe();
        expected.insert(source);
    }
    EXPECT_EQ(result.created.size(), expected.size());
    EXPECT_EQ(1u, expected.count(std::string("group ") + kGraph));
    EXPECT_EQ(1u, expected.count("parameter /Looks/Body.inputs:roughness"));
    std::size_t graphOutputs = 0;
    for (const std::string& source : expected) {
        if (source.compare(0, std::string("connector /Looks/Body/NodeGraphs.outputs:").size(), "connector /Looks/Body/NodeGraphs.outputs:") == 0) {
            ++graphOutputs;
        }
    }
    EXPECT_EQ(3u, graphOutputs);

    for (const NodePtr& node : result.created) {
        EXPECT_NO_THROW(node->setScriptName(node->getScriptName_mt_safe() + "Renamed"));
    }
    EXPECT_TRUE(loadedSources(edit) == expected);

    // The baseline is kept with the node, out of what it renders.
    const KnobIPtr baselineKnob = edit->getKnobByName(kMaterialNetworkLoaderParamBaseline);
    ASSERT_TRUE(baselineKnob != nullptr);
    EXPECT_TRUE(baselineKnob->getIsSecret());
    EXPECT_TRUE(baselineKnob->isHashExempt());
    const std::string baseline = baselineText(edit);
    EXPECT_EQ(result.baseline.toString(), baseline);

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ProjectPtr project = getApp()->getProject();
    const QString dirPath = dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("loaded-material.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    const std::string name = edit->getScriptName();

    edit.reset();
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    const NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(loaded != nullptr);
    EXPECT_TRUE(loadedSources(loaded) == expected);
    EXPECT_EQ(baseline, baselineText(loaded));
    MaterialNetworkLoader::MaterialBaseline restored;
    ASSERT_TRUE(MaterialNetworkLoader::MaterialBaseline::fromString(baselineText(loaded), &restored));
    EXPECT_TRUE(restored == result.baseline);
}

TEST_F(MaterialNetworkLoaderTest, AuthorsAFreshLoadAsItWasRead)
{
    {
        const NodePtr edit = createEdit();
        ASSERT_TRUE(edit != nullptr);
        const MaterialNetworkLoader::LoadResult result = loadInto(edit, kBlenderScene, "/Looks/Body");
        ASSERT_TRUE(result.loaded) << warningsText(result);
        std::vector<std::string> warnings;
        const UsdStageRefPtr stage = author(edit, "/Looks/Body", &warnings);
        ASSERT_TRUE((bool)stage);

        const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath("/Looks/Body")));
        ASSERT_TRUE((bool)material);
        const SdfPath terminal = connectedSource(material.GetSurfaceOutput(TfToken(kShaderTargetMaterialX)).GetAttr());
        EXPECT_EQ(std::string("outputs:surface"), terminal.GetName()) << terminal.GetString();

        const std::string imageName = result.nodes.at("/Looks/Body/NodeGraphs/Image")->getScriptName_mt_safe();
        int images = 0;
        for (const UsdPrim& prim : stage->Traverse()) {
            const UsdShadeShader shader(prim);
            if (!shader || (prim.GetName().GetString() != imageName)) {
                continue;
            }
            ++images;
            const UsdShadeInput file = shader.GetInput(TfToken("file"));
            ASSERT_TRUE((bool)file) << prim.GetPath().GetString();
            EXPECT_EQ(TfToken("srgb_texture"), file.GetAttr().GetColorSpace()) << prim.GetPath().GetString();
        }
        EXPECT_EQ(1, images);
    }

    resetBuilder();
    const NodePtr edit = createEdit();
    ASSERT_TRUE(edit != nullptr);
    const MaterialNetworkLoader::LoadResult result = loadInto(edit, kEdgeScene, "/Looks/Shaders");
    ASSERT_TRUE(result.loaded) << warningsText(result);
    const NodePtr surfaceNode = result.nodes.at("/Looks/Shaders/Surface");
    ASSERT_TRUE(surfaceNode != nullptr);
    std::vector<std::string> warnings;
    const UsdStageRefPtr stage = author(edit, "/Looks/Shaders", &warnings);
    ASSERT_TRUE((bool)stage);

    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath("/Looks/Shaders")));
    ASSERT_TRUE((bool)material);
    const SdfPath terminal = connectedSource(material.GetSurfaceOutput(TfToken(kShaderTargetMaterialX)).GetAttr());
    EXPECT_EQ(std::string("outputs:surface"), terminal.GetName()) << terminal.GetString();
    const UsdShadeShader surface(stage->GetPrimAtPath(terminal.GetPrimPath()));
    ASSERT_TRUE((bool)surface);
    EXPECT_EQ(surfaceNode->getScriptName_mt_safe(), surface.GetPath().GetName());
    const UsdShadeInput sheen = surface.GetInput(TfToken("legacy_sheen"));
    ASSERT_TRUE((bool)sheen);
    EXPECT_EQ(SdfValueTypeNames->Float, sheen.GetTypeName());
    float value = 0.f;
    ASSERT_TRUE(sheen.Get(&value));
    EXPECT_NEAR(0.5, value, 1e-6);
}

} // anonymous namespace
