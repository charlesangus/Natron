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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Scene/ShaderNodeTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kPrincipledVolume = "cycles_principled_volume";
const char* const kImageTexture = "cycles_image_texture";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kImageMap = "ImageMap";

class ShaderOutputTest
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
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& id)
    {
        return createShaderNode(getApp(), id, _graph);
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

} // namespace

TEST_F(ShaderOutputTest, HasOneTerminalPortPerRendererOutputAndNoOutputs)
{
    ASSERT_TRUE(bool(_output));
    NetworkNode* output = shaderEffect(_output);
    ASSERT_TRUE(output != nullptr);
    const std::vector<std::string> expected = {
        "cycles_surface",
        "cycles_displacement",
        "cycles_volume",
        "moonray_surface",
        "moonray_displacement",
        "moonray_volume",
        "mtlx_surface",
        "mtlx_displacement",
        "mtlx_volume",
        "preview_surface",
    };
    EXPECT_EQ(expected, output->getPorts());
    EXPECT_TRUE(output->getOutputPorts().empty());
    EXPECT_FALSE(output->isUserDeletable());
    EXPECT_TRUE(shaderEffect(create(kPrincipledBsdf))->isUserDeletable());
}

TEST_F(ShaderOutputTest, SurfaceTerminalsTakeTheirRenderersSurfaceShadersOnly)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr texture = create(kImageTexture);
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr map = create(kImageMap);
    ASSERT_TRUE(_output && bsdf && texture && dwa && map);

    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(bsdf, _output, "cycles_surface"));
    EXPECT_EQ(NetworkNode::eConnectionNoCommonTarget, checkShaderConnection(dwa, _output, "cycles_surface"));
    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, checkShaderConnection(texture, _output, "cycles_surface"));

    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(dwa, _output, "moonray_surface"));
    EXPECT_EQ(NetworkNode::eConnectionNoCommonTarget, checkShaderConnection(bsdf, _output, "moonray_surface"));
    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, checkShaderConnection(map, _output, "moonray_surface"));

    EXPECT_FALSE(connectShaderPort(dwa, _output, "cycles_surface"));
    EXPECT_FALSE(connectShaderPort(map, _output, "moonray_surface"));
    EXPECT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    EXPECT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    EXPECT_EQ(bsdf, portInput(_output, "cycles_surface"));
    EXPECT_EQ(dwa, portInput(_output, "moonray_surface"));
}

TEST_F(ShaderOutputTest, ASecondOutputIsRefusedAndAnotherBuilderHasItsOwn)
{
    ASSERT_TRUE(bool(_output));
    NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(_builder->getEffectInstance().get());
    ASSERT_TRUE(builder != nullptr);
    EXPECT_EQ(_output, builder->getResultNode());

    EXPECT_FALSE(bool(create(PLUGINID_NATRON_SHADEROUTPUT)));
    EXPECT_TRUE(bool(create(kPrincipledBsdf)));

    NodePtr other = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    ASSERT_TRUE(bool(other));
    const NodePtr otherOutput = builderOutput(other);
    EXPECT_TRUE(bool(otherOutput));
    EXPECT_NE(_output, otherOutput);
    EXPECT_FALSE(bool(createShaderNode(getApp(), PLUGINID_NATRON_SHADEROUTPUT, builderGraph(other))));
}

TEST_F(ShaderOutputTest, ASaveAndLoadKeepsTheTerminalsAndTheirConnections)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr volume = create(kPrincipledVolume);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && bsdf && volume && dwa);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(volume, _output, "cycles_volume"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));

    const std::vector<std::string> ports = shaderEffect(_output)->getPorts();
    const std::string outputName = _output->getFullyQualifiedName();
    const std::string bsdfName = bsdf->getFullyQualifiedName();
    const std::string volumeName = volume->getFullyQualifiedName();
    const std::string dwaName = dwa->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("output.ntpz"), &yaml));

    bsdf.reset();
    volume.reset();
    dwa.reset();
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("output.ntpz")));
    NodePtr output = project->getNodeByFullySpecifiedName(outputName);
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(std::string(PLUGINID_NATRON_SHADEROUTPUT), output->getPluginID());
    ASSERT_TRUE(shaderEffect(output) != nullptr);
    EXPECT_EQ(ports, shaderEffect(output)->getPorts());
    EXPECT_EQ(project->getNodeByFullySpecifiedName(bsdfName), portInput(output, "cycles_surface"));
    EXPECT_EQ(project->getNodeByFullySpecifiedName(volumeName), portInput(output, "cycles_volume"));
    EXPECT_EQ(project->getNodeByFullySpecifiedName(dwaName), portInput(output, "moonray_surface"));
    EXPECT_FALSE(bool(portInput(output, "cycles_displacement")));
    EXPECT_FALSE(bool(portInput(output, "moonray_volume")));
}
