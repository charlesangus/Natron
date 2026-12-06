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
#include <thread>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kImageTexture = "cycles_image_texture";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kPromoted = "surfaceRoughness";
// USDAssignMaterial grafts a Material input's material into the project's materials scope.
const char* const kMaterialPath = "/materials/Wood";

/*
 * The whole workflow written to disk: a Constant feeds a builder's Image input, a Principled BSDF
 * reads it through an inner Input and an image texture, a DwaBaseMaterial sits on the MoonRay
 * terminal, both roughnesses read one promoted parameter, and the builder is assigned to a card.
 * USDWrite exports the result and the file is read back with pxr alone.
 */
class USDMaterialBuilderExportTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        _assign.reset();
        _constant.reset();
        _dwa.reset();
        _bsdf.reset();
        _texture.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    template <typename KNOB>
    static KNOB* getKnob(const NodePtr& node,
                         const char* name)
    {
        return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const char* value)
    {
        KnobStringBase* knob = getKnob<KnobStringBase>(node, name);
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(std::string(value));
    }

    template <typename KNOB>
    static std::shared_ptr<KNOB> attributeKnob(const NodePtr& node,
                                               const std::string& attribute)
    {
        NetworkNode* network = shaderEffect(node);

        return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
    }

    void createWorkflow()
    {
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        ASSERT_TRUE(bool(_builder));
        setString(_builder, kSceneParamPrimPath, "/Wood");
        const NodeCollectionPtr graph = builderGraph(_builder);
        const NodePtr output = builderOutput(_builder);
        ASSERT_TRUE(graph && output);

        _bsdf = createShaderNode(getApp(), kPrincipledBsdf, graph);
        _texture = createShaderNode(getApp(), kImageTexture, graph);
        _dwa = createShaderNode(getApp(), kDwaBaseMaterial, graph);
        const NodePtr input = createShaderNode(getApp(), PLUGINID_NATRON_INPUT, graph);
        ASSERT_TRUE(_bsdf && _texture && _dwa && input);
        ASSERT_TRUE(shaderEffect(_bsdf)->showPort("base_color"));
        ASSERT_TRUE(shaderEffect(_texture)->showPort("filename"));
        ASSERT_TRUE(connectShaderPort(_texture, _bsdf, "base_color", "color"));
        ASSERT_TRUE(connectShaderPort(input, _texture, "filename"));
        ASSERT_TRUE(connectShaderPort(_bsdf, output, "cycles_surface"));
        ASSERT_TRUE(connectShaderPort(_dwa, output, "moonray_surface"));

        KnobDoublePtr bsdfRoughness = attributeKnob<KnobDouble>(_bsdf, "roughness");
        KnobDoublePtr dwaRoughness = attributeKnob<KnobDouble>(_dwa, "roughness");
        ASSERT_TRUE(bsdfRoughness && dwaRoughness);
        KnobIPtr promoted = bsdfRoughness->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, kPromoted,
                                                                   bsdfRoughness->getLabel(), bsdfRoughness->getHintToolTip(), true, true);
        ASSERT_TRUE(bool(promoted));
        ASSERT_TRUE(dwaRoughness->setKnobAsAliasOfThis(promoted, true));
        KnobDoublePtr surfaceRoughness = std::dynamic_pointer_cast<KnobDouble>(promoted);
        ASSERT_TRUE(surfaceRoughness != nullptr);
        surfaceRoughness->setValue(0.35, ViewSpec::all(), 0);

        _constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        ASSERT_TRUE(bool(_constant));
        ASSERT_EQ(1, _builder->getNInputs());
        ASSERT_TRUE(_builder->connectInput(_constant, 0));

        NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        _assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        ASSERT_TRUE(card && _assign);
        setString(card, kSceneParamPrimPath, "/Card");
        setString(_assign, kUSDAssignMaterialParamPrimPattern, "/Card");
        ASSERT_TRUE(_assign->connectInput(card, kUSDAssignMaterialInputScene));
        ASSERT_TRUE(_assign->connectInput(_builder, kUSDAssignMaterialInputMaterial));
    }

    // Exports the assigned card through a USDWrite on a render thread, as a write runs, with the
    // live textures left as natron:// URIs so the file still says what fed the texture.
    PXR_NS::UsdStageRefPtr exportAndOpen(const QString& path,
                                         USDWrite::ExportModeEnum mode)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        EXPECT_TRUE(bool(writer));
        if (!writer) {
            return PXR_NS::UsdStageRefPtr();
        }
        EXPECT_TRUE(writer->connectInput(_assign, 0));
        KnobOutputFile* file = getKnob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoice* exportMode = getKnob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoice* frameRange = getKnob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobInt* first = getKnob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobInt* last = getKnob<KnobInt>(writer, kUSDWriteParamLastFrame);
        KnobBool* exportLiveTextures = getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures);
        EXPECT_TRUE(file && exportMode && frameRange && first && last && exportLiveTextures);
        if (!(file && exportMode && frameRange && first && last && exportLiveTextures)) {
            return PXR_NS::UsdStageRefPtr();
        }
        file->setValue(path.toStdString());
        exportMode->setValue((int)mode);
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

    // The shader a material output of renderer connects to, invalid for none.
    static PXR_NS::UsdShadeShader surfaceOf(const PXR_NS::UsdShadeMaterial& material,
                                            const std::string& renderer)
    {
        const PXR_NS::UsdShadeOutput output = material.GetSurfaceOutput(PXR_NS::TfToken(renderer));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;

        if (!output || !output.GetConnectedSource(&source, &sourceName, &sourceType)) {
            return PXR_NS::UsdShadeShader();
        }

        return PXR_NS::UsdShadeShader(source.GetPrim());
    }

    static std::string shaderId(const PXR_NS::UsdShadeShader& shader)
    {
        PXR_NS::TfToken id;

        return (shader && shader.GetShaderId(&id)) ? id.GetString() : std::string();
    }

    void checkExported(const PXR_NS::UsdStageRefPtr& stage)
    {
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath(kMaterialPath)));
        ASSERT_TRUE(bool(material));
        const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card"))).ComputeBoundMaterial();
        ASSERT_TRUE(bool(bound));
        EXPECT_EQ(material.GetPath(), bound.GetPath());

        EXPECT_TRUE(material.GetPrim().GetAttribute(PXR_NS::TfToken("outputs:cycles:surface")).IsValid());
        EXPECT_TRUE(material.GetPrim().GetAttribute(PXR_NS::TfToken("outputs:moonray:surface")).IsValid());
        const PXR_NS::UsdShadeShader bsdf = surfaceOf(material, "cycles");
        const PXR_NS::UsdShadeShader dwa = surfaceOf(material, "moonray");
        ASSERT_TRUE(bsdf && dwa);
        EXPECT_EQ(material.GetPath().AppendChild(PXR_NS::TfToken("cycles")).AppendChild(PXR_NS::TfToken(_bsdf->getScriptName())), bsdf.GetPath());
        EXPECT_EQ(material.GetPath().AppendChild(PXR_NS::TfToken("moonray")).AppendChild(PXR_NS::TfToken(_dwa->getScriptName())), dwa.GetPath());
        EXPECT_FALSE(shaderId(bsdf).empty());
        EXPECT_FALSE(shaderId(dwa).empty());

        const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken(kPromoted));
        ASSERT_TRUE(interfaceInput.GetAttr().IsValid());
        float value = 0.f;
        ASSERT_TRUE(interfaceInput.Get(&value));
        EXPECT_FLOAT_EQ(0.35f, value);
        for (const PXR_NS::UsdShadeShader& shader : { bsdf, dwa }) {
            const PXR_NS::UsdShadeInput roughness = shader.GetInput(PXR_NS::TfToken("roughness"));
            PXR_NS::UsdShadeConnectableAPI source;
            PXR_NS::TfToken sourceName;
            PXR_NS::UsdShadeAttributeType sourceType;
            ASSERT_TRUE(roughness.GetConnectedSource(&source, &sourceName, &sourceType)) << shader.GetPath();
            EXPECT_EQ(material.GetPrim(), source.GetPrim()) << shader.GetPath();
            EXPECT_EQ(PXR_NS::TfToken(kPromoted), sourceName) << shader.GetPath();
            EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType) << shader.GetPath();
        }

        PXR_NS::UsdShadeConnectableAPI textureSource;
        PXR_NS::TfToken textureOutput;
        PXR_NS::UsdShadeAttributeType textureType;
        ASSERT_TRUE(bsdf.GetInput(PXR_NS::TfToken("base_color")).GetConnectedSource(&textureSource, &textureOutput, &textureType));
        const PXR_NS::UsdShadeShader texture(textureSource.GetPrim());
        ASSERT_TRUE(bool(texture));
        EXPECT_EQ(material.GetPath().AppendChild(PXR_NS::TfToken("cycles")).AppendChild(PXR_NS::TfToken(_texture->getScriptName())), texture.GetPath());
        EXPECT_EQ(PXR_NS::TfToken("color"), textureOutput);
        const PXR_NS::UsdShadeInput filename = texture.GetInput(PXR_NS::TfToken("filename"));
        ASSERT_TRUE(bool(filename));
        EXPECT_EQ(PXR_NS::SdfValueTypeNames->Asset, filename.GetTypeName());
        PXR_NS::SdfAssetPath asset;
        ASSERT_TRUE(filename.Get(&asset));
        const std::string prefix = std::string(kLiveTextureScheme) + "://" + _constant->getFullyQualifiedName() + "/";
        EXPECT_EQ(0u, asset.GetAssetPath().rfind(prefix, 0)) << asset.GetAssetPath();
    }

    NodePtr _builder;
    NodePtr _bsdf;
    NodePtr _texture;
    NodePtr _dwa;
    NodePtr _constant;
    NodePtr _assign;
};

} // namespace

TEST_F(USDMaterialBuilderExportTest, AFlattenedExportHoldsBothRenderersNetworksTheInterfaceAndTheLiveTexture)
{
    createWorkflow();
    ASSERT_FALSE(HasFatalFailure());
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    checkExported(exportAndOpen(tmp.path() + QString::fromUtf8("/flattened.usda"), USDWrite::eExportModeFlattened));
}

TEST_F(USDMaterialBuilderExportTest, ALayeredExportComposesToTheSameMaterial)
{
    createWorkflow();
    ASSERT_FALSE(HasFatalFailure());
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    checkExported(exportAndOpen(tmp.path() + QString::fromUtf8("/layered.usda"), USDWrite::eExportModeLayered));
}
