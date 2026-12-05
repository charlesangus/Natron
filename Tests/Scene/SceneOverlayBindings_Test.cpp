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
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneOverlayBindings.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
template <typename K>
K*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<K*>(node->getKnobByName(name).get());
}

PXR_NS::SdfPath
getNodePath(const NodePtr& node)
{
    return PXR_NS::SdfPath("/" + node->getScriptName_mt_safe());
}

// A card composes its material input under its own prim, not at the root.
PXR_NS::SdfPath
getComposedPath(const NodePtr& card,
                const NodePtr& material)
{
    return getNodePath(card).AppendChild(PXR_NS::TfToken(material->getScriptName_mt_safe()));
}

PXR_NS::GfVec2d
projectThrough(const PXR_NS::GfMatrix4d& worldToProjector,
               const PXR_NS::GfVec3d& p)
{
    const PXR_NS::GfVec4d c = PXR_NS::GfVec4d(p[0], p[1], p[2], 1.) * worldToProjector;

    return PXR_NS::GfVec2d(c[0] / c[3], c[1] / c[3]);
}
} // anonymous namespace

class SceneOverlayBindingsTest
    : public BaseTest {
protected:
    static constexpr double kDistance = 50. / 18.;

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    void createFormat()
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));
    }

    NodePtr createPlate(const char* name)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        EXPECT_TRUE(bool(node));
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    // A camera on +Z whose frame is 2 units wide at the origin.
    NodePtr createCamera()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        EXPECT_TRUE(bool(node));
        if (node) {
            getKnob<KnobDouble>(node, kUSDCameraParamFocalLength)->setValue(50.);
            getKnob<KnobDouble>(node, kUSDCameraParamHorizontalAperture)->setValue(36.);
            getKnob<KnobDouble>(node, kUSDCameraParamVerticalAperture)->setValue(18.);
            getKnob<KnobDouble>(node, kSceneParamTranslate)->setValue(kDistance, ViewSpec::all(), 2);
        }

        return node;
    }

    static bool evaluate(const NodePtr& node,
                         ScenePayload* payload)
    {
        std::string error;
        const EffectInstance::RenderRoIRetCode code = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << error;

        return code == EffectInstance::eRenderRoIRetCodeOk;
    }

    static SceneOverlayBindingList listBindings(const NodePtr& node)
    {
        ScenePayload payload;
        if (!evaluate(node, &payload)) {
            return SceneOverlayBindingList();
        }
        std::string error;
        const SceneOverlayBindingList bindings = SceneOverlayBindings::list(payload, SceneLoadSet::everything(), PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(payload, 1., 24.)), &error);

        EXPECT_TRUE(error.empty()) << error;

        return bindings;
    }
};

constexpr double SceneOverlayBindingsTest::kDistance;

TEST_F(SceneOverlayBindingsTest, AProjectionOntoACardIsListedWithItsCameraAndInput)
{
    createFormat();
    NodePtr plate = createPlate("Plate1");
    NodePtr camera = createCamera();
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(bool(plate) && bool(camera) && bool(projector) && bool(card));
    projector->setScriptName("Project1");
    getKnob<KnobChoice>(projector, kUSDProject3DParamFitMode)->setValue((int)HydraRender::eFitModeHorizontal);
    getKnob<KnobChoice>(projector, kUSDProject3DParamProjectOn)->setValue((int)USDProject3D::eProjectOnFront);
    ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
    ASSERT_TRUE(card->connectInput(projector, 0));

    const SceneOverlayBindingList bindings = listBindings(card);
    ASSERT_EQ((std::size_t)1, bindings.size());
    const SceneOverlayBinding& binding = bindings[0];
    EXPECT_EQ(SceneOverlayBinding::eKindProjection, binding.kind);
    EXPECT_EQ(plate, binding.source.lock());
    EXPECT_EQ(std::string("Plate1"), binding.sourceName);
    EXPECT_EQ(projector, binding.consumer.lock());
    EXPECT_EQ(kUSDProject3DInputImage, binding.inputNb);
    EXPECT_EQ(getComposedPath(card, projector), binding.material);
    ASSERT_EQ((std::size_t)1, binding.prims.size());
    EXPECT_EQ(getNodePath(card), binding.prims[0]);

    EXPECT_EQ(getNodePath(camera).GetString(), binding.cameraPath);
    EXPECT_FALSE(binding.cameraOnStage);
    EXPECT_EQ(HydraRender::eFitModeHorizontal, binding.fitMode);
    EXPECT_EQ((int)USDProject3D::eProjectOnFront, binding.projectOn);
    EXPECT_FALSE(binding.held);
    ASSERT_TRUE(binding.projectorResolved);
    const PXR_NS::GfVec2d centre = projectThrough(binding.worldToProjector, PXR_NS::GfVec3d(0., 0., 0.));
    EXPECT_NEAR(0.5, centre[0], 1e-6);
    EXPECT_NEAR(0.5, centre[1], 1e-6);
    EXPECT_NEAR(0., projectThrough(binding.worldToProjector, PXR_NS::GfVec3d(-1., 0., 0.))[0], 1e-6);
    EXPECT_NEAR(kDistance, binding.projectorOrigin[2], 1e-5);
}

TEST_F(SceneOverlayBindingsTest, AFrameHoldIsRecorded)
{
    createFormat();
    NodePtr plate = createPlate("Plate1");
    NodePtr camera = createCamera();
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(bool(plate) && bool(camera) && bool(projector) && bool(card));
    getKnob<KnobBool>(projector, kUSDProject3DParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(projector, kUSDProject3DParamFrameHold)->setValue(7.);
    ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
    ASSERT_TRUE(card->connectInput(projector, 0));

    const SceneOverlayBindingList bindings = listBindings(card);
    ASSERT_EQ((std::size_t)1, bindings.size());
    EXPECT_TRUE(bindings[0].held);
    EXPECT_EQ(7., bindings[0].holdFrame);
}

TEST_F(SceneOverlayBindingsTest, ATextureOnACardIsListedWithItsPrimvarAndInput)
{
    createFormat();
    NodePtr plate = createPlate("Diffuse1");
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(bool(plate) && bool(material) && bool(card));
    ASSERT_TRUE(material->connectInput(plate, kUSDPreviewSurfaceInputDiffuseColor));
    ASSERT_TRUE(card->connectInput(material, 0));

    const SceneOverlayBindingList bindings = listBindings(card);
    ASSERT_EQ((std::size_t)1, bindings.size());
    const SceneOverlayBinding& binding = bindings[0];
    EXPECT_EQ(SceneOverlayBinding::eKindUv, binding.kind);
    EXPECT_EQ(plate, binding.source.lock());
    EXPECT_EQ(material, binding.consumer.lock());
    EXPECT_EQ(kUSDPreviewSurfaceInputDiffuseColor, binding.inputNb);
    EXPECT_EQ(std::string("st"), binding.primvar);
    EXPECT_EQ(getComposedPath(card, material), binding.material);
    ASSERT_EQ((std::size_t)1, binding.prims.size());
    EXPECT_EQ(getNodePath(card), binding.prims[0]);
}

// One image textures two cards through two materials: each card's binding is its own material's.
TEST_F(SceneOverlayBindingsTest, AnImageFeedingTwoMaterialsIsListedOncePerMaterial)
{
    createFormat();
    NodePtr plate = createPlate("Diffuse1");
    NodePtr firstMaterial = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr secondMaterial = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr firstCard = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr secondCard = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(bool(plate) && bool(firstMaterial) && bool(secondMaterial) && bool(firstCard) && bool(secondCard) && bool(merge));
    ASSERT_TRUE(firstMaterial->connectInput(plate, kUSDPreviewSurfaceInputDiffuseColor));
    ASSERT_TRUE(secondMaterial->connectInput(plate, kUSDPreviewSurfaceInputEmissiveColor));
    ASSERT_TRUE(firstCard->connectInput(firstMaterial, 0));
    ASSERT_TRUE(secondCard->connectInput(secondMaterial, 0));
    ASSERT_TRUE(merge->connectInput(firstCard, 0));
    ASSERT_TRUE(merge->connectInput(secondCard, 1));

    const SceneOverlayBindingList bindings = listBindings(merge);
    ASSERT_EQ((std::size_t)2, bindings.size());
    const NodePtr materials[] = { firstMaterial, secondMaterial };
    const NodePtr cards[] = { firstCard, secondCard };
    const int inputs[] = { kUSDPreviewSurfaceInputDiffuseColor, kUSDPreviewSurfaceInputEmissiveColor };
    for (int i = 0; i < 2; ++i) {
        const SceneOverlayBinding* binding = nullptr;
        for (const SceneOverlayBinding& candidate : bindings) {
            if (candidate.material == getComposedPath(cards[i], materials[i])) {
                binding = &candidate;
            }
        }
        ASSERT_TRUE(binding != nullptr);
        EXPECT_EQ(plate, binding->source.lock());
        EXPECT_EQ(materials[i], binding->consumer.lock());
        EXPECT_EQ(inputs[i], binding->inputNb);
        ASSERT_EQ((std::size_t)1, binding->prims.size());
        EXPECT_EQ(getNodePath(cards[i]), binding->prims[0]);
    }
}

TEST_F(SceneOverlayBindingsTest, ASceneWithoutLiveTexturesHasNoBindings)
{
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(bool(material) && bool(card));
    ASSERT_TRUE(card->connectInput(material, 0));

    EXPECT_TRUE(listBindings(card).empty());
}
