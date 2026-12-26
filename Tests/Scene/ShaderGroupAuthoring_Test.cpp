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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <memory>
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
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kMaterialPath = "/Wood";

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

// The prims input is connected to, as paths of their attributes.
SdfPathVector
connectionsOf(const UsdShadeInput& input)
{
    SdfPathVector paths;

    if (input) {
        (void)input.GetAttr().GetConnections(&paths);
    }

    return paths;
}

SdfPathVector
connectionsOf(const UsdShadeOutput& output)
{
    SdfPathVector paths;

    if (output) {
        (void)output.GetAttr().GetConnections(&paths);
    }

    return paths;
}

// Two nested Groups, the outer one in the builder's graph, each with a color3 Group Input named
// tint and a surfaceshader Group Output named out; an open_pbr_surface in the inner one goes out
// through both onto the MaterialX surface terminal.
struct NestedGroups {
    NodePtr outer;
    NodePtr outerInput;
    NodePtr outerOutput;
    NodePtr inner;
    NodePtr innerInput;
    NodePtr innerOutput;
    NodePtr surface;
};

class ShaderGroupAuthoringTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        KnobStringBase* primPath = _builder ? dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get()) : nullptr;
        if (primPath) {
            primPath->setValue(std::string(kMaterialPath));
        }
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

    static NodeCollectionPtr collectionOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
    }

    static ShaderGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ShaderGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    static NodePtr onlyNodeOf(const NodePtr& group,
                              const std::string& pluginId)
    {
        NodePtr found;
        const NodeCollectionPtr collection = collectionOf(group);
        if (!collection) {
            return found;
        }
        for (const NodePtr& node : collection->getNodes()) {
            if (node->getPluginID() == pluginId) {
                if (found) {
                    return NodePtr();
                }
                found = node;
            }
        }

        return found;
    }

    static void setPortName(const NodePtr& node,
                            const std::string& name)
    {
        const KnobStringPtr knob = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kShaderGroupParamPortName)) : KnobStringPtr();
        ASSERT_TRUE(bool(knob));
        knob->setValue(name);
    }

    static void setType(const NodePtr& node,
                        const std::string& id)
    {
        const KnobChoicePtr knob = node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kShaderGroupParamType)) : KnobChoicePtr();
        ASSERT_TRUE(bool(knob));
        const int index = shaderGroupPortTypeIndex(id);
        ASSERT_GE(index, 0) << id;
        knob->setValue(index);
    }

    NodePtr createIn(const NodeCollectionPtr& collection,
                     const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, collection);
    }

    // A MaterialX node of node name node in collection, set by hand to type when type is not empty.
    NodePtr createMtlx(const NodeCollectionPtr& collection,
                       const std::string& node,
                       const std::string& type = std::string())
    {
        NodePtr created = createIn(collection, mtlxPluginId(std::string(), node));
        if (!created || type.empty()) {
            return created;
        }
        MtlxShaderNode* effect = dynamic_cast<MtlxShaderNode*>(created->getEffectInstance().get());
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }

        return NodePtr();
    }

    /**
     * @brief A Group in collection whose Group Input, named input, has type inputType and whose
     * Group Output, left unconnected inside, has type outputType.
     **/
    NodePtr createGroup(const NodeCollectionPtr& collection,
                        const std::string& input,
                        const std::string& inputType,
                        const std::string& outputType,
                        NodePtr* groupInput,
                        NodePtr* groupOutput)
    {
        NodePtr group = createIn(collection, PLUGINID_NATRON_SHADERGROUP);
        *groupInput = onlyNodeOf(group, PLUGINID_NATRON_SHADERGROUPINPUT);
        *groupOutput = onlyNodeOf(group, PLUGINID_NATRON_SHADERGROUPOUTPUT);
        if (!group || !*groupInput || !*groupOutput) {
            return NodePtr();
        }
        (void)(*groupOutput)->disconnectInput(0);
        setPortName(*groupInput, input);
        setType(*groupInput, inputType);
        setType(*groupOutput, outputType);

        return group;
    }

    void buildNestedGroups(NestedGroups* groups)
    {
        groups->outer = createGroup(_graph, "tint", "color3", "surfaceshader", &groups->outerInput, &groups->outerOutput);
        ASSERT_TRUE(bool(groups->outer));
        groups->inner = createGroup(collectionOf(groups->outer), "tint", "color3", "surfaceshader", &groups->innerInput, &groups->innerOutput);
        ASSERT_TRUE(bool(groups->inner));
        groups->surface = createMtlx(collectionOf(groups->inner), "open_pbr_surface");
        ASSERT_TRUE(_output && groups->surface);
        ASSERT_TRUE(shaderEffect(groups->surface)->showPort("base_color"));
        ASSERT_TRUE(connectShaderPort(groups->surface, groups->innerOutput, kShaderGroupValuePort));
        ASSERT_TRUE(connectShaderPort(groups->inner, groups->outerOutput, kShaderGroupValuePort, "out"));
        ASSERT_TRUE(connectShaderPort(groups->outer, _output, "mtlx_surface", "out"));
    }

    UsdStageRefPtr compose(double frame = 1.)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    bool isFrameVarying() const
    {
        const NodeMetadataConstPtr metadata = _builder->getEffectInstance()->getTimeInvariantMetadata();

        return metadata && metadata->getIsFrameVarying();
    }

    // The surface's base_metalness as the material authors it at frame.
    float authoredMetalness(const NestedGroups& groups,
                            double frame)
    {
        float value = -1.f;
        const UsdStageRefPtr stage = compose(frame);
        const UsdShadeShader surface = stage ? UsdShadeShader(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner, groups.surface })))
                                             : UsdShadeShader();
        EXPECT_TRUE(bool(surface));
        if (surface) {
            (void)surface.GetInput(TfToken("base_metalness")).Get(&value, UsdTimeCode(frame));
        }

        return value;
    }

    static SdfPath pathOf(const std::string& target,
                          const std::vector<NodePtr>& nodes)
    {
        SdfPath path = SdfPath(kMaterialPath).AppendChild(TfToken(target));
        for (const NodePtr& node : nodes) {
            path = path.AppendChild(TfToken(node->getScriptName()));
        }

        return path;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

TEST_F(ShaderGroupAuthoringTest, NestedGroupsAreNodeGraphsTheSurfaceResolvesThrough)
{
    NestedGroups groups;
    buildNestedGroups(&groups);
    ASSERT_TRUE(bool(groups.surface));
    ASSERT_TRUE(connectShaderPort(groups.innerInput, groups.surface, "base_color"));
    ASSERT_TRUE(groupOf(groups.inner)->connectPort(0, groups.outerInput, std::string()));
    const KnobColorPtr tint = std::dynamic_pointer_cast<KnobColor>(groupOf(groups.outer)->getInputControl(0));
    ASSERT_TRUE(tint != nullptr);
    tint->setValue(0.3, ViewSpec::all(), 0);
    tint->setValue(0.5, ViewSpec::all(), 1);
    tint->setValue(0.7, ViewSpec::all(), 2);
    NodePtr unreached = createMtlx(collectionOf(groups.inner), "constant", "color3");
    ASSERT_TRUE(unreached != nullptr);

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const SdfPath outerPath = pathOf(kShaderTargetMaterialX, { groups.outer });
    const SdfPath innerPath = pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner });
    const SdfPath surfacePath = pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner, groups.surface });
    const UsdShadeNodeGraph outer(stage->GetPrimAtPath(outerPath));
    const UsdShadeNodeGraph inner(stage->GetPrimAtPath(innerPath));
    const UsdShadeShader surface(stage->GetPrimAtPath(surfacePath));
    ASSERT_TRUE(outer && inner && surface);
    EXPECT_EQ(TfToken("NodeGraph"), outer.GetPrim().GetTypeName());
    EXPECT_EQ(TfToken("NodeGraph"), inner.GetPrim().GetTypeName());
    EXPECT_EQ(TfToken("Shader"), surface.GetPrim().GetTypeName());
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { groups.surface })));

    EXPECT_EQ(SdfPathVector { innerPath.AppendProperty(TfToken("outputs:out")) }, connectionsOf(outer.GetOutput(TfToken("out"))));
    const SdfPath surfaceOutput = connectionsOf(inner.GetOutput(TfToken("out"))).empty() ? SdfPath() : connectionsOf(inner.GetOutput(TfToken("out"))).front();
    EXPECT_EQ(surfacePath, surfaceOutput.GetPrimPath());
    EXPECT_EQ(SdfPathVector { outerPath.AppendProperty(TfToken("inputs:tint")) }, connectionsOf(inner.GetInput(TfToken("tint"))));
    EXPECT_EQ(SdfPathVector { innerPath.AppendProperty(TfToken("inputs:tint")) }, connectionsOf(surface.GetInput(TfToken("base_color"))));
    GfVec3f colour;
    ASSERT_TRUE(outer.GetInput(TfToken("tint")).Get(&colour, UsdTimeCode(1.)));
    EXPECT_EQ(GfVec3f(0.3f, 0.5f, 0.7f), colour);

    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(surfacePath, material.ComputeSurfaceSource(TfToken(kShaderTargetMaterialX)).GetPath());
    const UsdShadeAttributeVector producers = surface.GetInput(TfToken("base_color")).GetValueProducingAttributes();
    ASSERT_EQ(1u, producers.size());
    EXPECT_EQ(outerPath.AppendProperty(TfToken("inputs:tint")), producers.front().GetPath());

    EXPECT_FALSE(stage->GetPrimAtPath(innerPath.AppendChild(TfToken(unreached->getScriptName()))));
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { unreached })));
}

TEST_F(ShaderGroupAuthoringTest, AnUnconnectedBsdfGroupInputLeavesWhatItFeedsUnauthored)
{
    NodePtr input;
    NodePtr output;
    NodePtr group = createGroup(_graph, "shading", "BSDF", "surfaceshader", &input, &output);
    ASSERT_TRUE(group != nullptr);
    NodePtr surface = createMtlx(collectionOf(group), "surface");
    ASSERT_TRUE(surface != nullptr);
    (void)shaderEffect(surface)->showPort("bsdf");
    ASSERT_TRUE(connectShaderPort(input, surface, "bsdf"));
    ASSERT_TRUE(connectShaderPort(surface, output, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(group, _output, "mtlx_surface", "out"));

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const UsdShadeNodeGraph graph(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group })));
    const UsdShadeShader shader(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group, surface })));
    ASSERT_TRUE(graph && shader);
    EXPECT_FALSE(bool(graph.GetInput(TfToken("shading"))));
    EXPECT_FALSE(bool(shader.GetInput(TfToken("bsdf"))));
}

TEST_F(ShaderGroupAuthoringTest, AGroupOutputWithNothingInsideLeavesWhatReadsItUnauthored)
{
    NodePtr input;
    NodePtr output;
    NodePtr group = createGroup(_graph, "in", "float", "surfaceshader", &input, &output);
    ASSERT_TRUE(group != nullptr);
    ASSERT_TRUE(connectShaderPort(group, _output, "mtlx_surface", "out"));

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group })));
    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
    ASSERT_TRUE(bool(material));
    EXPECT_FALSE(bool(material.ComputeSurfaceSource(TfToken(kShaderTargetMaterialX))));
}

TEST_F(ShaderGroupAuthoringTest, AShaderInsideAGroupAndOneOutsideMayShareAName)
{
    NodePtr input;
    NodePtr output;
    NodePtr group = createGroup(_graph, "in", "float", "color3", &input, &output);
    ASSERT_TRUE(group != nullptr);
    NodePtr surface = createMtlx(_graph, "open_pbr_surface");
    NodePtr outside = createMtlx(_graph, "constant", "color3");
    NodePtr inside = createMtlx(collectionOf(group), "constant", "color3");
    ASSERT_TRUE(surface && outside && inside);
    outside->setScriptName("tint");
    inside->setScriptName("tint");
    ASSERT_EQ(outside->getScriptName(), inside->getScriptName());
    const KnobColorPtr outsideValue = attributeKnob<KnobColor>(outside, "value");
    const KnobColorPtr insideValue = attributeKnob<KnobColor>(inside, "value");
    ASSERT_TRUE(outsideValue && insideValue);
    outsideValue->setValue(0.1, ViewSpec::all(), 0);
    insideValue->setValue(0.9, ViewSpec::all(), 0);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_color"));
    ASSERT_TRUE(shaderEffect(surface)->showPort("specular_color"));
    ASSERT_TRUE(connectShaderPort(inside, output, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(outside, surface, "base_color"));
    ASSERT_TRUE(connectShaderPort(group, surface, "specular_color", "out"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const UsdShadeShader outsideShader(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { outside })));
    const UsdShadeShader insideShader(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group, inside })));
    ASSERT_TRUE(outsideShader && insideShader);
    GfVec3f outsideColour;
    GfVec3f insideColour;
    ASSERT_TRUE(outsideShader.GetInput(TfToken("value")).Get(&outsideColour, UsdTimeCode(1.)));
    ASSERT_TRUE(insideShader.GetInput(TfToken("value")).Get(&insideColour, UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(0.1f, outsideColour[0]);
    EXPECT_FLOAT_EQ(0.9f, insideColour[0]);
    const UsdShadeShader surfaceShader(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { surface })));
    ASSERT_TRUE(bool(surfaceShader));
    const UsdShadeAttributeVector base = surfaceShader.GetInput(TfToken("base_color")).GetValueProducingAttributes(true);
    const UsdShadeAttributeVector specular = surfaceShader.GetInput(TfToken("specular_color")).GetValueProducingAttributes(true);
    ASSERT_EQ(1u, base.size());
    ASSERT_EQ(1u, specular.size());
    EXPECT_EQ(outsideShader.GetPath(), base.front().GetPrimPath());
    EXPECT_EQ(insideShader.GetPath(), specular.front().GetPrimPath());
}

TEST_F(ShaderGroupAuthoringTest, AnImageInputFeedingAFileGroupInputReachesTheInnerImagePort)
{
    NodePtr input;
    NodePtr output;
    NodePtr group = createGroup(_graph, "image", "asset", "terminal", &input, &output);
    ASSERT_TRUE(group != nullptr);
    const NodeCollectionPtr inside = collectionOf(group);
    NodePtr texture = createIn(inside, "preview_UsdUVTexture");
    NodePtr surface = createIn(inside, "preview_UsdPreviewSurface");
    ASSERT_TRUE(texture && surface);
    ASSERT_TRUE(shaderEffect(texture)->showPort("file"));
    ASSERT_TRUE(shaderEffect(surface)->showPort("diffuseColor"));
    ASSERT_TRUE(connectShaderPort(input, texture, "file"));
    ASSERT_TRUE(connectShaderPort(texture, surface, "diffuseColor", "rgb"));
    ASSERT_TRUE(connectShaderPort(surface, output, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(group, _output, "preview_surface", "out"));
    NodePtr image = createIn(_graph, PLUGINID_NATRON_INPUT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(image && constant);
    ASSERT_TRUE(groupOf(group)->connectPort(0, image, std::string()));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const UsdShadeShader textureShader(stage->GetPrimAtPath(pathOf(kShaderTargetPreview, { group, texture })));
    ASSERT_TRUE(bool(textureShader));
    const UsdShadeInput file = textureShader.GetInput(TfToken("file"));
    ASSERT_TRUE(bool(file));
    EXPECT_EQ(SdfValueTypeNames->Asset, file.GetTypeName());
    SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset, UsdTimeCode(1.)));
    const std::string prefix = std::string(kLiveTextureScheme) + "://" + constant->getFullyQualifiedName() + "/rgba?v=";
    EXPECT_EQ(0u, asset.GetAssetPath().find(prefix)) << asset.GetAssetPath();
}

TEST_F(ShaderGroupAuthoringTest, AParameterTwoGroupsDeepReadsTheMaterialsInputThroughBothNodeGraphs)
{
    NestedGroups groups;
    buildNestedGroups(&groups);
    ASSERT_TRUE(bool(groups.surface));
    NodePtr parameter = createIn(collectionOf(groups.inner), PLUGINID_NATRON_SHADERPARAMETER);
    ASSERT_TRUE(parameter != nullptr);
    const KnobChoicePtr typeKnob = attributeKnob<KnobChoice>(parameter, kShaderParameterParamType);
    const KnobStringPtr nameKnob = attributeKnob<KnobString>(parameter, kShaderParameterParamName);
    ASSERT_TRUE(typeKnob && nameKnob);
    typeKnob->setValue((int)ShaderParameterType::Color);
    nameKnob->setValue(std::string("albedo"));
    ASSERT_TRUE(connectShaderPort(parameter, groups.surface, "base_color"));
    const ShaderParameter* effect = dynamic_cast<const ShaderParameter*>(parameter->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const KnobIPtr control = effect->getBuilderControl();
    const KnobColorPtr value = std::dynamic_pointer_cast<KnobColor>(control ? control : effect->getValueKnob());
    ASSERT_TRUE(value != nullptr);
    value->setValue(0.2, ViewSpec::all(), 0);
    value->setValue(0.4, ViewSpec::all(), 1);
    value->setValue(0.6, ViewSpec::all(), 2);

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const SdfPath outerPath = pathOf(kShaderTargetMaterialX, { groups.outer });
    const SdfPath innerPath = pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner });
    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
    const UsdShadeNodeGraph outer(stage->GetPrimAtPath(outerPath));
    const UsdShadeNodeGraph inner(stage->GetPrimAtPath(innerPath));
    const UsdShadeShader surface(stage->GetPrimAtPath(innerPath.AppendChild(TfToken(groups.surface->getScriptName()))));
    ASSERT_TRUE(material && outer && inner && surface);
    const UsdShadeInput materialInput = material.GetInput(TfToken("albedo"));
    ASSERT_TRUE(bool(materialInput));
    GfVec3f colour;
    ASSERT_TRUE(materialInput.Get(&colour, UsdTimeCode(1.)));
    EXPECT_EQ(GfVec3f(0.2f, 0.4f, 0.6f), colour);
    EXPECT_EQ(SdfPathVector { materialInput.GetAttr().GetPath() }, connectionsOf(outer.GetInput(TfToken("albedo"))));
    EXPECT_EQ(SdfPathVector { outerPath.AppendProperty(TfToken("inputs:albedo")) }, connectionsOf(inner.GetInput(TfToken("albedo"))));
    EXPECT_EQ(SdfPathVector { innerPath.AppendProperty(TfToken("inputs:albedo")) }, connectionsOf(surface.GetInput(TfToken("base_color"))));
    const UsdShadeAttributeVector producers = surface.GetInput(TfToken("base_color")).GetValueProducingAttributes();
    ASSERT_EQ(1u, producers.size());
    EXPECT_EQ(materialInput.GetAttr().GetPath(), producers.front().GetPath());
    EXPECT_FALSE(stage->GetPrimAtPath(innerPath.AppendChild(TfToken(parameter->getScriptName()))));
}

TEST_F(ShaderGroupAuthoringTest, AnEditInTheInnerGroupChangesTheBuildersHashAndAMoveDoesNot)
{
    NestedGroups groups;
    buildNestedGroups(&groups);
    ASSERT_TRUE(bool(groups.surface));
    const KnobDoublePtr metalness = attributeKnob<KnobDouble>(groups.surface, "base_metalness");
    ASSERT_TRUE(metalness != nullptr);
    const U64 before = _builder->getContentHash();

    groups.surface->setPosition(400., 300.);
    groups.inner->setPosition(-200., 120.);
    EXPECT_EQ(before, _builder->getContentHash());

    metalness->setValue(0.75);
    EXPECT_NE(before, _builder->getContentHash());
}

TEST_F(ShaderGroupAuthoringTest, AnAnimatedKnobInTheInnerGroupMakesTheBuilderVaryWithTheFrame)
{
    NestedGroups groups;
    buildNestedGroups(&groups);
    ASSERT_TRUE(bool(groups.surface));
    const KnobDoublePtr metalness = attributeKnob<KnobDouble>(groups.surface, "base_metalness");
    ASSERT_TRUE(metalness != nullptr);
    metalness->setValue(0.4);
    EXPECT_FALSE(isFrameVarying());

    metalness->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    metalness->setValueAtTime(10., 0.9, ViewSpec::all(), 0);
    EXPECT_TRUE(isFrameVarying());
    EXPECT_FLOAT_EQ(0.2f, authoredMetalness(groups, 1.));
    EXPECT_FLOAT_EQ(0.9f, authoredMetalness(groups, 10.));
}

// The input input of shader reads only the input named graphInput of the NodeGraph graph.
void
expectReads(const UsdShadeShader& shader,
            const char* input,
            const UsdShadeNodeGraph& graph,
            const char* graphInput)
{
    ASSERT_TRUE(shader && graph) << input;
    EXPECT_EQ(SdfPathVector { graph.GetPath().AppendProperty(TfToken(std::string("inputs:") + graphInput)) }, connectionsOf(shader.GetInput(TfToken(input))));
}

TEST_F(ShaderGroupAuthoringTest, AGroupFeedingTwoTargetsIsOneNodeGraphPerTarget)
{
    NodePtr input;
    NodePtr mtlxOutput;
    NodePtr group = createGroup(_graph, "rough", "float", "surfaceshader", &input, &mtlxOutput);
    ASSERT_TRUE(group != nullptr);
    const NodeCollectionPtr inside = collectionOf(group);
    NodePtr cyclesOutput = createIn(inside, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    NodePtr surface = createMtlx(inside, "open_pbr_surface");
    NodePtr principled = createIn(inside, "cycles_principled_bsdf");
    ASSERT_TRUE(cyclesOutput && surface && principled);
    std::string closure;
    for (const ShaderGroupPortType& type : shaderGroupPortTypes()) {
        for (const std::string& target : type.targets) {
            if ((type.type == "closure") && (target == kShaderTargetCycles)) {
                closure = type.id;
            }
        }
    }
    ASSERT_FALSE(closure.empty());
    setPortName(cyclesOutput, "cy");
    setType(cyclesOutput, closure);
    ASSERT_TRUE(shaderEffect(surface)->showPort("base_metalness"));
    ASSERT_TRUE(shaderEffect(principled)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(input, surface, "base_metalness"));
    ASSERT_TRUE(connectShaderPort(input, principled, "roughness"));
    ASSERT_TRUE(connectShaderPort(surface, mtlxOutput, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(principled, cyclesOutput, kShaderGroupValuePort, "BSDF"));
    ASSERT_TRUE(connectShaderPort(group, _output, "mtlx_surface", "out"));
    ASSERT_TRUE(connectShaderPort(group, _output, "cycles_surface", "cy"));

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const UsdShadeNodeGraph mtlxGraph(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group })));
    const UsdShadeNodeGraph cyclesGraph(stage->GetPrimAtPath(pathOf(kShaderTargetCycles, { group })));
    ASSERT_TRUE(mtlxGraph && cyclesGraph);
    EXPECT_TRUE(bool(mtlxGraph.GetInput(TfToken("rough"))));
    EXPECT_TRUE(bool(cyclesGraph.GetInput(TfToken("rough"))));
    const UsdShadeShader mtlxSurface(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group, surface })));
    const UsdShadeShader cyclesBsdf(stage->GetPrimAtPath(pathOf(kShaderTargetCycles, { group, principled })));
    expectReads(mtlxSurface, "base_metalness", mtlxGraph, "rough");
    expectReads(cyclesBsdf, "roughness", cyclesGraph, "rough");
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { group, principled })));
    EXPECT_FALSE(stage->GetPrimAtPath(pathOf(kShaderTargetCycles, { group, surface })));

    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(mtlxSurface.GetPath(), material.ComputeSurfaceSource(TfToken(kShaderTargetMaterialX)).GetPath());
    EXPECT_EQ(cyclesBsdf.GetPath(), material.ComputeSurfaceSource(TfToken(kShaderTargetCycles)).GetPath());
}

TEST_F(ShaderGroupAuthoringTest, AKnobPromotedFromInsideNestedGroupsPassesThroughTheirNodeGraphs)
{
    NestedGroups groups;
    buildNestedGroups(&groups);
    ASSERT_TRUE(bool(groups.surface));
    const KnobDoublePtr metalness = attributeKnob<KnobDouble>(groups.surface, "base_metalness");
    ASSERT_TRUE(metalness != nullptr);
    const KnobIPtr promoted = metalness->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "metal",
                                                                 metalness->getLabel(), metalness->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_EQ(promoted, metalness->getAliasMaster());

    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
    const UsdShadeNodeGraph outer(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { groups.outer })));
    const UsdShadeNodeGraph inner(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner })));
    const UsdShadeShader surface(stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, { groups.outer, groups.inner, groups.surface })));
    ASSERT_TRUE(material && outer && inner && surface);
    const UsdShadeInput materialInput = material.GetInput(TfToken("metal"));
    ASSERT_TRUE(bool(materialInput));
    EXPECT_EQ(SdfPathVector { materialInput.GetAttr().GetPath() }, connectionsOf(outer.GetInput(TfToken("metal"))));
    EXPECT_EQ(SdfPathVector { outer.GetInput(TfToken("metal")).GetAttr().GetPath() }, connectionsOf(inner.GetInput(TfToken("metal"))));
    expectReads(surface, "base_metalness", inner, "metal");
    const UsdShadeAttributeVector producers = surface.GetInput(TfToken("base_metalness")).GetValueProducingAttributes();
    ASSERT_EQ(1u, producers.size());
    EXPECT_EQ(materialInput.GetAttr().GetPath(), producers.front().GetPath());
}

} // namespace
