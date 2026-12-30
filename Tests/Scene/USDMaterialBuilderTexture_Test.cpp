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
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kImageTexture = "cycles_image_texture";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kImageMap = "ImageMap";
const char* const kTriplanarMap = "ProjectTriplanarMap_v2";

/*
 * There is no preview terminal, so Storm never draws a builder's material: these tests check the
 * network the builder authors and the live textures it records for the renderers' pre-render.
 */
class USDMaterialBuilderTextureTest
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
            primPath->setValue(std::string("/Wood"));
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

    NodePtr create(const std::string& id)
    {
        return createShaderNode(getApp(), id, _graph);
    }

    // A texture read by a Principled BSDF on the Cycles surface terminal.
    void cyclesTexture(NodePtr* texture)
    {
        NodePtr bsdf = create(kPrincipledBsdf);
        *texture = create(kImageTexture);
        ASSERT_TRUE(_output && bsdf && *texture);
        ASSERT_TRUE(shaderEffect(bsdf)->showPort("base_color"));
        ASSERT_TRUE(shaderEffect(*texture)->showPort("filename"));
        ASSERT_TRUE(connectShaderPort(*texture, bsdf, "base_color", "color"));
        ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    }

    bool evaluate(ScenePayload* payload)
    {
        std::string error;
        const bool ok = _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error) == EffectInstance::eRenderRoIRetCodeOk;

        EXPECT_TRUE(ok) << error;

        return ok;
    }

    static PXR_NS::UsdShadeShader shaderAt(const PXR_NS::UsdStageRefPtr& stage,
                                           const std::string& renderer,
                                           const NodePtr& node)
    {
        return PXR_NS::UsdShadeShader(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/" + renderer + "/" + node->getScriptName())));
    }

    // The value of a string or token input, empty for none.
    static std::string text(const PXR_NS::UsdShadeShader& shader,
                            const std::string& input)
    {
        PXR_NS::VtValue value;

        if (!shader || !shader.GetInput(PXR_NS::TfToken(input)).Get(&value)) {
            return std::string();
        }
        if (value.IsHolding<PXR_NS::TfToken>()) {
            return value.UncheckedGet<PXR_NS::TfToken>().GetString();
        }
        if (value.IsHolding<std::string>()) {
            return value.UncheckedGet<std::string>();
        }
        if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
            return value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
        }

        return std::string();
    }

    std::string warning() const
    {
        QString message;
        int type = 0;

        if (!_builder->hasPersistentMessage()) {
            return std::string();
        }
        _builder->getPersistentMessage(&message, &type, false);

        return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

} // namespace

TEST_F(USDMaterialBuilderTextureTest, AnInputFeedsAnImageFilePortTheLiveTextureOfWhatFeedsTheBuilder)
{
    NodePtr texture;
    cyclesTexture(&texture);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(texture && input && constant);
    ASSERT_EQ(1, _builder->getNInputs());
    EXPECT_EQ(eDataKindPolymorphic, _builder->getEffectInstance()->getInputDataKind(0));
    ASSERT_TRUE(connectShaderPort(input, texture, "filename"));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(&payload));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader textureShader = shaderAt(stage, "cycles", texture);
    ASSERT_TRUE(bool(textureShader));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Asset, textureShader.GetInput(PXR_NS::TfToken("filename")).GetTypeName());
    const std::string prefix = std::string(kLiveTextureScheme) + "://" + constant->getFullyQualifiedName() + "/rgba?v=";
    EXPECT_EQ(0u, text(textureShader, "filename").find(prefix)) << text(textureShader, "filename");
    EXPECT_EQ("raw", text(textureShader, "colorspace"));
    EXPECT_EQ("channel_packed", text(textureShader, "alpha_type"));

    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    ASSERT_EQ((std::size_t)1, sources.size());
    EXPECT_EQ(constant->getFullyQualifiedName(), sources[0].nodeName);
    EXPECT_EQ(text(textureShader, "filename"), sources[0].getUri(1.));
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(USDMaterialBuilderTextureTest, AnImageEditChangesTheUriTheBuilderAuthors)
{
    NodePtr texture;
    cyclesTexture(&texture);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(texture && input && constant);
    ASSERT_TRUE(connectShaderPort(input, texture, "filename"));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    ScenePayload before;
    ASSERT_TRUE(evaluate(&before));
    const std::string uri = text(shaderAt(SceneOps::compose(before), "cycles", texture), "filename");
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValue(0.25, ViewSpec::all(), 0);

    ScenePayload after;
    ASSERT_TRUE(evaluate(&after));
    const std::string edited = text(shaderAt(SceneOps::compose(after), "cycles", texture), "filename");
    EXPECT_FALSE(uri.empty());
    EXPECT_NE(uri, edited);
    EXPECT_EQ(0u, edited.find(std::string(kLiveTextureScheme) + "://"));
}

TEST_F(USDMaterialBuilderTextureTest, AnInputWithNothingFeedingTheBuilderLeavesTheFileKnobAndWarns)
{
    NodePtr texture;
    cyclesTexture(&texture);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(texture && input);
    ASSERT_TRUE(connectShaderPort(input, texture, "filename"));
    KnobStringBasePtr filename = std::dynamic_pointer_cast<KnobStringBase>(shaderEffect(texture)->getAttributeKnob("filename"));
    ASSERT_TRUE(filename != nullptr);
    filename->setValue(std::string("/textures/wood.exr"));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(&payload));
    // The stage outlives the shader read from it: a prim of a destroyed stage holds no input.
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader textureShader = shaderAt(stage, "cycles", texture);
    ASSERT_TRUE(bool(textureShader));
    EXPECT_EQ("/textures/wood.exr", text(textureShader, "filename"));
    EXPECT_TRUE(SceneOps::getLiveTextures(payload).empty());
    const std::string message = warning();
    EXPECT_NE(std::string::npos, message.find("filename")) << message;
}

TEST_F(USDMaterialBuilderTextureTest, OnlyImageFilePortsTakeAnInputAndOnlyAnInputFeedsThem)
{
    NodePtr texture;
    cyclesTexture(&texture);
    NodePtr other = create(kImageTexture);
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(texture && other && bsdf && input);
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));

    EXPECT_EQ(NetworkNode::eConnectionImageOnly, checkShaderConnection(other, texture, "filename"));
    EXPECT_FALSE(connectShaderPort(other, texture, "filename", "color"));
    EXPECT_FALSE(connectShaderPort(input, bsdf, "roughness"));
    EXPECT_TRUE(connectShaderPort(input, texture, "filename"));
}

TEST_F(USDMaterialBuilderTextureTest, AMoonRayImageMapReadsTheImageWithItsGammaOff)
{
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr map = create(kImageMap);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(_output && dwa && map && input && constant);
    ASSERT_TRUE(shaderEffect(map)->showPort("texture"));
    ASSERT_TRUE(connectShaderPort(map, dwa, "albedo"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    ASSERT_TRUE(connectShaderPort(input, map, "texture"));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(&payload));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader mapShader = shaderAt(stage, "moonray", map);
    ASSERT_TRUE(bool(mapShader));
    EXPECT_EQ(0u, text(mapShader, "texture").find(std::string(kLiveTextureScheme) + "://" + constant->getFullyQualifiedName()));
    EXPECT_EQ("off", text(mapShader, "gamma"));
    EXPECT_EQ((std::size_t)1, SceneOps::getLiveTextures(payload).size());
}

// Every face texture of a triplanar map takes an image, read with the map's gamma off, and a swap
// row accepts each of them; an OpenVDB map's texture is a volume file, not an image.
TEST_F(USDMaterialBuilderTextureTest, AMoonRayTriplanarMapReadsTheImageWithItsGammaOff)
{
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr map = create(kTriplanarMap);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(_output && dwa && map && input && constant);
    ASSERT_TRUE(shaderEffect(map)->showPort("negative_z_texture"));
    ASSERT_TRUE(connectShaderPort(map, dwa, "albedo"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    ASSERT_TRUE(connectShaderPort(input, map, "negative_z_texture"));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(&payload));
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader mapShader = shaderAt(stage, "moonray", map);
    ASSERT_TRUE(bool(mapShader));
    EXPECT_EQ(0u, text(mapShader, "negative_z_texture").find(std::string(kLiveTextureScheme) + "://" + constant->getFullyQualifiedName()));
    EXPECT_EQ("off", text(mapShader, "gamma"));
    EXPECT_EQ((std::size_t)1, SceneOps::getLiveTextures(payload).size());

    const char* const faces[] = { "positive_x_texture", "positive_y_texture", "positive_z_texture",
                                  "negative_x_texture", "negative_y_texture", "negative_z_texture" };
    for (const char* face : faces) {
        EXPECT_TRUE(USDShaderTweak::acceptsImageSwap(kTriplanarMap, "string", face)) << face;
        EXPECT_TRUE(USDShaderTweak::acceptsImageSwap("ProjectTriplanarNormalMap_v2", "string", face)) << face;
    }
    EXPECT_TRUE(USDShaderTweak::acceptsImageSwap("ProjectCameraMap_v2", "string", "texture"));
    EXPECT_TRUE(USDShaderTweak::acceptsImageSwap("ProjectPlanarNormalMap", "string", "texture"));
    EXPECT_FALSE(USDShaderTweak::acceptsImageSwap("OpenVdbMap_v2", "string", "texture"));
}

TEST_F(USDMaterialBuilderTextureTest, AWarningAboutADotFedByAnInputNamesTheInput)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr input = create(PLUGINID_NATRON_INPUT);
    NodePtr dot = create(PLUGINID_NATRON_DOT);
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(_output && bsdf && input && dot && constant);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    const std::vector<std::string> ports = shaderEffect(bsdf)->getPorts();
    const std::vector<std::string>::const_iterator roughness = std::find(ports.begin(), ports.end(), "roughness");
    ASSERT_TRUE(roughness != ports.end());
    ASSERT_TRUE(dot->connectInput(input, 0));
    ASSERT_TRUE(bsdf->connectInput(dot, (int)(roughness - ports.begin())));
    ASSERT_TRUE(_builder->connectInput(constant, 0));

    ScenePayload payload;
    ASSERT_TRUE(evaluate(&payload));
    const std::string message = warning();
    EXPECT_NE(std::string::npos, message.find(input->getScriptName_mt_safe())) << message;
    EXPECT_EQ(std::string::npos, message.find(constant->getScriptName_mt_safe())) << message;
}
