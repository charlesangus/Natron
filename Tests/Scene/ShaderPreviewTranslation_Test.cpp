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

#include <QByteArray>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/PreviewTranslation.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kMaterialPath = "/Wood";

bool
hasWarningContaining(const std::vector<std::string>& warnings,
                     const std::string& text)
{
    for (const std::string& warning : warnings) {
        if (warning.find(text) != std::string::npos) {
            return true;
        }
    }

    return false;
}

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

class ShaderPreviewTranslationTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        std::string error;
        _edit.layer = PXR_NS::SdfLayer::CreateAnonymous();
        _stage = SceneNodeAuthoring::openLayerStage(_edit, &error);
    }

    virtual void TearDown() OVERRIDE
    {
        _stage.Reset();
        _edit = SceneLayerEdit();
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

    bool author(const std::string& target)
    {
        std::string error;
        const bool authored = PreviewTranslation::authorPreview(_output, target, PreviewTranslation::builtinPreviewMap(), _stage,
                                                                PXR_NS::SdfPath(kMaterialPath), &_edit, ShaderAuthoring::InputTextures(),
                                                                &_warnings, &error);

        EXPECT_TRUE(authored) << error;

        return authored;
    }

    PXR_NS::UsdShadeShader previewShader(const std::string& name) const
    {
        return PXR_NS::UsdShadeShader(_stage->GetPrimAtPath(PXR_NS::SdfPath(std::string(kMaterialPath) + "/preview/" + name)));
    }

    PXR_NS::UsdShadeShader surface() const
    {
        return previewShader("PreviewSurface");
    }

    float floatInput(const std::string& name) const
    {
        float value = -1.f;

        EXPECT_TRUE(surface().GetInput(PXR_NS::TfToken(name)).Get(&value)) << name;

        return value;
    }

    PXR_NS::GfVec3f colorInput(const std::string& name) const
    {
        PXR_NS::GfVec3f value(-1.f);

        EXPECT_TRUE(surface().GetInput(PXR_NS::TfToken(name)).Get(&value)) << name;

        return value;
    }

    // The shader feeding input of the preview surface, and the output it reads.
    PXR_NS::UsdShadeShader inputSource(const std::string& input,
                                       std::string* output = nullptr) const
    {
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        const PXR_NS::UsdShadeInput shaderInput = surface().GetInput(PXR_NS::TfToken(input));

        if (!shaderInput || !shaderInput.GetConnectedSource(&source, &sourceName, &sourceType)) {
            return PXR_NS::UsdShadeShader();
        }
        if (output) {
            *output = sourceName.GetString();
        }

        return PXR_NS::UsdShadeShader(source.GetPrim());
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    SceneLayerEdit _edit;
    PXR_NS::UsdStageRefPtr _stage;
    std::vector<std::string> _warnings;
};

} // namespace

TEST_F(ShaderPreviewTranslationTest, TheBuiltInMapNamesAttributesTheShadersHave)
{
    const PreviewTranslation::PreviewMap& map = PreviewTranslation::builtinPreviewMap();

    ASSERT_EQ(3u, map.unmappedColor.size());
    ASSERT_EQ(1u, map.renderers.count(kShaderTargetCycles));
    ASSERT_EQ(1u, map.renderers.count(kShaderTargetMoonRay));
    for (const auto& renderer : map.renderers) {
        EXPECT_FALSE(renderer.second.surfaces.empty()) << renderer.first;
        for (const auto& surfaceRules : renderer.second.surfaces) {
            const NetworkNodeLayout* layout = NetworkNode::findLayout(surfaceRules.first);
            ASSERT_TRUE(layout != nullptr) << surfaceRules.first;
            for (const PreviewTranslation::InputRule& rule : surfaceRules.second) {
                for (const std::string& name : { rule.from, rule.scaleBy }) {
                    if (name.empty()) {
                        continue;
                    }
                    bool found = false;
                    for (const NetworkAttribute& attribute : layout->attributes) {
                        found = found || (attribute.name == name);
                    }
                    EXPECT_TRUE(found) << surfaceRules.first << "." << name;
                }
            }
        }
        for (const auto& layered : renderer.second.layered) {
            EXPECT_TRUE(NetworkNode::findLayout(layered.first) != nullptr) << layered.first;
        }
        for (const auto& texture : renderer.second.textures) {
            EXPECT_TRUE(NetworkNode::findLayout(texture.first) != nullptr) << texture.first;
        }
    }
}

TEST(ShaderPreviewMap, ReadsRulesAndRefusesMalformedMaps)
{
    PreviewTranslation::PreviewMap map;
    std::string error;

    ASSERT_TRUE(PreviewTranslation::parsePreviewMap(QByteArray(
                                                        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {\"cycles\": {"
                                                        "\"surfaces\": {\"s\": {\"diffuseColor\": {\"from\": \"c\", \"scale_by\": \"k\"}, \"opacity\": {\"value\": 0.25}}},"
                                                        "\"layered\": {\"m\": \"closure1\"},"
                                                        "\"textures\": {\"t\": {\"file\": \"filename\", \"outputs\": {\"color\": \"rgb\", \"red\": \"r\", \"alpha\": \"a\"}}}}}}"),
                                                    &map, &error))
        << error;
    const PreviewTranslation::RendererMap& cycles = map.renderers.at("cycles");
    ASSERT_EQ(2u, cycles.surfaces.at("s").size());
    EXPECT_EQ("closure1", cycles.layered.at("m"));
    EXPECT_EQ("filename", cycles.textures.at("t").file);
    EXPECT_EQ("a", cycles.textures.at("t").outputs.at("alpha"));
    EXPECT_EQ("r", cycles.textures.at("t").outputs.at("red"));
    for (const PreviewTranslation::InputRule& rule : cycles.surfaces.at("s")) {
        if (rule.input == "diffuseColor") {
            EXPECT_EQ("c", rule.from);
            EXPECT_EQ("k", rule.scaleBy);
        } else {
            EXPECT_EQ("opacity", rule.input);
            ASSERT_EQ(1u, rule.value.size());
            EXPECT_DOUBLE_EQ(0.25, rule.value[0]);
        }
    }

    const char* const malformed[] = {
        "[]",
        "{\"schema\": 2, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {}}",
        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": 0.5}, \"renderers\": {}}",
        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {\"cycles\": {\"surfaces\": {\"s\": {\"diffuseColour\": {\"from\": \"c\"}}}}}}",
        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {\"cycles\": {\"surfaces\": {\"s\": {\"opacity\": {\"value\": [1, 1, 1]}}}}}}",
        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {\"cycles\": {\"surfaces\": {\"s\": {\"opacity\": {\"from\": \"a\", \"value\": 1}}}}}}",
        "{\"schema\": 1, \"unmapped\": {\"diffuseColor\": [0.5, 0.5, 0.5]}, \"renderers\": {\"cycles\": {\"textures\": {\"t\": {\"file\": \"f\", \"outputs\": {\"color\": \"rgba\"}}}}}}",
    };
    for (const char* json : malformed) {
        error.clear();
        EXPECT_FALSE(PreviewTranslation::parsePreviewMap(QByteArray(json), &map, &error)) << json;
        EXPECT_FALSE(error.empty()) << json;
    }
}

TEST(ShaderPreviewSource, PrefersCyclesThenMoonRay)
{
    const std::vector<std::string> both = { kShaderTargetMoonRay, kShaderTargetCycles };
    const std::vector<std::string> moonRayOnly = { kShaderTargetMoonRay };
    const std::vector<std::string> previewOnly = { kShaderTargetPreview };

    EXPECT_EQ(kShaderTargetCycles, PreviewTranslation::selectSource(both));
    EXPECT_EQ(kShaderTargetMoonRay, PreviewTranslation::selectSource(moonRayOnly));
    EXPECT_EQ(std::string(), PreviewTranslation::selectSource(previewOnly));
    EXPECT_EQ(std::string(), PreviewTranslation::selectSource(std::vector<std::string>()));
}

TEST_F(ShaderPreviewTranslationTest, AuthoredTargetsAreTheConnectedSurfaceTerminals)
{
    NodePtr dwa = create("DwaBaseMaterial");
    ASSERT_TRUE(_output && dwa);

    EXPECT_TRUE(PreviewTranslation::authoredSurfaceTargets(_output).empty());
    EXPECT_EQ(std::string(), PreviewTranslation::selectSource(PreviewTranslation::authoredSurfaceTargets(_output)));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    EXPECT_EQ(std::vector<std::string>({ kShaderTargetMoonRay }), PreviewTranslation::authoredSurfaceTargets(_output));
    EXPECT_EQ(kShaderTargetMoonRay, PreviewTranslation::selectSource(PreviewTranslation::authoredSurfaceTargets(_output)));
}

TEST_F(ShaderPreviewTranslationTest, AnEmptySurfaceTerminalAuthorsNoPreview)
{
    ASSERT_TRUE(_output && _stage);
    ASSERT_TRUE(author(kShaderTargetCycles));
    EXPECT_FALSE(_stage->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)).IsValid());
    EXPECT_TRUE(_warnings.empty());
}

TEST_F(ShaderPreviewTranslationTest, APrincipledBsdfMapsOntoThePreviewSurface)
{
    NodePtr bsdf = create("cycles_principled_bsdf");
    ASSERT_TRUE(_output && bsdf && _stage);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr baseColor = attributeKnob<KnobColor>(bsdf, "base_color");
    KnobDoublePtr roughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    KnobDoublePtr metallic = attributeKnob<KnobDouble>(bsdf, "metallic");
    KnobColorPtr emissionColor = attributeKnob<KnobColor>(bsdf, "emission_color");
    KnobDoublePtr emissionStrength = attributeKnob<KnobDouble>(bsdf, "emission_strength");
    ASSERT_TRUE(baseColor && roughness && metallic && emissionColor && emissionStrength);
    baseColor->setValue(0.8, ViewSpec::all(), 0);
    baseColor->setValue(0.4, ViewSpec::all(), 1);
    baseColor->setValue(0.2, ViewSpec::all(), 2);
    roughness->setValue(0.3);
    metallic->setValue(1.);
    emissionColor->setValue(1., ViewSpec::all(), 0);
    emissionColor->setValue(0.5, ViewSpec::all(), 1);
    emissionColor->setValue(0., ViewSpec::all(), 2);
    emissionStrength->setValue(2.);

    ASSERT_TRUE(author(kShaderTargetCycles));
    const PXR_NS::UsdShadeMaterial material(_stage->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)));
    ASSERT_TRUE(bool(material));
    PXR_NS::TfToken id;
    ASSERT_TRUE(surface().GetIdAttr().Get(&id));
    EXPECT_EQ("UsdPreviewSurface", id.GetString());
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;
    EXPECT_EQ(surface().GetPrim(), material.ComputeSurfaceSource(PXR_NS::UsdShadeTokens->universalRenderContext, &sourceName, &sourceType).GetPrim());
    EXPECT_EQ(PXR_NS::GfVec3f(0.8f, 0.4f, 0.2f), colorInput("diffuseColor"));
    EXPECT_FLOAT_EQ(0.3f, floatInput("roughness"));
    EXPECT_FLOAT_EQ(1.f, floatInput("metallic"));
    EXPECT_EQ(PXR_NS::GfVec3f(2.f, 1.f, 0.f), colorInput("emissiveColor"));
    EXPECT_TRUE(_warnings.empty());
}

TEST_F(ShaderPreviewTranslationTest, ADwaBaseMaterialMapsOntoThePreviewSurface)
{
    NodePtr dwa = create("DwaBaseMaterial");
    ASSERT_TRUE(_output && dwa && _stage);
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobColorPtr albedo = attributeKnob<KnobColor>(dwa, "albedo");
    KnobDoublePtr roughness = attributeKnob<KnobDouble>(dwa, "roughness");
    KnobDoublePtr presence = attributeKnob<KnobDouble>(dwa, "presence");
    KnobBoolPtr showEmission = attributeKnob<KnobBool>(dwa, "show_emission");
    KnobColorPtr emission = attributeKnob<KnobColor>(dwa, "emission");
    ASSERT_TRUE(albedo && roughness && presence && showEmission && emission);
    albedo->setValue(0.1, ViewSpec::all(), 0);
    albedo->setValue(0.6, ViewSpec::all(), 1);
    albedo->setValue(0.3, ViewSpec::all(), 2);
    roughness->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    roughness->setValueAtTime(10., 0.6, ViewSpec::all(), 0);
    presence->setValue(0.75);
    emission->setValue(1., ViewSpec::all(), 0);
    showEmission->setValue(false);
    _edit.firstFrame = 1.;
    _edit.lastFrame = 10.;

    ASSERT_TRUE(author(kShaderTargetMoonRay));
    EXPECT_EQ(PXR_NS::GfVec3f(0.1f, 0.6f, 0.3f), colorInput("diffuseColor"));
    EXPECT_FLOAT_EQ(0.75f, floatInput("opacity"));
    EXPECT_EQ(PXR_NS::GfVec3f(0.f), colorInput("emissiveColor"));
    const PXR_NS::UsdAttribute roughnessAttr = surface().GetInput(PXR_NS::TfToken("roughness")).GetAttr();
    float sampled = 0.f;
    ASSERT_TRUE(roughnessAttr.ValueMightBeTimeVarying());
    ASSERT_TRUE(roughnessAttr.Get(&sampled, SceneNodeAuthoring::frameToTimeCode(_edit, 1.)));
    EXPECT_FLOAT_EQ(0.2f, sampled);
    ASSERT_TRUE(roughnessAttr.Get(&sampled, SceneNodeAuthoring::frameToTimeCode(_edit, 10.)));
    EXPECT_FLOAT_EQ(0.6f, sampled);
}

TEST_F(ShaderPreviewTranslationTest, AnImageTextureBecomesAUVTextureAndItsAlphaTheOpacity)
{
    NodePtr bsdf = create("cycles_principled_bsdf");
    NodePtr texture = create("cycles_image_texture");
    ASSERT_TRUE(_output && bsdf && texture && _stage);
    (void)shaderEffect(bsdf)->showPort("base_color");
    (void)shaderEffect(bsdf)->showPort("alpha");
    ASSERT_TRUE(connectShaderPort(texture, bsdf, "base_color", "color"));
    ASSERT_TRUE(connectShaderPort(texture, bsdf, "alpha", "alpha"));
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobStringBasePtr filename = attributeKnob<KnobStringBase>(texture, "filename");
    ASSERT_TRUE(bool(filename));
    filename->setValue(std::string("/textures/wood.exr"));

    ASSERT_TRUE(author(kShaderTargetCycles));
    std::string output;
    const PXR_NS::UsdShadeShader uvTexture = inputSource("diffuseColor", &output);
    ASSERT_TRUE(bool(uvTexture));
    EXPECT_EQ("rgb", output);
    PXR_NS::TfToken id;
    ASSERT_TRUE(uvTexture.GetIdAttr().Get(&id));
    EXPECT_EQ("UsdUVTexture", id.GetString());
    PXR_NS::SdfAssetPath file;
    ASSERT_TRUE(uvTexture.GetInput(PXR_NS::TfToken("file")).Get(&file));
    EXPECT_EQ("/textures/wood.exr", file.GetAssetPath());
    EXPECT_EQ(uvTexture.GetPrim(), inputSource("opacity", &output).GetPrim());
    EXPECT_EQ("a", output);
    PXR_NS::TfToken opacityMode;
    ASSERT_TRUE(surface().GetInput(PXR_NS::TfToken("opacityMode")).Get(&opacityMode));
    EXPECT_EQ("presence", opacityMode.GetString());

    PXR_NS::UsdShadeConnectableAPI reader;
    PXR_NS::TfToken readerOutput;
    PXR_NS::UsdShadeAttributeType readerType;
    ASSERT_TRUE(uvTexture.GetInput(PXR_NS::TfToken("st")).GetConnectedSource(&reader, &readerOutput, &readerType));
    const PXR_NS::UsdShadeShader readerShader(reader.GetPrim());
    ASSERT_TRUE(readerShader.GetIdAttr().Get(&id));
    EXPECT_EQ("UsdPrimvarReader_float2", id.GetString());
    std::string varname;
    ASSERT_TRUE(readerShader.GetInput(PXR_NS::TfToken("varname")).Get(&varname));
    EXPECT_EQ("st", varname);
}

TEST_F(ShaderPreviewTranslationTest, AUVTextureChannelFeedsANumberAndOnAColourWarns)
{
    NodePtr dwa = create("DwaBaseMaterial");
    NodePtr texture = create("UsdUVTexture");
    ASSERT_TRUE(_output && dwa && texture && _stage);
    const std::vector<std::pair<std::string, std::string>> wires = {
        { "presence", "r" },
        { "roughness", "g" },
        { "metallic", "b" },
        { "albedo", "a" },
    };
    for (const std::pair<std::string, std::string>& wire : wires) {
        (void)shaderEffect(dwa)->showPort(wire.first);
        ASSERT_TRUE(connectShaderPort(texture, dwa, wire.first, wire.second)) << wire.first;
    }
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobStringBasePtr file = attributeKnob<KnobStringBase>(texture, "file");
    ASSERT_TRUE(bool(file));
    file->setValue(std::string("/textures/wood.exr"));

    ASSERT_TRUE(author(kShaderTargetMoonRay));
    std::string output;
    const PXR_NS::UsdShadeShader uvTexture = inputSource("opacity", &output);
    ASSERT_TRUE(bool(uvTexture));
    EXPECT_EQ("r", output);
    PXR_NS::TfToken id;
    ASSERT_TRUE(uvTexture.GetIdAttr().Get(&id));
    EXPECT_EQ("UsdUVTexture", id.GetString());
    PXR_NS::SdfAssetPath path;
    ASSERT_TRUE(uvTexture.GetInput(PXR_NS::TfToken("file")).Get(&path));
    EXPECT_EQ("/textures/wood.exr", path.GetAssetPath());
    EXPECT_EQ(uvTexture.GetPrim(), inputSource("roughness", &output).GetPrim());
    EXPECT_EQ("g", output);
    EXPECT_EQ(uvTexture.GetPrim(), inputSource("metallic", &output).GetPrim());
    EXPECT_EQ("b", output);
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, uvTexture.GetOutput(PXR_NS::TfToken("g")).GetTypeName());

    EXPECT_FALSE(bool(inputSource("diffuseColor")));
    EXPECT_TRUE(hasWarningContaining(_warnings, "output a of " + texture->getScriptName_mt_safe())) << _warnings.size();
    EXPECT_EQ(1u, _warnings.size());
}

TEST_F(ShaderPreviewTranslationTest, AnUnmappedShaderShowsAFlatColourAndWarns)
{
    NodePtr holdout = create("cycles_holdout");
    ASSERT_TRUE(_output && holdout && _stage);
    ASSERT_TRUE(connectShaderPort(holdout, _output, "cycles_surface"));

    ASSERT_TRUE(author(kShaderTargetCycles));
    const std::vector<double>& flat = PreviewTranslation::builtinPreviewMap().unmappedColor;
    ASSERT_EQ(3u, flat.size());
    EXPECT_EQ(PXR_NS::GfVec3f((float)flat[0], (float)flat[1], (float)flat[2]), colorInput("diffuseColor"));
    EXPECT_TRUE(hasWarningContaining(_warnings, holdout->getScriptName_mt_safe()));
}

TEST_F(ShaderPreviewTranslationTest, ALayeredShaderFollowsItsFirstBranchAndWarns)
{
    NodePtr mix = create("cycles_mix_closure");
    NodePtr bsdf = create("cycles_principled_bsdf");
    NodePtr other = create("cycles_holdout");
    ASSERT_TRUE(_output && mix && bsdf && other && _stage);
    (void)shaderEffect(mix)->showPort("closure1");
    (void)shaderEffect(mix)->showPort("closure2");
    ASSERT_TRUE(connectShaderPort(bsdf, mix, "closure1"));
    ASSERT_TRUE(connectShaderPort(other, mix, "closure2"));
    ASSERT_TRUE(connectShaderPort(mix, _output, "cycles_surface"));
    KnobDoublePtr roughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    ASSERT_TRUE(bool(roughness));
    roughness->setValue(0.65);

    ASSERT_TRUE(author(kShaderTargetCycles));
    EXPECT_FLOAT_EQ(0.65f, floatInput("roughness"));
    EXPECT_TRUE(hasWarningContaining(_warnings, mix->getScriptName_mt_safe()));
    EXPECT_FALSE(hasWarningContaining(_warnings, other->getScriptName_mt_safe()));
}

TEST_F(ShaderPreviewTranslationTest, ANullStageGathersWarningsOnly)
{
    NodePtr holdout = create("cycles_holdout");
    ASSERT_TRUE(_output && holdout);
    ASSERT_TRUE(connectShaderPort(holdout, _output, "cycles_surface"));
    std::string error;

    ASSERT_TRUE(PreviewTranslation::authorPreview(_output, kShaderTargetCycles, PreviewTranslation::builtinPreviewMap(), PXR_NS::UsdStageRefPtr(),
                                                  PXR_NS::SdfPath(kMaterialPath), nullptr, ShaderAuthoring::InputTextures(), &_warnings, &error))
        << error;
    EXPECT_TRUE(hasWarningContaining(_warnings, holdout->getScriptName_mt_safe()));
}

TEST_F(ShaderPreviewTranslationTest, ThePreviewReadsAParameterFeedingAShader)
{
    NodePtr bsdf = create("cycles_principled_bsdf");
    NodePtr tint = create(PLUGINID_NATRON_SHADERPARAMETER);
    NodePtr level = create(PLUGINID_NATRON_SHADERPARAMETER);
    ASSERT_TRUE(_output && bsdf && tint && level && _stage);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobChoicePtr tintType = attributeKnob<KnobChoice>(tint, kShaderParameterParamType);
    KnobColorPtr tintValue = attributeKnob<KnobColor>(tint, kShaderParameterParamColorValue);
    KnobDoublePtr levelValue = attributeKnob<KnobDouble>(level, kShaderParameterParamFloatValue);
    ASSERT_TRUE(tintType && tintValue && levelValue);
    tintType->setValue((int)ShaderParameterType::Color);
    tintValue->setValue(0.9, ViewSpec::all(), 0);
    tintValue->setValue(0.2, ViewSpec::all(), 1);
    tintValue->setValue(0.1, ViewSpec::all(), 2);
    levelValue->setValue(0.65);
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("base_color"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(tint, bsdf, "base_color"));
    ASSERT_TRUE(connectShaderPort(level, bsdf, "roughness"));

    ASSERT_TRUE(author(kShaderTargetCycles));
    EXPECT_EQ(PXR_NS::GfVec3f(0.9f, 0.2f, 0.1f), colorInput("diffuseColor"));
    EXPECT_FLOAT_EQ(0.65f, floatInput("roughness"));
}

TEST_F(ShaderPreviewTranslationTest, ThePreviewKeepsTheShadersValueWhereAParameterIsRefused)
{
    NodePtr bsdf = create("cycles_principled_bsdf");
    NodePtr level = create(PLUGINID_NATRON_SHADERPARAMETER);
    ASSERT_TRUE(_output && bsdf && level && _stage);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    KnobColorPtr baseColor = attributeKnob<KnobColor>(bsdf, "base_color");
    KnobDoublePtr levelValue = attributeKnob<KnobDouble>(level, kShaderParameterParamFloatValue);
    ASSERT_TRUE(baseColor && levelValue);
    baseColor->setValue(0.8, ViewSpec::all(), 0);
    baseColor->setValue(0.4, ViewSpec::all(), 1);
    baseColor->setValue(0.2, ViewSpec::all(), 2);
    levelValue->setValue(0.65);
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("base_color"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(level, bsdf, "base_color"));
    ASSERT_TRUE(connectShaderPort(level, bsdf, "roughness"));

    ASSERT_TRUE(author(kShaderTargetCycles));
    EXPECT_EQ(PXR_NS::GfVec3f(0.8f, 0.4f, 0.2f), colorInput("diffuseColor"));
    EXPECT_FLOAT_EQ(0.65f, floatInput("roughness"));
}
