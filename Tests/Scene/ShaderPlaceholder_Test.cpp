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
#include <string>
#include <utility>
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
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kMaterialPath = "/Wood";
const char* const kExistingPrim = "/Library/Existing";

class ShaderPlaceholderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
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

    static ShaderPlaceholder* placeholderOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ShaderPlaceholder*>(node->getEffectInstance().get()) : nullptr;
    }

    static std::vector<OutputPortDescriptor> outputsOf(const std::vector<std::pair<std::string, std::string>>& named)
    {
        std::vector<OutputPortDescriptor> outputs;

        for (const std::pair<std::string, std::string>& entry : named) {
            OutputPortDescriptor output;
            output.name = entry.first;
            output.type = entry.second;
            outputs.push_back(output);
        }

        return outputs;
    }

    NodePtr createPlaceholder()
    {
        NodePtr node = createShaderNode(getApp(), PLUGINID_NATRON_SHADERPLACEHOLDER, _graph);
        ShaderPlaceholder* placeholder = placeholderOf(node);

        EXPECT_TRUE(placeholder != nullptr);
        if (placeholder) {
            placeholder->setPlaceholderShape(kExistingPrim, "ND_custom_vendor_shader", outputsOf({ { "out", "color3" }, { "mask", "float" } }));
        }

        return node;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

TEST_F(ShaderPlaceholderTest, HasOneOutputPerOutputOfThePrimAndNoInputs)
{
    const NodePtr node = createPlaceholder();
    ShaderPlaceholder* placeholder = placeholderOf(node);
    ASSERT_TRUE(placeholder != nullptr);

    EXPECT_EQ(0, node->getNInputs());
    EXPECT_EQ(std::string(kExistingPrim), placeholder->getPrimPath());
    EXPECT_EQ(std::string("ND_custom_vendor_shader"), placeholder->getPlaceholderShaderId());
    const std::vector<OutputPortDescriptor>& outputs = placeholder->getOutputPorts();
    ASSERT_EQ(2u, outputs.size());
    EXPECT_EQ(std::string("out"), outputs[0].name);
    EXPECT_EQ(std::string("color3"), outputs[0].type);
    EXPECT_EQ(PortTypeClass::Color, outputs[0].typeClass);
    EXPECT_EQ(std::string("mask"), outputs[1].name);
    EXPECT_EQ(std::string("float"), outputs[1].type);
}

TEST_F(ShaderPlaceholderTest, OutputsSurviveSaveAndLoad)
{
    NodePtr node = createPlaceholder();
    ASSERT_TRUE(placeholderOf(node) != nullptr);
    const std::string name = node->getFullyQualifiedName();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("shaderplaceholder.ntpz"), &yaml));
    node.reset();
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("shaderplaceholder.ntpz")));
    const NodePtr loaded = app->getNodeByFullySpecifiedName(name);
    ShaderPlaceholder* placeholder = placeholderOf(loaded);
    ASSERT_TRUE(placeholder != nullptr);
    EXPECT_EQ(std::string(kExistingPrim), placeholder->getPrimPath());
    EXPECT_EQ(std::string("ND_custom_vendor_shader"), placeholder->getPlaceholderShaderId());
    const std::vector<OutputPortDescriptor>& outputs = placeholder->getOutputPorts();
    ASSERT_EQ(2u, outputs.size());
    EXPECT_EQ(std::string("out"), outputs[0].name);
    EXPECT_EQ(std::string("color3"), outputs[0].type);
    EXPECT_EQ(std::string("mask"), outputs[1].name);
    EXPECT_EQ(std::string("float"), outputs[1].type);
}

TEST_F(ShaderPlaceholderTest, AShaderConnectedToItAuthorsTheConnectionAndNothingUnderThePrim)
{
    const NodePtr placeholder = createPlaceholder();
    const NodePtr surface = createShaderNode(getApp(), mtlxPluginId(std::string(), "open_pbr_surface"), _graph);
    ASSERT_TRUE(placeholder && surface && _output);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_color"));
    ASSERT_TRUE(connectShaderPort(placeholder, surface, "base_color", "out"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    const SdfPath existing(kExistingPrim);
    UsdShadeShader existingShader = UsdShadeShader::Define(stage, existing);
    ASSERT_TRUE(bool(existingShader.CreateOutput(TfToken("out"), SdfValueTypeNames->Color3f)));
    ASSERT_TRUE(bool(existingShader.CreateOutput(TfToken("mask"), SdfValueTypeNames->Float)));
    const SdfLayerHandle layer = stage->GetRootLayer();
    const std::size_t propertiesBefore = layer->GetPrimAtPath(existing)->GetProperties().size();
    const std::size_t childrenBefore = layer->GetPrimAtPath(existing)->GetNameChildren().size();

    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(ShaderAuthoring::authorShaderNetwork(_output, stage, SdfPath(kMaterialPath), nullptr, ShaderAuthoring::InputTextures(), &warnings, &error)) << error;

    const SdfPath surfacePath = SdfPath(kMaterialPath).AppendChild(TfToken(kShaderTargetMaterialX)).AppendChild(TfToken(surface->getScriptName()));
    const UsdShadeShader authored(stage->GetPrimAtPath(surfacePath));
    ASSERT_TRUE(bool(authored));
    const UsdShadeInput baseColor = authored.GetInput(TfToken("base_color"));
    ASSERT_TRUE(bool(baseColor));
    UsdShadeConnectableAPI source;
    TfToken sourceName;
    UsdShadeAttributeType sourceType;
    ASSERT_TRUE(UsdShadeConnectableAPI::GetConnectedSource(baseColor, &source, &sourceName, &sourceType));
    EXPECT_EQ(existing, source.GetPath());
    EXPECT_EQ(TfToken("out"), sourceName);
    EXPECT_EQ(UsdShadeAttributeType::Output, sourceType);
    SdfPathVector connections;
    ASSERT_TRUE(baseColor.GetAttr().GetConnections(&connections));
    ASSERT_EQ(1u, connections.size());
    EXPECT_EQ(existing.AppendProperty(TfToken("outputs:out")), connections[0]);

    EXPECT_EQ(propertiesBefore, layer->GetPrimAtPath(existing)->GetProperties().size());
    EXPECT_EQ(childrenBefore, layer->GetPrimAtPath(existing)->GetNameChildren().size());
    EXPECT_FALSE(bool(stage->GetPrimAtPath(SdfPath(kMaterialPath).AppendChild(TfToken(kShaderTargetMaterialX)).AppendChild(TfToken(placeholder->getScriptName())))));
}

TEST_F(ShaderPlaceholderTest, AnOutputMissingFromTheStageIsNotAuthored)
{
    const NodePtr placeholder = createPlaceholder();
    const NodePtr surface = createShaderNode(getApp(), mtlxPluginId(std::string(), "open_pbr_surface"), _graph);
    ASSERT_TRUE(placeholder && surface && _output);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_color"));
    ASSERT_TRUE(connectShaderPort(placeholder, surface, "base_color", "out"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(bool(stage));
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(ShaderAuthoring::authorShaderNetwork(_output, stage, SdfPath(kMaterialPath), nullptr, ShaderAuthoring::InputTextures(), &warnings, &error)) << error;

    EXPECT_FALSE(bool(stage->GetPrimAtPath(SdfPath(kExistingPrim))));
    EXPECT_FALSE(warnings.empty());
}

TEST_F(ShaderPlaceholderTest, IsNotOfferedInTheBuildersMenuYetTheBuilderTakesIt)
{
    const std::vector<std::pair<std::string, std::vector<std::string>>> menu = NetworkBuilder::networkMenuPlugins();
    EXPECT_FALSE(std::any_of(menu.begin(), menu.end(), [](const std::pair<std::string, std::vector<std::string>>& entry) {
        return entry.first == PLUGINID_NATRON_SHADERPLACEHOLDER;
    }));
    EXPECT_TRUE(std::any_of(menu.begin(), menu.end(), [](const std::pair<std::string, std::vector<std::string>>& entry) {
        return entry.first == PLUGINID_NATRON_SHADEROUTPUT;
    }));

    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_graph.get());
    ASSERT_TRUE(builder != nullptr);
    EXPECT_TRUE(builder->acceptsPlugin(PLUGINID_NATRON_SHADERPLACEHOLDER));
}
} // namespace
