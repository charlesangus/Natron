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

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdVol/volume.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/FogBoxPrimvars.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDFogBox.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

constexpr int kSize = 16;
constexpr double kHalfSize = 8.;
constexpr double kCameraZ = 30.;

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

// A stage synced through the Utility delegate on the CPU.
class UtilitySync {
public:
    explicit UtilitySync(const std::string& usda)
    {
        RenderDelegates::list();
        _layer = SdfLayer::CreateAnonymous(".usda");
        EXPECT_TRUE(_layer->ImportFromString(usda));
        _stage = UsdStage::Open(_layer);

        UsdImagingGLEngine::Parameters parameters;

        parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
        parameters.gpuEnabled = false;
        {
            const EngineLifecycle::Section section;
            const int liveBefore = UtilityRenderDelegate::liveCount();

            _engine.reset(new UsdImagingGLEngine(parameters));
            // The engine builds its delegate in its constructor, so it is the last one made.
            EXPECT_EQ(liveBefore + 1, UtilityRenderDelegate::liveCount());
            _delegate = UtilityRenderDelegate::liveCount() > liveBefore ? UtilityRenderDelegate::lastLive() : nullptr;
        }
        _engine->SetEnablePresentation(false);
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color, HdAovTokens->depth }));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(kUtilityDeviceCpu)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingPixelSamples), VtValue(1));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
    }

    void sync()
    {
        GfFrustum camera;

        camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, 1., 100.);
        camera.SetPosition(GfVec3d(0., 0., kCameraZ));
        _engine->SetRenderBufferSize(GfVec2i(kSize, kSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.frame = UsdTimeCode(1.);
        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        _engine->Render(_stage->GetPseudoRoot(), params);
    }

    UsdStageRefPtr stage() const
    {
        return _stage;
    }

    UtilityScene::Snapshot snapshot() const
    {
        UtilityScene* scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        if (!scene) {
            ADD_FAILURE() << "the engine has no utility scene";

            return UtilityScene::Snapshot();
        }

        return scene->snapshot();
    }

private:
    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
};

const UtilityScene::Volume*
volumeAt(const UtilityScene::Snapshot& snapshot,
         const SdfPath& path,
         UtilityScene::VolumeId* id = nullptr)
{
    for (const auto& entry : snapshot.volumes) {
        if (entry.second.path == path) {
            if (id) {
                *id = entry.first;
            }

            return &entry.second;
        }
    }

    return nullptr;
}

VtValue
primvarValue(const UsdPrim& prim,
             const char* name)
{
    VtValue value;
    const UsdGeomPrimvar primvar = UsdGeomPrimvarsAPI(prim).GetPrimvar(TfToken(name));

    EXPECT_TRUE(bool(primvar)) << name;
    EXPECT_EQ(UsdGeomTokens->constant, primvar.GetInterpolation()) << name;
    if (primvar) {
        primvar.Get(&value, UsdTimeCode(1.));
    }

    return value;
}

} // anonymous namespace

class USDFogBoxTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr createFogBox()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDFOGBOX));
        EXPECT_TRUE(bool(node));

        return node;
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = getKnob<KnobDouble>(node, name);
        ASSERT_TRUE(bool(knob)) << name;
        knob->setValue(value, ViewSpec::all(), dimension, eValueChangedReasonUserEdited, 0);
    }

    // A box of Size (2, 4, 6) about Center (1, 0, 0), with every fog knob off its default.
    static void setUpFog(const NodePtr& node)
    {
        setDouble(node, kUSDFogBoxParamSize, 2., 0);
        setDouble(node, kUSDFogBoxParamSize, 4., 1);
        setDouble(node, kUSDFogBoxParamSize, 6., 2);
        setDouble(node, kUSDFogBoxParamCenter, 1., 0);
        setDouble(node, kUSDFogBoxParamDensity, 0.25);
        setDouble(node, kUSDFogBoxParamNoiseAmplitude, 0.5);
        setDouble(node, kUSDFogBoxParamNoiseFrequency, 3.);
        setDouble(node, kUSDFogBoxParamNoiseOffset, 0.5, 0);
        setDouble(node, kUSDFogBoxParamNoiseOffset, -1., 1);
        setDouble(node, kUSDFogBoxParamNoiseOffset, 2., 2);
        setDouble(node, kUSDFogBoxParamStepSize, 0.125);
        KnobIntPtr octaves = getKnob<KnobInt>(node, kUSDFogBoxParamNoiseOctaves);
        ASSERT_TRUE(bool(octaves));
        octaves->setValue(3, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
    }

    static UsdStageRefPtr compose(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    static std::string flattened(const UsdStageRefPtr& stage)
    {
        std::string usda;
        EXPECT_TRUE(stage && stage->Flatten()->ExportToString(&usda));

        return usda;
    }

    static SdfPath pathOf(const NodePtr& node)
    {
        return SdfPath("/" + node->getScriptName());
    }
};

TEST_F(USDFogBoxTest, AuthorsAFieldlessVolumeWithTheKnobValues)
{
    NodePtr node = createFogBox();
    ASSERT_TRUE(bool(node));
    setUpFog(node);
    const UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));

    const UsdVolVolume volume(stage->GetPrimAtPath(pathOf(node)));
    ASSERT_TRUE(bool(volume));
    EXPECT_TRUE(volume.GetFieldPaths().empty());

    VtVec3fArray extent;
    ASSERT_TRUE(volume.GetExtentAttr().Get(&extent, UsdTimeCode(1.)));
    ASSERT_EQ(2u, extent.size());
    EXPECT_EQ(GfVec3f(0.f, -2.f, -3.f), extent[0]);
    EXPECT_EQ(GfVec3f(2.f, 2.f, 3.f), extent[1]);

    const UsdPrim prim = volume.GetPrim();
    EXPECT_EQ(VtValue(0.25f), primvarValue(prim, kFogBoxPrimvarDensity));
    EXPECT_EQ(VtValue(0.5f), primvarValue(prim, kFogBoxPrimvarNoiseAmplitude));
    EXPECT_EQ(VtValue(3.f), primvarValue(prim, kFogBoxPrimvarNoiseFrequency));
    EXPECT_EQ(VtValue(3), primvarValue(prim, kFogBoxPrimvarNoiseOctaves));
    EXPECT_EQ(VtValue(GfVec3f(0.5f, -1.f, 2.f)), primvarValue(prim, kFogBoxPrimvarNoiseOffset));
    EXPECT_EQ(VtValue(0.125f), primvarValue(prim, kFogBoxPrimvarStepSize));

    const SdfPath materialPath = pathOf(node).AppendChild(TfToken(kUSDFogBoxMaterialName));
    EXPECT_EQ(materialPath, UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial().GetPath());

    const UsdGeomBasisCurves bounds(stage->GetPrimAtPath(pathOf(node).AppendChild(TfToken(kUSDFogBoxBoundsName))));
    ASSERT_TRUE(bool(bounds));
    TfToken purpose;
    EXPECT_TRUE(bounds.GetPurposeAttr().Get(&purpose));
    EXPECT_EQ(UsdGeomTokens->guide, purpose);
    VtVec3fArray points;
    ASSERT_TRUE(bounds.GetPointsAttr().Get(&points, UsdTimeCode(1.)));
    EXPECT_EQ(24u, points.size());
}

TEST_F(USDFogBoxTest, TheUtilityDelegateHoldsOneFieldlessFogVolume)
{
    NodePtr node = createFogBox();
    ASSERT_TRUE(bool(node));
    setUpFog(node);
    UtilitySync render(flattened(compose(node)));

    render.sync();

    const UtilityScene::Snapshot snapshot = render.snapshot();
    ASSERT_EQ(1u, snapshot.volumes.size());
    const UtilityScene::Volume* volume = volumeAt(snapshot, pathOf(node));
    ASSERT_TRUE(volume);
    EXPECT_TRUE(volume->fields.empty());
    EXPECT_EQ(GfRange3d(GfVec3d(0., -2., -3.), GfVec3d(2., 2., 3.)), volume->extent);
    EXPECT_EQ(pathOf(node).AppendChild(TfToken(kUSDFogBoxMaterialName)), volume->materialId);
    EXPECT_TRUE(volume->fog.present);
    EXPECT_FLOAT_EQ(0.25f, volume->fog.density);
    EXPECT_FLOAT_EQ(0.5f, volume->fog.noiseAmplitude);
    EXPECT_FLOAT_EQ(3.f, volume->fog.noiseFrequency);
    EXPECT_EQ(3, volume->fog.noiseOctaves);
    EXPECT_EQ(GfVec3f(0.5f, -1.f, 2.f), volume->fog.noiseOffset);
    EXPECT_FLOAT_EQ(0.125f, volume->fog.stepSize);
}

TEST_F(USDFogBoxTest, ADensityChangeGivesANewVersion)
{
    NodePtr node = createFogBox();
    ASSERT_TRUE(bool(node));
    UtilitySync render(flattened(compose(node)));

    render.sync();
    const UtilityScene::Snapshot before = render.snapshot();
    UtilityScene::VolumeId id = 0;
    const UtilityScene::Volume* first = volumeAt(before, pathOf(node), &id);
    ASSERT_TRUE(first);
    EXPECT_FLOAT_EQ(1.f, first->fog.density);

    setDouble(node, kUSDFogBoxParamDensity, 2.);
    const UsdStageRefPtr edited = compose(node);
    ASSERT_TRUE(bool(edited));
    const VtValue density = primvarValue(edited->GetPrimAtPath(pathOf(node)), kFogBoxPrimvarDensity);
    ASSERT_EQ(VtValue(2.f), density);
    // Only the changed value is carried over, so the prim stays and Hydra dirties its primvars.
    const UsdGeomPrimvar synced = UsdGeomPrimvarsAPI(render.stage()->GetPrimAtPath(pathOf(node))).GetPrimvar(TfToken(kFogBoxPrimvarDensity));
    ASSERT_TRUE(bool(synced));
    ASSERT_TRUE(synced.Set(density));
    render.sync();

    const UtilityScene::Snapshot after = render.snapshot();
    UtilityScene::VolumeId afterId = 0;
    const UtilityScene::Volume* second = volumeAt(after, pathOf(node), &afterId);
    ASSERT_TRUE(second);
    EXPECT_EQ(id, afterId);
    EXPECT_FLOAT_EQ(2.f, second->fog.density);
    EXPECT_GT(second->version, first->version);
    EXPECT_GT(after.version, before.version);
}
