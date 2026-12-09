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

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#ifdef emit
#define NATRON_USDMATERIALBUILDERMTLX_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#ifdef NATRON_USDMATERIALBUILDERMTLX_TEST_RESTORE_EMIT
#undef NATRON_USDMATERIALBUILDERMTLX_TEST_RESTORE_EMIT
#define emit
#endif

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Scene/ShaderNodeTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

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

// The index of type among the variants of node's plug-in, -1 when it has none.
int
variantIndex(const NodePtr& node,
             const std::string& type)
{
    NetworkNode* effect = shaderEffect(node);
    const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;

    for (std::size_t i = 0; variants && (i < variants->size()); ++i) {
        if ((*variants)[i].type == type) {
            return (int)i;
        }
    }

    return -1;
}

UsdShadeShader
shaderAt(const UsdStageRefPtr& stage,
         const std::string& node)
{
    return UsdShadeShader(stage->GetPrimAtPath(SdfPath(std::string(kMaterialPath) + "/mtlx/" + node)));
}

std::string
shaderId(const UsdShadeShader& shader)
{
    TfToken id;

    return (shader && shader.GetShaderId(&id)) ? id.GetString() : std::string();
}

// The shader input feeds from and the output of it, or an invalid prim when it is not connected.
std::pair<UsdPrim, TfToken>
sourceOf(const UsdShadeShader& shader,
         const std::string& input)
{
    UsdShadeConnectableAPI source;
    TfToken sourceName;
    UsdShadeAttributeType sourceType;

    if (!shader.GetInput(TfToken(input)).GetConnectedSource(&source, &sourceName, &sourceType)) {
        return std::make_pair(UsdPrim(), TfToken());
    }

    return std::make_pair(source.GetPrim(), sourceName);
}

class USDMaterialBuilderMtlxTest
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
        _noise.reset();
        _separate.reset();
        _surface.reset();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& node,
                   const std::string& type)
    {
        NodePtr created = createShaderNode(getApp(), mtlxPluginId(std::string(), node), _graph);
        if (type.empty()) {
            return created;
        }
        KnobChoicePtr typeKnob = created ? std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType)) : KnobChoicePtr();
        const int index = variantIndex(created, type);
        if (!typeKnob || (index < 0)) {
            return NodePtr();
        }
        typeKnob->setValue(index);

        return created;
    }

    // An open_pbr_surface on the MaterialX surface terminal, its metalness and roughness fed by the
    // red and green of a colour noise3d through separate3, with a few values off their defaults.
    void buildNetwork()
    {
        _noise = create("noise3d", "color3");
        _separate = create("separate3", "color3");
        _surface = create("open_pbr_surface", std::string());
        ASSERT_TRUE(_output && _noise && _separate && _surface);
        (void)shaderEffect(_separate)->showPort("in");
        (void)shaderEffect(_surface)->showPort("base_metalness");
        (void)shaderEffect(_surface)->showPort("specular_roughness");
        ASSERT_TRUE(connectShaderPort(_noise, _separate, "in"));
        ASSERT_TRUE(connectShaderPort(_separate, _surface, "base_metalness", "outr"));
        ASSERT_TRUE(connectShaderPort(_separate, _surface, "specular_roughness", "outg"));
        ASSERT_TRUE(connectShaderPort(_surface, _output, "mtlx_surface"));

        KnobDoublePtr amplitude = attributeKnob<KnobDouble>(_noise, "amplitude");
        KnobDoublePtr pivot = attributeKnob<KnobDouble>(_noise, "pivot");
        KnobColorPtr baseColor = attributeKnob<KnobColor>(_surface, "base_color");
        ASSERT_TRUE(amplitude && pivot && baseColor);
        amplitude->setValue(2., ViewSpec::all(), 0);
        amplitude->setValue(3., ViewSpec::all(), 1);
        amplitude->setValue(4., ViewSpec::all(), 2);
        pivot->setValue(0.5);
        baseColor->setValue(0.2, ViewSpec::all(), 0);
        baseColor->setValue(0.4, ViewSpec::all(), 1);
        baseColor->setValue(0.6, ViewSpec::all(), 2);
    }

    UsdStageRefPtr compose()
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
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

    // What buildNetwork() authors, checked on stage.
    void expectNetwork(const UsdStageRefPtr& stage)
    {
        ASSERT_TRUE(bool(stage));
        const UsdShadeShader noise = shaderAt(stage, _noise->getScriptName());
        const UsdShadeShader separate = shaderAt(stage, _separate->getScriptName());
        const UsdShadeShader surface = shaderAt(stage, _surface->getScriptName());
        ASSERT_TRUE(noise && separate && surface);
        EXPECT_EQ(std::string("ND_noise3d_color3"), shaderId(noise));
        EXPECT_EQ(std::string("ND_separate3_color3"), shaderId(separate));
        EXPECT_EQ(std::string("ND_open_pbr_surface_surfaceshader"), shaderId(surface));
        EXPECT_EQ(shaderEffect(_noise)->getShaderId(), shaderId(noise));
        EXPECT_EQ(shaderEffect(_separate)->getShaderId(), shaderId(separate));

        const UsdShadeInput amplitude = noise.GetInput(TfToken("amplitude"));
        EXPECT_EQ(SdfValueTypeNames->Float3, amplitude.GetTypeName());
        GfVec3f amplitudeValue;
        ASSERT_TRUE(amplitude.Get(&amplitudeValue));
        EXPECT_EQ(GfVec3f(2.f, 3.f, 4.f), amplitudeValue);
        const UsdShadeInput pivot = noise.GetInput(TfToken("pivot"));
        EXPECT_EQ(SdfValueTypeNames->Float, pivot.GetTypeName());
        float pivotValue = 0.f;
        ASSERT_TRUE(pivot.Get(&pivotValue));
        EXPECT_FLOAT_EQ(0.5f, pivotValue);
        const UsdShadeInput baseColor = surface.GetInput(TfToken("base_color"));
        EXPECT_EQ(SdfValueTypeNames->Color3f, baseColor.GetTypeName());
        GfVec3f baseColorValue;
        ASSERT_TRUE(baseColor.Get(&baseColorValue));
        EXPECT_EQ(GfVec3f(0.2f, 0.4f, 0.6f), baseColorValue);
        // Defaults, and inputs reading a geometric property, are left to the nodedef.
        EXPECT_FALSE(surface.GetInput(TfToken("base_weight")).GetAttr().IsValid());
        EXPECT_FALSE(surface.GetInput(TfToken("geometry_normal")).GetAttr().IsValid());
        EXPECT_FALSE(noise.GetInput(TfToken("position")).GetAttr().IsValid());

        EXPECT_EQ(SdfValueTypeNames->Color3f, noise.GetOutput(TfToken("out")).GetTypeName());
        EXPECT_EQ(SdfValueTypeNames->Float, separate.GetOutput(TfToken("outr")).GetTypeName());
        EXPECT_EQ(SdfValueTypeNames->Float, separate.GetOutput(TfToken("outg")).GetTypeName());
        EXPECT_EQ(SdfValueTypeNames->Token, surface.GetOutput(TfToken("out")).GetTypeName());
        EXPECT_EQ(SdfValueTypeNames->Color3f, separate.GetInput(TfToken("in")).GetTypeName());
        EXPECT_EQ(SdfValueTypeNames->Float, surface.GetInput(TfToken("base_metalness")).GetTypeName());
        EXPECT_EQ(std::make_pair(noise.GetPrim(), TfToken("out")), sourceOf(separate, "in"));
        EXPECT_EQ(std::make_pair(separate.GetPrim(), TfToken("outr")), sourceOf(surface, "base_metalness"));
        EXPECT_EQ(std::make_pair(separate.GetPrim(), TfToken("outg")), sourceOf(surface, "specular_roughness"));

        const UsdShadeMaterial material(stage->GetPrimAtPath(SdfPath(kMaterialPath)));
        ASSERT_TRUE(bool(material));
        EXPECT_TRUE(material.GetPrim().GetAttribute(TfToken("outputs:mtlx:surface")).IsValid());
        EXPECT_EQ(surface.GetPrim(), material.ComputeSurfaceSource({ TfToken("mtlx") }).GetPrim());
        EXPECT_FALSE(material.GetPrim().GetAttribute(TfToken("outputs:mtlx:displacement")).IsValid());
        EXPECT_FALSE(material.GetPrim().GetAttribute(TfToken("outputs:cycles:surface")).IsValid());
        EXPECT_TRUE(warning().empty()) << warning();
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _noise;
    NodePtr _separate;
    NodePtr _surface;
};

} // namespace

TEST_F(USDMaterialBuilderMtlxTest, AMaterialXNetworkAuthorsItsNodedefsValuesAndNamedOutputs)
{
    buildNetwork();
    expectNetwork(compose());
}

TEST_F(USDMaterialBuilderMtlxTest, AMaterialXNetworkSurvivesASaveAndLoad)
{
    buildNetwork();
    ASSERT_TRUE(_builder && _noise && _separate && _surface);
    const std::string builderName = _builder->getFullyQualifiedName();
    const std::string outputName = _output->getFullyQualifiedName();
    const std::string noiseName = _noise->getFullyQualifiedName();
    const std::string separateName = _separate->getFullyQualifiedName();
    const std::string surfaceName = _surface->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("mtlx.ntpz"), &yaml));

    _noise.reset();
    _separate.reset();
    _surface.reset();
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("mtlx.ntpz")));
    _builder = project->getNodeByFullySpecifiedName(builderName);
    _output = project->getNodeByFullySpecifiedName(outputName);
    _noise = project->getNodeByFullySpecifiedName(noiseName);
    _separate = project->getNodeByFullySpecifiedName(separateName);
    _surface = project->getNodeByFullySpecifiedName(surfaceName);
    ASSERT_TRUE(_builder && _output && _noise && _separate && _surface);
    EXPECT_EQ(_surface, portInput(_output, "mtlx_surface"));
    expectNetwork(compose());
}

TEST_F(USDMaterialBuilderMtlxTest, CyclesTranslatesTheAuthoredNetworkWithoutFallback)
{
    buildNetwork();
    const UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));

    const UsdImagingSceneIndices indices = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
    indices.stageSceneIndex->SetStage(stage);
    indices.stageSceneIndex->ApplyPendingUpdates();
    const MtlxSceneIndexRefPtr index = MtlxSceneIndex::New(indices.finalSceneIndex, mtlxCyclesBackend(), nullptr);
    const SdfPath path(kMaterialPath);
    const HdSceneIndexPrim prim = index->GetPrim(path);
    const HdContainerDataSourceHandle material = prim.dataSource ? HdContainerDataSource::Cast(prim.dataSource->Get(HdMaterialSchemaTokens->material)) : HdContainerDataSourceHandle();
    const HdContainerDataSourceHandle network = material ? HdContainerDataSource::Cast(material->Get(TfToken(kMtlxCyclesContext))) : HdContainerDataSourceHandle();
    ASSERT_TRUE(bool(network));
    HdDataSourceMaterialNetworkInterface read(path, network, HdContainerDataSourceHandle());
    const std::pair<bool, HdMaterialNetworkInterface::InputConnection> surface = read.GetTerminalConnection(TfToken("surface"));
    ASSERT_TRUE(surface.first);
    EXPECT_FALSE(read.GetNodeType(surface.second.upstreamNodeName).IsEmpty());

    const std::vector<MtlxMaterialReport> reports = index->reports();
    ASSERT_EQ(1u, reports.size());
    EXPECT_EQ(path, reports.front().material);
    for (const MtlxUntranslatable& untranslatable : reports.front().untranslatable) {
        ADD_FAILURE() << untranslatable.node << " (" << untranslatable.nodeDef << "): " << untranslatable.detail;
    }
}
