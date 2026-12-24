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
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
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
#include "TestBuiltInPlugins.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kImageTexture = "cycles_image_texture";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kRampMap = "RampMap";
const char* const kBadInputBsdf = "TestBadInputNameBsdf";
const char* const kBadInputName = "rough-ness";

// A Principled BSDF whose roughness port has a name USD cannot hold, even with "." namespaced as ":".
void
registerBadInputBsdfOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* source = NetworkNode::findLayout(kPrincipledBsdf);
        if (!source) {
            return;
        }
        NetworkNodeLayout layout = *source;
        layout.pluginId = kBadInputBsdf;
        layout.label = "Test Bad Input Name BSDF";
        for (NetworkAttribute& attribute : layout.attributes) {
            if (attribute.name == "roughness") {
                attribute.name = kBadInputName;
                attribute.port.attribute = kBadInputName;
                attribute.knob = NetworkKnobKind::None;
                attribute.portOnly = true;
            }
        }
        std::replace(layout.defaultPorts.begin(), layout.defaultPorts.end(), std::string("roughness"), std::string(kBadInputName));
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}

class USDMaterialBuilderTest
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

    PXR_NS::UsdStageRefPtr compose()
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    static PXR_NS::UsdShadeShader shaderAt(const PXR_NS::UsdStageRefPtr& stage,
                                           const std::string& renderer,
                                           const NodePtr& node)
    {
        return PXR_NS::UsdShadeShader(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/" + renderer + "/" + node->getScriptName())));
    }

    static std::string shaderId(const PXR_NS::UsdShadeShader& shader)
    {
        PXR_NS::TfToken id;

        return (shader && shader.GetShaderId(&id)) ? id.GetString() : std::string();
    }

    static PXR_NS::UsdPrim surfaceSource(const PXR_NS::UsdStageRefPtr& stage,
                                         const std::string& renderer)
    {
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));

        return material ? material.ComputeSurfaceSource({ PXR_NS::TfToken(renderer) }).GetPrim() : PXR_NS::UsdPrim();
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

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

} // namespace

TEST_F(USDMaterialBuilderTest, ACyclesNetworkAuthorsTheShadersItsTerminalReaches)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr texture = create(kImageTexture);
    NodePtr unreachable = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf && texture && unreachable);
    (void)shaderEffect(bsdf)->showPort("base_color");
    ASSERT_TRUE(connectShaderPort(texture, bsdf, "base_color", "color"));
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));

    KnobDoublePtr roughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    KnobChoicePtr distribution = attributeKnob<KnobChoice>(bsdf, "distribution");
    KnobStringBasePtr filename = attributeKnob<KnobStringBase>(texture, "filename");
    const NetworkAttribute* distributionAttribute = shaderEffect(bsdf)->findAttribute("distribution");
    ASSERT_TRUE(roughness && distribution && filename && distributionAttribute);
    ASSERT_GT(distributionAttribute->choices.size(), 1u);
    const int otherChoice = (distributionAttribute->defaultChoice == 0) ? 1 : 0;
    roughness->setValue(0.25);
    distribution->setValue(otherChoice);
    filename->setValue(std::string("/textures/wood.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader bsdfShader = shaderAt(stage, "cycles", bsdf);
    const PXR_NS::UsdShadeShader textureShader = shaderAt(stage, "cycles", texture);
    EXPECT_EQ(std::string(kPrincipledBsdf), shaderId(bsdfShader));
    EXPECT_EQ(std::string(kImageTexture), shaderId(textureShader));
    EXPECT_EQ(bsdfShader.GetPrim(), surfaceSource(stage, "cycles"));
    EXPECT_FALSE(shaderAt(stage, "cycles", unreachable).GetPrim().IsValid());

    float roughnessValue = 0.f;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("roughness")).Get(&roughnessValue));
    EXPECT_FLOAT_EQ(0.25f, roughnessValue);
    PXR_NS::TfToken distributionValue;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("distribution")).Get(&distributionValue));
    EXPECT_EQ(distributionAttribute->choices[otherChoice].id, distributionValue.GetString());
    std::string filenameValue;
    ASSERT_TRUE(textureShader.GetInput(PXR_NS::TfToken("filename")).Get(&filenameValue));
    EXPECT_EQ(std::string("/textures/wood.exr"), filenameValue);
    EXPECT_FALSE(bsdfShader.GetInput(PXR_NS::TfToken("metallic")).GetAttr().IsValid());
    EXPECT_FALSE(bsdfShader.GetInput(PXR_NS::TfToken("ior")).GetAttr().IsValid());

    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("base_color")).GetConnectedSource(&source, &sourceName, &sourceType));
    EXPECT_EQ(textureShader.GetPrim(), source.GetPrim());
    EXPECT_EQ(PXR_NS::TfToken("color"), sourceName);
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(USDMaterialBuilderTest, CyclesAndMoonRayTerminalsAuthorOneRenderContextEach)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && bsdf && dwa);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));

    KnobDoublePtr roughness = attributeKnob<KnobDouble>(dwa, "roughness");
    KnobBoolPtr showDiffuse = attributeKnob<KnobBool>(dwa, "show_diffuse");
    ASSERT_TRUE(roughness && showDiffuse);
    roughness->setValue(0.3);
    showDiffuse->setValue(false);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader dwaShader = shaderAt(stage, "moonray", dwa);
    EXPECT_EQ(std::string(kDwaBaseMaterial), shaderId(dwaShader));
    EXPECT_EQ(dwaShader.GetPrim(), surfaceSource(stage, "moonray"));
    EXPECT_EQ(shaderAt(stage, "cycles", bsdf).GetPrim(), surfaceSource(stage, "cycles"));

    float roughnessValue = 0.f;
    ASSERT_TRUE(dwaShader.GetInput(PXR_NS::TfToken("roughness")).Get(&roughnessValue));
    EXPECT_FLOAT_EQ(0.3f, roughnessValue);
    bool showDiffuseValue = true;
    ASSERT_TRUE(dwaShader.GetInput(PXR_NS::TfToken("show_diffuse")).Get(&showDiffuseValue));
    EXPECT_FALSE(showDiffuseValue);
    EXPECT_FALSE(dwaShader.GetInput(PXR_NS::TfToken("specular")).GetAttr().IsValid());
}

TEST_F(USDMaterialBuilderTest, WithNoTerminalWiredTheMaterialHasNoOutputsAndTheNodeWarns)
{
    ASSERT_TRUE(bool(create(kPrincipledBsdf)));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_TRUE(material.GetOutputs().empty());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/cycles")).IsValid());
    EXPECT_FALSE(warning().empty());
}

TEST_F(USDMaterialBuilderTest, PromotedParametersAuthorOneInterfaceInputTheShadersConnectTo)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && bsdf && dwa);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobDoublePtr bsdfRoughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    KnobDoublePtr dwaRoughness = attributeKnob<KnobDouble>(dwa, "roughness");
    ASSERT_TRUE(bsdfRoughness && dwaRoughness);

    KnobIPtr promoted = bsdfRoughness->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "surfaceRoughness",
                                                               bsdfRoughness->getLabel(), bsdfRoughness->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_EQ(promoted, bsdfRoughness->getAliasMaster());
    ASSERT_TRUE(dwaRoughness->setKnobAsAliasOfThis(promoted, true));
    KnobDoublePtr surfaceRoughness = std::dynamic_pointer_cast<KnobDouble>(promoted);
    ASSERT_TRUE(surfaceRoughness != nullptr);
    surfaceRoughness->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    surfaceRoughness->setValueAtTime(10., 0.6, ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken("surfaceRoughness"));
    ASSERT_TRUE(interfaceInput.GetAttr().IsValid());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, interfaceInput.GetTypeName());
    std::vector<double> times;
    ASSERT_TRUE(interfaceInput.GetAttr().GetTimeSamples(&times));
    EXPECT_FALSE(times.empty());
    float first = 0.f;
    float last = 0.f;
    ASSERT_TRUE(interfaceInput.Get(&first, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(interfaceInput.Get(&last, PXR_NS::UsdTimeCode(10.)));
    EXPECT_FLOAT_EQ(0.2f, first);
    EXPECT_FLOAT_EQ(0.6f, last);

    for (const std::pair<std::string, NodePtr>& shader : { std::make_pair(std::string("cycles"), bsdf), std::make_pair(std::string("moonray"), dwa) }) {
        const PXR_NS::UsdShadeInput roughness = shaderAt(stage, shader.first, shader.second).GetInput(PXR_NS::TfToken("roughness"));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(roughness.GetConnectedSource(&source, &sourceName, &sourceType)) << shader.first;
        EXPECT_EQ(material.GetPrim(), source.GetPrim()) << shader.first;
        EXPECT_EQ(PXR_NS::TfToken("surfaceRoughness"), sourceName) << shader.first;
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType) << shader.first;
        EXPECT_FALSE(roughness.GetAttr().HasAuthoredValue()) << shader.first;
    }
    EXPECT_TRUE(warning().empty()) << warning();
}

// The arrays of a ramp share one knob, so one builder parameter; each array gets an interface
// input of its own type and value.
TEST_F(USDMaterialBuilderTest, APromotedRampAuthorsOneInterfaceInputPerArray)
{
    NodePtr ramp = create(kRampMap);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && ramp && dwa);
    ASSERT_TRUE(connectShaderPort(ramp, dwa, "albedo"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobParametricPtr curves = attributeKnob<KnobParametric>(ramp, "positions");
    ASSERT_TRUE(curves != nullptr);

    KnobIPtr promoted = curves->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "albedoRamp",
                                                        curves->getLabel(), curves->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_EQ(promoted, curves->getAliasMaster());
    KnobParametricPtr albedoRamp = std::dynamic_pointer_cast<KnobParametric>(promoted);
    ASSERT_TRUE(albedoRamp != nullptr);
    int points = 0;
    ASSERT_EQ(eStatusOK, albedoRamp->getNControlPoints(0, &points));
    for (int d = 0; d < albedoRamp->getDimension(); ++d) {
        ASSERT_EQ(eStatusOK, albedoRamp->addControlPoint(eValueChangedReasonUserEdited, d, 0.5, 1., eKeyframeTypeLinear));
    }

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_FALSE(material.GetInput(PXR_NS::TfToken("albedoRamp")).GetAttr().IsValid());
    const PXR_NS::UsdShadeShader rampShader = shaderAt(stage, "moonray", ramp);
    ASSERT_TRUE(bool(rampShader));
    const std::vector<std::pair<std::string, std::pair<std::string, PXR_NS::SdfValueTypeName>>> arrays = {
        { "positions", { "albedoRamp_positions", PXR_NS::SdfValueTypeNames->FloatArray } },
        { "colors", { "albedoRamp_values", PXR_NS::SdfValueTypeNames->Color3fArray } },
        { "interpolations", { "albedoRamp_interpolation_types", PXR_NS::SdfValueTypeNames->IntArray } },
    };
    for (const auto& array : arrays) {
        const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken(array.second.first));
        ASSERT_TRUE(interfaceInput.GetAttr().IsValid()) << array.first;
        EXPECT_EQ(array.second.second, interfaceInput.GetTypeName()) << array.first;
        const PXR_NS::UsdShadeInput input = rampShader.GetInput(PXR_NS::TfToken(array.first));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(input.GetConnectedSource(&source, &sourceName, &sourceType)) << array.first;
        EXPECT_EQ(material.GetPrim(), source.GetPrim()) << array.first;
        EXPECT_EQ(PXR_NS::TfToken(array.second.first), sourceName) << array.first;
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType) << array.first;
        EXPECT_EQ(array.second.second, input.GetTypeName()) << array.first;
        EXPECT_FALSE(input.GetAttr().HasAuthoredValue()) << array.first;
    }

    PXR_NS::VtFloatArray positions;
    PXR_NS::VtVec3fArray colors;
    PXR_NS::VtIntArray interpolations;
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_positions")).Get(&positions));
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_values")).Get(&colors));
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_interpolation_types")).Get(&interpolations));
    EXPECT_EQ((std::size_t)points + 1, positions.size());
    EXPECT_EQ(positions.size(), colors.size());
    EXPECT_EQ(positions.size(), interpolations.size());
    bool found = false;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (positions[i] == 0.5f) {
            found = true;
            EXPECT_EQ(PXR_NS::GfVec3f(1.f, 1.f, 1.f), colors[i]);
            EXPECT_EQ(1, interpolations[i]);
        }
    }
    EXPECT_TRUE(found);
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(USDMaterialBuilderTest, AChoiceConnectsOnlyToABuilderParameterWithTheSameEntries)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr otherBsdf = create(kPrincipledBsdf);
    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(bsdf && otherBsdf && texture);
    KnobChoicePtr distribution = attributeKnob<KnobChoice>(bsdf, "distribution");
    KnobChoicePtr otherDistribution = attributeKnob<KnobChoice>(otherBsdf, "distribution");
    KnobChoicePtr interpolation = attributeKnob<KnobChoice>(texture, "interpolation");
    KnobDoublePtr roughness = attributeKnob<KnobDouble>(otherBsdf, "roughness");
    ASSERT_TRUE(distribution && otherDistribution && interpolation && roughness);
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_builder->getEffectInstance().get());
    ASSERT_TRUE(builder != nullptr);

    KnobIPtr promoted = distribution->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "surfaceDistribution",
                                                              distribution->getLabel(), distribution->getHintToolTip(), true, true);
    KnobChoicePtr promotedChoice = std::dynamic_pointer_cast<KnobChoice>(promoted);
    ASSERT_TRUE(promotedChoice != nullptr);
    const auto ids = [](const KnobChoicePtr& choice) {
        std::vector<std::string> result;
        for (const ChoiceOption& option : choice->getEntries_mt_safe()) {
            result.push_back(option.id);
        }

        return result;
    };
    const std::vector<std::string> entries = ids(promotedChoice);
    ASSERT_EQ(ids(distribution), entries);
    ASSERT_NE(ids(interpolation), entries);

    EXPECT_EQ(std::vector<KnobIPtr>({ promoted }), builder->getConnectableParameters(otherDistribution));
    EXPECT_TRUE(builder->getConnectableParameters(interpolation).empty());
    EXPECT_TRUE(builder->getConnectableParameters(roughness).empty());

    ASSERT_TRUE(otherDistribution->setKnobAsAliasOfThis(promoted, true));
    EXPECT_EQ(entries, ids(promotedChoice));
    EXPECT_EQ(entries, ids(distribution));
}

TEST_F(USDMaterialBuilderTest, AnInputUSDCannotNameLeavesWhatFeedsItUnauthored)
{
    registerBadInputBsdfOnce();
    NodePtr bad = create(kBadInputBsdf);
    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(_output && bad && texture);
    NetworkNode* badEffect = shaderEffect(bad);
    ASSERT_TRUE(badEffect != nullptr);
    (void)badEffect->showPort(kBadInputName);
    const std::vector<std::string> ports = badEffect->getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), std::string(kBadInputName));
    ASSERT_TRUE(port != ports.end());
    ASSERT_TRUE(bad->connectInput(texture, (int)(port - ports.begin())));
    ASSERT_TRUE(connectShaderPort(bad, _output, "cycles_surface"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(shaderAt(stage, "cycles", bad).GetPrim().IsValid());
    EXPECT_FALSE(shaderAt(stage, "cycles", texture).GetPrim().IsValid());
    EXPECT_NE(std::string::npos, warning().find(kBadInputName)) << warning();
}

TEST_F(USDMaterialBuilderTest, TheHelpPagesCarryTheBundledReferences)
{
    const QString builderPage = _builder->makeDocumentation(false);
    EXPECT_TRUE(builderPage.contains(QString::fromUtf8("## Promoted parameters"))) << builderPage.toStdString();
    EXPECT_FALSE(builderPage.contains(QString::fromUtf8("Tolerance:"))) << builderPage.toStdString();

    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(texture != nullptr);
    const QString texturePage = texture->makeDocumentation(false);
    EXPECT_TRUE(texturePage.contains(QString::fromUtf8("Cycles texture `cycles_image_texture`"))) << texturePage.toStdString();

    NodePtr uvTexture = create("preview_UsdUVTexture");
    ASSERT_TRUE(uvTexture != nullptr);
    const QString uvTexturePage = uvTexture->makeDocumentation(false);
    EXPECT_TRUE(uvTexturePage.contains(QString::fromUtf8("USD Preview texture `UsdUVTexture`"))) << uvTexturePage.toStdString();
}

TEST_F(USDMaterialBuilderTest, ThePanelOpensOnTheControlsPageAndKeepsTheNodePage)
{
    ASSERT_TRUE(_builder != nullptr);
    const std::vector<KnobIPtr> knobs = _builder->getEffectInstance()->getKnobs_mt_safe();
    std::vector<std::string> pages;
    for (const KnobIPtr& knob : knobs) {
        // The panel skips a page with no children (the empty "Settings" page), so it never shows as a tab.
        KnobPage* page = dynamic_cast<KnobPage*>(knob.get());
        if (page && !page->getChildren().empty()) {
            pages.push_back(knob->getLabel());
        }
    }
    ASSERT_FALSE(pages.empty());
    EXPECT_EQ(std::string("Controls"), pages.front());
    EXPECT_NE(pages.end(), std::find(pages.begin(), pages.end(), std::string(NATRON_PARAMETER_PAGE_NAME_EXTRA)));

    const KnobIPtr exportButton = _builder->getKnobByName("exportAsPyPlug");
    ASSERT_TRUE(exportButton != nullptr);
    const KnobIPtr parent = exportButton->getParentKnob();
    ASSERT_TRUE(parent != nullptr);
    EXPECT_EQ(std::string(NATRON_PARAMETER_PAGE_NAME_EXTRA), parent->getLabel());
}
