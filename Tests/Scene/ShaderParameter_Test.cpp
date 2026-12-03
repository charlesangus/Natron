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
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

ShaderParameter*
parameterEffect(const NodePtr& node)
{
    return node ? dynamic_cast<ShaderParameter*>(node->getEffectInstance().get()) : nullptr;
}

std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = 0;

    if (!node || !node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
}

class ShaderParameterTest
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

    // A Parameter of type named name.
    NodePtr createParameter(ShaderParameterType type,
                            const std::string& name)
    {
        NodePtr node = create(PLUGINID_NATRON_SHADERPARAMETER);
        KnobChoicePtr typeKnob = attributeKnob<KnobChoice>(node, kShaderParameterParamType);
        KnobStringPtr nameKnob = attributeKnob<KnobString>(node, kShaderParameterParamName);
        if (!typeKnob || !nameKnob) {
            return NodePtr();
        }
        typeKnob->setValue((int)type);
        nameKnob->setValue(name);

        return node;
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

    static PXR_NS::UsdShadeInput shaderInput(const PXR_NS::UsdStageRefPtr& stage,
                                             const std::string& renderer,
                                             const NodePtr& node,
                                             const std::string& input)
    {
        const PXR_NS::UsdShadeShader shader(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/" + renderer + "/" + node->getScriptName())));

        return shader.GetInput(PXR_NS::TfToken(input));
    }

    // Whether input connects to the material's interface input name.
    static void expectConnectedTo(const PXR_NS::UsdShadeMaterial& material,
                                  const PXR_NS::UsdShadeInput& input,
                                  const std::string& name)
    {
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;

        ASSERT_TRUE(input.GetConnectedSource(&source, &sourceName, &sourceType));
        EXPECT_EQ(material.GetPrim(), source.GetPrim());
        EXPECT_EQ(PXR_NS::TfToken(name), sourceName);
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType);
        EXPECT_FALSE(input.GetAttr().HasAuthoredValue());
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

} // namespace

TEST_F(ShaderParameterTest, TheNameDefaultsToTheNodeNameAndTheOutputFollowsTheType)
{
    NodePtr parameter = create(PLUGINID_NATRON_SHADERPARAMETER);
    ShaderParameter* effect = parameterEffect(parameter);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(ShaderParameter::sanitizeName(parameter->getScriptName()), effect->getParameterName());
    EXPECT_EQ(std::string("a_b_c"), ShaderParameter::sanitizeName("a.b-c"));
    EXPECT_EQ(std::string("_2x"), ShaderParameter::sanitizeName("2x"));
    EXPECT_EQ(std::string(kShaderParameterFallbackName), ShaderParameter::sanitizeName(""));

    ASSERT_EQ(1u, effect->getOutputPorts().size());
    EXPECT_EQ(std::string("float"), effect->getOutputPorts()[0].type);
    KnobChoicePtr type = attributeKnob<KnobChoice>(parameter, kShaderParameterParamType);
    ASSERT_TRUE(type != nullptr);
    type->setValue((int)ShaderParameterType::Color);
    ASSERT_EQ(1u, effect->getOutputPorts().size());
    EXPECT_EQ(std::string("color"), effect->getOutputPorts()[0].type);
    EXPECT_TRUE(effect->getAttributeKnob(kShaderParameterParamFloatValue)->getIsSecret());
    EXPECT_FALSE(effect->getAttributeKnob(kShaderParameterParamColorValue)->getIsSecret());
}

TEST_F(ShaderParameterTest, AFloatParameterAuthorsOneInterfaceInputEveryRendererConnectsTo)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr parameter = createParameter(ShaderParameterType::Float, "surfaceRoughness");
    ASSERT_TRUE(_output && bsdf && dwa && parameter);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    ASSERT_TRUE(shaderEffect(dwa)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(parameter, bsdf, "roughness"));
    ASSERT_TRUE(connectShaderPort(parameter, dwa, "roughness"));
    KnobDoublePtr value = attributeKnob<KnobDouble>(parameter, kShaderParameterParamFloatValue);
    ASSERT_TRUE(value != nullptr);
    value->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    value->setValueAtTime(10., 0.6, ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(1u, material.GetInterfaceInputs().size());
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

    expectConnectedTo(material, shaderInput(stage, "cycles", bsdf, "roughness"), "surfaceRoughness");
    expectConnectedTo(material, shaderInput(stage, "moonray", dwa, "roughness"), "surfaceRoughness");
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/cycles/" + parameter->getScriptName())).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/moonray/" + parameter->getScriptName())).IsValid());
    EXPECT_TRUE(warningOf(_builder).empty()) << warningOf(_builder);
}

TEST_F(ShaderParameterTest, AColorParameterAuthorsAColorInterfaceInput)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr parameter = createParameter(ShaderParameterType::Color, "tint");
    ASSERT_TRUE(_output && bsdf && parameter);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("base_color"));
    ASSERT_TRUE(connectShaderPort(parameter, bsdf, "base_color"));
    KnobColorPtr value = attributeKnob<KnobColor>(parameter, kShaderParameterParamColorValue);
    ASSERT_TRUE(value != nullptr);
    value->setValue(0.1, ViewSpec::all(), 0);
    value->setValue(0.4, ViewSpec::all(), 1);
    value->setValue(0.7, ViewSpec::all(), 2);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken("tint"));
    ASSERT_TRUE(interfaceInput.GetAttr().IsValid());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Color3f, interfaceInput.GetTypeName());
    PXR_NS::GfVec3f color;
    ASSERT_TRUE(interfaceInput.Get(&color, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(0.1f, color[0]);
    EXPECT_FLOAT_EQ(0.4f, color[1]);
    EXPECT_FLOAT_EQ(0.7f, color[2]);
    expectConnectedTo(material, shaderInput(stage, "cycles", bsdf, "base_color"), "tint");
    EXPECT_TRUE(warningOf(_builder).empty()) << warningOf(_builder);
}

TEST_F(ShaderParameterTest, TwoParametersSharingANameWarn)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr first = createParameter(ShaderParameterType::Float, "roughness");
    NodePtr second = createParameter(ShaderParameterType::Float, "roughness");
    ASSERT_TRUE(_output && bsdf && dwa && first && second);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    ASSERT_TRUE(shaderEffect(dwa)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(first, bsdf, "roughness"));
    ASSERT_TRUE(connectShaderPort(second, dwa, "roughness"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(1u, material.GetInterfaceInputs().size());
    const std::string warning = warningOf(_builder);
    EXPECT_NE(std::string::npos, warning.find(first->getScriptName())) << warning;
    EXPECT_NE(std::string::npos, warning.find(second->getScriptName())) << warning;
    EXPECT_NE(std::string::npos, warning.find("are named roughness")) << warning;
}

TEST_F(ShaderParameterTest, AParameterNamedAsAPromotedParameterWarns)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    NodePtr parameter = createParameter(ShaderParameterType::Float, "surfaceRoughness");
    ASSERT_TRUE(_output && bsdf && dwa && parameter);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobDoublePtr bsdfRoughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    ASSERT_TRUE(bsdfRoughness != nullptr);
    KnobIPtr promoted = bsdfRoughness->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "surfaceRoughness",
                                                               bsdfRoughness->getLabel(), bsdfRoughness->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_TRUE(shaderEffect(dwa)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(parameter, dwa, "roughness"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(1u, material.GetInterfaceInputs().size());
    expectConnectedTo(material, shaderInput(stage, "moonray", dwa, "roughness"), "surfaceRoughness");
    const std::string warning = warningOf(_builder);
    EXPECT_NE(std::string::npos, warning.find("are named surfaceRoughness")) << warning;

    KnobBoolPtr show = attributeKnob<KnobBool>(parameter, kShaderParameterParamShowOnBuilderPanel);
    ASSERT_TRUE(show != nullptr);
    show->setValue(true);
    EXPECT_FALSE(bool(parameterEffect(parameter)->getBuilderControl()));
    EXPECT_EQ(promoted, _builder->getKnobByName("surfaceRoughness"));
    EXPECT_NE(std::string::npos, warningOf(parameter).find("already has a parameter named surfaceRoughness")) << warningOf(parameter);
}

TEST_F(ShaderParameterTest, ShowOnBuilderPanelAddsAControlThatEditsTheParameter)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr parameter = createParameter(ShaderParameterType::Float, "gloss");
    ShaderParameter* effect = parameterEffect(parameter);
    ASSERT_TRUE(_output && bsdf && effect);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(shaderEffect(bsdf)->showPort("roughness"));
    ASSERT_TRUE(connectShaderPort(parameter, bsdf, "roughness"));
    KnobDoublePtr value = attributeKnob<KnobDouble>(parameter, kShaderParameterParamFloatValue);
    KnobBoolPtr show = attributeKnob<KnobBool>(parameter, kShaderParameterParamShowOnBuilderPanel);
    ASSERT_TRUE(value != nullptr);
    ASSERT_TRUE(show != nullptr);
    EXPECT_FALSE(bool(_builder->getKnobByName("gloss")));

    show->setValue(true);
    KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(_builder->getKnobByName("gloss"));
    ASSERT_TRUE(control != nullptr);
    EXPECT_EQ(KnobIPtr(control), value->getAliasMaster());
    EXPECT_EQ(KnobIPtr(control), effect->getBuilderControl());
    EXPECT_TRUE(warningOf(parameter).empty()) << warningOf(parameter);

    control->setValue(0.35, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.35, value->getValue());
    {
        const PXR_NS::UsdStageRefPtr stage = compose();
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
        float authored = 0.f;
        ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("gloss")).Get(&authored, PXR_NS::UsdTimeCode(1.)));
        EXPECT_FLOAT_EQ(0.35f, authored);
    }

    show->setValue(false);
    EXPECT_FALSE(bool(_builder->getKnobByName("gloss")));
    EXPECT_FALSE(bool(value->getAliasMaster()));
    EXPECT_FALSE(bool(effect->getBuilderControl()));
    EXPECT_DOUBLE_EQ(0.35, value->getValue());
}

TEST_F(ShaderParameterTest, TheBuilderControlSurvivesSaveAndReload)
{
    NodePtr parameter = createParameter(ShaderParameterType::Float, "gloss");
    ASSERT_TRUE(bool(parameter));
    KnobBoolPtr show = attributeKnob<KnobBool>(parameter, kShaderParameterParamShowOnBuilderPanel);
    ASSERT_TRUE(show != nullptr);
    show->setValue(true);
    KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(_builder->getKnobByName("gloss"));
    ASSERT_TRUE(control != nullptr);
    control->setValue(0.45, ViewSpec::all(), 0);

    const std::string builderName = _builder->getFullyQualifiedName();
    const std::string parameterName = parameter->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("parameter.ntpz"), &yaml));

    control.reset();
    show.reset();
    parameter.reset();
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("parameter.ntpz")));
    NodePtr builder = project->getNodeByFullySpecifiedName(builderName);
    NodePtr loaded = project->getNodeByFullySpecifiedName(parameterName);
    ASSERT_TRUE(bool(builder));
    ASSERT_TRUE(bool(loaded));
    ShaderParameter* effect = parameterEffect(loaded);
    ASSERT_TRUE(effect != nullptr);
    KnobDoublePtr reloaded = std::dynamic_pointer_cast<KnobDouble>(builder->getKnobByName("gloss"));
    ASSERT_TRUE(reloaded != nullptr);
    EXPECT_EQ(KnobIPtr(reloaded), effect->getBuilderControl());
    EXPECT_DOUBLE_EQ(0.45, reloaded->getValue());

    reloaded->setValue(0.65, ViewSpec::all(), 0);
    KnobDoublePtr value = attributeKnob<KnobDouble>(loaded, kShaderParameterParamFloatValue);
    ASSERT_TRUE(value != nullptr);
    EXPECT_DOUBLE_EQ(0.65, value->getValue());
}
