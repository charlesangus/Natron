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

#include <cmath>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDOpenPBR.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
void
setString(const NodePtr& node,
          const std::string& name,
          const std::string& value)
{
    KnobStringBase* knob = dynamic_cast<KnobStringBase*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

void
setBool(const NodePtr& node,
        const char* name,
        bool value)
{
    KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = 0;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);

    return message.toStdString();
}

// The shader output input reads from, with its name in *outputName; invalid for an unconnected one.
PXR_NS::UsdShadeShader
sourceOf(const PXR_NS::UsdShadeInput& input,
         PXR_NS::TfToken* outputName = nullptr)
{
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;

    if (!input || !input.GetConnectedSource(&source, &sourceName, &sourceType)) {
        return PXR_NS::UsdShadeShader();
    }
    if (outputName) {
        *outputName = sourceName;
    }

    return PXR_NS::UsdShadeShader(source.GetPrim());
}

PXR_NS::TfToken
idOf(const PXR_NS::UsdShadeShader& shader)
{
    PXR_NS::TfToken id;

    if (shader) {
        shader.GetShaderId(&id);
    }

    return id;
}

// The shader a surface output of the material for renderContext ("" for the universal one) reads.
PXR_NS::UsdShadeShader
surfaceOf(const PXR_NS::UsdShadeMaterial& material,
          const std::string& renderContext)
{
    const PXR_NS::UsdShadeOutput output = material ? material.GetSurfaceOutput(PXR_NS::TfToken(renderContext)) : PXR_NS::UsdShadeOutput();
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;

    if (!output || !output.GetConnectedSource(&source, &sourceName, &sourceType)) {
        return PXR_NS::UsdShadeShader();
    }

    return PXR_NS::UsdShadeShader(source.GetPrim());
}

PXR_NS::UsdShadeShader
mtlxSurfaceOf(const PXR_NS::UsdStageRefPtr& stage)
{
    return surfaceOf(PXR_NS::UsdShadeMaterial(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1"))), "mtlx");
}

PXR_NS::UsdShadeShader
previewSurfaceOf(const PXR_NS::UsdStageRefPtr& stage)
{
    return surfaceOf(PXR_NS::UsdShadeMaterial(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1"))), "");
}

std::string
assetOf(const PXR_NS::UsdShadeShader& shader)
{
    PXR_NS::SdfAssetPath file;

    if (!shader || !shader.GetInput(PXR_NS::TfToken("file")).Get(&file)) {
        return std::string();
    }

    return file.GetAssetPath();
}
} // anonymous namespace

class USDOpenPBRTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    // A node of pluginID named name, its inputs connected in order.
    NodePtr node(const char* pluginID,
                 const char* name,
                 const std::vector<NodePtr>& inputs = std::vector<NodePtr>())
    {
        NodePtr result = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(result)) << pluginID;
        if (!result) {
            return result;
        }
        result->setScriptName(name);
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            EXPECT_TRUE(result->connectInput(inputs[i], (int)i)) << name << " input " << i;
        }

        return result;
    }

    std::size_t sampleCount()
    {
        double first = 0.;
        double last = 0.;

        getApp()->getProject()->getFrameRange(&first, &last);

        return (std::size_t)(std::floor(last) - std::ceil(first) + 1);
    }

    // Writes geometry through a flattened USDWrite on a render thread, as a write runs, and opens
    // the file.
    PXR_NS::UsdStageRefPtr exportAndOpen(const NodePtr& geometry,
                                         const QString& path)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        EXPECT_TRUE(bool(writer));
        if (!writer) {
            return PXR_NS::UsdStageRefPtr();
        }
        EXPECT_TRUE(writer->connectInput(geometry, 0));
        KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(writer->getKnobByName(kUSDWriteParamFile).get());
        KnobChoice* exportMode = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamExportMode).get());
        KnobChoice* frameRange = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamFrameRange).get());
        KnobInt* first = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamFirstFrame).get());
        KnobInt* last = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamLastFrame).get());
        KnobBool* exportLiveTextures = dynamic_cast<KnobBool*>(writer->getKnobByName(kUSDWriteParamExportLiveTextures).get());
        EXPECT_TRUE(file && exportMode && frameRange && first && last && exportLiveTextures);
        if (!(file && exportMode && frameRange && first && last && exportLiveTextures)) {
            return PXR_NS::UsdStageRefPtr();
        }
        file->setValue(path.toStdString());
        exportMode->setValue((int)USDWrite::eExportModeFlattened);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);
        exportLiveTextures->setValue(false);

        USDWrite* write = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
        EXPECT_TRUE(write != NULL);
        if (!write) {
            return PXR_NS::UsdStageRefPtr();
        }
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() { status = write->writeFrameRange(1, 1, ViewIdx(0)); });
        renderThread.join();
        EXPECT_EQ(eStatusOK, status);

        return PXR_NS::UsdStage::Open(path.toStdString());
    }
};

TEST_F(USDOpenPBRTest, ADefaultNodeAuthorsTheSurfaceWithNoInputValues)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    EXPECT_EQ(kUSDOpenPBRInputCount, material->getNInputs());
    EXPECT_EQ(std::string("/Material1"), dynamic_cast<KnobString*>(material->getKnobByName(kSceneParamPrimPath).get())->getValue());

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    EXPECT_EQ(PXR_NS::TfToken(kUSDOpenPBRNodeDef), idOf(surface));
    for (const PXR_NS::UsdShadeInput& input : surface.GetInputs(false)) {
        ADD_FAILURE() << "authored " << input.GetBaseName().GetString();
    }
    EXPECT_FALSE(material->hasPersistentMessage()) << warningOf(material);
}

TEST_F(USDOpenPBRTest, EveryInputHasAKnobLabelledFromItsName)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    int textures = 0;
    int spaces = 0;
    for (const USDOpenPBRInputSpec& spec : kUSDOpenPBRInputSpecs) {
        const KnobIPtr value = material->getKnobByName(spec.name);
        ASSERT_TRUE(bool(value)) << spec.name;
        const KnobIPtr texture = material->getKnobByName(std::string(spec.name) + kUSDOpenPBRTextureSuffix);
        const KnobIPtr space = material->getKnobByName(std::string(spec.name) + kUSDOpenPBRColorSpaceSuffix);
        textures += texture ? 1 : 0;
        spaces += space ? 1 : 0;
        EXPECT_EQ(spec.type == eUSDOpenPBRValueTypeBoolean, !texture) << spec.name;
        EXPECT_EQ(spec.type == eUSDOpenPBRValueTypeColor3, bool(space)) << spec.name;
        if (texture) {
            EXPECT_EQ(value->getLabel() + " Texture", texture->getLabel());
        }
    }
    EXPECT_EQ(40, textures);
    EXPECT_EQ(9, spaces);
    EXPECT_EQ(std::string("Base Color"), material->getKnobByName("base_color")->getLabel());
    EXPECT_EQ(std::string("Specular IOR"), material->getKnobByName("specular_ior")->getLabel());
    EXPECT_EQ(std::string("Transmission Dispersion Abbe Number"), material->getKnobByName("transmission_dispersion_abbe_number")->getLabel());
    EXPECT_EQ(std::string("Base Color Colorspace"), material->getKnobByName(std::string("base_color") + kUSDOpenPBRColorSpaceSuffix)->getLabel());
    EXPECT_EQ(std::string("Use Alpha"), material->getKnobByName(kUSDOpenPBRParamUseAlpha)->getLabel());
}

TEST_F(USDOpenPBRTest, TheKnobTableMatchesTheNodedef)
{
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(kUSDOpenPBRNodeDef);
    ASSERT_TRUE(bool(nodeDef));
    const std::vector<MaterialX::InputPtr> inputs = nodeDef->getActiveInputs();
    ASSERT_EQ((std::size_t)kUSDOpenPBRSurfaceInputCount, inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const MaterialX::InputPtr& input = inputs[i];
        const USDOpenPBRInputSpec& spec = kUSDOpenPBRInputSpecs[i];
        const std::string name = input->getName();
        ASSERT_EQ(name, std::string(spec.name)) << "input " << i;
        EXPECT_EQ(input->getAttribute("uifolder"), std::string(spec.folder)) << name;
        const std::string type = input->getType();
        switch (spec.type) {
        case eUSDOpenPBRValueTypeFloat:
            EXPECT_EQ(std::string("float"), type) << name;
            break;
        case eUSDOpenPBRValueTypeColor3:
            EXPECT_EQ(std::string("color3"), type) << name;
            break;
        case eUSDOpenPBRValueTypeVector3:
            EXPECT_EQ(std::string("vector3"), type) << name;
            break;
        case eUSDOpenPBRValueTypeBoolean:
            EXPECT_EQ(std::string("boolean"), type) << name;
            break;
        }
        EXPECT_EQ(input->hasDefaultGeomPropString(), spec.fromGeometry) << name;
        if (spec.fromGeometry) {
            continue;
        }
        const MaterialX::ValuePtr value = input->getValue();
        ASSERT_TRUE(bool(value)) << name;
        if (type == "float") {
            EXPECT_FLOAT_EQ(value->asA<float>(), (float)spec.value[0]) << name;
            const auto bound = [&input](const char* attribute, double table) {
                if (input->hasAttribute(attribute)) {
                    EXPECT_DOUBLE_EQ(std::stod(input->getAttribute(attribute)), table) << input->getName() << " " << attribute;
                }
            };
            bound("uimin", spec.minimum);
            bound("uimax", spec.maximum);
            bound(input->hasAttribute("uisoftmin") ? "uisoftmin" : "uimin", spec.displayMinimum);
            bound(input->hasAttribute("uisoftmax") ? "uisoftmax" : "uimax", spec.displayMaximum);
            EXPECT_EQ(input->hasAttribute("uimax"), std::isfinite(spec.maximum)) << name;
        } else if (type == "color3") {
            const MaterialX::Color3 color = value->asA<MaterialX::Color3>();
            for (int d = 0; d < 3; ++d) {
                EXPECT_FLOAT_EQ(color[d], (float)spec.value[d]) << name << " " << d;
            }
        } else if (type == "boolean") {
            EXPECT_EQ(value->asA<bool>(), spec.value[0] != 0.) << name;
        }
    }
}

TEST_F(USDOpenPBRTest, SettingCoatWeightAuthorsOnlyThatValue)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    KnobDouble* coatWeight = dynamic_cast<KnobDouble*>(material->getKnobByName("coat_weight").get());
    ASSERT_TRUE(coatWeight != NULL);
    coatWeight->setValue(0.7);
    setBool(material, "geometry_thin_walled", true);

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    float value = 0.f;
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("coat_weight")).Get(&value));
    EXPECT_FLOAT_EQ(0.7f, value);
    const PXR_NS::UsdShadeInput thinWalled = surface.GetInput(PXR_NS::TfToken("geometry_thin_walled"));
    bool walled = false;
    ASSERT_TRUE(thinWalled.Get(&walled));
    EXPECT_TRUE(walled);
    EXPECT_EQ(PXR_NS::SdfVariabilityUniform, thinWalled.GetAttr().GetVariability());
    EXPECT_EQ((std::size_t)2, surface.GetInputs(false).size());
}

TEST_F(USDOpenPBRTest, AnAnimatedBaseColorAuthorsTimeSamples)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    KnobColor* color = dynamic_cast<KnobColor*>(material->getKnobByName("base_color").get());
    ASSERT_TRUE(color != NULL);
    color->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    color->setValueAtTime(10., 0.9, ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    const PXR_NS::UsdAttribute baseColor = surface.GetInput(PXR_NS::TfToken("base_color")).GetAttr();
    ASSERT_TRUE(bool(baseColor));
    std::vector<double> times;
    ASSERT_TRUE(baseColor.GetTimeSamples(&times));
    EXPECT_EQ(sampleCount(), times.size());
    std::set<float> reds;
    for (double time : times) {
        PXR_NS::GfVec3f value;
        ASSERT_TRUE(baseColor.Get(&value, PXR_NS::UsdTimeCode(time)));
        reds.insert(value[0]);
        EXPECT_FLOAT_EQ(0.8f, value[1]);
    }
    EXPECT_LT((std::size_t)1, reds.size());
}

TEST_F(USDOpenPBRTest, AColourTextureIsReadInItsColorspaceAndAMissingOneWarns)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string missing = dir.filePath(QString::fromUtf8("missing_albedo.exr")).toStdString();
    setString(material, std::string("base_color") + kUSDOpenPBRTextureSuffix, missing);
    KnobChoice* menu = dynamic_cast<KnobChoice*>(material->getKnobByName(std::string("base_color") + kUSDOpenPBRColorSpaceSuffix).get());
    ASSERT_TRUE(menu != NULL);
    std::string picked;
    for (const ChoiceOption& entry : menu->getEntries_mt_safe()) {
        if (entry.id != OcioSpaceKnobs::projectDefaultID()) {
            picked = entry.id;
        }
    }
    ASSERT_FALSE(picked.empty());
    menu->setValueFromID(picked, 0);

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader image = sourceOf(surface.GetInput(PXR_NS::TfToken("base_color")), &outputName);
    ASSERT_TRUE(bool(image));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), idOf(image));
    EXPECT_EQ(PXR_NS::TfToken("out"), outputName);
    EXPECT_EQ(missing, assetOf(image));
    EXPECT_EQ(PXR_NS::TfToken(picked), image.GetInput(PXR_NS::TfToken("file")).GetAttr().GetColorSpace());
    const PXR_NS::UsdShadeShader texcoord = sourceOf(image.GetInput(PXR_NS::TfToken("texcoord")));
    EXPECT_EQ(PXR_NS::TfToken("ND_texcoord_vector2"), idOf(texcoord));

    const std::string warning = warningOf(material);
    EXPECT_NE(std::string::npos, warning.find(missing)) << warning;
}

TEST_F(USDOpenPBRTest, ARoughnessTextureIsReadRawThroughTheSharedCoordinates)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    setString(material, std::string("specular_roughness") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/rough.exr"));
    setString(material, std::string("base_metalness") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/metal.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    const PXR_NS::UsdShadeShader rough = sourceOf(surface.GetInput(PXR_NS::TfToken("specular_roughness")));
    const PXR_NS::UsdShadeShader metal = sourceOf(surface.GetInput(PXR_NS::TfToken("base_metalness")));
    ASSERT_TRUE(bool(rough));
    ASSERT_TRUE(bool(metal));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_float"), idOf(rough));
    EXPECT_EQ(std::string("/nonexistent/rough.exr"), assetOf(rough));
    EXPECT_FALSE(rough.GetInput(PXR_NS::TfToken("file")).GetAttr().HasColorSpace());
    EXPECT_EQ(sourceOf(rough.GetInput(PXR_NS::TfToken("texcoord"))).GetPath(), sourceOf(metal.GetInput(PXR_NS::TfToken("texcoord"))).GetPath());
}

TEST_F(USDOpenPBRTest, ANormalTextureGoesThroughANormalMap)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    setString(material, std::string("geometry_normal") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/normal.exr"));
    setString(material, std::string("geometry_tangent") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/tangent.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    const PXR_NS::UsdShadeShader normalMap = sourceOf(surface.GetInput(PXR_NS::TfToken("geometry_normal")));
    EXPECT_EQ(PXR_NS::TfToken("ND_normalmap_float"), idOf(normalMap));
    const PXR_NS::UsdShadeShader image = sourceOf(normalMap.GetInput(PXR_NS::TfToken("in")));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_vector3"), idOf(image));
    EXPECT_EQ(std::string("/nonexistent/normal.exr"), assetOf(image));
    EXPECT_FALSE(image.GetInput(PXR_NS::TfToken("file")).GetAttr().HasColorSpace());
    // The tangent is read as it is, with no normal map.
    const PXR_NS::UsdShadeShader tangent = sourceOf(surface.GetInput(PXR_NS::TfToken("geometry_tangent")));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_vector3"), idOf(tangent));
    // The preview reads the normal map too.
    const PXR_NS::UsdShadeShader previewNormal = sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("normal")));
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), idOf(previewNormal));
    EXPECT_EQ(std::string("/nonexistent/normal.exr"), assetOf(previewNormal));
}

TEST_F(USDOpenPBRTest, AConnectedBaseColorAuthorsALiveImageWinningOverTheFile)
{
    NodePtr constant = node(PLUGINID_NATRON_CONSTANT, "Constant1");
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(constant && material);
    setString(material, std::string("base_color") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/albedo.exr"));
    setBool(material, kUSDOpenPBRParamUseAlpha, false);
    ASSERT_TRUE(material->connectInput(constant, kUSDOpenPBRInputBaseColor));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    const PXR_NS::UsdShadeShader image = sourceOf(surface.GetInput(PXR_NS::TfToken("base_color")));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), idOf(image));
    const PXR_NS::UsdAttribute file = image.GetInput(PXR_NS::TfToken("file")).GetAttr();
    EXPECT_EQ((std::size_t)0, file.GetNumTimeSamples());
    const std::string prefix = std::string(kLiveTextureScheme) + "://" + constant->getFullyQualifiedName() + "/rgba?v=";
    EXPECT_EQ(0u, assetOf(image).rfind(prefix, 0)) << assetOf(image);
    EXPECT_FALSE(file.HasColorSpace());
    // The coordinates go through the texture's window.
    const PXR_NS::UsdShadeShader offset = sourceOf(image.GetInput(PXR_NS::TfToken("texcoord")));
    EXPECT_EQ(PXR_NS::TfToken("ND_add_vector2"), idOf(offset));
    const PXR_NS::UsdShadeShader scale = sourceOf(offset.GetInput(PXR_NS::TfToken("in1")));
    EXPECT_EQ(PXR_NS::TfToken("ND_multiply_vector2"), idOf(scale));
    EXPECT_EQ(PXR_NS::TfToken("ND_texcoord_vector2"), idOf(sourceOf(scale.GetInput(PXR_NS::TfToken("in1")))));
    // The file is not authored, so it raises no warning.
    EXPECT_FALSE(material->hasPersistentMessage()) << warningOf(material);
    // With Use Alpha off, no opacity is authored on either surface.
    EXPECT_FALSE(bool(surface.GetInput(PXR_NS::TfToken("geometry_opacity"))));
    const PXR_NS::UsdShadeInput previewOpacity = previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("opacity"));
    EXPECT_FALSE(previewOpacity && previewOpacity.HasConnectedSource());

    // Both networks read the one recorded texture.
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              material->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
        << error;
    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    ASSERT_EQ((std::size_t)1, sources.size());
    EXPECT_EQ(assetOf(image), sources[0].getUri(1.));
    EXPECT_EQ(assetOf(image), assetOf(sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("diffuseColor")))));
}

TEST_F(USDOpenPBRTest, AnAnimatedSourceAuthorsALiveImagePerFrame)
{
    NodePtr constant = node(PLUGINID_NATRON_CONSTANT, "Constant1");
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(constant && material);
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());
    ASSERT_TRUE(color != NULL);
    color->setValueAtTime(1., 0., ViewSpec::all(), 0);
    color->setValueAtTime(10., 1., ViewSpec::all(), 0);
    ASSERT_TRUE(material->connectInput(constant, kUSDOpenPBRInputSpecularRoughness));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader image = sourceOf(mtlxSurfaceOf(stage).GetInput(PXR_NS::TfToken("specular_roughness")));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_float"), idOf(image));
    const PXR_NS::UsdAttribute file = image.GetInput(PXR_NS::TfToken("file")).GetAttr();
    std::vector<double> times;
    ASSERT_TRUE(file.GetTimeSamples(&times));
    EXPECT_EQ(sampleCount(), times.size());
    std::set<std::string> versions;
    for (double time : times) {
        PXR_NS::SdfAssetPath path;
        ASSERT_TRUE(file.Get(&path, PXR_NS::UsdTimeCode(time)));
        const std::string uri = path.GetAssetPath();
        ASSERT_NE(std::string::npos, uri.find("?v=")) << uri;
        versions.insert(uri.substr(uri.find("?v=")));
    }
    EXPECT_EQ(times.size(), versions.size());
}

TEST_F(USDOpenPBRTest, UseAlphaWiresTheOpacityFromTheImagesAlpha)
{
    NodePtr base = node(PLUGINID_NATRON_CONSTANT, "Constant1");
    NodePtr emission = node(PLUGINID_NATRON_CONSTANT, "Constant2");
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(base && emission && material);
    KnobBool* useAlpha = dynamic_cast<KnobBool*>(material->getKnobByName(kUSDOpenPBRParamUseAlpha).get());
    ASSERT_TRUE(useAlpha != NULL);
    EXPECT_TRUE(useAlpha->getValue()) << "Use Alpha is on by default";
    ASSERT_TRUE(material->connectInput(emission, kUSDOpenPBRInputEmissionColor));

    // The opacity reads the alpha of the image feeding colourInput, through ND_image_color4.
    const auto expectOpacityFrom = [](const PXR_NS::UsdStageRefPtr& stage,
                                      const char* colourInput,
                                      const char* previewInput) {
        const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
        ASSERT_TRUE(bool(surface));
        const PXR_NS::UsdShadeShader rgb = sourceOf(surface.GetInput(PXR_NS::TfToken(colourInput)));
        EXPECT_EQ(PXR_NS::TfToken("ND_convert_color4_color3"), idOf(rgb));
        const PXR_NS::UsdShadeShader image = sourceOf(rgb.GetInput(PXR_NS::TfToken("in")));
        EXPECT_EQ(PXR_NS::TfToken("ND_image_color4"), idOf(image));
        const PXR_NS::UsdShadeShader alpha = sourceOf(surface.GetInput(PXR_NS::TfToken("geometry_opacity")));
        EXPECT_EQ(PXR_NS::TfToken("ND_extract_color4"), idOf(alpha));
        int index = -1;
        ASSERT_TRUE(alpha.GetInput(PXR_NS::TfToken("index")).Get(&index));
        EXPECT_EQ(3, index);
        EXPECT_EQ(image.GetPath(), sourceOf(alpha.GetInput(PXR_NS::TfToken("in"))).GetPath());

        const PXR_NS::UsdShadeShader preview = previewSurfaceOf(stage);
        PXR_NS::TfToken alphaName;
        const PXR_NS::UsdShadeShader previewAlpha = sourceOf(preview.GetInput(PXR_NS::TfToken("opacity")), &alphaName);
        EXPECT_EQ(PXR_NS::TfToken("a"), alphaName);
        EXPECT_EQ(sourceOf(preview.GetInput(PXR_NS::TfToken(previewInput))).GetPath(), previewAlpha.GetPath());
    };

    PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    expectOpacityFrom(stage, "emission_color", "emissiveColor");

    ASSERT_TRUE(material->connectInput(base, kUSDOpenPBRInputBaseColor));
    stage = compose(material);
    ASSERT_TRUE(bool(stage));
    expectOpacityFrom(stage, "base_color", "diffuseColor");

    useAlpha->setValue(false);
    stage = compose(material);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(bool(mtlxSurfaceOf(stage).GetInput(PXR_NS::TfToken("geometry_opacity"))));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), idOf(sourceOf(mtlxSurfaceOf(stage).GetInput(PXR_NS::TfToken("base_color")))));
    const PXR_NS::UsdShadeInput previewOpacity = previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("opacity"));
    EXPECT_FALSE(previewOpacity && previewOpacity.HasConnectedSource());
}

TEST_F(USDOpenPBRTest, GeometryOpacityMultipliesTheImagesAlpha)
{
    NodePtr base = node(PLUGINID_NATRON_CONSTANT, "Constant1");
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(base && material);
    ASSERT_TRUE(material->connectInput(base, kUSDOpenPBRInputBaseColor));
    KnobDouble* opacity = dynamic_cast<KnobDouble*>(material->getKnobByName("geometry_opacity").get());
    ASSERT_TRUE(opacity != NULL);

    // At the default of 1 the alpha drives the opacity on its own.
    PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("ND_extract_color4"), idOf(sourceOf(mtlxSurfaceOf(stage).GetInput(PXR_NS::TfToken("geometry_opacity")))));
    PXR_NS::TfToken alphaName;
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), idOf(sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("opacity")), &alphaName)));

    opacity->setValue(0.25);
    stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    const PXR_NS::UsdShadeShader product = sourceOf(surface.GetInput(PXR_NS::TfToken("geometry_opacity")));
    EXPECT_EQ(PXR_NS::TfToken("ND_multiply_float"), idOf(product));
    float knobValue = 0.f;
    ASSERT_TRUE(product.GetInput(PXR_NS::TfToken("in1")).Get(&knobValue));
    EXPECT_FLOAT_EQ(0.25f, knobValue);
    const PXR_NS::UsdShadeShader alpha = sourceOf(product.GetInput(PXR_NS::TfToken("in2")));
    EXPECT_EQ(PXR_NS::TfToken("ND_extract_color4"), idOf(alpha));
    int index = -1;
    ASSERT_TRUE(alpha.GetInput(PXR_NS::TfToken("index")).Get(&index));
    EXPECT_EQ(3, index);

    // The preview reads the alpha of the same texture as the colour, scaled by the knob.
    const PXR_NS::UsdShadeShader preview = previewSurfaceOf(stage);
    const PXR_NS::UsdShadeShader texture = sourceOf(preview.GetInput(PXR_NS::TfToken("opacity")), &alphaName);
    EXPECT_EQ(PXR_NS::TfToken("a"), alphaName);
    EXPECT_EQ(sourceOf(preview.GetInput(PXR_NS::TfToken("diffuseColor"))).GetPath(), texture.GetPath());
    PXR_NS::GfVec4f scale;
    ASSERT_TRUE(texture.GetInput(PXR_NS::TfToken("scale")).Get(&scale));
    EXPECT_FLOAT_EQ(0.25f, scale[3]);
    EXPECT_FLOAT_EQ(1.f, scale[0]);
}

TEST_F(USDOpenPBRTest, AnOpacityTextureFileWinsOverTheImagesAlpha)
{
    NodePtr base = node(PLUGINID_NATRON_CONSTANT, "Constant1");
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(base && material);
    ASSERT_TRUE(material->connectInput(base, kUSDOpenPBRInputBaseColor));
    setString(material, std::string("geometry_opacity") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/opacity.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader surface = mtlxSurfaceOf(stage);
    ASSERT_TRUE(bool(surface));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_color3"), idOf(sourceOf(surface.GetInput(PXR_NS::TfToken("base_color")))));
    const PXR_NS::UsdShadeShader opacity = sourceOf(surface.GetInput(PXR_NS::TfToken("geometry_opacity")));
    EXPECT_EQ(PXR_NS::TfToken("ND_image_float"), idOf(opacity));
    EXPECT_EQ(std::string("/nonexistent/opacity.exr"), assetOf(opacity));

    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader previewOpacity = sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("opacity")), &outputName);
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), idOf(previewOpacity));
    EXPECT_EQ(PXR_NS::TfToken("r"), outputName);
    EXPECT_EQ(std::string("/nonexistent/opacity.exr"), assetOf(previewOpacity));
}

TEST_F(USDOpenPBRTest, ThePreviewTextureCarriesTheChosenColorspace)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    setString(material, std::string("base_color") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/albedo.exr"));
    KnobChoice* menu = dynamic_cast<KnobChoice*>(material->getKnobByName(std::string("base_color") + kUSDOpenPBRColorSpaceSuffix).get());
    ASSERT_TRUE(menu != NULL);
    KnobString* workingKnob = dynamic_cast<KnobString*>(material->getKnobByName("ocioWorkingSpace").get());
    ASSERT_TRUE(workingKnob != NULL);
    const std::string working = workingKnob->getValue();
    std::string other;
    bool hasWorking = false;
    for (const ChoiceOption& entry : menu->getEntries_mt_safe()) {
        if (entry.id == OcioSpaceKnobs::projectDefaultID()) {
            continue;
        }
        if (entry.id == working) {
            hasWorking = true;
        } else {
            other = entry.id;
        }
    }
    ASSERT_FALSE(other.empty());

    PXR_NS::UsdStageRefPtr stage;
    const auto previewTexture = [&material, &stage]() {
        stage = compose(material);
        EXPECT_TRUE(bool(stage));

        return sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("diffuseColor")));
    };
    const auto sourceSpaceOf = [](const PXR_NS::UsdShadeShader& texture) {
        PXR_NS::TfToken space;
        EXPECT_TRUE(texture.GetInput(PXR_NS::TfToken("sourceColorSpace")).Get(&space));

        return space;
    };

    menu->setValueFromID(other, 0);
    PXR_NS::UsdShadeShader texture = previewTexture();
    ASSERT_TRUE(bool(texture));
    EXPECT_EQ(PXR_NS::TfToken(other), texture.GetInput(PXR_NS::TfToken("file")).GetAttr().GetColorSpace());
    EXPECT_EQ(PXR_NS::TfToken("auto"), sourceSpaceOf(texture));

    if (hasWorking) {
        menu->setValueFromID(working, 0);
        texture = previewTexture();
        ASSERT_TRUE(bool(texture));
        EXPECT_EQ(PXR_NS::TfToken(working), texture.GetInput(PXR_NS::TfToken("file")).GetAttr().GetColorSpace());
        EXPECT_EQ(PXR_NS::TfToken("raw"), sourceSpaceOf(texture));
    }
}

TEST_F(USDOpenPBRTest, ThePreviewDiffuseIsBaseColorTimesWeight)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    KnobDouble* weight = dynamic_cast<KnobDouble*>(material->getKnobByName("base_weight").get());
    KnobDouble* luminance = dynamic_cast<KnobDouble*>(material->getKnobByName("emission_luminance").get());
    KnobDouble* roughness = dynamic_cast<KnobDouble*>(material->getKnobByName("specular_roughness").get());
    ASSERT_TRUE(weight && luminance && roughness);
    weight->setValue(0.5);
    luminance->setValue(2.);
    roughness->setValue(0.6);

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader preview = previewSurfaceOf(stage);
    ASSERT_TRUE(bool(preview));
    EXPECT_EQ(PXR_NS::TfToken("UsdPreviewSurface"), idOf(preview));
    PXR_NS::GfVec3f diffuse;
    ASSERT_TRUE(preview.GetInput(PXR_NS::TfToken("diffuseColor")).Get(&diffuse));
    EXPECT_FLOAT_EQ(0.4f, diffuse[0]);
    EXPECT_FLOAT_EQ(0.4f, diffuse[2]);
    PXR_NS::GfVec3f emissive;
    ASSERT_TRUE(preview.GetInput(PXR_NS::TfToken("emissiveColor")).Get(&emissive));
    EXPECT_FLOAT_EQ(2.f, emissive[1]);
    float value = 0.f;
    ASSERT_TRUE(preview.GetInput(PXR_NS::TfToken("roughness")).Get(&value));
    EXPECT_FLOAT_EQ(0.6f, value);
    ASSERT_TRUE(preview.GetInput(PXR_NS::TfToken("ior")).Get(&value));
    EXPECT_FLOAT_EQ(1.5f, value);
}

TEST_F(USDOpenPBRTest, ABaseColorTextureAppearsOnBothNetworks)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    KnobDouble* weight = dynamic_cast<KnobDouble*>(material->getKnobByName("base_weight").get());
    ASSERT_TRUE(weight != NULL);
    weight->setValue(0.5);
    setString(material, std::string("base_color") + kUSDOpenPBRTextureSuffix, std::string("/nonexistent/albedo.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose(material);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader image = sourceOf(mtlxSurfaceOf(stage).GetInput(PXR_NS::TfToken("base_color")));
    EXPECT_EQ(std::string("/nonexistent/albedo.exr"), assetOf(image));
    PXR_NS::TfToken outputName;
    const PXR_NS::UsdShadeShader texture = sourceOf(previewSurfaceOf(stage).GetInput(PXR_NS::TfToken("diffuseColor")), &outputName);
    EXPECT_EQ(PXR_NS::TfToken("UsdUVTexture"), idOf(texture));
    EXPECT_EQ(PXR_NS::TfToken("rgb"), outputName);
    EXPECT_EQ(std::string("/nonexistent/albedo.exr"), assetOf(texture));
    PXR_NS::GfVec4f scale;
    ASSERT_TRUE(texture.GetInput(PXR_NS::TfToken("scale")).Get(&scale));
    EXPECT_EQ(PXR_NS::GfVec4f(0.5f, 0.5f, 0.5f, 1.f), scale);
    EXPECT_EQ(PXR_NS::TfToken("UsdPrimvarReader_float2"), idOf(sourceOf(texture.GetInput(PXR_NS::TfToken("st")))));
}

TEST_F(USDOpenPBRTest, AWrittenFileHoldsBothSurfaceOutputs)
{
    NodePtr material = node(PLUGINID_NATRON_USDOPENPBR, "Material1");
    ASSERT_TRUE(bool(material));
    KnobDouble* coatWeight = dynamic_cast<KnobDouble*>(material->getKnobByName("coat_weight").get());
    ASSERT_TRUE(coatWeight != NULL);
    coatWeight->setValue(0.25);
    NodePtr card = node(kTestPluginIDSceneGeometry, "Card1", { material });
    ASSERT_TRUE(bool(card));
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const PXR_NS::UsdStageRefPtr stage = exportAndOpen(card, dir.filePath(QString::fromUtf8("openpbr.usda")));
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdShadeMaterial written;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdShadeMaterial>()) {
            written = PXR_NS::UsdShadeMaterial(prim);
            break;
        }
    }
    ASSERT_TRUE(bool(written));
    const PXR_NS::UsdShadeShader mtlx = surfaceOf(written, "mtlx");
    EXPECT_EQ(PXR_NS::TfToken(kUSDOpenPBRNodeDef), idOf(mtlx));
    float value = 0.f;
    ASSERT_TRUE(mtlx.GetInput(PXR_NS::TfToken("coat_weight")).Get(&value));
    EXPECT_FLOAT_EQ(0.25f, value);
    const PXR_NS::UsdShadeShader preview = surfaceOf(written, "");
    EXPECT_EQ(PXR_NS::TfToken("UsdPreviewSurface"), idOf(preview));
    ASSERT_TRUE(preview.GetInput(PXR_NS::TfToken("clearcoat")).Get(&value));
    EXPECT_FLOAT_EQ(0.25f, value);
}
