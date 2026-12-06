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

#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Two matched materials of a UsdPreviewSurface each, a third outside the pattern, and in /Looks a
// Scope that is not a material.
const char* const kAsset = R"(#usda 1.0
def Scope "Looks"
{
    def Material "A"
    {
        token outputs:surface.connect = </Looks/A/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            float inputs:metallic = 0
            float inputs:opacity = 0.8
            color3f inputs:diffuseColor = (0.2, 0.4, 0.6)
            color3f inputs:emissiveColor = (0, 0, 0)
            color3f inputs:specularColor = (0.1, 0.2, 0.3)
            normal3f inputs:normal.connect = </Looks/A/Normal.outputs:rgb>
            token outputs:surface
        }
        def Shader "Normal"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @tex.png@
            token inputs:wrapS = "repeat"
            string inputs:note = "plain"
            float3 outputs:rgb
        }
    }
    def Material "B"
    {
        token outputs:surface.connect = </Looks/B/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.6
            float inputs:metallic = 0.5
            float inputs:opacity = 1
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            color3f inputs:emissiveColor = (0, 0, 0)
            color3f inputs:specularColor = (0.3, 0.2, 0.1)
            token outputs:surface
        }
    }
    def Scope "Notes"
    {
    }
}
def Scope "Other"
{
    def Material "C"
    {
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.9
        }
    }
    def Material "D"
    {
        float inputs:gloss = 0.3
        token outputs:surface.connect = </Other/D/Surface.outputs:surface>
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness.connect = </Other/D.inputs:gloss>
            float inputs:metallic.connect = </Other/D.inputs:gloss>
            token outputs:surface
        }
    }
}
class Scope "Proto"
{
    def Material "M"
    {
        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.2
        }
    }
}
def Xform "Inst" (
    instanceable = true
    references = </Proto>
)
{
}
)";

PXR_NS::SdfLayerRefPtr
getTopLayer(const ScenePayload& payload)
{
    return payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

template <typename T>
T
getInput(const PXR_NS::UsdStageRefPtr& stage,
         const char* shader,
         const char* input)
{
    T value = T();
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(shader));
    const PXR_NS::UsdAttribute attribute = prim ? prim.GetAttribute(PXR_NS::TfToken(std::string("inputs:") + input)) : PXR_NS::UsdAttribute();
    EXPECT_TRUE(bool(attribute)) << shader << " " << input;
    if (attribute) {
        EXPECT_TRUE(attribute.Get(&value)) << shader << " " << input;
    }

    return value;
}

void
expectColor(const PXR_NS::GfVec3f& expected,
            const PXR_NS::GfVec3f& actual,
            const char* what)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-6) << what << " [" << i << "]";
    }
}
} // anonymous namespace

class USDShaderTweakTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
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
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // A USDShaderTweak over the asset, on the materials pattern matches.
    NodePtr createTweak(const std::string& pattern)
    {
        _reader = asset();
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
        EXPECT_TRUE(bool(node));
        if (!_reader || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(node->connectInput(_reader, 0));
        getKnob<KnobString>(node, kUSDShaderTweakParamMaterialPattern)->setValue(pattern);

        return node;
    }

    static std::shared_ptr<USDShaderTweak> effectOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<USDShaderTweak>(node->getEffectInstance());
    }

    static void setMode(const NodePtr& node,
                        int id,
                        USDShaderTweak::ModeEnum mode)
    {
        KnobChoicePtr knob = getKnob<KnobChoice>(node, USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowMode));
        ASSERT_TRUE(knob != nullptr);
        knob->setValue((int)mode);
    }

    static QString getWarning(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return (type == eMessageTypeWarning) ? message : QString();
    }

    QTemporaryDir _dir;
    NodePtr _reader;
};

TEST_F(USDShaderTweakTest, ARowsValueKnobIsOfThePickedType)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    const int colour = effect->addTweak("Surface", "inputs:diffuseColor", "color3f", std::vector<double> { 0.1, 0.2, 0.3 });
    const int scalar = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.5 });
    ASSERT_EQ(2u, effect->getTweakIds().size());
    EXPECT_EQ(std::string("color3f"), effect->getTweakType(colour));
    EXPECT_EQ(std::string("float"), effect->getTweakType(scalar));

    KnobColorPtr colourValue = getKnob<KnobColor>(node, USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowValue));
    ASSERT_TRUE(colourValue != nullptr);
    EXPECT_EQ(3, colourValue->getDimension());
    EXPECT_DOUBLE_EQ(0.2, colourValue->getValue(1));
    EXPECT_EQ(std::string("Tweak 1 Value"), colourValue->getLabel());
    KnobStringPtr input = getKnob<KnobString>(node, USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowInput));
    ASSERT_TRUE(input != nullptr);
    EXPECT_EQ(std::string("diffuseColor"), input->getValue());
    KnobDoublePtr scalarValue = getKnob<KnobDouble>(node, USDShaderTweak::getRowKnobName(scalar, kUSDShaderTweakRowValue));
    ASSERT_TRUE(scalarValue != nullptr);
    EXPECT_DOUBLE_EQ(0.5, scalarValue->getValue());

    // The saved list rebuilds the rows: a row typed differently gets a new Value knob.
    KnobStringPtr list = getKnob<KnobString>(node, kUSDShaderTweakParamTweakList);
    ASSERT_TRUE(list != nullptr);
    list->setValue(std::to_string(scalar) + "\tcolor3f\n");
    ASSERT_EQ(1u, effect->getTweakIds().size());
    EXPECT_EQ(scalar, effect->getTweakIds()[0]);
    EXPECT_TRUE(getKnob<KnobColor>(node, USDShaderTweak::getRowKnobName(scalar, kUSDShaderTweakRowValue)) != nullptr);
    EXPECT_TRUE(node->getKnobByName(USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowValue)) == nullptr);
}

TEST_F(USDShaderTweakTest, ReplaceAddAndMultiplyOnFloatAndColourInputs)
{
    NodePtr node = createTweak("/Looks/*");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    const int metallic = effect->addTweak("Surface", "metallic", "float", std::vector<double> { 0.75 });
    const int roughness = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.1 });
    setMode(node, roughness, USDShaderTweak::eModeAdd);
    const int opacity = effect->addTweak("Surface", "opacity", "float", std::vector<double> { 0.5 });
    setMode(node, opacity, USDShaderTweak::eModeMultiply);
    (void)effect->addTweak("Surface", "emissiveColor", "color3f", std::vector<double> { 0.1, 0.2, 0.3 });
    const int specular = effect->addTweak("Surface", "specularColor", "color3f", std::vector<double> { 0.1, 0.1, 0.1 });
    setMode(node, specular, USDShaderTweak::eModeAdd);
    const int diffuse = effect->addTweak("Surface", "diffuseColor", "color3f", std::vector<double> { 2., 0.5, 1. });
    setMode(node, diffuse, USDShaderTweak::eModeMultiply);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);

    EXPECT_NEAR(0.75f, getInput<float>(stage, "/Looks/A/Surface", "metallic"), 1e-6);
    EXPECT_NEAR(0.75f, getInput<float>(stage, "/Looks/B/Surface", "metallic"), 1e-6);
    EXPECT_NEAR(0.5f, getInput<float>(stage, "/Looks/A/Surface", "roughness"), 1e-6);
    EXPECT_NEAR(0.7f, getInput<float>(stage, "/Looks/B/Surface", "roughness"), 1e-6);
    EXPECT_NEAR(0.4f, getInput<float>(stage, "/Looks/A/Surface", "opacity"), 1e-6);
    EXPECT_NEAR(0.5f, getInput<float>(stage, "/Looks/B/Surface", "opacity"), 1e-6);
    expectColor(PXR_NS::GfVec3f(0.1f, 0.2f, 0.3f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/A/Surface", "emissiveColor"), "A emissive");
    expectColor(PXR_NS::GfVec3f(0.1f, 0.2f, 0.3f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/B/Surface", "emissiveColor"), "B emissive");
    expectColor(PXR_NS::GfVec3f(0.2f, 0.3f, 0.4f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/A/Surface", "specularColor"), "A specular");
    expectColor(PXR_NS::GfVec3f(0.4f, 0.3f, 0.2f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/B/Surface", "specularColor"), "B specular");
    expectColor(PXR_NS::GfVec3f(0.4f, 0.2f, 0.6f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/A/Surface", "diffuseColor"), "A diffuse");
    expectColor(PXR_NS::GfVec3f(1.f, 0.25f, 0.5f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/B/Surface", "diffuseColor"), "B diffuse");
    EXPECT_NEAR(0.9f, getInput<float>(stage, "/Other/C/Surface", "roughness"), 1e-6);

    // The node's layer holds overs of the inputs, of their own types.
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/Looks/B/Surface"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier());
    EXPECT_EQ(6u, spec->GetProperties().size());
    PXR_NS::SdfAttributeSpecHandle diffuseSpec = layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/B/Surface.inputs:diffuseColor"));
    ASSERT_TRUE(bool(diffuseSpec));
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Color3f, diffuseSpec->GetTypeName());
    EXPECT_FALSE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/Other/C/Surface"))));

    // The input scene is left as it was.
    ScenePayload input;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(_reader, &input));
    PXR_NS::UsdStageRefPtr upstream = SceneOps::compose(input);
    ASSERT_TRUE(upstream != nullptr);
    EXPECT_NEAR(0.4f, getInput<float>(upstream, "/Looks/A/Surface", "roughness"), 1e-6);
    EXPECT_NEAR(0.f, getInput<float>(upstream, "/Looks/A/Surface", "metallic"), 1e-6);
    expectColor(PXR_NS::GfVec3f(0.5f, 0.5f, 0.5f), getInput<PXR_NS::GfVec3f>(upstream, "/Looks/B/Surface", "diffuseColor"), "upstream B diffuse");
    PXR_NS::SdfLayerRefPtr upstreamTop = getTopLayer(input);
    ASSERT_TRUE(upstreamTop != nullptr);
    EXPECT_NE(layer, upstreamTop);
    PXR_NS::SdfAttributeSpecHandle untouched = upstreamTop->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/B/Surface.inputs:diffuseColor"));
    if (untouched) {
        EXPECT_EQ(PXR_NS::VtValue(PXR_NS::GfVec3f(0.5f, 0.5f, 0.5f)), untouched->GetDefaultValue());
    }
}

TEST_F(USDShaderTweakTest, AMissingInputWarnsWhileTheOtherRowsApply)
{
    NodePtr node = createTweak("/Looks/*");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addTweak("Surface", "sheen", "float", std::vector<double> { 1. });
    (void)effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.3 });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const QString warning = getWarning(node);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("inputs:sheen"))) << warning.toStdString();
    EXPECT_TRUE(warning.contains(QString::fromUtf8("/Looks/A/Surface"))) << warning.toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(0.3f, getInput<float>(stage, "/Looks/A/Surface", "roughness"), 1e-6);
    EXPECT_NEAR(0.3f, getInput<float>(stage, "/Looks/B/Surface", "roughness"), 1e-6);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Looks/A/Surface")).GetAttribute(PXR_NS::TfToken("inputs:sheen")));

    getKnob<KnobBool>(node, kUSDShaderTweakParamIgnoreMissing)->setValue(true);
    ScenePayload ignored;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &ignored));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
}

TEST_F(USDShaderTweakTest, RowsOnOneInputApplyInListOrder)
{
    NodePtr node = createTweak("/Looks/B");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addTweak("Surface", "roughness", "float", std::vector<double> { 1. });
    const int added = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.25 });
    setMode(node, added, USDShaderTweak::eModeAdd);
    const int multiplied = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 2. });
    setMode(node, multiplied, USDShaderTweak::eModeMultiply);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(2.5f, getInput<float>(stage, "/Looks/B/Surface", "roughness"), 1e-6);

    getKnob<KnobBool>(node, USDShaderTweak::getRowKnobName(added, kUSDShaderTweakRowEnabled))->setValue(false);
    ScenePayload disabled;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &disabled));
    stage = SceneOps::compose(disabled);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(2.f, getInput<float>(stage, "/Looks/B/Surface", "roughness"), 1e-6);
}

TEST_F(USDShaderTweakTest, RefusedRowsWarnByName)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int token = effect->addTweak("Normal", "wrapS", "token", std::vector<double>(), "clamp");
    setMode(node, token, USDShaderTweak::eModeAdd);
    (void)effect->addTweak("Surface", "normal", "normal3f", std::vector<double> { 0., 0., 1. });
    (void)effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.3 });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const QString warning = getWarning(node);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("Tweak %1:").arg(token))) << warning.toStdString();
    EXPECT_TRUE(warning.contains(QString::fromUtf8("inputs:wrapS"))) << warning.toStdString();
    EXPECT_TRUE(warning.contains(QString::fromUtf8("another shader's output"))) << warning.toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(PXR_NS::TfToken("repeat"), getInput<PXR_NS::TfToken>(stage, "/Looks/A/Normal", "wrapS"));
    EXPECT_NEAR(0.3f, getInput<float>(stage, "/Looks/A/Surface", "roughness"), 1e-6);
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    EXPECT_FALSE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:normal"))));

    // Replace is allowed on a token input.
    setMode(node, token, USDShaderTweak::eModeReplace);
    ScenePayload replaced;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &replaced));
    stage = SceneOps::compose(replaced);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(PXR_NS::TfToken("clamp"), getInput<PXR_NS::TfToken>(stage, "/Looks/A/Normal", "wrapS"));
}

// A shader input that reads the material's interface input is tweaked through that input, and two
// rows on shader inputs reading the same interface input stack on it in list order.
TEST_F(USDShaderTweakTest, AModeSwitchedWhileARenderReadsTheRowsIsAppliedOnceOnTheNextRender)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int opacity = effect->addTweak("Surface", "opacity", "float", std::vector<double> { 0.5 });

    struct HookGuard {
        ~HookGuard() { USDShaderTweak::setRowsReadHookForTesting(std::function<void()>()); }
    } guard;
    bool switched = false;
    USDShaderTweak::setRowsReadHookForTesting([&node, &switched, opacity]() {
        if (!switched) {
            switched = true;
            setMode(node, opacity, USDShaderTweak::eModeMultiply);
        }
    });

    ScenePayload raced;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &raced));
    ASSERT_TRUE(switched);
    USDShaderTweak::setRowsReadHookForTesting(std::function<void()>());

    // The layer the first render authored from the Replace it read must not stand for Multiply.
    for (int pass = 0; pass < 2; ++pass) {
        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(stage != nullptr);
        EXPECT_NEAR(0.4f, getInput<float>(stage, "/Looks/A/Surface", "opacity"), 1e-6) << "pass " << pass;
    }
}

TEST_F(USDShaderTweakTest, AnInputReadingTheInterfaceTweaksTheInterfaceInput)
{
    NodePtr node = createTweak("/Other/D");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int added = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.2 });
    setMode(node, added, USDShaderTweak::eModeAdd);
    const int multiplied = effect->addTweak("Surface", "metallic", "float", std::vector<double> { 2. });
    setMode(node, multiplied, USDShaderTweak::eModeMultiply);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getWarning(node).toStdString();
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(1.f, getInput<float>(stage, "/Other/D", "gloss"), 1e-6);
    const PXR_NS::UsdShadeShader surface(stage->GetPrimAtPath(PXR_NS::SdfPath("/Other/D/Surface")));
    ASSERT_TRUE(bool(surface));
    EXPECT_TRUE(PXR_NS::UsdShadeConnectableAPI::HasConnectedSource(surface.GetInput(PXR_NS::TfToken("roughness"))));
    EXPECT_TRUE(PXR_NS::UsdShadeConnectableAPI::HasConnectedSource(surface.GetInput(PXR_NS::TfToken("metallic"))));

    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    EXPECT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Other/D.inputs:gloss"))));
    EXPECT_FALSE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Other/D/Surface.inputs:roughness"))));
    EXPECT_FALSE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Other/D/Surface.inputs:metallic"))));
}

TEST_F(USDShaderTweakTest, AddAndMultiplyOnAssetAndStringInputsAreRefused)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int file = effect->addTweak("Normal", "file", "asset", std::vector<double>(), "other.png");
    setMode(node, file, USDShaderTweak::eModeMultiply);
    const int note = effect->addTweak("Normal", "note", "string", std::vector<double>(), "more");
    setMode(node, note, USDShaderTweak::eModeAdd);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const QString warning = getWarning(node);
    for (const int id : { file, note }) {
        const QString row = QString::fromUtf8("Tweak %1:").arg(id);
        const int start = warning.indexOf(row);
        ASSERT_TRUE(start >= 0) << warning.toStdString();
        int end = warning.indexOf(QString::fromUtf8("Tweak "), start + row.size());
        const QString line = warning.mid(start, (end < 0) ? -1 : end - start);
        EXPECT_TRUE(line.contains(QString::fromUtf8((id == file) ? "inputs:file" : "inputs:note"))) << line.toStdString();
        EXPECT_TRUE(line.contains(QString::fromUtf8("can only be replaced"))) << line.toStdString();
    }
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string("tex.png"), getInput<PXR_NS::SdfAssetPath>(stage, "/Looks/A/Normal", "file").GetAssetPath());
    EXPECT_EQ(std::string("plain"), getInput<std::string>(stage, "/Looks/A/Normal", "note"));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    EXPECT_FALSE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Normal.inputs:file"))));
    EXPECT_FALSE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Normal.inputs:note"))));
}

TEST_F(USDShaderTweakTest, ARowAddedBeforeItsSceneTakesTheInputsTypeOnceARenderFindsIt)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    // As Add Tweak and a typed Shader and Input: no type, no pattern, no scene yet.
    const int id = effect->addTweak("Surface", "diffuseColor", std::string());
    EXPECT_EQ(std::string("float"), effect->getTweakType(id));

    _reader = asset();
    ASSERT_TRUE(_reader != nullptr);
    ASSERT_TRUE(node->connectInput(_reader, 0));
    getKnob<KnobString>(node, kUSDShaderTweakParamMaterialPattern)->setValue("/Looks/A");
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    // The retype is posted to the main thread.
    QCoreApplication::processEvents();

    EXPECT_EQ(std::string("color3f"), effect->getTweakType(id));
    KnobColorPtr value = getKnob<KnobColor>(node, USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowValue));
    ASSERT_TRUE(value != nullptr);
    EXPECT_EQ(3, value->getDimension());
    KnobStringPtr input = getKnob<KnobString>(node, USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowInput));
    ASSERT_TRUE(input != nullptr);
    EXPECT_EQ(std::string("diffuseColor"), input->getValue());

    // Once retyped, the row applies, and a row on an input of its own type is left as it is.
    value->setValue(0.7, ViewSpec::all(), 0);
    ScenePayload retyped;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &retyped));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(retyped);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(0.7f, getInput<PXR_NS::GfVec3f>(stage, "/Looks/A/Surface", "diffuseColor")[0], 1e-6);
    EXPECT_TRUE(getWarning(node).isEmpty()) << getWarning(node).toStdString();
}

TEST_F(USDShaderTweakTest, AnInstancedMaterialWarnsNamingTheInstance)
{
    NodePtr node = createTweak("/Inst/M");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.3 });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const QString warning = getWarning(node);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("/Inst"))) << warning.toStdString();
    EXPECT_TRUE(warning.contains(QString::fromUtf8("instance"))) << warning.toStdString();
}

TEST_F(USDShaderTweakTest, APatternMatchingNoMaterialWarns)
{
    NodePtr node = createTweak("/Looks/Notes");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    (void)effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.3 });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(getWarning(node).isEmpty());
}

TEST_F(USDShaderTweakTest, AnAnimatedValueIsAuthoredAsTimeSamples)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int id = effect->addTweak("Surface", "roughness", "float");
    KnobDoublePtr value = getKnob<KnobDouble>(node, USDShaderTweak::getRowKnobName(id, kUSDShaderTweakRowValue));
    ASSERT_TRUE(value != nullptr);
    value->setValueAtTime(1., 0.1, ViewSpec::all(), 0);
    value->setValueAtTime(10., 0.9, ViewSpec::all(), 0);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:roughness"));
    ASSERT_TRUE(bool(spec));
    EXPECT_GT(layer->GetNumTimeSamplesForPath(spec->GetPath()), 1u);
}

TEST_F(USDShaderTweakTest, AListEditThatRetypesARowMovesTheHash)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSHADERTWEAK));
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int id = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.5 });
    const U64 before = node->getHashValue();

    KnobStringPtr list = getKnob<KnobString>(node, kUSDShaderTweakParamTweakList);
    ASSERT_TRUE(list != nullptr);
    list->setValue(std::to_string(id) + "\tcolor3f\n");
    ASSERT_EQ(std::string("color3f"), effect->getTweakType(id));
    EXPECT_NE(before, node->getHashValue());
}

TEST_F(USDShaderTweakTest, RowsValuesAndAnimationSurviveSaveAndLoad)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    const std::string name = node->getScriptName();
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int colour = effect->addTweak("Surface", "diffuseColor", "color3f", std::vector<double> { 0.5, 0.5, 0.5 });
    const int scalar = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.5 });
    setMode(node, scalar, USDShaderTweak::eModeMultiply);
    KnobColorPtr value = getKnob<KnobColor>(node, USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowValue));
    ASSERT_TRUE(value != nullptr);
    value->setValueAtTime(1., 0.8, ViewSpec::all(), 0);
    value->setValueAtTime(21., 0.1, ViewSpec::all(), 0);

    ProjectPtr project = getApp()->getProject();
    const QString dirPath = _dir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("shader-tweak.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    node.reset();
    effect.reset();
    value.reset();
    _reader.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(loaded != nullptr);
    std::shared_ptr<USDShaderTweak> loadedEffect = effectOf(loaded);
    ASSERT_TRUE(loadedEffect != nullptr);
    ASSERT_EQ((std::vector<int> { colour, scalar }), loadedEffect->getTweakIds());
    EXPECT_EQ(std::string("color3f"), loadedEffect->getTweakType(colour));
    EXPECT_EQ(std::string("float"), loadedEffect->getTweakType(scalar));

    // Each row's knobs exist once: the load fills the rows it built rather than adding more.
    const std::string valueName = USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowValue);
    int named = 0;
    for (const KnobIPtr& knob : loaded->getKnobs()) {
        named += (knob && (knob->getName() == valueName)) ? 1 : 0;
    }
    EXPECT_EQ(1, named);

    KnobColorPtr loadedValue = getKnob<KnobColor>(loaded, valueName);
    ASSERT_TRUE(loadedValue != nullptr);
    ASSERT_EQ(3, loadedValue->getDimension());
    EXPECT_TRUE(loadedValue->isAnimated(0));
    EXPECT_DOUBLE_EQ(0.8, loadedValue->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(0.1, loadedValue->getValueAtTime(21., 0));
    EXPECT_DOUBLE_EQ(0.5, loadedValue->getValue(1));
    KnobStringPtr input = getKnob<KnobString>(loaded, USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowInput));
    ASSERT_TRUE(input != nullptr);
    EXPECT_EQ(std::string("diffuseColor"), input->getValue());
    KnobChoicePtr mode = getKnob<KnobChoice>(loaded, USDShaderTweak::getRowKnobName(scalar, kUSDShaderTweakRowMode));
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ((int)USDShaderTweak::eModeMultiply, mode->getValue());
    KnobDoublePtr scalarValue = getKnob<KnobDouble>(loaded, USDShaderTweak::getRowKnobName(scalar, kUSDShaderTweakRowValue));
    ASSERT_TRUE(scalarValue != nullptr);
    EXPECT_DOUBLE_EQ(0.5, scalarValue->getValue());

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(loaded, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    EXPECT_GT(layer->GetNumTimeSamplesForPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:diffuseColor")), 1u);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_NEAR(0.2f, getInput<float>(stage, "/Looks/A/Surface", "roughness"), 1e-6);
}

TEST_F(USDShaderTweakTest, RemovingARowDropsItsTweakFromTheLayer)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    std::shared_ptr<USDShaderTweak> effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);
    const int colour = effect->addTweak("Surface", "diffuseColor", "color3f", std::vector<double> { 0.8, 0.1, 0.1 });
    const int scalar = effect->addTweak("Surface", "roughness", "float", std::vector<double> { 0.3 });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    ASSERT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:diffuseColor"))));
    ASSERT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:roughness"))));
    const U64 before = node->getHashValue();

    // The row's Remove button removes it on the next event loop pass.
    KnobButtonPtr remove = getKnob<KnobButton>(node, USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowRemove));
    ASSERT_TRUE(remove != nullptr);
    remove->trigger();
    remove.reset();
    QCoreApplication::processEvents();
    ASSERT_EQ((std::vector<int> { scalar }), effect->getTweakIds());
    EXPECT_TRUE(node->getKnobByName(USDShaderTweak::getRowKnobName(colour, kUSDShaderTweakRowValue)) == nullptr);
    EXPECT_NE(before, node->getHashValue());

    ScenePayload removed;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &removed));
    PXR_NS::SdfLayerRefPtr removedLayer = getTopLayer(removed);
    ASSERT_TRUE(removedLayer != nullptr);
    EXPECT_NE(layer, removedLayer);
    EXPECT_FALSE(bool(removedLayer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:diffuseColor"))));
    EXPECT_TRUE(bool(removedLayer->GetAttributeAtPath(PXR_NS::SdfPath("/Looks/A/Surface.inputs:roughness"))));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(removed);
    ASSERT_TRUE(stage != nullptr);
    expectColor(PXR_NS::GfVec3f(0.2f, 0.4f, 0.6f), getInput<PXR_NS::GfVec3f>(stage, "/Looks/A/Surface", "diffuseColor"), "A diffuse");
    EXPECT_NEAR(0.3f, getInput<float>(stage, "/Looks/A/Surface", "roughness"), 1e-6);
}

TEST_F(USDShaderTweakTest, TheHelpPageCarriesTheBundledReference)
{
    NodePtr node = createTweak("/Looks/A");
    ASSERT_TRUE(node != nullptr);
    const QString page = node->makeDocumentation(false);
    EXPECT_TRUE(page.contains(QString::fromUtf8("## Image swaps"))) << page.toStdString();
    EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:"))) << page.toStdString();
}
