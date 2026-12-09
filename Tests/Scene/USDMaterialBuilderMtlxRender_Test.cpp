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

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef emit
#define NATRON_USDMATERIALBUILDERMTLXRENDER_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#ifdef NATRON_USDMATERIALBUILDERMTLXRENDER_TEST_RESTORE_EMIT
#undef NATRON_USDMATERIALBUILDERMTLXRENDER_TEST_RESTORE_EMIT
#define emit
#endif

#include <gtest/gtest.h>

#include <QString>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

/*
 * A sphere whose material is a MaterialX network built in a USDMaterialBuilder: an open_pbr_surface
 * with a fractal3d on its base colour, an image on its roughness and a noise3d displacement. Cycles
 * and MoonRay render it against references and must follow an edit inside the network; Storm,
 * which compiles the network itself, is handed it with its nodedefs.
 */

namespace {
const char* const kSphere = "/World/Sphere";
const char* const kTexture = NATRON_TESTS_FIXTURES_DIR "/moonray-texture.png";
const int kLookSize = 64;
const int kCyclesSamples = 16;
const int kMoonRaySamples = 4;
// Storm draws without a backend of Natron's, under the display name its scene indices register for.
const char* const kStormDisplayName = "GL";
// The noise swings about a unit, which would tear a sphere of radius 1.6 apart.
const double kDisplacementScale = 0.05;
// Sampling is seeded, so only the shading the edit changes differs between the two renders.
const double kEditDifference = 0.005;

// The node's warning or error; an info message only notes an approximated input.
std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = (int)eMessageTypeInfo;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeInfo) ? std::string() : message.toStdString();
}

class StormShaderTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    StormShaderTest()
        : ShaderRenderTest(kRenderDelegateStormId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return std::map<std::string, PXR_NS::VtValue>();
    }
};

/*
 * Renders kSphere of a stage file with the builder's MaterialX network through Base's renderer:
 * USDRead -> USDAssignMaterial (material from the USDMaterialBuilder) -> USDRenderSettings -> USDRender.
 */
template <class Base>
class MtlxBuilderRenderTest
    : public Base {
protected:
    MtlxBuilderRenderTest(const char* fixture,
                          const char* goldenPrefix)
        : _fixture(fixture)
        , _goldenPrefix(goldenPrefix)
    {
    }

    virtual void TearDown() OVERRIDE
    {
        _fractal.reset();
        Base::TearDown();
    }

    // A node of the MaterialX library set to its variant type, or to its first for an empty type.
    NodePtr mtlxNode(const std::string& node,
                     const std::string& type)
    {
        NodePtr created = this->shader(mtlxPluginId(std::string(), node));
        if (!created || type.empty()) {
            return created;
        }
        NetworkNode* effect = shaderEffect(created);
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }
        ADD_FAILURE() << node << " has no " << type << " variant";

        return NodePtr();
    }

    // False after a gtest failure.
    bool buildNetwork()
    {
        if (!this->buildGraph(_fixture, kSphere)) {
            return false;
        }
        NodePtr surface = mtlxNode("open_pbr_surface", std::string());
        _fractal = mtlxNode("fractal3d", "color3");
        NodePtr image = mtlxNode("image", "float");
        NodePtr noise = mtlxNode("noise3d", "float");
        NodePtr displacement = mtlxNode("displacement", "float");
        if (!surface || !_fractal || !image || !noise || !displacement) {
            return false;
        }

        return this->setText(image, "file", kTexture) && this->set(displacement, "scale", { kDisplacementScale })
            && this->connect(_fractal, std::string(), surface, "base_color") && this->connect(image, std::string(), surface, "specular_roughness")
            && this->connect(noise, std::string(), displacement, "displacement") && this->connectTerminal(surface, std::string(), "mtlx_surface")
            && this->connectTerminal(displacement, std::string(), "mtlx_displacement");
    }

    // Renders the network against its reference, without the backend's fallback or any other
    // warning, then again with the fractal's amplitude lowered, which must show.
    void expectReferenceAndInnerEdit()
    {
        ASSERT_TRUE(buildNetwork());
        ShaderRenderTestUtils::ShaderRender first;
        ASSERT_TRUE(this->render(&first));
        EXPECT_TRUE(first.warning.empty()) << first.warning;
        EXPECT_TRUE(warningOf(this->_builder).empty()) << warningOf(this->_builder);
        ProjectionTestUtils::matchGoldenCrop(first.rgba, RectI(0, 0, this->_size, this->_size), (std::string(_goldenPrefix) + "-mtlxbuilder").c_str());

        ASSERT_TRUE(this->set(_fractal, "amplitude", { 0.1, 0.1, 0.1 }));
        ShaderRenderTestUtils::ShaderRender edited;
        ASSERT_TRUE(this->render(&edited));
        EXPECT_TRUE(edited.warning.empty()) << edited.warning;
        EXPECT_TRUE(warningOf(this->_builder).empty()) << warningOf(this->_builder);
        EXPECT_GT(ShaderRenderTestUtils::meanDifference(first, edited), kEditDifference);
    }

    const char* const _fixture;
    const char* const _goldenPrefix;
    NodePtr _fractal;
};
} // anon namespace

class USDMaterialBuilderMtlxRenderCyclesTest
    : public MtlxBuilderRenderTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    USDMaterialBuilderMtlxRenderCyclesTest()
        : MtlxBuilderRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda", "cycles")
    {
    }

    virtual void SetUp() OVERRIDE
    {
        MtlxBuilderRenderTest::SetUp();
        _size = kLookSize;
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(kCyclesSamples));
    }
};

class USDMaterialBuilderMtlxRenderMoonRayTest
    : public MtlxBuilderRenderTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    USDMaterialBuilderMtlxRenderMoonRayTest()
        : MtlxBuilderRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-sphere.usda", "moonray")
    {
    }

    virtual void SetUp() OVERRIDE
    {
        MtlxBuilderRenderTest::SetUp();
        _size = kLookSize;
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTestUtils::pixelSamples(kMoonRaySamples);
        // Each pixel sample fans out into light x bsdf samples, which dominates the render time.
        settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }
};

class USDMaterialBuilderMtlxRenderStormTest
    : public MtlxBuilderRenderTest<StormShaderTest> {
protected:
    USDMaterialBuilderMtlxRenderStormTest()
        : MtlxBuilderRenderTest(NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda", "storm")
    {
    }

    // The network UsdImaging hands every renderer for the material bound to kSphere, in the mtlx
    // context Storm reads, has the surface and displacement on their terminals and every node
    // under its nodedef.
    void expectMtlxNetworkReachesHydra()
    {
        const NodePtr settings = _render->getInput(0);
        const NodePtr assign = settings ? settings->getInput(0) : NodePtr();
        ASSERT_TRUE(assign != nullptr);
        ScenePayload payload;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, assign->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdPrim sphere = stage->GetPrimAtPath(PXR_NS::SdfPath(kSphere));
        ASSERT_TRUE(sphere.IsValid()) << kSphere;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(sphere).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << kSphere << " has no bound material";
        const PXR_NS::SdfPath materialPath = material.GetPath();

        const PXR_NS::UsdImagingSceneIndices indices = PXR_NS::UsdImagingCreateSceneIndices(PXR_NS::UsdImagingCreateSceneIndicesInfo());
        indices.stageSceneIndex->SetStage(stage);
        indices.stageSceneIndex->ApplyPendingUpdates();
        const PXR_NS::HdSceneIndexPrim prim = indices.finalSceneIndex->GetPrim(materialPath);
        const PXR_NS::HdContainerDataSourceHandle container = prim.dataSource ? PXR_NS::HdContainerDataSource::Cast(prim.dataSource->Get(PXR_NS::HdMaterialSchemaTokens->material)) : PXR_NS::HdContainerDataSourceHandle();
        const PXR_NS::HdContainerDataSourceHandle network = container ? PXR_NS::HdContainerDataSource::Cast(container->Get(PXR_NS::TfToken("mtlx"))) : PXR_NS::HdContainerDataSourceHandle();
        ASSERT_TRUE(network != nullptr) << materialPath.GetString() << " has no mtlx network in Hydra";
        PXR_NS::HdDataSourceMaterialNetworkInterface read(materialPath, network, PXR_NS::HdContainerDataSourceHandle());
        const std::pair<bool, PXR_NS::HdMaterialNetworkInterface::InputConnection> surface = read.GetTerminalConnection(PXR_NS::HdMaterialTerminalTokens->surface);
        ASSERT_TRUE(surface.first) << materialPath.GetString() << " has no mtlx surface terminal";
        EXPECT_EQ(PXR_NS::TfToken("ND_open_pbr_surface_surfaceshader"), read.GetNodeType(surface.second.upstreamNodeName));
        const std::pair<bool, PXR_NS::HdMaterialNetworkInterface::InputConnection> displacement = read.GetTerminalConnection(PXR_NS::HdMaterialTerminalTokens->displacement);
        ASSERT_TRUE(displacement.first) << materialPath.GetString() << " has no mtlx displacement terminal";
        EXPECT_EQ(PXR_NS::TfToken("ND_displacement_float"), read.GetNodeType(displacement.second.upstreamNodeName));

        std::set<std::string> nodeDefs;
        for (const PXR_NS::TfToken& node : read.GetNodeNames()) {
            nodeDefs.insert(read.GetNodeType(node).GetString());
        }
        for (const char* nodeDef : { "ND_fractal3d_color3", "ND_image_float", "ND_noise3d_float" }) {
            EXPECT_TRUE(nodeDefs.count(nodeDef) != 0) << materialPath.GetString() << " has no " << nodeDef << " node in Hydra";
        }
        indices.stageSceneIndex->SetStage(PXR_NS::UsdStageRefPtr());
    }
};

TEST_F(USDMaterialBuilderMtlxRenderCyclesTest, TheNetworkMatchesItsReferenceAndFollowsAnInnerEdit)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectReferenceAndInnerEdit();
}

TEST_F(USDMaterialBuilderMtlxRenderMoonRayTest, TheNetworkMatchesItsReferenceAndFollowsAnInnerEdit)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    expectReferenceAndInnerEdit();
}

// Storm compiles the mtlx network itself, so no backend of Natron's may stand between it and the
// material.
TEST_F(USDMaterialBuilderMtlxRenderStormTest, TheNetworkReachesStormWithItsNodedefsAndNoFallback)
{
    EXPECT_TRUE(MtlxSceneIndex::makeBackend(kStormDisplayName) == nullptr);
    ASSERT_TRUE(buildNetwork());
    expectMtlxNetworkReachesHydra();
    EXPECT_TRUE(warningOf(_builder).empty()) << warningOf(_builder);
}
