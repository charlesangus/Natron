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

#include <string>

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
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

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
