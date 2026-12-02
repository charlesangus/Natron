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
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kImageTexture = "cycles_image_texture";

// Every node the downstream walk of an edit of start reaches, start excluded.
std::vector<NodePtr>
downstreamOf(const NodePtr& start)
{
    std::vector<NodePtr> reached;
    std::vector<NodePtr> pending;
    start->appendOutputsWithGroupRedirection(&pending);
    while (!pending.empty()) {
        NodePtr node = pending.back();
        pending.pop_back();
        if ((node == start) || (std::find(reached.begin(), reached.end(), node) != reached.end())) {
            continue;
        }
        reached.push_back(node);
        node->appendOutputsWithGroupRedirection(&pending);
    }

    return reached;
}

bool
contains(const std::vector<NodePtr>& nodes,
         const NodePtr& node)
{
    return std::find(nodes.begin(), nodes.end(), node) != nodes.end();
}

bool
contains(const NodesList& nodes,
         const NodePtr& node)
{
    return std::find(nodes.begin(), nodes.end(), node) != nodes.end();
}

class USDMaterialBuilderHashTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        _bsdf = createShaderNode(getApp(), kPrincipledBsdf, _graph);
        _connected = _output && _bsdf && connectShaderPort(_bsdf, _output, "cycles_surface");
        NetworkNode* bsdf = shaderEffect(_bsdf);
        _roughness = bsdf ? std::dynamic_pointer_cast<KnobDouble>(bsdf->getAttributeKnob("roughness")) : KnobDoublePtr();
        KnobStringBase* primPath = _builder ? dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get()) : nullptr;
        if (primPath) {
            primPath->setValue(std::string("/Wood"));
        }
    }

    virtual void TearDown() OVERRIDE
    {
        _roughness.reset();
        _bsdf.reset();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    bool isFrameVarying() const
    {
        const NodeMetadataConstPtr metadata = _builder->getEffectInstance()->getTimeInvariantMetadata();

        return metadata && metadata->getIsFrameVarying();
    }

    // The bsdf's roughness as the material authors it at frame.
    float authoredRoughness(double frame)
    {
        ScenePayload payload;
        std::string error;
        float value = -1.f;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error))
            << error;
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        if (!stage) {
            return value;
        }
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
        const PXR_NS::UsdShadeShader surface = material ? material.ComputeSurfaceSource({ PXR_NS::TfToken("cycles") }) : PXR_NS::UsdShadeShader();
        EXPECT_TRUE(bool(surface));
        if (surface) {
            surface.GetInput(PXR_NS::TfToken("roughness")).Get(&value, PXR_NS::UsdTimeCode(frame));
        }

        return value;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _bsdf;
    bool _connected = false;
    KnobDoublePtr _roughness;
};

} // namespace

TEST_F(USDMaterialBuilderHashTest, AnInnerKnobEditChangesTheHashAndAMoveDoesNot)
{
    ASSERT_TRUE(_connected && _roughness);
    const U64 before = _builder->getContentHash();

    _bsdf->setPosition(400., 300.);
    ASSERT_TRUE(bool(createShaderNode(getApp(), PLUGINID_NATRON_BACKDROP, _graph)));
    EXPECT_EQ(before, _builder->getContentHash());

    _roughness->setValue(0.8);
    const U64 edited = _builder->getContentHash();
    EXPECT_NE(before, edited);

    ASSERT_TRUE(connectShaderPort(createShaderNode(getApp(), kPrincipledBsdf, _graph), _output, "cycles_surface"));
    EXPECT_NE(edited, _builder->getContentHash());
}

TEST_F(USDMaterialBuilderHashTest, AnAnimatedInnerKnobMakesTheMaterialVaryWithTheFrame)
{
    ASSERT_TRUE(_connected && _roughness);
    _roughness->setValue(0.4);
    EXPECT_FALSE(isFrameVarying());
    EXPECT_FLOAT_EQ(authoredRoughness(1.), authoredRoughness(10.));

    _roughness->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    _roughness->setValueAtTime(10., 0.9, ViewSpec::all(), 0);
    EXPECT_TRUE(isFrameVarying());
    EXPECT_FLOAT_EQ(0.2f, authoredRoughness(1.));
    EXPECT_FLOAT_EQ(0.9f, authoredRoughness(10.));
}

TEST_F(USDMaterialBuilderHashTest, APlainGroupStaysAPassThroughAndTheBuilderDoesNot)
{
    NodePtr group = createNode(QString::fromUtf8(PLUGINID_NATRON_GROUP));
    ASSERT_TRUE(group && _builder);
    EXPECT_TRUE(group->isPassThroughGroup() != nullptr);
    EXPECT_TRUE(group->isEffectGroup() != nullptr);
    EXPECT_TRUE(_builder->isEffectGroup() != nullptr);
    EXPECT_TRUE(_builder->isPassThroughGroup() == nullptr);
}

TEST_F(USDMaterialBuilderHashTest, AnEditAboveTheBuilderChangesTheHashOfTheNodeItsInputFeeds)
{
    ASSERT_TRUE(_connected);
    NodePtr texture = createShaderNode(getApp(), kImageTexture, _graph);
    NodePtr input = createShaderNode(getApp(), PLUGINID_NATRON_INPUT, _graph);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(texture && input && constant);
    ASSERT_TRUE(shaderEffect(texture)->showPort("filename"));
    ASSERT_TRUE(connectShaderPort(input, texture, "filename"));
    ASSERT_TRUE(_builder->connectInput(constant, 0));
    KnobColorPtr color = std::dynamic_pointer_cast<KnobColor>(constant->getKnobByName(kConstantParamColor));
    ASSERT_TRUE(bool(color));

    const U64 textureBefore = texture->getContentHash();
    const U64 builderBefore = _builder->getContentHash();
    color->setValue(0.25, ViewSpec::all(), 0);
    EXPECT_NE(builderBefore, _builder->getContentHash());
    EXPECT_NE(textureBefore, texture->getContentHash());
}

TEST_F(USDMaterialBuilderHashTest, AnEditInsideTheBuilderReachesTheBuilderAndTheNodesBelowIt)
{
    ASSERT_TRUE(_connected && _roughness);
    NodePtr below = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(below));
    ASSERT_TRUE(below->connectInput(_builder, 0));

    EXPECT_EQ(_builder, _output->getBuilderOfResultNode());
    EXPECT_FALSE(bool(_bsdf->getBuilderOfResultNode()));
    NodesList outputs;
    _output->getOutputsWithGroupRedirection(outputs);
    EXPECT_TRUE(contains(outputs, _builder));

    const std::vector<NodePtr> reached = downstreamOf(_bsdf);
    EXPECT_TRUE(contains(reached, _output));
    EXPECT_TRUE(contains(reached, _builder));
    EXPECT_TRUE(contains(reached, below));

    const U64 before = below->getContentHash();
    _roughness->setValue(0.8);
    EXPECT_NE(before, below->getContentHash());
}

TEST_F(USDMaterialBuilderHashTest, AWalkFromOutsideTheBuilderNeverEntersIt)
{
    ASSERT_TRUE(_connected);
    NodePtr below = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(bool(below));
    ASSERT_TRUE(below->connectInput(_builder, 0));

    const std::vector<NodePtr> reached = downstreamOf(_builder);
    EXPECT_TRUE(contains(reached, below));
    EXPECT_FALSE(contains(reached, _output));
    EXPECT_FALSE(contains(reached, _bsdf));
    EXPECT_FALSE(contains(downstreamOf(below), _output));
}

TEST_F(USDMaterialBuilderHashTest, APlainGroupsInteriorReachesWhatFollowsTheGroupButNotTheGroup)
{
    NodePtr group = createNode(QString::fromUtf8(PLUGINID_NATRON_GROUP));
    ASSERT_TRUE(bool(group));
    NodeGroup* isGroup = group->isEffectGroup();
    ASSERT_TRUE(isGroup != nullptr);
    NodePtr groupOutput = isGroup->getOutputNode(false);
    NodePtr inner = createShaderNode(getApp(), PLUGINID_NATRON_DOT, builderGraph(group));
    NodePtr after = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(groupOutput && inner && after);
    ASSERT_TRUE(groupOutput->replaceInput(inner, 0));
    ASSERT_TRUE(after->connectInput(group, 0));

    EXPECT_FALSE(bool(inner->getBuilderOfResultNode()));
    EXPECT_FALSE(bool(groupOutput->getBuilderOfResultNode()));
    const std::vector<NodePtr> reached = downstreamOf(inner);
    EXPECT_TRUE(contains(reached, groupOutput));
    EXPECT_TRUE(contains(reached, after));
    EXPECT_FALSE(contains(reached, group));
}
