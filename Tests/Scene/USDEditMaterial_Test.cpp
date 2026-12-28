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
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// A material, and beside it a prim that is not one.
const char* const kAsset = R"(#usda 1.0
def Scope "Looks"
{
    def Material "Metal"
    {
        token outputs:surface.connect = </Looks/Metal/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            float inputs:metallic = 1
            token outputs:surface
        }
    }
    def Scope "Notes"
    {
    }
}
)";

// A float addition reading upstream on in1 when it is not empty.
void
addShader(std::ostringstream& text,
          const std::string& name,
          const std::string& upstream,
          double in2)
{
    text << "    def Shader \"" << name << "\"\n    {\n"
         << "        uniform token info:id = \"ND_add_float\"\n";
    if (!upstream.empty()) {
        text << "        float inputs:in1.connect = </Chain/" << upstream << ".outputs:out>\n";
    }
    text << "        float inputs:in2 = " << in2 << "\n"
         << "        float outputs:out\n    }\n";
}

/**
 * The material /Chain, whose surface reads Add2 <- Add1 <- Add0 <- Old, or with next the scene
 * changed upstream: Add0's in2 is 5 rather than 1, and New feeds it in place of Old. Beside it,
 * another MaterialX material, one with no MaterialX network, a material inside an instance and a
 * prim that is no material.
 **/
std::string
chainScene(bool next)
{
    std::ostringstream text;
    text << "#usda 1.0\n"
         << "def Material \"Chain\"\n{\n"
         << "    token outputs:mtlx:surface.connect = </Chain/Surface.outputs:out>\n"
         << "    def Shader \"Surface\"\n    {\n"
         << "        uniform token info:id = \"ND_surface\"\n"
         << "        float inputs:opacity.connect = </Chain/Add2.outputs:out>\n"
         << "        token outputs:out\n    }\n";
    if (next) {
        addShader(text, "New", std::string(), 9.);
        addShader(text, "Add0", "New", 5.);
    } else {
        addShader(text, "Old", std::string(), 7.);
        addShader(text, "Add0", "Old", 1.);
    }
    addShader(text, "Add1", "Add0", 2.);
    addShader(text, "Add2", "Add1", 3.);
    text << "}\n"
         << "def Material \"Other\"\n{\n"
         << "    token outputs:mtlx:surface.connect = </Other/Surface.outputs:out>\n"
         << "    def Shader \"Surface\"\n    {\n"
         << "        uniform token info:id = \"ND_surface\"\n"
         << "        float inputs:opacity = 0.5\n"
         << "        token outputs:out\n    }\n"
         << "}\n"
         << "def Material \"Preview\"\n{\n"
         << "    token outputs:surface.connect = </Preview/Surface.outputs:surface>\n"
         << "    def Shader \"Surface\"\n    {\n"
         << "        uniform token info:id = \"UsdPreviewSurface\"\n"
         << "        float inputs:roughness = 0.4\n"
         << "        token outputs:surface\n    }\n"
         << "}\n"
         << "def Scope \"Proto\"\n{\n"
         << "    def Material \"Inner\"\n    {\n    }\n"
         << "}\n"
         << "def Xform \"Inst\" (\n    instanceable = true\n    references = </Proto>\n)\n{\n}\n";

    return text.str();
}

UsdStageRefPtr
stageOf(const std::string& text)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    if (!stage->GetRootLayer()->ImportFromString(text)) {
        return UsdStageRefPtr();
    }

    return stage;
}

KnobDoubleBasePtr
in2Knob(const NodePtr& node)
{
    const NetworkNode* network = node ? dynamic_cast<const NetworkNode*>(node->getEffectInstance().get()) : nullptr;

    return network ? std::dynamic_pointer_cast<KnobDoubleBase>(network->getAttributeKnob("in2")) : KnobDoubleBasePtr();
}

double
in2Of(const NodePtr& node)
{
    const KnobDoubleBasePtr knob = in2Knob(node);

    return knob ? knob->getValue() : -1.;
}

// The node connected to port of node; null when the port is missing or free.
NodePtr
inputAt(const NodePtr& node,
        const std::string& port)
{
    const NetworkPorts* ports = node ? networkPortsOf(node) : nullptr;
    if (!ports) {
        return NodePtr();
    }
    const std::vector<std::string> labels = ports->getPorts();
    const std::vector<std::string>::const_iterator found = std::find(labels.begin(), labels.end(), port);

    return (found == labels.end()) ? NodePtr() : node->getInput((int)(found - labels.begin()));
}

NodePtr
loadedNode(const std::map<std::string, NodePtr>& nodes,
           const std::string& prim)
{
    const std::map<std::string, NodePtr>::const_iterator found = nodes.find(prim);

    return (found == nodes.end()) ? NodePtr() : found->second;
}

std::string
joined(const std::vector<std::string>& lines)
{
    std::string text;
    for (const std::string& line : lines) {
        text += line + "\n";
    }

    return text;
}

// A material of one MaterialX shader chain, Surface reading Add0, at root.
std::string
materialAt(const std::string& root,
           const std::string& extraOutputs)
{
    return "def Material \"Chain\"\n{\n"
           "    token outputs:mtlx:surface.connect = <"
        + root + "/Surface.outputs:out>\n" + extraOutputs
        + "    def Shader \"Surface\"\n    {\n"
          "        uniform token info:id = \"ND_surface\"\n"
          "        float inputs:opacity.connect = <"
        + root + "/Add0.outputs:out>\n"
                 "        token outputs:out\n    }\n"
                 "    def Shader \"Add0\"\n    {\n"
                 "        uniform token info:id = \"ND_add_float\"\n"
                 "        float inputs:in2 = 1\n"
                 "        float outputs:out\n    }\n}\n";
}

// /Inst/Chain, its own prim or, when instanced, a prim of the instance of /Proto.
std::string
instancedScene(bool instanced)
{
    if (instanced) {
        return "#usda 1.0\ndef Scope \"Proto\"\n{\n" + materialAt("/Proto/Chain", std::string()) + "}\n"
                                                                                                   "def Xform \"Inst\" (\n    instanceable = true\n    references = </Proto>\n)\n{\n}\n";
    }

    return "#usda 1.0\ndef Xform \"Inst\"\n{\n" + materialAt("/Inst/Chain", std::string()) + "}\n";
}

int
countLines(const QString& text)
{
    return text.isEmpty() ? 0 : text.split(QLatin1Char('\n')).size();
}

class USDEditMaterialTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        _reader.reset();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const bool ok = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;

        EXPECT_TRUE(ok) << error;

        return ok;
    }

    NodePtr asset()
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("asset.usda"));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(kAsset);
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return reader;
        }
        KnobFile* knob = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(knob != nullptr);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    NodePtr createEdit(const NodeCollectionPtr& collection)
    {
        return createShaderNode(getApp(), PLUGINID_NATRON_USDEDITMATERIAL, collection);
    }

    static KnobStringPtr materialPath(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDEditMaterialParamMaterialPath));
    }

    static std::shared_ptr<USDEditMaterial> effectOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<USDEditMaterial>(node->getEffectInstance()) : std::shared_ptr<USDEditMaterial>();
    }

    // The scene a node passes on matches the reader's, layer for layer.
    void expectReadersScene(const NodePtr& node)
    {
        ScenePayload read;
        ScenePayload edited;
        ASSERT_TRUE(evaluate(_reader, &read));
        ASSERT_TRUE(evaluate(node, &edited));
        EXPECT_FALSE(read.isEmpty());
        EXPECT_EQ(read.getNumLayers(), edited.getNumLayers());
        EXPECT_EQ(read.getStackHash(), edited.getStackHash());
        EXPECT_TRUE(read.isSameStack(edited));
    }

    static std::string baselineOf(const NodePtr& node)
    {
        const KnobStringBasePtr knob = std::dynamic_pointer_cast<KnobStringBase>(node->getKnobByName(kMaterialNetworkLoaderParamBaseline));

        return knob ? knob->getValue() : std::string();
    }

    static std::string baselineMaterial(const NodePtr& node)
    {
        MaterialNetworkLoader::MaterialBaseline baseline;

        return MaterialNetworkLoader::MaterialBaseline::fromString(baselineOf(node), &baseline) ? baseline.material : std::string();
    }

    // The active nodes of node's network.
    static std::set<NodePtr> networkOf(const NodePtr& node)
    {
        NodesList nodes;
        const NodeCollectionPtr graph = builderGraph(node);
        if (graph) {
            graph->getNodes_recursive(nodes, true);
        }

        return std::set<NodePtr>(nodes.begin(), nodes.end());
    }

    /**
     * Loads path from stage into edit as a load from the GUI does, keeping the command so a test
     * can undo it; null, with *report saying why, when the load is refused.
     **/
    static std::shared_ptr<MaterialLoadCommand> load(const NodePtr& edit,
                                                     const UsdStageRefPtr& stage,
                                                     const std::string& path,
                                                     bool replaceEdits,
                                                     MaterialLoadReport* report)
    {
        const std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
        EXPECT_TRUE(effect != nullptr);
        if (!effect) {
            return std::shared_ptr<MaterialLoadCommand>();
        }
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, path);
        const std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoad(description, stage, replaceEdits, report);
        *report = effect->commitMaterialLoad(command, *report, [](const UndoCommandPtr& pushed) { pushed->redo(); });

        return command;
    }

    // A USDRead of text, written to name in the test's folder.
    NodePtr readerOf(const char* name,
                     const std::string& text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text.c_str());
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : nullptr;
        EXPECT_TRUE(knob != nullptr);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // Renders node and returns its persistent message, empty when there is none.
    static QString renderedMessage(const NodePtr& node)
    {
        ScenePayload payload;
        evaluate(node, &payload);
        QString text;
        int type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, &type, false);
            EXPECT_EQ((int)eMessageTypeWarning, type);
        }

        return text;
    }

    // Loads path of reader into a new edit, then sets the in2 of the loaded node at prim.
    NodePtr loadedEdit(const NodePtr& reader,
                       const std::string& path,
                       const std::string& prim,
                       double in2)
    {
        NodePtr edit = createEdit(getApp()->getProject());
        EXPECT_TRUE(edit != nullptr);
        if (!edit) {
            return edit;
        }
        EXPECT_TRUE(edit->connectInput(reader, 0));
        materialPath(edit)->setValue(path);
        const MaterialLoadReport report = effectOf(edit)->loadMaterial(false);
        EXPECT_TRUE(report.loaded) << report.toString();
        for (const NodePtr& node : networkOf(edit)) {
            const KnobStringBasePtr source = std::dynamic_pointer_cast<KnobStringBase>(node->getKnobByName(kMtlxShaderNodeParamSourcePrim));
            if (source && (source->getValue() == prim) && in2Knob(node)) {
                in2Knob(node)->setValue(in2);
            }
        }

        return edit;
    }

    QTemporaryDir _dir;
    NodePtr _reader;
};

} // namespace

TEST_F(USDEditMaterialTest, ANewNodeHoldsItsSceneInputAndOutput)
{
    NodePtr edit = createEdit(getApp()->getProject());
    std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    ASSERT_TRUE(effect != nullptr);

    ASSERT_EQ(1, effect->getNInputs());
    EXPECT_EQ(eDataKindScene, effect->getInputDataKind(0));
    EXPECT_EQ(eDataKindScene, effect->getOutputDataKind());
    const NodePtr scene = effect->getGroupInputNode(0);
    ASSERT_TRUE(scene != nullptr);
    EXPECT_EQ(std::string(PLUGINID_NATRON_SHADERSCENEINPUT), scene->getPluginID());
    const NetworkNode* sceneEffect = dynamic_cast<const NetworkNode*>(scene->getEffectInstance().get());
    ASSERT_TRUE(sceneEffect != nullptr);
    EXPECT_FALSE(sceneEffect->isUserDeletable());
    ASSERT_TRUE(builderOutput(edit) != nullptr);
    EXPECT_EQ(std::string(PLUGINID_NATRON_SHADEROUTPUT), builderOutput(edit)->getPluginID());

    KnobStringPtr path = materialPath(edit);
    ASSERT_TRUE(path != nullptr);
    EXPECT_EQ(std::string("Material Path"), path->getLabel());
    EXPECT_EQ(KnobString::ePrimPathHintPath, path->getPrimPathHint());
}

TEST_F(USDEditMaterialTest, TheGraphTakesOneSceneInputAndOnlyThisNodeTakesIt)
{
    NodePtr edit = createEdit(getApp()->getProject());
    NodeCollectionPtr graph = builderGraph(edit);
    ASSERT_TRUE(graph != nullptr);
    EXPECT_FALSE(createShaderNode(getApp(), PLUGINID_NATRON_SHADERSCENEINPUT, graph));
    EXPECT_EQ(1, effectOf(edit)->getNInputs());

    NodePtr builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    NodeCollectionPtr builderNodes = builderGraph(builder);
    ASSERT_TRUE(builderNodes != nullptr);
    EXPECT_FALSE(createShaderNode(getApp(), PLUGINID_NATRON_SHADERSCENEINPUT, builderNodes));
}

TEST_F(USDEditMaterialTest, TheSceneComesOutUnchangedWhateverMaterialPathHolds)
{
    _reader = asset();
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(_reader && edit);
    ASSERT_TRUE(edit->connectInput(_reader, 0));
    KnobStringPtr path = materialPath(edit);
    ASSERT_TRUE(path != nullptr);

    expectReadersScene(edit);
    path->setValue("/Looks/Metal");
    expectReadersScene(edit);
    path->setValue("/Looks/Missing");
    expectReadersScene(edit);
    path->setValue("/Looks/Notes");
    expectReadersScene(edit);
}

TEST_F(USDEditMaterialTest, ASecondNodeOnTheSameMaterialSeesTheFirstsScene)
{
    _reader = asset();
    NodePtr first = createEdit(getApp()->getProject());
    NodePtr second = createEdit(getApp()->getProject());
    ASSERT_TRUE(_reader && first && second);
    ASSERT_TRUE(first->connectInput(_reader, 0));
    ASSERT_TRUE(second->connectInput(first, 0));
    materialPath(first)->setValue("/Looks/Metal");
    materialPath(second)->setValue("/Looks/Metal");

    ScenePayload upstream;
    ScenePayload downstream;
    ASSERT_TRUE(evaluate(first, &upstream));
    ASSERT_TRUE(evaluate(second, &downstream));
    EXPECT_TRUE(upstream.isSameStack(downstream));
}

TEST_F(USDEditMaterialTest, AnInnerInputAddsAnImageInputAfterTheScene)
{
    NodePtr edit = createEdit(getApp()->getProject());
    NodeCollectionPtr graph = builderGraph(edit);
    ASSERT_TRUE(graph != nullptr);
    NodePtr input = createShaderNode(getApp(), PLUGINID_NATRON_INPUT, graph);
    ASSERT_TRUE(input != nullptr);

    std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    ASSERT_EQ(2, effect->getNInputs());
    EXPECT_EQ(eDataKindScene, effect->getInputDataKind(0));
    EXPECT_EQ(eDataKindImage, effect->getInputDataKind(1));
    EXPECT_EQ(std::string(PLUGINID_NATRON_SHADERSCENEINPUT), effect->getGroupInputNode(0)->getPluginID());
    EXPECT_EQ(input, effect->getGroupInputNode(1));
}

TEST_F(USDEditMaterialTest, TheInputsAndMaterialPathSurviveSaveAndLoad)
{
    _reader = asset();
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(_reader && edit);
    ASSERT_TRUE(edit->connectInput(_reader, 0));
    materialPath(edit)->setValue("/Looks/Metal");
    NodeCollectionPtr graph = builderGraph(edit);
    ASSERT_TRUE(graph != nullptr);
    ASSERT_TRUE(createShaderNode(getApp(), PLUGINID_NATRON_INPUT, graph) != nullptr);
    const std::string name = edit->getScriptName();
    const std::string readerName = _reader->getScriptName();

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = _dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("edit-material.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    edit.reset();
    graph.reset();
    _reader.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    std::shared_ptr<USDEditMaterial> effect = effectOf(loaded);
    ASSERT_TRUE(effect != nullptr);
    ASSERT_EQ(2, effect->getNInputs());
    EXPECT_EQ(eDataKindScene, effect->getInputDataKind(0));
    EXPECT_EQ(eDataKindImage, effect->getInputDataKind(1));
    EXPECT_EQ(std::string(PLUGINID_NATRON_SHADERSCENEINPUT), effect->getGroupInputNode(0)->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_INPUT), effect->getGroupInputNode(1)->getPluginID());
    ASSERT_TRUE(builderOutput(loaded) != nullptr);
    EXPECT_EQ(std::string("/Looks/Metal"), materialPath(loaded)->getValue());

    _reader = project->getNodeByName(readerName);
    ASSERT_TRUE(_reader != nullptr);
    EXPECT_EQ(_reader, loaded->getInput(0));
    expectReadersScene(loaded);
}

TEST_F(USDEditMaterialTest, LoadingAgainKeepsTheEditsAndTakesTheRestFromTheScene)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const UsdStageRefPtr first = stageOf(chainScene(false));
    ASSERT_TRUE(first);

    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, first, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    ASSERT_TRUE(report.loaded) << report.toString();
    const std::map<std::string, NodePtr> before = initial->getLoadedNodes();
    const NodePtr oldShader = loadedNode(before, "/Chain/Old");
    const NodePtr oldAdd0 = loadedNode(before, "/Chain/Add0");
    ASSERT_TRUE(oldShader && oldAdd0);
    ASSERT_TRUE(in2Knob(loadedNode(before, "/Chain/Add1")) && in2Knob(loadedNode(before, "/Chain/Add2")));
    in2Knob(loadedNode(before, "/Chain/Add1"))->setValue(20.);
    in2Knob(loadedNode(before, "/Chain/Add2"))->setValue(30.);
    const std::string oldBaseline = baselineOf(edit);
    const std::set<NodePtr> oldNetwork = networkOf(edit);

    const UsdStageRefPtr next = stageOf(chainScene(true));
    ASSERT_TRUE(next);
    const std::shared_ptr<MaterialLoadCommand> again = load(edit, next, "/Chain", false, &report);
    ASSERT_TRUE(again != nullptr) << report.toString();
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_TRUE(report.droppedEdits.empty()) << joined(report.droppedEdits);

    const std::map<std::string, NodePtr> after = again->getLoadedNodes();
    EXPECT_DOUBLE_EQ(20., in2Of(loadedNode(after, "/Chain/Add1")));
    EXPECT_DOUBLE_EQ(30., in2Of(loadedNode(after, "/Chain/Add2")));
    EXPECT_DOUBLE_EQ(5., in2Of(loadedNode(after, "/Chain/Add0")));
    const NodePtr newShader = loadedNode(after, "/Chain/New");
    ASSERT_TRUE(newShader != nullptr);
    EXPECT_DOUBLE_EQ(9., in2Of(newShader));
    EXPECT_EQ(newShader, inputAt(loadedNode(after, "/Chain/Add0"), "in1"));
    EXPECT_EQ(loadedNode(after, "/Chain/Add1"), inputAt(loadedNode(after, "/Chain/Add2"), "in1"));
    EXPECT_TRUE(loadedNode(after, "/Chain/Old") == nullptr);
    const std::set<NodePtr> network = networkOf(edit);
    EXPECT_TRUE(network.count(newShader) == 1);
    EXPECT_TRUE(network.count(oldShader) == 0);
    EXPECT_FALSE(oldShader->isActivated());
    EXPECT_NE(oldBaseline, baselineOf(edit));
    EXPECT_EQ(std::string("/Chain"), baselineMaterial(edit));

    again->undo();
    EXPECT_EQ(oldBaseline, baselineOf(edit));
    EXPECT_EQ(oldNetwork, networkOf(edit));
    EXPECT_TRUE(oldShader->isActivated());
    EXPECT_FALSE(newShader->isActivated());
    EXPECT_EQ(oldShader, inputAt(oldAdd0, "in1"));
    EXPECT_DOUBLE_EQ(1., in2Of(oldAdd0));
    EXPECT_DOUBLE_EQ(20., in2Of(loadedNode(before, "/Chain/Add1")));
    EXPECT_DOUBLE_EQ(30., in2Of(loadedNode(before, "/Chain/Add2")));

    again->redo();
    EXPECT_EQ(network, networkOf(edit));
    EXPECT_FALSE(oldShader->isActivated());
    EXPECT_DOUBLE_EQ(20., in2Of(loadedNode(after, "/Chain/Add1")));
    EXPECT_DOUBLE_EQ(5., in2Of(loadedNode(after, "/Chain/Add0")));
}

TEST_F(USDEditMaterialTest, LoadingAgainKeepsADeletedShaderDeleted)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const UsdStageRefPtr stage = stageOf(chainScene(false));
    ASSERT_TRUE(stage);
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr oldAdd1 = loadedNode(initial->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(oldAdd1 != nullptr);
    oldAdd1->deactivate(NodesList(), true, false, true, false);
    ASSERT_TRUE(inputAt(loadedNode(initial->getLoadedNodes(), "/Chain/Add2"), "in1") == nullptr);
    const std::set<NodePtr> before = networkOf(edit);

    const auto deactivated = [&edit, &stage]() {
        MaterialNetworkLoader::MaterialBaseline baseline;
        EXPECT_TRUE(MaterialNetworkLoader::MaterialBaseline::fromString(baselineOf(edit), &baseline));

        return MaterialEditAuthoring::gatherEdits(edit, baseline, stage, SceneLayerEdit()).deactivated;
    };
    ASSERT_EQ(std::vector<SdfPath>(1, SdfPath("/Chain/Add1")), deactivated());

    const std::shared_ptr<MaterialLoadCommand> again = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(again != nullptr) << report.toString();
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_TRUE(report.droppedEdits.empty()) << joined(report.droppedEdits);
    const std::map<std::string, NodePtr> after = again->getLoadedNodes();
    const NodePtr newAdd1 = loadedNode(after, "/Chain/Add1");
    ASSERT_TRUE(newAdd1 != nullptr);
    EXPECT_FALSE(newAdd1->isActivated());
    EXPECT_TRUE(networkOf(edit).count(newAdd1) == 0);
    EXPECT_TRUE(inputAt(loadedNode(after, "/Chain/Add2"), "in1") == nullptr);
    EXPECT_EQ(std::vector<SdfPath>(1, SdfPath("/Chain/Add1")), deactivated());
    const std::set<NodePtr> reloaded = networkOf(edit);

    again->undo();
    EXPECT_EQ(before, networkOf(edit));
    EXPECT_FALSE(oldAdd1->isActivated());
    EXPECT_FALSE(newAdd1->isActivated());

    again->redo();
    EXPECT_EQ(reloaded, networkOf(edit));
    EXPECT_FALSE(newAdd1->isActivated());
    EXPECT_EQ(std::vector<SdfPath>(1, SdfPath("/Chain/Add1")), deactivated());
}

TEST_F(USDEditMaterialTest, AnEditOfAShaderGoneFromTheSceneIsReported)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stageOf(chainScene(false)), "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr oldShader = loadedNode(initial->getLoadedNodes(), "/Chain/Old");
    ASSERT_TRUE(in2Knob(oldShader) != nullptr);
    in2Knob(oldShader)->setValue(70.);

    const std::shared_ptr<MaterialLoadCommand> again = load(edit, stageOf(chainScene(true)), "/Chain", false, &report);
    ASSERT_TRUE(again != nullptr) << report.toString();
    EXPECT_TRUE(report.loaded);
    ASSERT_FALSE(report.droppedEdits.empty());
    EXPECT_NE(std::string::npos, joined(report.droppedEdits).find("/Chain/Old")) << joined(report.droppedEdits);
    EXPECT_NE(std::string::npos, report.toString().find("/Chain/Old"));
    EXPECT_FALSE(oldShader->isActivated());
}

TEST_F(USDEditMaterialTest, ARefusedLoadSaysWhyAndChangesNothing)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const UsdStageRefPtr stage = stageOf(chainScene(false));
    ASSERT_TRUE(stage);
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr add1 = loadedNode(initial->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(in2Knob(add1) != nullptr);
    in2Knob(add1)->setValue(20.);
    const std::string baseline = baselineOf(edit);
    const std::set<NodePtr> network = networkOf(edit);

    const auto expectRefused = [&](const UsdStageRefPtr& from, const std::string& path, const std::string& mentions) {
        MaterialLoadReport refused;
        EXPECT_TRUE(load(edit, from, path, true, &refused) == nullptr) << path;
        EXPECT_FALSE(refused.loaded) << path;
        EXPECT_FALSE(refused.message.empty()) << path;
        EXPECT_NE(std::string::npos, refused.message.find(mentions)) << path << ": " << refused.message;
        EXPECT_EQ(refused.toString(), effectOf(edit)->getLastLoadReport());
        EXPECT_EQ(baseline, baselineOf(edit)) << path;
        EXPECT_EQ(network, networkOf(edit)) << path;
        EXPECT_DOUBLE_EQ(20., in2Of(add1)) << path;
    };
    expectRefused(stage, "", std::string());
    expectRefused(stage, "/Missing", "/Missing");
    expectRefused(stage, "/Chain/Surface", "/Chain/Surface");
    expectRefused(stage, "/Inst/Inner", "/Inst");
    expectRefused(stage, "/Preview", "/Preview");

    // A payload the stage leaves unloaded.
    ASSERT_TRUE(_dir.isValid());
    const QString payloadPath = _dir.filePath(QString::fromUtf8("payload.usda"));
    QFile payloadFile(payloadPath);
    ASSERT_TRUE(payloadFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    payloadFile.write(chainScene(false).c_str());
    payloadFile.close();
    const QString rootPath = _dir.filePath(QString::fromUtf8("root.usda"));
    QFile rootFile(rootPath);
    ASSERT_TRUE(rootFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    rootFile.write("#usda 1.0\ndef Xform \"Asset\" (\n    payload = @./payload.usda@</Chain>\n)\n{\n}\n");
    rootFile.close();
    const UsdStageRefPtr unloaded = UsdStage::Open(rootPath.toStdString(), UsdStage::LoadNone);
    ASSERT_TRUE(unloaded);
    expectRefused(unloaded, "/Asset/Add1", "/Asset");
}

TEST_F(USDEditMaterialTest, AnotherMaterialOverEditsNeedsTheFlag)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const UsdStageRefPtr stage = stageOf(chainScene(false));
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr add1 = loadedNode(initial->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(in2Knob(add1) != nullptr);
    in2Knob(add1)->setValue(20.);
    const std::string baseline = baselineOf(edit);
    const std::set<NodePtr> network = networkOf(edit);

    EXPECT_TRUE(load(edit, stage, "/Other", false, &report) == nullptr);
    EXPECT_FALSE(report.loaded);
    EXPECT_TRUE(report.needsConfirmation);
    EXPECT_EQ(baseline, baselineOf(edit));
    EXPECT_EQ(network, networkOf(edit));

    const std::shared_ptr<MaterialLoadCommand> other = load(edit, stage, "/Other", true, &report);
    ASSERT_TRUE(other != nullptr) << report.toString();
    EXPECT_TRUE(report.loaded);
    EXPECT_EQ(std::string("/Other"), baselineMaterial(edit));
    EXPECT_FALSE(add1->isActivated());
    EXPECT_TRUE(loadedNode(other->getLoadedNodes(), "/Other/Surface") != nullptr);

    other->undo();
    EXPECT_EQ(baseline, baselineOf(edit));
    EXPECT_EQ(network, networkOf(edit));
    EXPECT_DOUBLE_EQ(20., in2Of(add1));
}

TEST_F(USDEditMaterialTest, ResetToSceneDropsEveryEditInOneUndoStep)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    const UsdStageRefPtr stage = stageOf(chainScene(false));
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr add1 = loadedNode(initial->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(in2Knob(add1) != nullptr);
    const double loadedValue = in2Of(add1);
    in2Knob(add1)->setValue(20.);

    const auto edits = [&edit, &stage]() {
        MaterialNetworkLoader::MaterialBaseline baseline;
        EXPECT_TRUE(MaterialNetworkLoader::MaterialBaseline::fromString(baselineOf(edit), &baseline));

        return MaterialEditAuthoring::gatherEdits(edit, baseline, stage, SceneLayerEdit());
    };
    EXPECT_FALSE(edits().isEmpty());
    const std::string baseline = baselineOf(edit);
    const std::set<NodePtr> network = networkOf(edit);

    MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Chain");
    EXPECT_TRUE(effect->prepareMaterialLoad(description, stage, false, &report, true) == nullptr);
    EXPECT_TRUE(report.needsConfirmation);
    EXPECT_EQ(network, networkOf(edit));

    const std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoad(description, stage, true, &report, true);
    ASSERT_TRUE(command != nullptr) << report.toString();
    report = effect->commitMaterialLoad(command, report, [](const UndoCommandPtr& pushed) { pushed->redo(); });
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_TRUE(edits().isEmpty());
    EXPECT_EQ(std::string("/Chain"), baselineMaterial(edit));
    EXPECT_FALSE(add1->isActivated());
    const NodePtr fresh = loadedNode(command->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(fresh != nullptr);
    EXPECT_DOUBLE_EQ(loadedValue, in2Of(fresh));
    const std::set<NodePtr> reset = networkOf(edit);

    command->undo();
    EXPECT_EQ(baseline, baselineOf(edit));
    EXPECT_EQ(network, networkOf(edit));
    EXPECT_TRUE(add1->isActivated());
    EXPECT_DOUBLE_EQ(20., in2Of(add1));
    EXPECT_FALSE(edits().isEmpty());

    command->redo();
    EXPECT_EQ(reset, networkOf(edit));
    EXPECT_TRUE(edits().isEmpty());
    EXPECT_FALSE(add1->isActivated());
}

TEST_F(USDEditMaterialTest, ResetToSceneWithNothingEditedNeedsNoConfirmation)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    const UsdStageRefPtr stage = stageOf(chainScene(false));
    const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Chain");

    MaterialLoadReport report;
    std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoad(description, stage, false, &report, true);
    ASSERT_TRUE(command != nullptr) << report.toString();
    report = effect->commitMaterialLoad(command, report, [](const UndoCommandPtr& pushed) { pushed->redo(); });
    ASSERT_TRUE(report.loaded) << report.toString();

    command = effect->prepareMaterialLoad(description, stage, false, &report, true);
    EXPECT_TRUE(command != nullptr) << report.toString();
    EXPECT_FALSE(report.needsConfirmation);
}

TEST_F(USDEditMaterialTest, TheGraphViewerOutlivesLoadsAndResetsAndIsNoEdit)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    const NodePtr viewer = effect->getGraphViewer();
    ASSERT_TRUE(viewer != nullptr);
    EXPECT_EQ(builderOutput(edit), viewer->getInput(0));

    const UsdStageRefPtr stage = stageOf(chainScene(false));
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> initial = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(initial != nullptr) << report.toString();
    const NodePtr add1 = loadedNode(initial->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(add1 != nullptr);
    ASSERT_TRUE(viewer->replaceInput(add1, 0));

    const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, "/Chain");
    const std::shared_ptr<MaterialLoadCommand> reset = effect->prepareMaterialLoad(description, stage, false, &report, true);
    ASSERT_TRUE(reset != nullptr) << report.toString();
    EXPECT_FALSE(report.needsConfirmation);
    report = effect->commitMaterialLoad(reset, report, [](const UndoCommandPtr& pushed) { pushed->redo(); });
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_TRUE(viewer->isActivated());
    EXPECT_EQ(viewer, effect->getGraphViewer());
    const NodePtr resetAdd1 = loadedNode(reset->getLoadedNodes(), "/Chain/Add1");
    ASSERT_TRUE(resetAdd1 != nullptr);
    EXPECT_EQ(resetAdd1, viewer->getInput(0));

    const std::shared_ptr<MaterialLoadCommand> again = load(edit, stage, "/Chain", false, &report);
    ASSERT_TRUE(again != nullptr) << report.toString();
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_TRUE(report.droppedEdits.empty()) << joined(report.droppedEdits);
    EXPECT_TRUE(viewer->isActivated());
    EXPECT_EQ(loadedNode(again->getLoadedNodes(), "/Chain/Add1"), viewer->getInput(0));
}

TEST_F(USDEditMaterialTest, LoadMaterialReadsTheInputScene)
{
    NodePtr edit = createEdit(getApp()->getProject());
    ASSERT_TRUE(edit != nullptr);
    const std::shared_ptr<USDEditMaterial> effect = effectOf(edit);
    materialPath(edit)->setValue("/Chain");

    MaterialLoadReport report = effect->loadMaterial(false);
    EXPECT_FALSE(report.loaded);
    EXPECT_FALSE(report.message.empty());
    const std::set<NodePtr> empty = networkOf(edit);

    _reader = readerOf("first.usda", chainScene(false));
    ASSERT_TRUE(_reader != nullptr);
    ASSERT_TRUE(edit->connectInput(_reader, 0));
    report = effect->loadMaterial(false);
    ASSERT_TRUE(report.loaded) << report.toString();
    EXPECT_GT(networkOf(edit).size(), empty.size());
    EXPECT_EQ(std::string("/Chain"), baselineMaterial(edit));

    materialPath(edit)->setValue("/Missing");
    const std::string baseline = baselineOf(edit);
    const std::set<NodePtr> network = networkOf(edit);
    report = effect->loadMaterial(true);
    EXPECT_FALSE(report.loaded);
    EXPECT_NE(std::string::npos, report.message.find("/Missing")) << report.message;
    EXPECT_EQ(baseline, baselineOf(edit));
    EXPECT_EQ(network, networkOf(edit));
}

TEST_F(USDEditMaterialTest, ASecondNodeLoadsTheFirstsEdits)
{
    _reader = readerOf("chain.usda", chainScene(false));
    NodePtr first = createEdit(getApp()->getProject());
    NodePtr second = createEdit(getApp()->getProject());
    ASSERT_TRUE(_reader && first && second);
    ASSERT_TRUE(first->connectInput(_reader, 0));
    ASSERT_TRUE(second->connectInput(first, 0));
    materialPath(first)->setValue("/Chain");
    materialPath(second)->setValue("/Chain");

    MaterialLoadReport report = effectOf(first)->loadMaterial(false);
    ASSERT_TRUE(report.loaded) << report.toString();
    NodePtr add1;
    for (const NodePtr& node : networkOf(first)) {
        const KnobIPtr source = node->getKnobByName(kMtlxShaderNodeParamSourcePrim);
        const KnobStringBasePtr text = std::dynamic_pointer_cast<KnobStringBase>(source);
        if (text && (text->getValue() == "/Chain/Add1")) {
            add1 = node;
        }
    }
    ASSERT_TRUE(in2Knob(add1) != nullptr);
    in2Knob(add1)->setValue(20.);

    report = effectOf(second)->loadMaterial(false);
    ASSERT_TRUE(report.loaded) << report.toString();
    MaterialNetworkLoader::MaterialBaseline baseline;
    ASSERT_TRUE(MaterialNetworkLoader::MaterialBaseline::fromString(baselineOf(second), &baseline));
    const MaterialNetworkLoader::BaselineEntry* value = baseline.findInput("/Chain/Add1", "in2");
    ASSERT_TRUE(value != nullptr);
    EXPECT_NE(std::string::npos, value->value.find("20")) << value->value;
}

TEST_F(USDEditMaterialTest, AnEditedShaderGoneFromTheSceneGivesOneMessageUntilItReturns)
{
    const NodePtr before = readerOf("before.usda", chainScene(false));
    const NodePtr after = readerOf("after.usda", chainScene(true));
    ASSERT_TRUE(before && after);
    NodePtr edit = loadedEdit(before, "/Chain", "/Chain/Old", 70.);
    ASSERT_TRUE(edit != nullptr);
    EXPECT_TRUE(renderedMessage(edit).isEmpty());

    ASSERT_TRUE(edit->replaceInput(after, 0));
    const QString message = renderedMessage(edit);
    EXPECT_EQ(1, countLines(message)) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Chain/Old"))) << message.toStdString();

    ASSERT_TRUE(edit->replaceInput(before, 0));
    EXPECT_TRUE(renderedMessage(edit).isEmpty());
}

TEST_F(USDEditMaterialTest, AMaterialGoneFromTheSceneGivesOneMessageUntilItReturns)
{
    const NodePtr before = readerOf("before.usda", chainScene(false));
    const NodePtr without = readerOf("without.usda", kAsset);
    ASSERT_TRUE(before && without);
    NodePtr edit = loadedEdit(before, "/Chain", "/Chain/Add1", 20.);
    ASSERT_TRUE(edit != nullptr);
    EXPECT_TRUE(renderedMessage(edit).isEmpty());

    ASSERT_TRUE(edit->replaceInput(without, 0));
    const QString message = renderedMessage(edit);
    EXPECT_EQ(1, countLines(message)) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Chain"))) << message.toStdString();
    ScenePayload payload;
    ScenePayload read;
    ASSERT_TRUE(evaluate(edit, &payload));
    ASSERT_TRUE(evaluate(without, &read));
    EXPECT_TRUE(read.isSameStack(payload));

    ASSERT_TRUE(edit->replaceInput(before, 0));
    EXPECT_TRUE(renderedMessage(edit).isEmpty());
}

TEST_F(USDEditMaterialTest, AMaterialInsideAnInstanceGivesOneMessageUntilItIsOutside)
{
    const NodePtr plain = readerOf("plain.usda", instancedScene(false));
    const NodePtr instanced = readerOf("instanced.usda", instancedScene(true));
    ASSERT_TRUE(plain && instanced);
    NodePtr edit = loadedEdit(plain, "/Inst/Chain", "/Inst/Chain/Add0", 4.);
    ASSERT_TRUE(edit != nullptr);
    EXPECT_TRUE(renderedMessage(edit).isEmpty());

    ASSERT_TRUE(edit->replaceInput(instanced, 0));
    const QString message = renderedMessage(edit);
    EXPECT_EQ(1, countLines(message)) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Inst/Chain"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("instance"))) << message.toStdString();

    ASSERT_TRUE(edit->replaceInput(plain, 0));
    EXPECT_TRUE(renderedMessage(edit).isEmpty());
}

TEST_F(USDEditMaterialTest, ANativeRendererOutputGivesOneMessageNamingTheRenderer)
{
    const NodePtr plain = readerOf("plain.usda", "#usda 1.0\n" + materialAt("/Chain", std::string()));
    const NodePtr native = readerOf("native.usda", "#usda 1.0\n" + materialAt("/Chain", "    token outputs:cycles:surface.connect = </Chain/Surface.outputs:out>\n"));
    const NodePtr unconnected = readerOf("unconnected.usda", "#usda 1.0\n" + materialAt("/Chain", "    token outputs:cycles:surface\n"));
    ASSERT_TRUE(plain && native && unconnected);
    NodePtr edit = loadedEdit(plain, "/Chain", "/Chain/Add0", 4.);
    ASSERT_TRUE(edit != nullptr);
    EXPECT_TRUE(renderedMessage(edit).isEmpty());

    ASSERT_TRUE(edit->replaceInput(native, 0));
    const QString message = renderedMessage(edit);
    EXPECT_EQ(1, countLines(message)) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Chain"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("cycles"))) << message.toStdString();

    ASSERT_TRUE(edit->replaceInput(unconnected, 0));
    EXPECT_TRUE(renderedMessage(edit).isEmpty()) << renderedMessage(edit).toStdString();

    ASSERT_TRUE(edit->replaceInput(plain, 0));
    EXPECT_TRUE(renderedMessage(edit).isEmpty());
}

TEST_F(USDEditMaterialTest, AChangedMaterialPathGivesOneMessageUntilItIsRestored)
{
    const NodePtr scene = readerOf("chain.usda", chainScene(false));
    ASSERT_TRUE(scene != nullptr);
    NodePtr edit = loadedEdit(scene, "/Chain", "/Chain/Add1", 20.);
    ASSERT_TRUE(edit != nullptr);
    EXPECT_TRUE(renderedMessage(edit).isEmpty());

    materialPath(edit)->setValue("/Other");
    const QString message = renderedMessage(edit);
    EXPECT_EQ(1, countLines(message)) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Chain"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Other"))) << message.toStdString();
    EXPECT_EQ(std::string("/Chain"), baselineMaterial(edit));

    materialPath(edit)->setValue("/Chain");
    EXPECT_TRUE(renderedMessage(edit).isEmpty());
}
