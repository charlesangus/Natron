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
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include "Engine/DeepPixelOps.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/Utility/Kernels/FogNoise.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeGrid.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeMarch.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeShadow.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#include "utility_test_fog_noise_spirv.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

constexpr int kSize = 16;
constexpr double kHalfSize = 8.;
constexpr double kCameraZ = 30.;
constexpr double kNear = 1.;
constexpr double kFar = 100.;

const char* const kSmoke = "/World/Smoke";
const char* const kSmokeLook = "/World/Looks/SmokeLook";

// A stage synced through the delegate on the CPU in Ray mode at a frame.
class VolumeRender {
public:
    explicit VolumeRender(const std::string& usda)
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
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color, HdAovTokens->depth, HdAovTokens->primId, HdAovTokens->Neye }));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(kUtilityDeviceCpu)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingPixelSamples), VtValue(1));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
        _engine->SetRendererSetting(TfToken(kRenderDelegateUtilityShutterSetting), VtValue(GfVec2d(0., 0.)));
    }

    // Syncs the prims at frame; the frame the delegate then draws is not waited for.
    void sync(double frame)
    {
        GfFrustum camera;

        camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, kNear, kFar);
        camera.SetPosition(GfVec3d(0., 0., kCameraZ));
        _engine->SetRenderBufferSize(GfVec2i(kSize, kSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.frame = UsdTimeCode(frame);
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

    UtilityScene* scene() const
    {
        UtilityScene* scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        if (!scene) {
            ADD_FAILURE() << "the engine has no utility scene";
        }

        return scene;
    }

    UtilityScene::Snapshot snapshot() const
    {
        UtilityScene* s = scene();

        return s ? s->snapshot() : UtilityScene::Snapshot();
    }

private:
    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
};

// The fixture, with a glslfx volume material bound to its volume in the stronger layer.
std::string
boundSmokeStage()
{
    return std::string("#usda 1.0\n(\n    subLayers = [@") + NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda" + "@]\n)\n"
                                                                                                              "over \"World\" {\n"
                                                                                                              "    over \"Smoke\" (\n"
                                                                                                              "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                                                                                              "    ) {\n"
                                                                                                              "        rel material:binding = </World/Looks/SmokeLook>\n"
                                                                                                              "    }\n"
                                                                                                              "    over \"Looks\" {\n"
                                                                                                              "        def Material \"SmokeLook\" {\n"
                                                                                                              "            token outputs:glslfx:volume.connect = </World/Looks/SmokeLook/Volume.outputs:volume>\n"
                                                                                                              "            def Shader \"Volume\" {\n"
                                                                                                              "                uniform token info:implementationSource = \"sourceAsset\"\n"
                                                                                                              "                uniform asset info:glslfx:sourceAsset = @natronVolume.glslfx@\n"
                                                                                                              "                float inputs:density = 2.5\n"
                                                                                                              "                color3f inputs:color = (0.25, 0.5, 0.75)\n"
                                                                                                              "                token outputs:volume\n"
                                                                                                              "            }\n"
                                                                                                              "        }\n"
                                                                                                              "    }\n"
                                                                                                              "}\n";
}

const UtilityScene::Volume*
volumeAt(const UtilityScene::Snapshot& snapshot,
         const char* path,
         UtilityScene::VolumeId* id = nullptr)
{
    for (const auto& entry : snapshot.volumes) {
        if (entry.second.path == SdfPath(path)) {
            if (id) {
                *id = entry.first;
            }

            return &entry.second;
        }
    }

    return nullptr;
}

std::vector<UtilityScene::VolumeInstance>
instancesOf(const UtilityScene::Snapshot& snapshot,
            UtilityScene::VolumeId id)
{
    std::vector<UtilityScene::VolumeInstance> instances;

    for (const UtilityScene::VolumeInstance& instance : snapshot.volumeInstances) {
        if (instance.volume == id) {
            instances.push_back(instance);
        }
    }

    return instances;
}

bool
endsWith(const std::string& text,
         const std::string& suffix)
{
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// make-volume-fixtures.py's sphere: radius 0.5 in voxels of 1/24, centred at x = -0.625 on frame 1 and +0.625 on
// frame 2, its density 4 inside, falling smoothly to 0 over the outer fifth of the radius, and 0 outside.
constexpr double kSphereVoxel = 1. / 24.;
constexpr double kSphereRadius = 0.5;
constexpr double kFrame1CentreX = -0.625;
constexpr double kFrame2CentreX = 0.625;
constexpr float kSphereDensity = 4.f;

// The sphere's density at distance r from its centre, as make-volume-fixtures.py writes it.
double
sphereDensityAt(double r)
{
    const double edge = 0.8 * kSphereRadius;

    if (r >= kSphereRadius) {
        return 0.;
    }
    if (r <= edge) {
        return kSphereDensity;
    }

    const double s = (r - edge) / (kSphereRadius - edge);

    return kSphereDensity * (1. - s * s * (3. - 2. * s));
}

// The density the sphere sums along a straight line through it passing offset from its centre.
double
sphereOpticalDepth(double offset)
{
    const int steps = 4096;
    const double step = 2. * kSphereRadius / steps;
    double depth = 0.;

    for (int i = 0; i < steps; ++i) {
        const double z = -kSphereRadius + (i + 0.5) * step;

        depth += sphereDensityAt(std::sqrt(offset * offset + z * z)) * step;
    }

    return depth;
}
const char* const kSphereFrame1 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const char* const kSphereFrame2 = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0002.vdb";

// A volume /Cloud whose field:density binds the grid name of file.
std::string
cloudStage(const std::string& file,
           const std::string& gridName)
{
    return "#usda 1.0\n"
           "def Volume \"Cloud\" {\n"
           "    rel field:density = </Cloud/density>\n"
           "    def OpenVDBAsset \"density\" {\n"
           "        asset filePath = @"
        + file + "@\n"
                 "        token fieldName = \""
        + gridName + "\"\n"
                     "    }\n"
                     "}\n";
}

bool
onlyDensity(const UtilityScene::Volume& /*volume*/,
            const TfToken& binding)
{
    return binding == TfToken("density");
}

// The grids of the volume at path after a prepare() of the render's snapshot, null when it has none.
std::shared_ptr<const UtilityVolumeGridSet>
preparedGrids(const VolumeRender& render,
              const char* path,
              std::uint64_t budget = 0,
              const UtilityVolumeGridPool::BindingFilter& filter = UtilityVolumeGridPool::BindingFilter())
{
    const UtilityScene::Snapshot snapshot = render.snapshot();
    UtilityScene::VolumeId id = 0;

    if (!volumeAt(snapshot, path, &id) || !snapshot.volumeGrids) {
        ADD_FAILURE() << "no volume " << path << " or no grid pool";

        return std::shared_ptr<const UtilityVolumeGridSet>();
    }

    UtilityVolumeGridMap grids;

    EXPECT_TRUE(snapshot.volumeGrids->prepare(snapshot, budget, nullptr, &grids, filter));

    const auto found = grids.find(id);

    return (found == grids.end()) ? std::shared_ptr<const UtilityVolumeGridSet>() : found->second;
}

bool
hasProblem(const std::vector<std::string>& lines,
           const std::string& part)
{
    for (const std::string& line : lines) {
        if (line.find(part) != std::string::npos) {
            return true;
        }
    }

    return false;
}

// The volume lines the render node shows for the stage with the Utility delegate, as HydraRender checks them.
std::vector<std::string>
stageWarnings(const UsdStageRefPtr& stage)
{
    const std::string text = DelegateSupport::volumeWarningText(stage, DelegateSupport::volumePrims(stage), UsdTimeCode(1.), DelegateSupport::VolumeLimits(), "Natron Utility");

    return text.empty() ? std::vector<std::string>() : TfStringSplit(text, "\n");
}

std::string
joined(const std::vector<std::string>& lines)
{
    std::string text;

    for (const std::string& line : lines) {
        text += line + "\n";
    }

    return text;
}

const double kIdentity[16] = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };

// Rays in the march's layout, each from an origin along a direction, with no far limit of their own.
struct MarchRays {
    std::vector<float> arrays;
    std::vector<float> far;
    std::size_t count = 0;

    void add(const GfVec3f& origin,
             const GfVec3f& direction,
             float farT = std::numeric_limits<float>::infinity())
    {
        origins.push_back(origin);
        directions.push_back(direction);
        far.push_back(farT);
        ++count;
    }

    UtilityVolumeRays build()
    {
        arrays.assign(count * kKernelRayArrays, 0.f);
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t c = 0; c < 3; ++c) {
                arrays[c * count + i] = origins[i][c];
                arrays[(3 + c) * count + i] = directions[i][c];
            }
            arrays[7 * count + i] = std::numeric_limits<float>::infinity();
        }

        UtilityVolumeRays rays;

        rays.arrays = arrays.data();
        rays.stride = count;
        rays.first = 0;
        rays.count = count;
        rays.far = far.data();

        return rays;
    }

    std::vector<GfVec3f> origins;
    std::vector<GfVec3f> directions;
};

struct Marched {
    bool finished = false;
    std::vector<float> color;
    std::vector<float> transmittance;
    UtilityVolumeMarchStats stats;
};

Marched
march(const std::vector<UtilityVolumeSource>& sources,
      MarchRays& rays,
      const UtilityVolumeLights& lights = UtilityVolumeLights(),
      const UtilityVolumeShadowTracer& shadows = UtilityVolumeShadowTracer(),
      bool stopped = false,
      const UtilityVolumeMarchParams& params = UtilityVolumeMarchParams())
{
    const std::atomic<bool> stop(stopped);
    const UtilityVolumeRays built = rays.build();
    Marched out;

    out.color.assign(rays.count * 4, -1.f);
    out.transmittance.assign(rays.count, -1.f);
    out.finished = utilityVolumeMarch(sources, lights, params, built, shadows, stop, out.color.data(), out.transmittance.data(), &out.stats);

    return out;
}

// A box of uniform density placed by localToWorld.
UtilityVolumeSource
boxSource(float halfSize,
          float density,
          const double* localToWorld = kIdentity)
{
    const float boxMin[3] = { -halfSize, -halfSize, -halfSize };
    const float boxMax[3] = { halfSize, halfSize, halfSize };
    UtilityVolumeSource source;

    EXPECT_TRUE(utilityVolumeBoxSource(boxMin, boxMax, density, 0.05f, localToWorld, &source));

    return source;
}

// scene-volume.usda seen through /World/Cam, converged, as VolumeRender_Test.cpp reads it: the sphere's centre falls
// on column 22 of the middle rows on frame 1 and on column 41 on frame 2.
constexpr int kCamSize = 64;
constexpr int kCamLeftX = 22;
constexpr int kCamRightX = 41;
constexpr int kCamMiddleY = 32;
constexpr int kCamHalfWindow = 2;

const char* const kSceneMeshOnly = "over \"World\" {\n"
                                   "    over \"Smoke\" (\n"
                                   "        active = false\n"
                                   "    ) {\n"
                                   "    }\n"
                                   "}\n";

class CameraRender {
public:
    // overrides over the base layer, which has a /World/Cam to look through.
    explicit CameraRender(const std::string& overrides,
                          const std::string& base = NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda")
    {
        RenderDelegates::list();
        _layer = SdfLayer::CreateAnonymous(".usda");
        EXPECT_TRUE(_layer->ImportFromString(std::string("#usda 1.0\n(\n    subLayers = [@") + base + "@]\n)\n" + overrides));
        _stage = UsdStage::Open(_layer);

        UsdImagingGLEngine::Parameters parameters;

        parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
        parameters.gpuEnabled = false;
        {
            const EngineLifecycle::Section section;
            const int liveBefore = UtilityRenderDelegate::liveCount();

            _engine.reset(new UsdImagingGLEngine(parameters));
            _delegate = UtilityRenderDelegate::liveCount() > liveBefore ? UtilityRenderDelegate::lastLive() : nullptr;
        }
        _engine->SetEnablePresentation(false);
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color }));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(kUtilityDeviceCpu)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingPixelSamples), VtValue(1));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
        _engine->SetRendererSetting(TfToken(kRenderDelegateUtilityShutterSetting), VtValue(GfVec2d(0., 0.)));
    }

    void setSetting(const char* key,
                    const VtValue& value)
    {
        _engine->SetRendererSetting(TfToken(key), value);
    }

    void setDevice(const char* device)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(device)));
    }

    std::string textStat(const char* key) const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), key, VtDefault = std::string());
    }

    void render(double frame)
    {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

        renderOnce(frame);
        while (!_engine->IsConverged() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            renderOnce(frame);
        }
        EXPECT_TRUE(_engine->IsConverged());
    }

    // The mean of the red, green and blue of the middle rows' pixels from x0 to x1.
    float meanOf(int x0,
                 int x1) const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);

        if (!buffer) {
            ADD_FAILURE() << "no colour buffer";

            return 0.f;
        }
        EXPECT_EQ(sizeof(GfVec4f), HdDataSizeOfFormat(buffer->GetFormat()));

        const GfVec4f* pixels = static_cast<const GfVec4f*>(buffer->Map());
        double sum = 0.;
        int n = 0;

        for (int y = kCamMiddleY - kCamHalfWindow; y <= kCamMiddleY + kCamHalfWindow; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const GfVec4f& p = pixels[y * kCamSize + x];

                sum += (p[0] + p[1] + p[2]) / 3.;
                ++n;
            }
        }
        buffer->Unmap();

        return static_cast<float>(sum / n);
    }

    // Every pixel of the colour buffer, rows from the bottom.
    std::vector<GfVec4f> pixels() const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);

        if (!buffer) {
            ADD_FAILURE() << "no colour buffer";

            return std::vector<GfVec4f>();
        }
        EXPECT_EQ(sizeof(GfVec4f), HdDataSizeOfFormat(buffer->GetFormat()));

        const GfVec4f* mapped = static_cast<const GfVec4f*>(buffer->Map());
        const std::vector<GfVec4f> copy(mapped, mapped + kCamSize * kCamSize);

        buffer->Unmap();

        return copy;
    }

    GfVec4f pixel(int x,
                  int y) const
    {
        const std::vector<GfVec4f> all = pixels();

        return all.empty() ? GfVec4f(0.f) : all[y * kCamSize + x];
    }

    // Binds the colour and aovs.
    void setAovs(const TfTokenVector& aovs)
    {
        TfTokenVector all = { HdAovTokens->color };

        all.insert(all.end(), aovs.begin(), aovs.end());
        EXPECT_TRUE(_engine->SetRendererAovs(all));
    }

    template <class T>
    T pixelAt(const TfToken& aov,
              int x,
              int y) const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(aov);

        if (!buffer) {
            ADD_FAILURE() << "no buffer for " << aov.GetString();

            return T();
        }
        EXPECT_EQ(sizeof(T), HdDataSizeOfFormat(buffer->GetFormat()));

        const T* mapped = static_cast<const T*>(buffer->Map());
        const T value = mapped[y * kCamSize + x];

        buffer->Unmap();

        return value;
    }

    // The frame's deep samples, which setAovs() must have asked for; an invalid buffer, with a failure, if none came.
    HydraDeepBuffer deep() const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(TfToken("deep"));

        if (!buffer) {
            ADD_FAILURE() << "no deep buffer";

            return HydraDeepBuffer();
        }
        buffer->Resolve();

        const VtValue resource = buffer->GetResource(false);

        if (!resource.IsHolding<HydraDeepBuffer>()) {
            ADD_FAILURE() << "the deep buffer holds no samples";

            return HydraDeepBuffer();
        }

        return resource.UncheckedGet<HydraDeepBuffer>();
    }

    float leftOf() const
    {
        return meanOf(kCamLeftX - kCamHalfWindow, kCamLeftX + kCamHalfWindow);
    }

    float rightOf() const
    {
        return meanOf(kCamRightX - kCamHalfWindow, kCamRightX + kCamHalfWindow);
    }

    UsdStageRefPtr stage() const
    {
        return _stage;
    }

    UtilityScene* scene() const
    {
        UtilityScene* scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        if (!scene) {
            ADD_FAILURE() << "the engine has no utility scene";
        }

        return scene;
    }

private:
    void renderOnce(double frame)
    {
        _engine->SetCameraPath(SdfPath("/World/Cam"));
        _engine->SetRenderBufferSize(GfVec2i(kCamSize, kCamSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kCamSize, kCamSize)));

        UsdImagingGLRenderParams params;

        params.frame = UsdTimeCode(frame);
        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        _engine->Render(_stage->GetPseudoRoot(), params);
    }

    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
};

// The natronVolume shader as USDVolumeMaterial authors it, with inputs, a usda line each, and when readers, its
// density field reading the volume's field:<densityField> and its emission field field:<emissionField>.
std::string
volumeLook(const std::string& name,
           const std::string& inputs,
           bool readers,
           const std::string& densityField = "density",
           const std::string& emissionField = "density")
{
    const std::string path = "/World/Looks/" + name;
    std::string look = "        def Material \"" + name + "\" {\n"
                                                          "            token outputs:glslfx:volume.connect = <"
        + path + "/Volume.outputs:volume>\n"
                 "            def Shader \"Volume\" {\n"
                 "                uniform token info:implementationSource = \"sourceAsset\"\n"
                 "                uniform asset info:glslfx:sourceAsset = @"
        + USDVolumeMaterial::getShaderPath() + "@\n"
        + inputs;

    if (readers) {
        look += "                float inputs:densityField.connect = <" + path + "/DensityReader.outputs:result>\n"
                                                                                 "                float inputs:emissionField.connect = <"
            + path + "/EmissionReader.outputs:result>\n";
    }
    look += "                token outputs:volume\n"
            "            }\n";
    if (readers) {
        for (const auto& reader : { std::make_pair(std::string("DensityReader"), densityField), std::make_pair(std::string("EmissionReader"), emissionField) }) {
            look += "            def Shader \"" + reader.first + "\" {\n"
                                                                 "                uniform token info:id = \"HwFieldReader_float\"\n"
                                                                 "                token inputs:fieldname = \""
                + reader.second + "\"\n"
                                  "                float outputs:result\n"
                                  "            }\n";
        }
    }

    return look + "        }\n";
}

struct VolumeLookScene {
    // The usda lines of the natronVolume inputs; empty leaves the volume unbound.
    std::string inputs;
    bool bound = true;
    bool readers = true;
    bool backdrop = false;
    bool lit = false;
    // With lit, the sun shines toward the camera instead of away from it, so the camera looks into the light.
    bool sunFacesCamera = false;
};

// Overrides of scene-volume.usda that bind its volume to a volumeLook() and light it from the camera's side.
std::string
volumeLookOverrides(const VolumeLookScene& scene)
{
    std::string text = "over \"World\" {\n";

    if (!scene.backdrop) {
        text += "    over \"Backdrop\" (\n"
                "        active = false\n"
                "    ) {\n"
                "    }\n";
    }
    if (scene.lit) {
        text += "    def DistantLight \"Sun\" {\n"
                "        float inputs:angle = 0\n"
                "        float inputs:intensity = 4\n";
        if (scene.sunFacesCamera) {
            text += "        float3 xformOp:rotateXYZ = (0, 180, 0)\n"
                    "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n";
        }
        text += "    }\n";
    }
    if (scene.bound) {
        text += "    over \"Smoke\" (\n"
                "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                "    ) {\n"
                "        rel material:binding = </World/Looks/SmokeLook>\n"
                "    }\n"
                "    over \"Looks\" {\n"
            + volumeLook("SmokeLook", scene.inputs, scene.readers) + "    }\n";
    }

    return text + "}\n";
}

// The fixture with its volume bound to the look, as a whole stage.
std::string
volumeLookStage(const VolumeLookScene& scene)
{
    return std::string("#usda 1.0\n(\n    subLayers = [@") + NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda" + "@]\n)\n" + volumeLookOverrides(scene);
}

GfVec4f
renderedCentre(const VolumeLookScene& scene,
               const char* device = kUtilityDeviceCpu)
{
    CameraRender render(volumeLookOverrides(scene));

    render.setDevice(device);
    render.render(1.);
    EXPECT_EQ(std::string(device) == kUtilityDeviceGpu ? 0u : std::string::npos, render.textStat(kUtilityStatDevice).rfind("GPU", 0)) << render.textStat(kUtilityStatDevice);

    return render.pixel(kCamLeftX, kCamMiddleY);
}

std::shared_ptr<const UtilityMaterialDesc>
syncedLook(const VolumeLookScene& scene)
{
    VolumeRender render(volumeLookStage(scene));

    render.sync(1.);

    UtilityScene* utility = render.scene();

    return utility ? utility->material(SdfPath("/World/Looks/SmokeLook")) : std::shared_ptr<const UtilityMaterialDesc>();
}

} // anon namespace

TEST(NatronUtilityVolumeScene, TheFixtureVolumeHasTwoNamedFieldsAndItsMaterial)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const UtilityScene::Snapshot snapshot = render.snapshot();

    ASSERT_EQ(1u, snapshot.volumes.size());

    UtilityScene::VolumeId id = 0;
    const UtilityScene::Volume* volume = volumeAt(snapshot, kSmoke, &id);

    ASSERT_TRUE(volume);
    ASSERT_EQ(2u, volume->fields.size());
    EXPECT_EQ(TfToken("density"), volume->fields[0].name);
    EXPECT_EQ(SdfPath("/World/Smoke/density"), volume->fields[0].fieldId);
    EXPECT_EQ(TfToken("openvdbAsset"), volume->fields[0].fieldPrimType);
    EXPECT_EQ(TfToken("velocity"), volume->fields[1].name);
    EXPECT_EQ(SdfPath("/World/Smoke/velocity"), volume->fields[1].fieldId);
    EXPECT_EQ(SdfPath(kSmokeLook), volume->materialId);
    EXPECT_EQ(1u, instancesOf(snapshot, id).size());

    const auto density = snapshot.fields.find(SdfPath("/World/Smoke/density"));

    ASSERT_TRUE(density != snapshot.fields.end());
    EXPECT_EQ(TfToken("openvdbAsset"), density->second.primType);
    EXPECT_EQ(TfToken("density"), density->second.fieldName);
    EXPECT_TRUE(endsWith(density->second.filePath, "volume-sphere.0001.vdb")) << density->second.filePath;
}

TEST(NatronUtilityVolumeScene, ATransformEditIsANewVersion)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const UtilityScene::Snapshot before = render.snapshot();
    UtilityScene::VolumeId id = 0;
    const UtilityScene::Volume* volumeBefore = volumeAt(before, kSmoke, &id);

    ASSERT_TRUE(volumeBefore);

    const UsdPrim smoke = render.stage()->GetPrimAtPath(SdfPath(kSmoke));

    ASSERT_TRUE(smoke.IsValid());
    EXPECT_TRUE(smoke.CreateAttribute(TfToken("xformOp:translate"), SdfValueTypeNames->Double3).Set(GfVec3d(1., 2., 3.)));
    EXPECT_TRUE(smoke.CreateAttribute(TfToken("xformOpOrder"), SdfValueTypeNames->TokenArray, false, SdfVariabilityUniform)
                    .Set(VtTokenArray { TfToken("xformOp:translate") }));
    render.sync(1.);

    const UtilityScene::Snapshot after = render.snapshot();
    const UtilityScene::Volume* volumeAfter = volumeAt(after, kSmoke);

    ASSERT_TRUE(volumeAfter);
    EXPECT_GT(after.version, before.version);
    EXPECT_GT(volumeAfter->placementVersion, volumeBefore->placementVersion);

    const std::vector<UtilityScene::VolumeInstance> instances = instancesOf(after, id);

    ASSERT_EQ(1u, instances.size());
    EXPECT_EQ(GfVec3d(1., 2., 3.), instances[0].transform.ExtractTranslation());
}

TEST(NatronUtilityVolumeScene, AVolumeWithoutFieldsKeepsItsExtent)
{
    VolumeRender render("#usda 1.0\n"
                        "def Volume \"Box\" {\n"
                        "    float3[] extent = [(-1, -2, -3), (1, 2, 3)]\n"
                        "}\n");

    render.sync(1.);

    const UtilityScene::Snapshot snapshot = render.snapshot();
    UtilityScene::VolumeId id = 0;
    const UtilityScene::Volume* volume = volumeAt(snapshot, "/Box", &id);

    ASSERT_TRUE(volume);
    EXPECT_TRUE(volume->fields.empty());
    EXPECT_TRUE(volume->materialId.IsEmpty());
    EXPECT_EQ(GfRange3d(GfVec3d(-1., -2., -3.), GfVec3d(1., 2., 3.)), volume->extent);
    EXPECT_EQ(1u, instancesOf(snapshot, id).size());
}

TEST(NatronUtilityVolumeScene, AField3DFieldIsWarned)
{
    VolumeRender render("#usda 1.0\n"
                        "def Volume \"Cloud\" {\n"
                        "    rel field:density = </Cloud/density>\n"
                        "    def Field3DAsset \"density\" {\n"
                        "        asset filePath = @cloud.f3d@\n"
                        "        token fieldName = \"density\"\n"
                        "    }\n"
                        "}\n");

    render.sync(1.);

    const UtilityScene::Snapshot snapshot = render.snapshot();
    const UtilityScene::Volume* volume = volumeAt(snapshot, "/Cloud");

    ASSERT_TRUE(volume);
    ASSERT_EQ(1u, volume->fields.size());
    EXPECT_EQ(TfToken("field3dAsset"), volume->fields[0].fieldPrimType);

    bool warned = false;

    for (const std::string& line : stageWarnings(render.stage())) {
        warned = warned || line.find("Natron Utility reads only OpenVDB volume fields, not: /Cloud (density)") != std::string::npos;
    }
    EXPECT_TRUE(warned);
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "/Cloud")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeScene, TheVolumeMaterialHandsOverItsGlslfxParameters)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene);

    const std::shared_ptr<const UtilityMaterialDesc> material = scene->material(SdfPath(kSmokeLook));

    ASSERT_TRUE(material != nullptr);

    const HdMaterialNetwork2& network = material->volumeNetwork;
    const auto terminal = network.terminals.find(HdMaterialTerminalTokens->volume);

    ASSERT_TRUE(terminal != network.terminals.end());

    const auto shader = network.nodes.find(terminal->second.upstreamNode);

    ASSERT_TRUE(shader != network.nodes.end());

    const auto density = shader->second.parameters.find(TfToken("density"));
    const auto color = shader->second.parameters.find(TfToken("color"));

    ASSERT_TRUE(density != shader->second.parameters.end());
    ASSERT_TRUE(density->second.IsHolding<float>());
    EXPECT_FLOAT_EQ(2.5f, density->second.UncheckedGet<float>());
    ASSERT_TRUE(color != shader->second.parameters.end());
    ASSERT_TRUE(color->second.IsHolding<GfVec3f>());
    EXPECT_EQ(GfVec3f(0.25f, 0.5f, 0.75f), color->second.UncheckedGet<GfVec3f>());
}

// Volumes read the glslfx context, yet a material with a surface in both contexts keeps its universal one.
TEST(NatronUtilityVolumeScene, AGlslfxSurfaceLeavesTheUniversalSurfaceInPlace)
{
    VolumeRender render("#usda 1.0\n"
                        "def Mesh \"Card\" (\n"
                        "    prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                        ") {\n"
                        "    int[] faceVertexCounts = [4]\n"
                        "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                        "    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
                        "    rel material:binding = </Look>\n"
                        "}\n"
                        "def Material \"Look\" {\n"
                        "    token outputs:surface.connect = </Look/Universal.outputs:surface>\n"
                        "    token outputs:glslfx:surface.connect = </Look/Glslfx.outputs:surface>\n"
                        "    token outputs:glslfx:volume.connect = </Look/Volume.outputs:volume>\n"
                        "    def Shader \"Universal\" {\n"
                        "        uniform token info:id = \"UsdPreviewSurface\"\n"
                        "        color3f inputs:diffuseColor = (0.1, 0.2, 0.3)\n"
                        "        token outputs:surface\n"
                        "    }\n"
                        "    def Shader \"Glslfx\" {\n"
                        "        uniform token info:id = \"UsdPreviewSurface\"\n"
                        "        color3f inputs:diffuseColor = (0.9, 0.8, 0.7)\n"
                        "        token outputs:surface\n"
                        "    }\n"
                        "    def Shader \"Volume\" {\n"
                        "        uniform token info:implementationSource = \"sourceAsset\"\n"
                        "        uniform asset info:glslfx:sourceAsset = @natronVolume.glslfx@\n"
                        "        float inputs:density = 0.5\n"
                        "        token outputs:volume\n"
                        "    }\n"
                        "}\n");

    render.sync(1.);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene);

    const std::shared_ptr<const UtilityMaterialDesc> material = scene->material(SdfPath("/Look"));

    ASSERT_TRUE(material != nullptr);
    ASSERT_EQ(UtilityMaterialDesc::eKindPreviewSurface, material->kind) << material->unsupportedReason;
    EXPECT_EQ(GfVec3f(0.1f, 0.2f, 0.3f), material->diffuseColor);

    const auto terminal = material->volumeNetwork.terminals.find(HdMaterialTerminalTokens->volume);

    ASSERT_TRUE(terminal != material->volumeNetwork.terminals.end());
    EXPECT_EQ("Volume", terminal->second.upstreamNode.GetName());
    ASSERT_EQ(1u, material->volumeNetwork.nodes.size());
    EXPECT_EQ("Volume", material->volumeNetwork.nodes.begin()->first.GetName());
}

TEST(NatronUtilityVolumeScene, ASurfaceMaterialHasNoVolumeNetwork)
{
    VolumeRender render("#usda 1.0\n"
                        "def Material \"Look\" {\n"
                        "    token outputs:surface.connect = </Look/Universal.outputs:surface>\n"
                        "    def Shader \"Universal\" {\n"
                        "        uniform token info:id = \"UsdPreviewSurface\"\n"
                        "        token outputs:surface\n"
                        "    }\n"
                        "}\n");

    render.sync(1.);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene);

    const std::shared_ptr<const UtilityMaterialDesc> material = scene->material(SdfPath("/Look"));

    ASSERT_TRUE(material != nullptr);
    EXPECT_TRUE(material->volumeNetwork.terminals.empty());
    EXPECT_TRUE(material->volumeNetwork.nodes.empty());
}

TEST(NatronUtilityVolumeTest, TheDensityGridHasTheSpheresBoundsVoxelsAndValues)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, kSmoke, 0, onlyDensity);

    ASSERT_TRUE(set != nullptr);
    EXPECT_FALSE(set->overBudget);
    ASSERT_EQ(1u, set->grids.size());

    const UtilityVolumeGridConstPtr density = set->find(TfToken("density"));

    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ("density", density->gridName);
    EXPECT_TRUE(endsWith(density->filePath, "volume-sphere.0001.vdb")) << density->filePath;
    EXPECT_GT(density->byteSize(), 0u);
    EXPECT_EQ(density->byteSize(), set->byteSize);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(kSphereVoxel, density->voxelSize[i], 1e-9) << "axis " << i;
    }

    const double centres[3] = { kFrame1CentreX, 0., 0. };

    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(centres[i] - kSphereRadius, density->bounds.GetMin()[i], 1.5 * kSphereVoxel) << "axis " << i;
        EXPECT_NEAR(centres[i] + kSphereRadius, density->bounds.GetMax()[i], 1.5 * kSphereVoxel) << "axis " << i;
    }
    EXPECT_FLOAT_EQ(kSphereDensity, density->valueAt(GfVec3d(kFrame1CentreX, 0., 0.)));
    EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(kFrame1CentreX + kSphereRadius + 2. * kSphereVoxel, 0., 0.)));
    EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(kFrame2CentreX, 0., 0.)));
    EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(5., 5., 5.)));
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "cannot read the OpenVDB files")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeTest, TheFrameOfATimeSampledPathReadsItsFile)
{
    VolumeRender render(boundSmokeStage());

    render.sync(2.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, kSmoke, 0, onlyDensity);

    ASSERT_TRUE(set != nullptr);

    const UtilityVolumeGridConstPtr density = set->find(TfToken("density"));

    ASSERT_TRUE(density != nullptr);
    EXPECT_TRUE(endsWith(density->filePath, "volume-sphere.0002.vdb")) << density->filePath;
    EXPECT_FLOAT_EQ(kSphereDensity, density->valueAt(GfVec3d(kFrame2CentreX, 0., 0.)));
    EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(kFrame1CentreX, 0., 0.)));
}

TEST(NatronUtilityVolumeTest, AVectorGridIsWarnedAndNotRead)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, kSmoke);

    ASSERT_TRUE(set != nullptr);
    EXPECT_TRUE(set->find(TfToken("density")) != nullptr);
    EXPECT_TRUE(set->find(TfToken("velocity")) == nullptr);

    const std::vector<std::string> warnings = render.scene()->warnings();

    EXPECT_TRUE(hasProblem(warnings, "Natron Utility renders volumes without the fields whose grid type it cannot use (")) << joined(warnings);
    EXPECT_TRUE(hasProblem(warnings, "/World/Smoke (velocity): velocity is vec3s")) << joined(warnings);
    EXPECT_FALSE(hasProblem(warnings, "/World/Smoke (density)")) << joined(warnings);
}

TEST(NatronUtilityVolumeTest, ALevelSetIsWarnedAndNotRead)
{
    VolumeRender render(cloudStage(NATRON_TESTS_FIXTURES_DIR "/volume-grids.vdb", "heat map"));

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(set != nullptr);
    EXPECT_TRUE(set->grids.empty());
    EXPECT_TRUE(hasProblem(render.scene()->warnings(), "/Cloud (density): heat map is a level set")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeTest, AMissingFileIsWarnedAndGivesNoGrid)
{
    VolumeRender render(cloudStage(NATRON_TESTS_FIXTURES_DIR "/no-such-volume.vdb", "density"));

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(set != nullptr);
    EXPECT_TRUE(set->grids.empty());

    const std::vector<std::string> warnings = stageWarnings(render.stage());

    EXPECT_TRUE(hasProblem(warnings, "Natron Utility finds no file for volume fields: /Cloud (density)")) << joined(warnings);
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "/Cloud")) << joined(render.scene()->warnings());
    EXPECT_EQ(0u, render.snapshot().volumeGrids->readCount());
}

TEST(NatronUtilityVolumeTest, AWrongGridNameIsWarnedAndGivesNoGrid)
{
    VolumeRender render(cloudStage(kSphereFrame1, "smoke"));

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(set != nullptr);
    EXPECT_TRUE(set->grids.empty());
    EXPECT_TRUE(hasProblem(stageWarnings(render.stage()), "Natron Utility finds no grid of the given name for volume fields: /Cloud (density): smoke in"))
        << joined(stageWarnings(render.stage()));
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "/Cloud")) << joined(render.scene()->warnings());
    EXPECT_EQ(0u, render.snapshot().volumeGrids->readCount());
}

TEST(NatronUtilityVolumeTest, DoubleAndHalfGridsAreReadAsFloats)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string doubles = dir.path().toStdString() + "/doubles.vdb";
    const std::string halves = dir.path().toStdString() + "/halves.vdb";
    std::string error;

    geoInitializeOpenVDB();
    {
        const openvdb::DoubleGrid::Ptr grid = openvdb::DoubleGrid::create(0.);

        grid->getAccessor().setValue(openvdb::Coord(1, 2, 3), 2.5);
        grid->setGridClass(openvdb::GRID_FOG_VOLUME);
        ASSERT_TRUE(geoWriteVDBFile(*grid, "density", doubles, &error)) << error;
    }
    {
        const openvdb::HalfGrid::Ptr grid = openvdb::HalfGrid::create(openvdb::math::half(0.f));

        grid->getAccessor().setValue(openvdb::Coord(1, 2, 3), openvdb::math::half(0.75f));
        grid->setGridClass(openvdb::GRID_FOG_VOLUME);
        ASSERT_TRUE(geoWriteVDBFile(*grid, "density", halves, &error)) << error;
    }

    const std::pair<std::string, float> cases[2] = { { doubles, 2.5f }, { halves, 0.75f } };

    for (const std::pair<std::string, float>& c : cases) {
        VolumeRender render(cloudStage(c.first, "density"));

        render.sync(1.);

        const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, "/Cloud");

        ASSERT_TRUE(set != nullptr) << c.first;

        const UtilityVolumeGridConstPtr density = set->find(TfToken("density"));

        ASSERT_TRUE(density != nullptr) << c.first << "\n"
                                        << joined(render.scene()->warnings());
        EXPECT_FLOAT_EQ(c.second, density->valueAt(GfVec3d(1., 2., 3.))) << c.first;
        EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(0., 0., 0.))) << c.first;
    }
}

TEST(NatronUtilityVolumeTest, AHeldGridIsNotReadAgainAndAChangedFileReloads)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string file = dir.path().toStdString() + "/sphere.vdb";

    std::filesystem::copy_file(kSphereFrame1, file);

    VolumeRender render(cloudStage(file, "density"));

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> first = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(first != nullptr);
    ASSERT_TRUE(first->find(TfToken("density")) != nullptr);
    EXPECT_FLOAT_EQ(kSphereDensity, first->find(TfToken("density"))->valueAt(GfVec3d(kFrame1CentreX, 0., 0.)));

    const std::size_t reads = render.snapshot().volumeGrids->readCount();

    EXPECT_EQ(1u, reads);

    const std::shared_ptr<const UtilityVolumeGridSet> again = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(again != nullptr);
    EXPECT_EQ(first->find(TfToken("density")), again->find(TfToken("density")));
    EXPECT_EQ(reads, render.snapshot().volumeGrids->readCount());

    std::filesystem::copy_file(kSphereFrame2, file, std::filesystem::copy_options::overwrite_existing);

    const std::shared_ptr<const UtilityVolumeGridSet> changed = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(changed != nullptr);

    const UtilityVolumeGridConstPtr density = changed->find(TfToken("density"));

    ASSERT_TRUE(density != nullptr);
    EXPECT_EQ(reads + 1, render.snapshot().volumeGrids->readCount());
    EXPECT_FLOAT_EQ(kSphereDensity, density->valueAt(GfVec3d(kFrame2CentreX, 0., 0.)));
    EXPECT_FLOAT_EQ(0.f, density->valueAt(GfVec3d(kFrame1CentreX, 0., 0.)));
}

TEST(NatronUtilityVolumeTest, AVolumeOverTheBudgetIsSkippedWhole)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> fits = preparedGrids(render, kSmoke, 0, onlyDensity);

    ASSERT_TRUE(fits != nullptr);
    ASSERT_GT(fits->byteSize, 0u);

    const std::shared_ptr<const UtilityVolumeGridSet> exact = preparedGrids(render, kSmoke, fits->byteSize, onlyDensity);

    ASSERT_TRUE(exact != nullptr);
    EXPECT_FALSE(exact->overBudget);
    EXPECT_EQ(1u, exact->grids.size());

    const std::shared_ptr<const UtilityVolumeGridSet> over = preparedGrids(render, kSmoke, fits->byteSize - 1, onlyDensity);

    ASSERT_TRUE(over != nullptr);
    EXPECT_TRUE(over->overBudget);
    EXPECT_TRUE(over->grids.empty());
    EXPECT_TRUE(hasProblem(render.scene()->warnings(), "Natron Utility skips the volumes whose grids do not fit in the GPU memory left for volumes: /World/Smoke"))
        << joined(render.scene()->warnings());

    EXPECT_TRUE(preparedGrids(render, kSmoke, 0, onlyDensity) != nullptr);
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "skips the volumes")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeTest, AnUnreadableFileIsWarned)
{
    VolumeRender render(cloudStage(NATRON_TESTS_FIXTURES_DIR "/scene-fog-box.usda", "density"));

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, "/Cloud");

    ASSERT_TRUE(set != nullptr);
    EXPECT_TRUE(set->grids.empty());

    const std::vector<std::string> warnings = stageWarnings(render.stage());

    EXPECT_TRUE(hasProblem(warnings, "Natron Utility cannot read the OpenVDB files of volume fields: /Cloud (density)")) << joined(warnings);
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "/Cloud")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeTest, AField3DFieldIsWarnedOnce)
{
    VolumeRender render("#usda 1.0\n"
                        "def Volume \"Cloud\" {\n"
                        "    rel field:density = </Cloud/density>\n"
                        "    def Field3DAsset \"density\" {\n"
                        "        asset filePath = @cloud.f3d@\n"
                        "        token fieldName = \"density\"\n"
                        "    }\n"
                        "}\n");

    render.sync(1.);

    const std::vector<std::string> warnings = stageWarnings(render.stage());

    EXPECT_TRUE(hasProblem(warnings, "Natron Utility reads only OpenVDB volume fields, not: /Cloud (density)")) << joined(warnings);
    EXPECT_FALSE(hasProblem(render.scene()->warnings(), "reads only OpenVDB")) << joined(render.scene()->warnings());
}

TEST(NatronUtilityVolumeTest, AStopBeforeTheReadReadsNothing)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    UtilityScene::Snapshot snapshot = render.snapshot();

    ASSERT_TRUE(snapshot.volumeGrids != nullptr);
    // The render's own pool is read by the frame sync() starts, so count reads on a pool nothing else uses.
    snapshot.volumeGrids = std::make_shared<UtilityVolumeGridPool>();

    const std::atomic<bool> stop(true);
    UtilityVolumeGridMap grids;

    EXPECT_FALSE(snapshot.volumeGrids->prepare(snapshot, 0, &stop, &grids));
    EXPECT_EQ(0u, snapshot.volumeGrids->readCount());

    const std::atomic<bool> go(false);

    EXPECT_TRUE(snapshot.volumeGrids->prepare(snapshot, 0, &go, &grids));
    EXPECT_EQ(1u, snapshot.volumeGrids->readCount());
    EXPECT_EQ(1u, grids.size());
}

TEST(NatronUtilityVolumeTest, AConstantBoxLetsThroughWhatBeerLambertSays)
{
    const float sigma = 0.7f;
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma) };
    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(3.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    // A direction of another length crosses the same box.
    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 0.25f));

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);

    const float expected = 1.f - std::exp(-sigma * 2.f);

    EXPECT_NEAR(expected, out.color[3], 0.02f * expected);
    EXPECT_NEAR(1.f - out.color[3], out.transmittance[0], 1e-6f);
    EXPECT_EQ(0.f, out.color[4 + 3]);
    EXPECT_EQ(1.f, out.transmittance[1]);
    EXPECT_NEAR(expected, out.color[8 + 3], 0.02f * expected);
    // No light reaches the box, and it emits nothing.
    for (int c = 0; c < 3; ++c) {
        EXPECT_EQ(0.f, out.color[c]) << "channel " << c;
    }
    EXPECT_GT(out.stats.samples, 0u);
}

TEST(NatronUtilityVolumeTest, APlacedBoxIsCrossedInTheWorld)
{
    const float sigma = 0.7f;
    // Twice as large, and moved 10 along x.
    const double placement[16] = { 2., 0., 0., 0., 0., 2., 0., 0., 0., 0., 2., 0., 10., 0., 0., 1. };
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma, placement) };
    MarchRays rays;

    rays.add(GfVec3f(10.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);

    const float expected = 1.f - std::exp(-sigma * 4.f);

    EXPECT_NEAR(expected, out.color[3], 0.02f * expected);
    EXPECT_EQ(0.f, out.color[4 + 3]);
}

TEST(NatronUtilityVolumeTest, ASurfaceInFrontHidesTheVolumeAndOneBehindIsDarkened)
{
    const float sigma = 0.7f;
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma) };
    MarchRays rays;

    // The box spans t from 4 to 6 along these rays.
    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f), 3.f);
    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f), 5.f);
    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f), 20.f);

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);
    EXPECT_EQ(0.f, out.color[3]);
    EXPECT_EQ(1.f, out.transmittance[0]);

    const float half = std::exp(-sigma);
    const float whole = std::exp(-sigma * 2.f);

    EXPECT_NEAR(half, out.transmittance[1], 0.02f * half);
    EXPECT_NEAR(whole, out.transmittance[2], 0.02f * whole);
}

TEST(NatronUtilityVolumeTest, AStoppedMarchReturnsFalse)
{
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, 0.7f) };
    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    EXPECT_FALSE(march(sources, rays, UtilityVolumeLights(), UtilityVolumeShadowTracer(), true).finished);
}

/**
 * A spot light at z = 10 shines down on a slab of fog at z = 0 through a card at z = 5 with a hole in it for x from -3
 * to 0, so it lights the slab from x = -6 to 0 where its 20 degree cone, 3.64 across at the slab, lets it. Rays
 * along y through the slab see the shaft at x = -1.5, the card's shadow at 1.5 and the dark outside the cone at -5.
 **/
TEST(NatronUtilityVolumeTest, ASpotThroughAHoleLightsAShaft)
{
    UtilityVolumeSource slab;
    const float slabMin[3] = { -10.f, -1.f, -0.5f };
    const float slabMax[3] = { 10.f, 1.f, 0.5f };

    ASSERT_TRUE(utilityVolumeBoxSource(slabMin, slabMax, 0.5f, 0.05f, kIdentity, &slab));

    const std::vector<UtilityVolumeSource> sources { slab };
    KernelLightRecord spot {};

    spot.position[2] = 10.f;
    spot.axisX[0] = 1.f;
    spot.axisY[1] = 1.f;
    spot.axisZ[2] = 1.f;
    for (int c = 0; c < 3; ++c) {
        spot.radiance[c] = 100.f;
    }
    spot.shaping[0] = 20.f * 3.14159265f / 180.f;
    spot.kind[0] = 1;
    spot.kind[1] = kKernelLightCastsShadows | kKernelLightShaped | kKernelLightPoint;

    UtilityVolumeLights lights;

    lights.lights = &spot;
    lights.count = 1;

    std::uint64_t traced = 0;
    const UtilityVolumeShadowTracer card = [&](float* shadowRays, const std::uint32_t* lightOf, float* contributions, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            EXPECT_EQ(0u, lightOf[i]);

            const float oz = shadowRays[2 * n + i];
            const float dz = shadowRays[5 * n + i];
            const float t = (5.f - oz) / dz;
            const float x = shadowRays[i] + t * shadowRays[3 * n + i];

            if (t > 0.f && t < shadowRays[7 * n + i] && !(x >= -3.f && x <= 0.f)) {
                std::fill_n(contributions + 4 * i, 4, 0.f);
            }
        }
        traced += n;

        return true;
    };
    MarchRays rays;

    rays.add(GfVec3f(-1.5f, -5.f, 0.f), GfVec3f(0.f, 1.f, 0.f));
    rays.add(GfVec3f(1.5f, -5.f, 0.f), GfVec3f(0.f, 1.f, 0.f));
    rays.add(GfVec3f(-5.f, -5.f, 0.f), GfVec3f(0.f, 1.f, 0.f));

    const Marched out = march(sources, rays, lights, card);

    ASSERT_TRUE(out.finished);
    EXPECT_GT(traced, 0u);
    EXPECT_EQ(traced, out.stats.shadowRays);

    const float shaft = out.color[1];
    const float shadow = out.color[4 + 1];
    const float outside = out.color[8 + 1];

    EXPECT_GT(shaft, 0.01f);
    EXPECT_LT(shadow, 0.1f * shaft) << "shaft " << shaft;
    EXPECT_LT(outside, 0.1f * shaft) << "shaft " << shaft;
    // The fog is as dense in the dark as in the light.
    EXPECT_NEAR(out.color[3], out.color[4 + 3], 1e-5f);
}

TEST(NatronUtilityVolumeTest, TheSphereGridIsMarchedWhereItsVoxelsAre)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, kSmoke, 0, onlyDensity);

    ASSERT_TRUE(set != nullptr);

    const UtilityVolumeGridConstPtr density = set->find(TfToken("density"));

    ASSERT_TRUE(density != nullptr);

    std::vector<UtilityVolumeSource> sources(1);

    ASSERT_TRUE(utilityVolumeGridSource(density->nano, kIdentity, &sources[0]));

    const float x = static_cast<float>(kFrame1CentreX);
    MarchRays rays;

    rays.add(GfVec3f(x, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(x + 0.3f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    // Inside the grid's bounds, outside the sphere.
    rays.add(GfVec3f(x + 0.45f, 0.45f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(static_cast<float>(kFrame2CentreX), 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);

    EXPECT_NEAR(1. - std::exp(-sphereOpticalDepth(0.)), out.color[3], 0.02f);
    EXPECT_NEAR(1. - std::exp(-sphereOpticalDepth(0.3)), out.color[4 + 3], 0.02f);
    EXPECT_EQ(0.f, out.color[8 + 3]);
    EXPECT_EQ(0.f, out.color[12 + 3]);
}

/**
 * The Utility renderer's frames of scene-volume.usda darken the card where the sphere is, left on frame 1 and right
 * on frame 2, by the bounds VolumeRender_Test.cpp holds the other renderers to.
 **/
TEST(NatronUtilityVolumeTest, TheVolumeDarkensItsSideOfTheCard)
{
    CameraRender card(kSceneMeshOnly);

    card.render(1.);
    ASSERT_GT(card.leftOf(), 0.1f);
    ASSERT_GT(card.rightOf(), 0.1f);

    CameraRender smoke((std::string()));

    smoke.render(1.);

    const float left1 = smoke.leftOf();
    const float right1 = smoke.rightOf();

    smoke.render(2.);

    const float left2 = smoke.leftOf();
    const float right2 = smoke.rightOf();

    EXPECT_LT(left1, 0.6f * card.leftOf()) << "frame 1 left, card " << card.leftOf();
    EXPECT_GT(right1, 0.9f * card.rightOf()) << "frame 1 right, card " << card.rightOf();
    EXPECT_GT(left2, 0.9f * card.leftOf()) << "frame 2 left, card " << card.leftOf();
    EXPECT_LT(right2, 0.6f * card.rightOf()) << "frame 2 right, card " << card.rightOf();
}

TEST(NatronUtilityVolumeScene, AnUnauthoredVolumeInputTakesTheShaderFilesDefault)
{
    ASSERT_FALSE(USDVolumeMaterial::getShaderPath().empty());

    VolumeLookScene scene;

    scene.readers = false;

    const std::shared_ptr<const UtilityMaterialDesc> material = syncedLook(scene);

    ASSERT_TRUE(material != nullptr);
    ASSERT_TRUE(material->volume.has_value());
    EXPECT_FLOAT_EQ(1.f, material->volume->density);
    EXPECT_EQ(GfVec3f(0.5f), material->volume->color);
    EXPECT_FLOAT_EQ(0.f, material->volume->emissionStrength);
    EXPECT_EQ(GfVec3f(1.f), material->volume->emissionColor);
    EXPECT_TRUE(material->volume->densityField.IsEmpty());
    EXPECT_TRUE(material->volume->emissionField.IsEmpty());
}

TEST(NatronUtilityVolumeScene, TheVolumeMaterialGivesItsInputsAndTheFieldsItsReadersRead)
{
    VolumeLookScene scene;

    scene.inputs = "                float inputs:density = 2.5\n"
                   "                color3f inputs:color = (0.25, 0.5, 0.75)\n"
                   "                float inputs:emissionStrength = 3\n"
                   "                color3f inputs:emissionColor = (1, 0.5, 0)\n";

    const std::shared_ptr<const UtilityMaterialDesc> material = syncedLook(scene);

    ASSERT_TRUE(material != nullptr);
    ASSERT_TRUE(material->volume.has_value());

    const UtilityVolumeMaterialDesc& volume = *material->volume;

    EXPECT_FLOAT_EQ(2.5f, volume.density);
    EXPECT_EQ(GfVec3f(0.25f, 0.5f, 0.75f), volume.color);
    EXPECT_FLOAT_EQ(3.f, volume.emissionStrength);
    EXPECT_EQ(GfVec3f(1.f, 0.5f, 0.f), volume.emissionColor);
    EXPECT_EQ(TfToken("density"), volume.densityField);
    EXPECT_EQ(TfToken("density"), volume.emissionField);
    EXPECT_TRUE(volume.reads(TfToken("density")));
    EXPECT_FALSE(volume.reads(TfToken("velocity")));
}

TEST(NatronUtilityVolumeScene, AnEmissionFieldIsReadOnlyWhenItCanGlow)
{
    UtilityVolumeMaterialDesc material;

    material.densityField = TfToken("density");
    material.emissionField = TfToken("flame");
    EXPECT_FALSE(material.emits());
    EXPECT_FALSE(material.reads(TfToken("flame")));
    material.emissionStrength = 1.f;
    EXPECT_TRUE(material.emits());
    EXPECT_TRUE(material.reads(TfToken("flame")));
    material.emissionColor = GfVec3f(0.f);
    EXPECT_FALSE(material.reads(TfToken("flame")));
    material.useEmissionRamp = true;
    EXPECT_TRUE(material.emits());
    EXPECT_TRUE(material.reads(TfToken("flame")));
    material.useEmissionRamp = false;
    EXPECT_TRUE(material.reads(TfToken("density")));
}

TEST(NatronUtilityVolumeScene, AnUnboundVolumeGetsTheViewersDefaultMaterial)
{
    const USDVolumeMaterial::RampColor fire = USDVolumeMaterial::getFireRampColor(1.);
    const UtilityVolumeFieldInfo density { TfToken("density"), TfToken("float") };
    const UtilityVolumeFieldInfo velocity { TfToken("velocity"), TfToken("float3") };
    const UtilityVolumeFieldInfo flame { TfToken("flame"), TfToken() };

    const UtilityVolumeMaterialDesc smoke = utilityVolumeDefaultMaterial({ density, velocity });

    EXPECT_FLOAT_EQ(1.f, smoke.density);
    EXPECT_EQ(GfVec3f(0.8f), smoke.color);
    EXPECT_FALSE(smoke.emits());
    EXPECT_FALSE(smoke.useEmissionRamp);
    EXPECT_EQ(TfToken("density"), smoke.densityField);
    EXPECT_FALSE(smoke.reads(TfToken("velocity")));

    const UtilityVolumeMaterialDesc fireAndSmoke = utilityVolumeDefaultMaterial({ density, flame });

    EXPECT_FLOAT_EQ(1.f, fireAndSmoke.density);
    EXPECT_EQ(TfToken("density"), fireAndSmoke.densityField);
    EXPECT_EQ(TfToken("flame"), fireAndSmoke.emissionField);
    EXPECT_FLOAT_EQ(1.f, fireAndSmoke.emissionStrength);
    EXPECT_TRUE(fireAndSmoke.useEmissionRamp);
    EXPECT_FLOAT_EQ(0.f, fireAndSmoke.emissionRangeMin);
    EXPECT_FLOAT_EQ(1.f, fireAndSmoke.emissionRangeMax);
    EXPECT_EQ(GfVec3f(fire[0], fire[1], fire[2]), fireAndSmoke.emissionRamp[USDVolumeMaterial::kStormRampStops - 1]);
    EXPECT_EQ(GfVec3f(0.f), fireAndSmoke.emissionRamp[0]);

    const UtilityVolumeMaterialDesc fireOnly = utilityVolumeDefaultMaterial({ flame });

    EXPECT_FLOAT_EQ(0.f, fireOnly.density);
    EXPECT_TRUE(fireOnly.densityField.IsEmpty());
    EXPECT_EQ(TfToken("flame"), fireOnly.emissionField);
    EXPECT_TRUE(fireOnly.emits());
}

TEST(NatronUtilityVolumeTest, AnEmissionGridGlowsWhereTheDensityIsZero)
{
    const double halfSize = 0.5;
    const UtilityVolumeSource box = boxSource(static_cast<float>(halfSize), 0.f);
    std::vector<UtilityVolumeSource> sources { box };

    sources[0].shading.emission[0] = 1.f;

    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(0.f, 2.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);
    // Radiance per unit length over the box's depth of 1, with nothing to absorb it.
    EXPECT_NEAR(1.f, out.color[0], 1e-4f);
    EXPECT_EQ(0.f, out.color[3]);
    EXPECT_EQ(1.f, out.transmittance[0]);
    EXPECT_EQ(0.f, out.color[4]);
}

namespace {
void
expectDoubledDensitySquaresTheTransmittance(const char* device)
{
    VolumeLookScene once;

    once.inputs = "                float inputs:density = 1\n";

    VolumeLookScene twice = once;

    twice.inputs = "                float inputs:density = 2\n";

    const GfVec4f a = renderedCentre(once, device);
    const GfVec4f b = renderedCentre(twice, device);

    ASSERT_GT(a[3], 0.2f);
    ASSERT_LT(a[3], 0.99f);
    EXPECT_NEAR((1.f - a[3]) * (1.f - a[3]), 1.f - b[3], 2e-3f) << "alpha " << a[3] << " then " << b[3];
    // Unlit, the volume scatters nothing and emits nothing.
    EXPECT_LT(std::max({ a[0], a[1], a[2], b[0], b[1], b[2] }), 1e-6f);
}

void
expectColourChangesTheScatteredColourOnly(const char* device)
{
    VolumeLookScene grey;

    grey.lit = true;
    grey.inputs = "                color3f inputs:color = (0.8, 0.8, 0.8)\n";

    VolumeLookScene tinted = grey;

    tinted.inputs = "                color3f inputs:color = (0.8, 0.2, 0.4)\n";

    const GfVec4f a = renderedCentre(grey, device);
    const GfVec4f b = renderedCentre(tinted, device);

    ASSERT_GT(a[0], 0.01f);
    EXPECT_NEAR(a[3], b[3], 1e-5f);
    EXPECT_NEAR(a[0], b[0], 1e-3f * a[0]);
    EXPECT_NEAR(0.25f * a[1], b[1], 1e-3f * a[1]);
    EXPECT_NEAR(0.5f * a[2], b[2], 1e-3f * a[2]);
}

void
expectEmissionLightsAnUnlitScene(const char* device)
{
    VolumeLookScene dark;

    dark.inputs = "                float inputs:emissionStrength = 0\n"
                  "                color3f inputs:emissionColor = (1, 0.5, 0.25)\n";

    VolumeLookScene glowing;

    glowing.inputs = "                float inputs:emissionStrength = 1\n"
                     "                color3f inputs:emissionColor = (1, 0.5, 0.25)\n";

    const GfVec4f a = renderedCentre(dark, device);
    const GfVec4f b = renderedCentre(glowing, device);

    EXPECT_LT(std::max({ a[0], a[1], a[2] }), 1e-6f);
    ASSERT_GT(b[0], 0.05f);
    EXPECT_NEAR(0.5f * b[0], b[1], 1e-4f);
    EXPECT_NEAR(0.25f * b[0], b[2], 1e-4f);
    EXPECT_NEAR(a[3], b[3], 1e-5f);
}

// The red scattered toward the camera by the smoke lit from the camera's side (back scattering) or from behind the
// smoke (forward scattering), at the given anisotropy.
GfVec4f
anisotropicCentre(float anisotropy,
                  bool lightBehind,
                  const char* device)
{
    VolumeLookScene scene;

    scene.lit = true;
    scene.sunFacesCamera = lightBehind;
    scene.inputs = "                float inputs:anisotropy = " + std::to_string(anisotropy) + "\n";

    return renderedCentre(scene, device);
}

void
expectAnisotropyFollowsTheLightSide(const char* device)
{
    for (const bool lightBehind : { false, true }) {
        const GfVec4f forward = anisotropicCentre(0.6f, lightBehind, device);
        const GfVec4f isotropic = anisotropicCentre(0.f, lightBehind, device);
        const GfVec4f back = anisotropicCentre(-0.6f, lightBehind, device);

        ASSERT_GT(isotropic[0], 0.001f) << "light behind " << lightBehind;
        EXPECT_NEAR(isotropic[3], forward[3], 1e-5f);
        EXPECT_NEAR(isotropic[3], back[3], 1e-5f);
        if (lightBehind) {
            // The camera looks into the light, where forward scattering peaks and back scattering is least.
            EXPECT_GT(forward[0], 2.f * isotropic[0]);
            EXPECT_LT(back[0], 0.5f * isotropic[0]);
        } else {
            EXPECT_LT(forward[0], 0.5f * isotropic[0]);
            EXPECT_GT(back[0], 2.f * isotropic[0]);
        }
    }
}

// The unlit smoke over the white backdrop: what shows through is the transmittance, per channel.
void
expectAbsorptionColourTintsTheTransmittedSurface(const char* device)
{
    VolumeLookScene grey;

    grey.backdrop = true;
    grey.inputs = "                color3f inputs:color = (0.5, 0.5, 0.5)\n";

    VolumeLookScene tinted = grey;

    tinted.inputs = "                color3f inputs:color = (0.5, 0.5, 0.5)\n"
                    "                color3f inputs:absorptionColor = (0.81, 0.25, 0)\n";

    const GfVec4f a = renderedCentre(grey, device);
    const GfVec4f b = renderedCentre(tinted, device);
    const float through = a[0];

    ASSERT_GT(through, 0.02f);
    ASSERT_LT(through, 0.9f);
    EXPECT_NEAR(a[0], a[1], 1e-5f);
    EXPECT_NEAR(a[0], a[2], 1e-5f);

    // albedo + (1 - albedo)(1 - sqrt(absorption)) per channel: 0.55, 0.75 and 1.
    const float extinction[3] = { 0.55f, 0.75f, 1.f };

    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(std::pow(through, extinction[c]), b[c], 2e-3f) << "channel " << c;
    }
    EXPECT_GT(b[0], b[1] + 0.01f);
    EXPECT_GT(b[1], b[2] + 0.01f);
    EXPECT_NEAR(through, b[2], 1e-4f);
}

void
expectNoAbsorptionColourIsTheGreyPath(const char* device)
{
    VolumeLookScene unset;

    unset.lit = true;
    unset.backdrop = true;

    VolumeLookScene black = unset;

    black.inputs = "                color3f inputs:absorptionColor = (0, 0, 0)\n";

    const GfVec4f a = renderedCentre(unset, device);
    const GfVec4f b = renderedCentre(black, device);

    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(a[c], b[c]) << "channel " << c;
    }
}

// The usda inputs of a volume's emission ramp, its 16 stops running straight from first to last, and its range.
std::string
emissionRampInputs(const float first[3],
                   const float last[3],
                   float rangeMin,
                   float rangeMax)
{
    std::string inputs = "                float inputs:emissionStrength = 1\n"
                         "                color3f inputs:emissionColor = (0, 0, 0)\n"
                         "                float inputs:useEmissionRamp = 1\n"
                         "                float inputs:emissionRangeMin = "
        + std::to_string(rangeMin) + "\n                float inputs:emissionRangeMax = " + std::to_string(rangeMax) + "\n";

    for (int i = 0; i < 16; ++i) {
        const float t = static_cast<float>(i) / 15.f;

        inputs += "                color3f inputs:emissionRamp" + std::to_string(i) + " = (" + std::to_string(first[0] + (last[0] - first[0]) * t) + ", "
            + std::to_string(first[1] + (last[1] - first[1]) * t) + ", " + std::to_string(first[2] + (last[2] - first[2]) * t) + ")\n";
    }

    return inputs;
}

const float kRampFirst[3] = { 0.2f, 0.4f, 0.8f };
const float kRampLast[3] = { 1.f, 0.5f, 0.25f };

// With every value of the grid at or past the range's top the emission is the last stop's colour, with every one
// below its bottom the first stop's, whatever Emission Color is.
void
expectEmissionRampReachesItsEndStops(const char* device)
{
    VolumeLookScene top;

    top.inputs = emissionRampInputs(kRampFirst, kRampLast, 0.f, 1e-6f);

    VolumeLookScene bottom;

    bottom.inputs = emissionRampInputs(kRampFirst, kRampLast, 1e6f, 2e6f);

    const GfVec4f a = renderedCentre(top, device);
    const GfVec4f b = renderedCentre(bottom, device);

    ASSERT_GT(a[0], 0.05f);
    EXPECT_NEAR(kRampLast[1] / kRampLast[0] * a[0], a[1], 1e-3f * a[0]);
    EXPECT_NEAR(kRampLast[2] / kRampLast[0] * a[0], a[2], 1e-3f * a[0]);
    ASSERT_GT(b[0], 0.05f);
    EXPECT_NEAR(kRampFirst[1] / kRampFirst[0] * b[0], b[1], 1e-3f * b[0]);
    EXPECT_NEAR(kRampFirst[2] / kRampFirst[0] * b[0], b[2], 1e-3f * b[0]);
}
} // anon namespace

TEST(NatronUtilityVolumeTest, DoublingTheMaterialDensitySquaresTheTransmittance)
{
    expectDoubledDensitySquaresTheTransmittance(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, TheMaterialColourChangesTheScatteredColourOnly)
{
    expectColourChangesTheScatteredColourOnly(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, EmissionLightsAnUnlitScene)
{
    expectEmissionLightsAnUnlitScene(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, TheSignOfTheAnisotropyDecidesWhichSideOfTheLightScattersMore)
{
    expectAnisotropyFollowsTheLightSide(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, AnAbsorptionColourTintsTheSurfaceBehindTheVolume)
{
    expectAbsorptionColourTintsTheTransmittedSurface(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, ABlackAbsorptionColourKeepsTheGreyPath)
{
    expectNoAbsorptionColourIsTheGreyPath(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeTest, AnEmissionRampMapsTheFieldThroughItsStopsAndClampsOutsideTheRange)
{
    // A box whose density is its emission field and that absorbs nothing: each ray gathers the ramp's colour once
    // over the box's depth of 1.
    const auto glowAt = [](float density,
                           float rangeMin,
                           float rangeMax) {
        std::vector<UtilityVolumeSource> sources { boxSource(0.5f, density) };

        sources[0].emissionFollowsDensity = true;
        sources[0].shading.density = 0.f;
        sources[0].shading.emission[0] = sources[0].shading.emission[1] = sources[0].shading.emission[2] = 2.f;
        sources[0].shading.emissionRamp = true;
        sources[0].shading.rampRange[0] = rangeMin;
        sources[0].shading.rampRange[1] = rangeMax;
        for (int i = 0; i < 16; ++i) {
            sources[0].shading.ramp[i][0] = static_cast<float>(i);
            sources[0].shading.ramp[i][1] = 16.f - static_cast<float>(i);
            sources[0].shading.ramp[i][2] = 0.5f;
        }

        MarchRays rays;

        rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

        const Marched out = march(sources, rays);

        EXPECT_TRUE(out.finished);

        return GfVec3f(out.color[0], out.color[1], out.color[2]);
    };

    // The field at the range's top is the last stop, at its bottom the first, and past either end the same.
    EXPECT_NEAR(2.f * 15.f, glowAt(1.f, 0.f, 1.f)[0], 1e-3f);
    EXPECT_NEAR(2.f * 1.f, glowAt(1.f, 0.f, 1.f)[1], 1e-3f);
    EXPECT_NEAR(2.f * 15.f, glowAt(3.f, 0.f, 1.f)[0], 1e-3f);
    EXPECT_NEAR(2.f * 0.f, glowAt(0.25f, 0.5f, 1.f)[0], 1e-3f);
    EXPECT_NEAR(2.f * 16.f, glowAt(0.25f, 0.5f, 1.f)[1], 1e-3f);
    // Halfway along the range is halfway between the 8th and 9th stops, 7.5 of 15 intervals in.
    EXPECT_NEAR(2.f * 7.5f, glowAt(0.5f, 0.f, 1.f)[0], 1e-3f);
    EXPECT_NEAR(2.f * 8.5f, glowAt(0.5f, 0.f, 1.f)[1], 1e-3f);
    EXPECT_NEAR(2.f * 0.5f, glowAt(0.5f, 0.f, 1.f)[2], 1e-3f);
    // A range of no width reads the first stop.
    EXPECT_NEAR(0.f, glowAt(0.7f, 1.f, 1.f)[0], 1e-3f);
}

TEST(NatronUtilityVolumeTest, AnEmissionRampThatIsNotBlackAtZeroGlowsWhereTheGridIsEmpty)
{
    const UtilityVolumeSource box = boxSource(0.5f, 0.f);
    std::vector<UtilityVolumeSource> sources { box };

    sources[0].shading.emission[0] = sources[0].shading.emission[1] = sources[0].shading.emission[2] = 1.f;
    sources[0].emissionFollowsDensity = true;
    sources[0].shading.emissionRamp = true;
    for (int i = 0; i < 16; ++i) {
        sources[0].shading.ramp[i][0] = 0.25f;
    }

    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched out = march(sources, rays);

    ASSERT_TRUE(out.finished);
    EXPECT_NEAR(0.25f, out.color[0], 1e-4f);
}

TEST(NatronUtilityVolumeTest, AnEmissionRampColoursTheGlowFromItsEndStops)
{
    expectEmissionRampReachesItsEndStops(kUtilityDeviceCpu);
}

TEST(NatronUtilityVolumeScene, TheVolumeMaterialGivesItsEmissionRamp)
{
    VolumeLookScene scene;

    scene.inputs = emissionRampInputs(kRampFirst, kRampLast, 0.25f, 0.75f);

    const std::shared_ptr<const UtilityMaterialDesc> material = syncedLook(scene);

    ASSERT_TRUE(material != nullptr);
    ASSERT_TRUE(material->volume.has_value());

    const UtilityVolumeMaterialDesc& volume = *material->volume;

    EXPECT_TRUE(volume.useEmissionRamp);
    EXPECT_FLOAT_EQ(0.25f, volume.emissionRangeMin);
    EXPECT_FLOAT_EQ(0.75f, volume.emissionRangeMax);
    EXPECT_NEAR(kRampFirst[0], volume.emissionRamp[0][0], 1e-5f);
    EXPECT_NEAR(kRampLast[2], volume.emissionRamp[15][2], 1e-5f);
    EXPECT_TRUE(volume.emits());

    scene.inputs = "                float inputs:emissionStrength = 1\n";
    EXPECT_FALSE(syncedLook(scene)->volume->useEmissionRamp);
}

TEST(NatronUtilityVolumeScene, TheVolumeMaterialGivesItsAnisotropy)
{
    VolumeLookScene scene;

    scene.inputs = "                float inputs:anisotropy = -0.35\n";

    const std::shared_ptr<const UtilityMaterialDesc> material = syncedLook(scene);

    ASSERT_TRUE(material != nullptr);
    ASSERT_TRUE(material->volume.has_value());
    EXPECT_FLOAT_EQ(-0.35f, material->volume->anisotropy);
}

TEST(NatronUtilityVolumeTest, AnUnboundVolumeMatchesOneBoundToTheDefaultValues)
{
    VolumeLookScene unbound;

    unbound.bound = false;
    unbound.backdrop = true;
    unbound.lit = true;

    VolumeLookScene bound = unbound;

    bound.bound = true;
    bound.inputs = "                float inputs:density = 1\n"
                   "                color3f inputs:color = (0.8, 0.8, 0.8)\n"
                   "                float inputs:emissionStrength = 0\n";

    CameraRender a(volumeLookOverrides(unbound));
    CameraRender b(volumeLookOverrides(bound));

    a.render(1.);
    b.render(1.);

    const std::vector<GfVec4f> left = a.pixels();
    const std::vector<GfVec4f> right = b.pixels();

    ASSERT_EQ(left.size(), right.size());
    ASSERT_FALSE(left.empty());
    EXPECT_GT(left[kCamMiddleY * kCamSize + kCamLeftX][3], 0.2f);

    float worst = 0.f;

    for (std::size_t i = 0; i < left.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            worst = std::max(worst, std::abs(left[i][c] - right[i][c]));
        }
    }
    EXPECT_LT(worst, 1e-5f);
}

TEST(NatronUtilityVolumeTest, AnUnboundVolumeWithOnlyAFlameFieldGlowsThroughTheFireRamp)
{
    CameraRender render(std::string("over \"World\" {\n"
                                    "    over \"Backdrop\" (\n"
                                    "        active = false\n"
                                    "    ) {\n"
                                    "    }\n"
                                    "    over \"Smoke\" (\n"
                                    "        active = false\n"
                                    "    ) {\n"
                                    "    }\n"
                                    "    def Volume \"Fire\" {\n"
                                    "        rel field:flame = </World/Fire/flame>\n"
                                    "        def OpenVDBAsset \"flame\" {\n"
                                    "            asset filePath = @")
                        + kSphereFrame1 + "@\n"
                                          "            token fieldName = \"density\"\n"
                                          "        }\n"
                                          "    }\n"
                                          "}\n");

    render.render(1.);

    const GfVec4f centre = render.pixel(kCamLeftX, kCamMiddleY);

    ASSERT_GT(centre[0], 0.05f);
    EXPECT_LT(centre[3], 1e-6f);

    // The ray integrates emission over several field values, so the hue is a
    // blend of ramp stops; a blend's channel ratios stay within the stops' ratios.
    const std::vector<USDVolumeMaterial::RampColor> stops = USDVolumeMaterial::sampleRamp(&USDVolumeMaterial::getFireRampColor, USDVolumeMaterial::kStormRampStops);
    float minGreen = std::numeric_limits<float>::max();
    float maxGreen = 0.f;
    float minBlue = std::numeric_limits<float>::max();
    float maxBlue = 0.f;

    for (const USDVolumeMaterial::RampColor& stop : stops) {
        if (stop[0] <= 0.) {
            continue;
        }
        minGreen = std::min(minGreen, static_cast<float>(stop[1] / stop[0]));
        maxGreen = std::max(maxGreen, static_cast<float>(stop[1] / stop[0]));
        minBlue = std::min(minBlue, static_cast<float>(stop[2] / stop[0]));
        maxBlue = std::max(maxBlue, static_cast<float>(stop[2] / stop[0]));
    }

    EXPECT_GE(centre[0], centre[1]);
    EXPECT_GE(centre[1], centre[2]);
    EXPECT_GE(centre[1] / centre[0], minGreen - 1e-3f);
    EXPECT_LE(centre[1] / centre[0], maxGreen + 1e-3f);
    EXPECT_GE(centre[2] / centre[0], minBlue - 1e-3f);
    EXPECT_LE(centre[2] / centre[0], maxBlue + 1e-3f);
}

namespace {
// A distant light of radiance 1 shining from toward, casting shadows.
KernelLightRecord
distantLightFrom(const GfVec3f& toward)
{
    KernelLightRecord light {};

    light.axisX[0] = 1.f;
    light.axisY[1] = 1.f;
    for (int c = 0; c < 3; ++c) {
        light.axisZ[c] = toward[c];
        light.radiance[c] = 1.f;
    }
    light.kind[0] = 0;
    light.kind[1] = kKernelLightCastsShadows;

    return light;
}

// A point light of radiance 1 at position, casting shadows.
KernelLightRecord
pointLightAt(const GfVec3f& position)
{
    KernelLightRecord light {};

    light.axisX[0] = 1.f;
    light.axisY[1] = 1.f;
    light.axisZ[2] = 1.f;
    for (int c = 0; c < 3; ++c) {
        light.position[c] = position[c];
        light.radiance[c] = 1.f;
    }
    light.kind[0] = 1;
    light.kind[1] = kKernelLightCastsShadows | kKernelLightPoint;

    return light;
}

// The fixture's sphere at frame 1, placed where its file puts it.
bool
sphereSource(UtilityVolumeSource* source)
{
    VolumeRender render(boundSmokeStage());

    render.sync(1.);

    const std::shared_ptr<const UtilityVolumeGridSet> set = preparedGrids(render, kSmoke, 0, onlyDensity);
    const UtilityVolumeGridConstPtr density = set ? set->find(TfToken("density")) : UtilityVolumeGridConstPtr();

    return density && utilityVolumeGridSource(density->nano, kIdentity, source);
}

UtilityVolumeShadowCache::Key
shadowKey(const std::string& light,
          std::uint64_t volume = 1)
{
    UtilityVolumeShadowCache::Key key;

    key.volume = volume;
    key.light = light;

    return key;
}

const char* const kTwoLights = "over \"World\" {\n"
                               "    def DistantLight \"Sun\" {\n"
                               "        float inputs:intensity = 1\n"
                               "        float3 xformOp:rotateXYZ = (0, 90, 0)\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
                               "    }\n"
                               "    def SphereLight \"Bulb\" {\n"
                               "        float inputs:intensity = 1\n"
                               "        float inputs:radius = 0.1\n"
                               "        double3 xformOp:translate = (0, 2, 0)\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "    }\n"
                               "}\n";
} // anon namespace

/**
 * Lit along +x, the sphere's right side shines and its left side, behind the rest of the sphere from the light, is
 * darker by far; without its shadow grid the two sides are lit alike.
 **/
TEST(NatronUtilityVolumeTest, TheSphereIsDarkerOnItsFarSideFromTheLight)
{
    std::vector<UtilityVolumeSource> sources(1);

    ASSERT_TRUE(sphereSource(&sources[0]));

    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    UtilityVolumeLights lights;

    lights.lights = &sun;
    lights.count = 1;

    const float x = static_cast<float>(kFrame1CentreX);
    MarchRays rays;

    rays.add(GfVec3f(x + 0.3f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(x - 0.3f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched unshadowed = march(sources, rays, lights);

    ASSERT_TRUE(unshadowed.finished);
    EXPECT_NEAR(unshadowed.color[0], unshadowed.color[4], 0.1f * unshadowed.color[0]);

    UtilityVolumeShadowCache cache;

    sources[0].shadows.resize(1);
    ASSERT_TRUE(cache.acquire(shadowKey("sun"), sources[0], sun, UtilityVolumeParallelFor(), nullptr, &sources[0].shadows[0]));
    ASSERT_TRUE(sources[0].shadows[0] != nullptr);
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_GE(sources[0].shadows[0]->resolution[axis], 2u);
        EXPECT_LE(sources[0].shadows[0]->resolution[axis], kUtilityVolumeShadowMaxResolution);
    }

    const Marched shadowed = march(sources, rays, lights);

    ASSERT_TRUE(shadowed.finished);

    const float nearSide = shadowed.color[0];
    const float farSide = shadowed.color[4];

    EXPECT_GT(nearSide, 0.f);
    EXPECT_LT(farSide, 0.5f * nearSide) << "near " << nearSide;
    EXPECT_LT(nearSide, unshadowed.color[0]);
    // Only the light is shadowed, not what the sphere lets through.
    EXPECT_NEAR(unshadowed.color[3], shadowed.color[3], 1e-6f);
}

/**
 * A ray along z through a box from -1 to 1 of extinction sigma, lit along +x by a distant light of radiance L, gathers
 * albedo L / (4 pi) exp(-sigma (1 - x)) (1 - exp(-2 sigma)), the light reaching it having crossed 1 - x of the box.
 **/
TEST(NatronUtilityVolumeTest, HenyeyGreensteinScatteringPeaksTowardTheLightForPositiveAnisotropy)
{
    const float sigma = 0.7f;
    const KernelLightRecord sun = distantLightFrom(GfVec3f(0.f, 0.f, 1.f));
    UtilityVolumeLights lights;

    lights.lights = &sun;
    lights.count = 1;

    const float pi = 3.14159265f;
    const auto phaseOf = [pi](float cosine, float g) { return (1.f - g * g) / (4.f * pi * std::pow(1.f + g * g - 2.f * g * cosine, 1.5f)); };
    const float anisotropies[3] = { 0.5f, -0.5f, 0.99f };

    // A ray looking toward the light (light at +z, ray along +z, cosine 1) and one looking away from it.
    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(0.f, 0.f, 5.f), GfVec3f(0.f, 0.f, -1.f));

    std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma) };
    const Marched isotropic = march(sources, rays, lights);

    ASSERT_TRUE(isotropic.finished);
    for (const float g : anisotropies) {
        sources[0].shading.anisotropy = g;

        const Marched out = march(sources, rays, lights);

        ASSERT_TRUE(out.finished);
        EXPECT_NEAR(4.f * pi * phaseOf(1.f, g), out.color[0] / isotropic.color[0], 0.02f * 4.f * pi * phaseOf(1.f, g)) << "toward the light, g " << g;
        EXPECT_NEAR(4.f * pi * phaseOf(-1.f, g), out.color[4] / isotropic.color[4], 0.02f * 4.f * pi * phaseOf(-1.f, g)) << "away from the light, g " << g;
        EXPECT_EQ(isotropic.color[3], out.color[3]);
    }
    EXPECT_GT(isotropic.color[0], 0.f);
}

TEST(NatronUtilityVolumeTest, TheAnisotropyIsClampedJustShortOfOne)
{
    const KernelLightRecord sun = distantLightFrom(GfVec3f(0.f, 0.f, 1.f));
    UtilityVolumeLights lights;

    lights.lights = &sun;
    lights.count = 1;

    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    std::vector<UtilityVolumeSource> sources { boxSource(1.f, 0.7f) };

    sources[0].shading.anisotropy = 1.f;

    const Marched one = march(sources, rays, lights);

    sources[0].shading.anisotropy = 0.99f;

    const Marched clamped = march(sources, rays, lights);

    ASSERT_TRUE(one.finished);
    EXPECT_TRUE(std::isfinite(one.color[0]));
    EXPECT_EQ(clamped.color[0], one.color[0]);
}

TEST(NatronUtilityVolumeTest, AUniformBoxScattersWhatSingleScatteringSays)
{
    const float sigma = 0.7f;
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma) };
    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    UtilityVolumeLights lights;

    lights.lights = &sun;
    lights.count = 1;

    const float xs[3] = { -0.5f, 0.f, 0.5f };
    MarchRays rays;

    for (float x : xs) {
        rays.add(GfVec3f(x, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    }

    const Marched out = march(sources, rays, lights);

    ASSERT_TRUE(out.finished);

    const float albedo = UtilityVolumeShading().albedo[0];

    for (int i = 0; i < 3; ++i) {
        const float expected = albedo / (4.f * 3.14159265f) * std::exp(-sigma * (1.f - xs[i])) * (1.f - std::exp(-2.f * sigma));

        EXPECT_NEAR(expected, out.color[4 * i], 0.03f * expected) << "x " << xs[i];
    }
}

TEST(NatronUtilityVolumeTest, ASecondPassRebuildsNoShadowGrid)
{
    UtilityVolumeSource source;

    ASSERT_TRUE(sphereSource(&source));

    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    UtilityVolumeShadowCache cache;
    UtilityVolumeShadowGridConstPtr first;
    UtilityVolumeShadowGridConstPtr second;

    ASSERT_TRUE(cache.acquire(shadowKey("sun"), source, sun, UtilityVolumeParallelFor(), nullptr, &first));
    ASSERT_TRUE(cache.acquire(shadowKey("sun"), source, sun, UtilityVolumeParallelFor(), nullptr, &second));
    EXPECT_EQ(1u, cache.buildCount());
    EXPECT_EQ(first, second);
    EXPECT_EQ(1u, cache.size());
    EXPECT_GT(cache.byteSize(), 0u);

    // A change to the material's density is a new grid.
    UtilityVolumeSource denser = source;

    denser.shading.density *= 2.f;
    ASSERT_TRUE(cache.acquire(shadowKey("sun"), denser, sun, UtilityVolumeParallelFor(), nullptr, &second));
    EXPECT_EQ(2u, cache.buildCount());
    EXPECT_NE(first, second);
}

TEST(NatronUtilityVolumeTest, MovingALightRebuildsOnlyItsGrids)
{
    UtilityVolumeSource source;

    ASSERT_TRUE(sphereSource(&source));

    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    KernelLightRecord bulb = pointLightAt(GfVec3f(0.f, 2.f, 0.f));
    UtilityVolumeShadowCache cache;
    UtilityVolumeShadowGridConstPtr sunGrid;
    UtilityVolumeShadowGridConstPtr bulbGrid;
    UtilityVolumeShadowGridConstPtr again;

    ASSERT_TRUE(cache.acquire(shadowKey("sun"), source, sun, UtilityVolumeParallelFor(), nullptr, &sunGrid));
    ASSERT_TRUE(cache.acquire(shadowKey("bulb"), source, bulb, UtilityVolumeParallelFor(), nullptr, &bulbGrid));
    EXPECT_EQ(2u, cache.buildCount());

    // Brighter is not a new shadow.
    bulb.radiance[0] = 5.f;
    ASSERT_TRUE(cache.acquire(shadowKey("bulb"), source, bulb, UtilityVolumeParallelFor(), nullptr, &again));
    EXPECT_EQ(2u, cache.buildCount());
    EXPECT_EQ(bulbGrid, again);

    bulb.position[0] = 1.f;
    ASSERT_TRUE(cache.acquire(shadowKey("bulb"), source, bulb, UtilityVolumeParallelFor(), nullptr, &again));
    EXPECT_EQ(3u, cache.buildCount());
    EXPECT_NE(bulbGrid, again);
    ASSERT_TRUE(cache.acquire(shadowKey("sun"), source, sun, UtilityVolumeParallelFor(), nullptr, &again));
    EXPECT_EQ(3u, cache.buildCount());
    EXPECT_EQ(sunGrid, again);

    std::set<UtilityVolumeShadowCache::Key> kept;

    kept.insert(shadowKey("sun"));
    cache.retainOnly(kept);
    EXPECT_EQ(1u, cache.size());
}

TEST(NatronUtilityVolumeTest, ConcurrentAcquiresBuildOneGrid)
{
    UtilityVolumeSource source;

    ASSERT_TRUE(sphereSource(&source));

    const KernelLightRecord bulb = pointLightAt(GfVec3f(0.f, 2.f, 0.f));
    UtilityVolumeShadowCache cache;
    const int threadCount = 8;
    std::vector<UtilityVolumeShadowGridConstPtr> grids(threadCount);
    std::vector<int> acquired(threadCount, 0);
    std::vector<std::thread> threads;
    std::atomic<bool> go(false);

    for (int t = 0; t < threadCount; ++t) {
        threads.emplace_back([&, t]() {
            while (!go.load()) {
                std::this_thread::yield();
            }
            acquired[t] = cache.acquire(shadowKey("bulb"), source, bulb, UtilityVolumeParallelFor(), nullptr, &grids[t]) ? 1 : 0;
        });
    }
    go.store(true);
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(1u, cache.buildCount());
    for (int t = 0; t < threadCount; ++t) {
        EXPECT_EQ(1, acquired[t]) << "thread " << t;
        EXPECT_TRUE(grids[t] != nullptr) << "thread " << t;
        EXPECT_EQ(grids[0], grids[t]) << "thread " << t;
    }
}

TEST(NatronUtilityVolumeTest, AStoppedShadowBuildKeepsNothing)
{
    UtilityVolumeSource source;

    ASSERT_TRUE(sphereSource(&source));

    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    const std::atomic<bool> stop(true);
    UtilityVolumeShadowCache cache;
    UtilityVolumeShadowGridConstPtr grid;

    EXPECT_FALSE(cache.acquire(shadowKey("sun"), source, sun, UtilityVolumeParallelFor(), &stop, &grid));
    EXPECT_TRUE(grid == nullptr);
    EXPECT_EQ(0u, cache.buildCount());
    EXPECT_EQ(0u, cache.size());
    EXPECT_TRUE(utilityVolumeBuildShadowGrid(source, sun, UtilityVolumeParallelFor(), &stop) == nullptr);
}

/**
 * The progressive passes of a render of the fixture under two lights build one grid per light, and moving one light
 * rebuilds that light's grid alone.
 **/
TEST(NatronUtilityVolumeTest, RenderPassesReuseShadowGridsUntilALightMoves)
{
    CameraRender render(kTwoLights);

    render.render(1.);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene != nullptr);
    ASSERT_TRUE(scene->volumeShadows() != nullptr);
    EXPECT_EQ(2u, scene->volumeShadows()->buildCount());
    EXPECT_EQ(2u, scene->volumeShadows()->size());

    const UsdAttribute rotate = render.stage()->GetPrimAtPath(SdfPath("/World/Sun")).GetAttribute(TfToken("xformOp:rotateXYZ"));

    ASSERT_TRUE(rotate.IsValid());
    ASSERT_TRUE(rotate.Set(GfVec3f(0.f, 45.f, 0.f)));
    render.render(1.);
    EXPECT_EQ(3u, scene->volumeShadows()->buildCount());
    EXPECT_EQ(2u, scene->volumeShadows()->size());
}

namespace {
// A dome light of radiance 1, and its mean radiance as WavefrontShadeTables::domeMeanRadiance() lays it out.
KernelLightRecord
domeLight()
{
    KernelLightRecord light {};

    light.axisX[0] = 1.f;
    light.axisY[1] = 1.f;
    light.axisZ[2] = 1.f;
    for (int c = 0; c < 3; ++c) {
        light.radiance[c] = 1.f;
    }
    light.kind[0] = static_cast<std::uint32_t>(UtilityLightDesc::eTypeDome);
    light.kind[1] = kKernelLightCastsShadows;
    light.kind[2] = static_cast<std::uint32_t>(-1);

    return light;
}

UtilityVolumeMarchParams
withDomeAmbient(bool on)
{
    UtilityVolumeMarchParams params;

    params.domeAmbient = on;

    return params;
}

// A lat-long image of width by height texels of colour, but for row y, black.
UtilityTextureImage
imageDarkAtRow(int width,
               int height,
               const GfVec4f& colour,
               int y)
{
    UtilityTextureImage image;

    image.width = width;
    image.height = height;
    image.levels = 1;
    image.storesFloat = true;
    image.texels.assign(static_cast<std::size_t>(width) * height, colour);
    if (y >= 0) {
        std::fill_n(image.texels.begin() + static_cast<std::ptrdiff_t>(y) * width, width, GfVec4f(0.f, 0.f, 0.f, 1.f));
    }

    return image;
}

const char* const kDomeOnly = "over \"World\" {\n"
                              "    def DomeLight \"Sky\" {\n"
                              "        float inputs:intensity = 1\n"
                              "    }\n"
                              "}\n";

const char* const kSpotOnly = "over \"World\" {\n"
                              "    def SphereLight \"Spot\" (\n"
                              "        prepend apiSchemas = [\"ShapingAPI\"]\n"
                              "    ) {\n"
                              "        float inputs:intensity = 2000\n"
                              "        float inputs:radius = 0.1\n"
                              "        float inputs:shaping:cone:angle = 25\n"
                              "        double3 xformOp:translate = (0, 0, 8)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "    }\n"
                              "}\n";
} // anon namespace

/**
 * Each row of a lat-long dome stands for the band of latitude it covers, so a uniform image's mean is its colour, and
 * blacking out one row of four takes away that band's share of the sphere: (1 - sin 45 degrees) / 2 for a row at a
 * pole, sin 45 degrees / 2 for one beside the equator.
 **/
TEST(NatronUtilityVolumeTest, TheDomeMeanWeighsEachRowByItsSolidAngle)
{
    const GfVec4f colour(0.5f, 1.f, 2.f, 1.f);
    const GfVec3f uniform = wavefrontDomeMeanTexel(imageDarkAtRow(8, 4, colour, -1));

    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(colour[c], uniform[c], 1e-5f);
    }

    const float poleShare = 0.5f * (1.f - std::sqrt(0.5f));
    const float equatorShare = 0.5f * std::sqrt(0.5f);

    EXPECT_NEAR(1.f - poleShare, wavefrontDomeMeanTexel(imageDarkAtRow(8, 4, GfVec4f(1.f), 0))[0], 1e-5f);
    EXPECT_NEAR(1.f - poleShare, wavefrontDomeMeanTexel(imageDarkAtRow(8, 4, GfVec4f(1.f), 3))[0], 1e-5f);
    EXPECT_NEAR(1.f - equatorShare, wavefrontDomeMeanTexel(imageDarkAtRow(8, 4, GfVec4f(1.f), 1))[0], 1e-5f);
    EXPECT_EQ(GfVec3f(0.f), wavefrontDomeMeanTexel(UtilityTextureImage()));
}

/**
 * Under a dome of radiance L alone, a box of extinction sigma and width 2 scatters albedo L (1 - exp(-2 sigma)) with
 * Volume Dome Ambient on; off, it shows only its emission, as it does with no lights at all.
 **/
TEST(NatronUtilityVolumeTest, UnderADomeAloneAVolumeIsLitOnlyWithDomeAmbientOn)
{
    const float sigma = 0.7f;
    std::vector<UtilityVolumeSource> sources { boxSource(1.f, sigma) };

    sources[0].shading.emission[0] = 0.2f;

    const KernelLightRecord dome = domeLight();
    const float domeMean[3] = { 1.f, 2.f, 0.5f };
    UtilityVolumeLights lights;

    lights.lights = &dome;
    lights.count = 1;
    lights.domeMeanRadiance = domeMean;

    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched emissionOnly = march(sources, rays);
    const Marched on = march(sources, rays, lights, UtilityVolumeShadowTracer(), false, withDomeAmbient(true));
    const Marched off = march(sources, rays, lights, UtilityVolumeShadowTracer(), false, withDomeAmbient(false));

    ASSERT_TRUE(emissionOnly.finished);
    ASSERT_TRUE(on.finished);
    ASSERT_TRUE(off.finished);
    EXPECT_GT(emissionOnly.color[0], 0.f);
    EXPECT_EQ(0u, on.stats.shadowRays);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(emissionOnly.color[c], off.color[c]) << "channel " << c;
    }

    const float albedo = UtilityVolumeShading().albedo[0];
    const float scattered = albedo * (1.f - std::exp(-2.f * sigma));

    EXPECT_NEAR(emissionOnly.color[0] + scattered * domeMean[0], on.color[0], 1e-3f);
    EXPECT_NEAR(scattered * domeMean[1], on.color[1], 1e-3f * domeMean[1]);
    EXPECT_NEAR(scattered * domeMean[2], on.color[2], 1e-3f);
    EXPECT_EQ(off.color[3], on.color[3]);
    EXPECT_EQ(off.transmittance[0], on.transmittance[0]);
}

// Turning the ambient off changes nothing a dome does not light: a dome-free rig, or the other lights beside a dome.
TEST(NatronUtilityVolumeTest, DomeAmbientOffLeavesWhatOtherLightsLightUnchanged)
{
    const std::vector<UtilityVolumeSource> sources { boxSource(1.f, 0.7f) };
    const std::vector<KernelLightRecord> sunAndDome { distantLightFrom(GfVec3f(1.f, 0.f, 0.f)), domeLight() };
    const float domeMean[6] = { 0.f, 0.f, 0.f, 1.f, 1.f, 1.f };
    UtilityVolumeLights sunOnly;

    sunOnly.lights = sunAndDome.data();
    sunOnly.count = 1;
    sunOnly.domeMeanRadiance = domeMean;

    UtilityVolumeLights both = sunOnly;

    both.count = 2;

    MarchRays rays;

    rays.add(GfVec3f(-0.5f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(0.5f, 0.2f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched sunOn = march(sources, rays, sunOnly, UtilityVolumeShadowTracer(), false, withDomeAmbient(true));
    const Marched sunOff = march(sources, rays, sunOnly, UtilityVolumeShadowTracer(), false, withDomeAmbient(false));
    const Marched bothOff = march(sources, rays, both, UtilityVolumeShadowTracer(), false, withDomeAmbient(false));
    const Marched bothOn = march(sources, rays, both, UtilityVolumeShadowTracer(), false, withDomeAmbient(true));

    ASSERT_TRUE(sunOn.finished && sunOff.finished && bothOff.finished && bothOn.finished);
    EXPECT_GT(sunOn.color[0], 0.f);
    for (std::size_t i = 0; i < sunOn.color.size(); ++i) {
        EXPECT_EQ(sunOn.color[i], sunOff.color[i]) << "value " << i;
        EXPECT_EQ(sunOn.color[i], bothOff.color[i]) << "value " << i;
    }
    EXPECT_GT(bothOn.color[0], bothOff.color[0]);
}

/**
 * With a shadow grid built for the sun, the dome's ambient on the sphere is dimmed by it, darker on the side away from
 * the sun; without one it lights both sides alike. Either way the dome itself builds no grid and traces no rays.
 **/
TEST(NatronUtilityVolumeTest, TheDomeAmbientIsDimmedByAShadowGridWhereOneExists)
{
    std::vector<UtilityVolumeSource> sources(1);

    ASSERT_TRUE(sphereSource(&sources[0]));

    KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));

    sun.radiance[0] = sun.radiance[1] = sun.radiance[2] = 0.f;

    const std::vector<KernelLightRecord> table { sun, domeLight() };
    const float domeMean[6] = { 0.f, 0.f, 0.f, 1.f, 1.f, 1.f };
    UtilityVolumeLights lights;

    lights.lights = table.data();
    lights.count = table.size();
    lights.domeMeanRadiance = domeMean;

    const float x = static_cast<float>(kFrame1CentreX);
    MarchRays rays;

    rays.add(GfVec3f(x + 0.3f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(x - 0.3f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched undimmed = march(sources, rays, lights);

    ASSERT_TRUE(undimmed.finished);
    EXPECT_GT(undimmed.color[0], 0.f);
    EXPECT_NEAR(undimmed.color[0], undimmed.color[4], 0.1f * undimmed.color[0]);
    EXPECT_EQ(0u, undimmed.stats.shadowRays);

    UtilityVolumeShadowCache cache;

    sources[0].shadows.resize(1);
    ASSERT_TRUE(cache.acquire(shadowKey("sun"), sources[0], sun, UtilityVolumeParallelFor(), nullptr, &sources[0].shadows[0]));
    ASSERT_TRUE(sources[0].shadows[0] != nullptr);

    const Marched dimmed = march(sources, rays, lights);

    ASSERT_TRUE(dimmed.finished);
    EXPECT_EQ(1u, cache.buildCount());
    EXPECT_LT(dimmed.color[0], undimmed.color[0]);
    EXPECT_LT(dimmed.color[4], 0.5f * dimmed.color[0]) << "near " << dimmed.color[0];
    EXPECT_NEAR(undimmed.color[3], dimmed.color[3], 1e-6f);
}

// Under a dome alone the smoke scatters the dome's light with Volume Dome Ambient on, and only darkens its side of the
// card with it off; the side with no smoke is the same either way.
TEST(NatronUtilityVolumeTest, UnderADomeOnlyRigTheSmokeIsLitOnlyWithDomeAmbientOn)
{
    CameraRender on(kDomeOnly);
    CameraRender off(kDomeOnly);

    off.setSetting(kUtilitySettingVolumeDomeAmbient, VtValue(false));
    on.render(1.);
    off.render(1.);
    EXPECT_GT(on.leftOf(), off.leftOf() + 0.1f) << "off " << off.leftOf();
    EXPECT_NEAR(on.rightOf(), off.rightOf(), 1e-5f);
}

TEST(NatronUtilityVolumeTest, TurningDomeAmbientOffLeavesASpotLitRenderUnchanged)
{
    CameraRender on(kSpotOnly);
    CameraRender off(kSpotOnly);

    off.setSetting(kUtilitySettingVolumeDomeAmbient, VtValue(false));
    on.render(1.);
    off.render(1.);

    const std::vector<GfVec4f> a = on.pixels();
    const std::vector<GfVec4f> b = off.pixels();

    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.empty());

    std::size_t differing = 0;

    for (std::size_t i = 0; i < a.size(); ++i) {
        differing += (a[i] != b[i]) ? 1u : 0u;
    }
    EXPECT_EQ(0u, differing);

    // The spot does reach the smoke, so the comparison above covers lit samples. A bulb of radius 0.1 eight units
    // away subtends so little that it takes this intensity to lift the smoke's dense front by a few hundredths.
    std::string unlitSpot(kSpotOnly);
    const std::string lit("intensity = 2000");

    unlitSpot.replace(unlitSpot.find(lit), lit.size(), "intensity = 0");

    CameraRender dark(unlitSpot);

    dark.render(1.);
    EXPECT_GT(on.leftOf(), dark.leftOf() + 0.01f) << "unlit " << dark.leftOf();
}

namespace {
const char* const kFogBoxScene = NATRON_TESTS_FIXTURES_DIR "/scene-fog-box.usda";
// The fixture's box: 4 x 4 across the middle 32 pixels of the camera, 2 deep, of density 0.5.
constexpr int kFogFirstInside = 20;
constexpr int kFogLastInside = 43;
constexpr float kFogDensity = 0.5f;
constexpr float kFogDepth = 2.f;

// The alpha of the pixels well inside the fixture's box.
std::vector<float>
fogAlphas(const CameraRender& render)
{
    const std::vector<GfVec4f> all = render.pixels();
    std::vector<float> alphas;

    for (int y = kFogFirstInside; !all.empty() && y <= kFogLastInside; ++y) {
        for (int x = kFogFirstInside; x <= kFogLastInside; ++x) {
            alphas.push_back(all[y * kCamSize + x][3]);
        }
    }

    return alphas;
}

// A fog box from -1 to 1 of density sigma in its own space.
UtilityVolumeSource
fogSource(float sigma,
          float amplitude,
          float worldStep = 0.05f,
          const double* localToWorld = kIdentity)
{
    const float boxMin[3] = { -1.f, -1.f, -1.f };
    const float boxMax[3] = { 1.f, 1.f, 1.f };
    UtilityVolumeNoise noise;
    UtilityVolumeSource source;

    noise.amplitude = amplitude;
    noise.frequency = 1.5f;
    noise.octaves = 3;
    noise.offset[0] = 0.2f;
    noise.offset[1] = -0.4f;
    noise.offset[2] = 1.1f;
    EXPECT_TRUE(utilityVolumeFogSource(boxMin, boxMax, sigma, noise, worldStep, 64., localToWorld, &source));

    return source;
}

// Rays along z through the box at x from -0.9 to 0.9.
void
addFogRays(MarchRays* rays)
{
    for (int i = 0; i < 10; ++i) {
        rays->add(GfVec3f(-0.9f + 0.2f * static_cast<float>(i), 0.1f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    }
}
} // anon namespace

namespace {
struct FogNoiseRecorded {
    float p[3];
    float noise;
    float fbm4;
    float density;
};
// utilityFogNoiseDensity() with density 0.5, amplitude 1, frequency 1.5, 3 octaves and offset (0.2, -0.4, 1.1).
const FogNoiseRecorded kFogNoiseRecorded[] = {
    { { 0.f, 0.f, 0.f }, 0.f, -0.054070998f, 0.600454152f },
    { { 0.5f, 0.25f, 0.75f }, -0.0334606171f, -0.172294334f, 0.536365509f },
    { { 1.3f, -2.7f, 0.45f }, 0.216374621f, 0.100276224f, 0.609010577f },
    { { -3.1f, 4.6f, -0.2f }, -0.468123436f, -0.290275693f, 0.506395638f },
    { { 10.25f, -7.5f, 3.125f }, 0.230280116f, 0.233002529f, 0.581248045f },
};
} // anon namespace

TEST(NatronUtilityVolumeTest, TheFogNoiseMatchesItsRecordedValues)
{
    for (const FogNoiseRecorded& r : kFogNoiseRecorded) {
        EXPECT_FLOAT_EQ(r.noise, utilityFogNoise(r.p[0], r.p[1], r.p[2])) << r.p[0] << " " << r.p[1] << " " << r.p[2];
        EXPECT_FLOAT_EQ(r.noise, utilityFogNoiseFbm(r.p[0], r.p[1], r.p[2], 1));
        EXPECT_FLOAT_EQ(r.fbm4, utilityFogNoiseFbm(r.p[0], r.p[1], r.p[2], 4));
        EXPECT_FLOAT_EQ(r.density, utilityFogNoiseDensity(0.5f, 1.f, 1.5f, 3, 0.2f, -0.4f, 1.1f, r.p[0], r.p[1], r.p[2]));
    }
    // The noise is 0 on the integer lattice, and amplitude 0 leaves the density as it is.
    EXPECT_EQ(0.f, utilityFogNoise(3.f, -2.f, 7.f));
    EXPECT_EQ(0.5f, utilityFogNoiseDensity(0.5f, 0.f, 1.5f, 3, 0.2f, -0.4f, 1.1f, 1.3f, -2.7f, 0.45f));
    // A large amplitude clamps the density at 0 rather than make it negative.
    EXPECT_EQ(0.f, utilityFogNoiseDensity(0.5f, 100.f, 1.f, 1, 0.f, 0.f, 0.f, -3.1f, 4.6f, -0.2f));
}

TEST(NatronUtilityVolumeTest, AFogBoxWithoutNoiseEvaluatesNoneAndOneWithNoiseDiffers)
{
    const float sigma = 0.7f;
    const std::vector<UtilityVolumeSource> uniform { fogSource(sigma, 0.f) };
    const std::vector<UtilityVolumeSource> noisy { fogSource(sigma, 1.f) };

    EXPECT_FALSE(utilityVolumeIsNoisyBox(uniform[0]));
    EXPECT_TRUE(utilityVolumeIsNoisyBox(noisy[0]));

    MarchRays rays;

    addFogRays(&rays);

    const Marched flat = march(uniform, rays);
    const Marched broken = march(noisy, rays);

    ASSERT_TRUE(flat.finished);
    ASSERT_TRUE(broken.finished);
    EXPECT_GT(flat.stats.samples, 0u);
    EXPECT_EQ(0u, flat.stats.noiseSamples);
    EXPECT_GT(broken.stats.noiseSamples, 0u);

    const float expected = 1.f - std::exp(-sigma * 2.f);
    float largest = 0.f;

    for (std::size_t i = 0; i < rays.count; ++i) {
        // Each stretch of a uniform box loses exactly exp(-sigma x its length).
        EXPECT_NEAR(expected, flat.color[4 * i + 3], 1e-4f * expected) << "ray " << i;
        largest = std::max(largest, std::abs(broken.color[4 * i + 3] - flat.color[4 * i + 3]));
    }
    EXPECT_GT(largest, 0.01f);
}

TEST(NatronUtilityVolumeTest, AUniformFogBoxShowsNoJitterBetweenPasses)
{
    const float sigma = 0.7f;
    const std::vector<UtilityVolumeSource> sources { fogSource(sigma, 0.f) };
    UtilityVolumeMarchParams first;
    UtilityVolumeMarchParams second;

    first.seed = 1;
    second.seed = 0x9e3779b9u;

    MarchRays rays;

    addFogRays(&rays);

    const Marched a = march(sources, rays, UtilityVolumeLights(), UtilityVolumeShadowTracer(), false, first);
    const Marched b = march(sources, rays, UtilityVolumeLights(), UtilityVolumeShadowTracer(), false, second);

    ASSERT_TRUE(a.finished);
    ASSERT_TRUE(b.finished);

    const float expected = 1.f - std::exp(-sigma * 2.f);

    for (std::size_t i = 0; i < rays.count; ++i) {
        EXPECT_NEAR(a.color[4 * i + 3], b.color[4 * i + 3], 1e-6f) << "ray " << i;
        EXPECT_NEAR(expected, a.color[4 * i + 3], 0.01f * expected) << "ray " << i;
    }
}

TEST(NatronUtilityVolumeTest, AFogBoxStepsInWorldUnits)
{
    const double twice[16] = { 2., 0., 0., 0., 0., 2., 0., 0., 0., 0., 2., 0., 0., 0., 0., 1. };
    const std::vector<UtilityVolumeSource> small { fogSource(0.7f, 0.f, 0.1f) };
    const std::vector<UtilityVolumeSource> large { fogSource(0.7f, 0.f, 0.1f, twice) };
    MarchRays rays;

    rays.add(GfVec3f(0.f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched a = march(small, rays);
    const Marched b = march(large, rays);

    ASSERT_TRUE(a.finished);
    ASSERT_TRUE(b.finished);
    // The default step rate of 0.25 gives 80 steps over the 2 units of the small box, twice as many over the large one.
    EXPECT_NEAR(80., static_cast<double>(a.stats.samples), 1.);
    EXPECT_NEAR(160., static_cast<double>(b.stats.samples), 1.);

    // A step of 0 is the placed box's world diagonal over the divisions.
    const UtilityVolumeSource automatic = fogSource(0.7f, 0.f, 0.f, twice);

    EXPECT_TRUE(automatic.stepInWorld);
    EXPECT_NEAR(4. * std::sqrt(3.) / 64., automatic.stepUnit, 1e-6);
}

TEST(NatronUtilityVolumeTest, AFogBoxGlowsInProportionToItsDensity)
{
    for (float amplitude : { 0.f, 1.f }) {
        std::vector<UtilityVolumeSource> sources { fogSource(0.7f, amplitude) };

        for (float& e : sources[0].shading.emission) {
            e = 1.f;
        }

        MarchRays rays;

        addFogRays(&rays);

        const Marched out = march(sources, rays);

        ASSERT_TRUE(out.finished);
        // Emission of density x 1 per unit length, dimmed on its way out, adds up to what the box stops.
        for (std::size_t i = 0; i < rays.count; ++i) {
            EXPECT_NEAR(out.color[4 * i + 3], out.color[4 * i], 1e-4f) << "amplitude " << amplitude << " ray " << i;
        }
    }
}

TEST(NatronUtilityVolumeTest, ANoisyFogBoxGetsAShadowGridAndAUniformOneDoesNot)
{
    const KernelLightRecord sun = distantLightFrom(GfVec3f(1.f, 0.f, 0.f));
    UtilityVolumeShadowCache cache;
    UtilityVolumeSource uniform = fogSource(0.7f, 0.f);
    UtilityVolumeSource noisy = fogSource(0.7f, 0.5f);
    UtilityVolumeShadowGridConstPtr none;
    UtilityVolumeShadowGridConstPtr grid;

    ASSERT_TRUE(cache.acquire(shadowKey("sun", 1), uniform, sun, UtilityVolumeParallelFor(), nullptr, &none));
    EXPECT_TRUE(none == nullptr);
    ASSERT_TRUE(cache.acquire(shadowKey("sun", 2), noisy, sun, UtilityVolumeParallelFor(), nullptr, &grid));
    ASSERT_TRUE(grid != nullptr);
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_GE(grid->resolution[axis], 2u);
        EXPECT_LE(grid->resolution[axis], kUtilityVolumeShadowMaxResolution);
    }

    // The noise keeps the density above 0.69 of 0.7 at amplitude 0.5, so the far side sees the light through at
    // least 1.9 units of it.
    const double nearSide[3] = { 0.99, 0., 0. };
    const double farSide[3] = { -0.99, 0., 0. };

    EXPECT_GT(utilityVolumeShadowAt(*grid, nearSide), 0.9f);
    EXPECT_LT(utilityVolumeShadowAt(*grid, farSide), 0.45f);

    const std::size_t builds = cache.buildCount();
    UtilityVolumeShadowGridConstPtr again;

    ASSERT_TRUE(cache.acquire(shadowKey("sun", 2), noisy, sun, UtilityVolumeParallelFor(), nullptr, &again));
    EXPECT_EQ(builds, cache.buildCount());
    EXPECT_EQ(grid, again);

    // Drifting the noise moves the shadows, so the grid is built again.
    noisy.noise.offset[0] += 0.5f;
    ASSERT_TRUE(cache.acquire(shadowKey("sun", 2), noisy, sun, UtilityVolumeParallelFor(), nullptr, &again));
    EXPECT_EQ(builds + 1, cache.buildCount());

    // Marched with its grid, the far side is lit less than the near side.
    std::vector<UtilityVolumeSource> sources { noisy };
    UtilityVolumeLights lights;

    sources[0].shadows.assign(1, again);
    lights.lights = &sun;
    lights.count = 1;

    MarchRays rays;

    rays.add(GfVec3f(0.7f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));
    rays.add(GfVec3f(-0.7f, 0.f, -5.f), GfVec3f(0.f, 0.f, 1.f));

    const Marched out = march(sources, rays, lights);

    ASSERT_TRUE(out.finished);
    EXPECT_GT(out.color[0], 0.f);
    EXPECT_LT(out.color[4], 0.6f * out.color[0]) << "near " << out.color[0];
}

TEST(NatronUtilityVolumeTest, TheFogBoxFixtureLetsThroughWhatBeerLambertSays)
{
    CameraRender once("", kFogBoxScene);
    CameraRender passes("", kFogBoxScene);

    passes.setSetting(kUtilitySettingPixelSamples, VtValue(4));
    once.render(1.);
    passes.render(1.);

    const std::vector<float> a = fogAlphas(once);
    const std::vector<float> b = fogAlphas(passes);
    const float expected = 1.f - std::exp(-kFogDensity * kFogDepth);

    ASSERT_FALSE(a.empty());
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_NEAR(expected, a[i], 0.01f * expected) << "pixel " << i;
        // The march's jitter moves the samples, not what a uniform box lets through.
        EXPECT_NEAR(a[i], b[i], 1e-5f) << "pixel " << i;
    }
    // Outside the box nothing is drawn.
    EXPECT_EQ(0.f, once.pixel(4, 4)[3]);
}

TEST(NatronUtilityVolumeTest, TheFogBoxFixtureIsBrokenUpByItsNoise)
{
    CameraRender uniform("", kFogBoxScene);
    CameraRender noisy("over \"World\" {\n"
                       "    over \"Fog\" {\n"
                       "        float primvars:natron:fog:noiseAmplitude = 1\n"
                       "    }\n"
                       "}\n",
                       kFogBoxScene);

    uniform.render(1.);
    noisy.render(1.);

    const std::vector<float> flat = fogAlphas(uniform);
    const std::vector<float> broken = fogAlphas(noisy);

    ASSERT_FALSE(flat.empty());
    ASSERT_EQ(flat.size(), broken.size());

    const auto range = std::minmax_element(broken.begin(), broken.end());
    float largest = 0.f;

    for (std::size_t i = 0; i < flat.size(); ++i) {
        largest = std::max(largest, std::abs(broken[i] - flat[i]));
    }
    EXPECT_GT(*range.second - *range.first, 0.02f);
    EXPECT_GT(largest, 0.01f);
}

#ifdef NATRON_HAVE_GPU
namespace {
// Relative above 1 so that bright scattering is held alike. March rounding (FMA contraction and ordering) differs
// between the CPU and the Slang kernel and reaches ~2.4e-5; 1e-4 still catches real defects, which differ by far more.
constexpr float kGpuParityTolerance = 1e-4f;

// FogNoiseProbeParams in Tests/Gpu/kernels/fog_noise_probe.slang.
struct FogNoiseProbeParams {
    std::uint32_t count;
    std::int32_t octaves;
    float density;
    float amplitude;
    float frequency;
    float offsetX;
    float offsetY;
    float offsetZ;
};
static_assert(sizeof(FogNoiseProbeParams) == 32, "FogNoiseProbeParams must match fog_noise_probe.slang");

#define VOLUME_GPU_OR_SKIP(runtime)                                                 \
    GPUTEST_DEVICE_OR_SKIP((runtime).unavailable.empty(), (runtime).unavailable);   \
    if (const std::string missing = (runtime).missingSupport(); !missing.empty()) { \
        GPUTEST_SKIP() << missing;                                                  \
    }

struct DeviceImages {
    std::vector<GfVec4f> cpu;
    std::vector<GfVec4f> gpu;
};

// The frame of overrides over base drawn on the CPU and then, by the same engine, on the GPU.
DeviceImages
renderOnBothDevices(const std::string& overrides,
                    const std::string& base = NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda",
                    double frame = 1.)
{
    DeviceImages out;
    CameraRender render(overrides, base);

    render.render(frame);
    EXPECT_EQ("CPU", render.textStat(kUtilityStatDevice));
    out.cpu = render.pixels();
    render.setDevice(kUtilityDeviceGpu);
    render.render(frame);
    EXPECT_EQ(0u, render.textStat(kUtilityStatDevice).rfind("GPU", 0)) << render.textStat(kUtilityStatDevice) << ": " << render.textStat(kUtilityStatWarning);
    EXPECT_EQ(std::string(), render.textStat(kUtilityStatWarning));
    out.gpu = render.pixels();

    return out;
}

void
expectSameImage(const DeviceImages& images,
                const char* what)
{
    ASSERT_EQ(images.cpu.size(), images.gpu.size()) << what;
    ASSERT_FALSE(images.cpu.empty()) << what;

    std::size_t differing = 0;
    std::size_t worstAt = 0;
    int worstChannel = 0;
    float worst = 0.f;

    for (std::size_t i = 0; i < images.cpu.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            const float cpu = images.cpu[i][c];
            const float gpu = images.gpu[i][c];
            const float difference = std::abs(cpu - gpu);

            if (!std::isfinite(gpu) || difference > kGpuParityTolerance * std::max(1.f, std::abs(cpu))) {
                ++differing;
            }
            if (!std::isfinite(gpu) || difference > worst) {
                worst = std::isfinite(gpu) ? difference : std::numeric_limits<float>::infinity();
                worstAt = i;
                worstChannel = c;
            }
        }
    }
    EXPECT_EQ(0u, differing) << what << ": worst " << worst << " at (" << worstAt % kCamSize << ", " << worstAt / kCamSize << ") channel " << worstChannel << ", CPU "
                             << images.cpu[worstAt][worstChannel] << " GPU " << images.gpu[worstAt][worstChannel];
}

// A spot at y = 8 shines down through the fixture's fog box past a card at y = 3 over x >= 0, edge on to the camera:
// the left half of the box is lit and the right half is in the card's shadow.
const char* const kSpotShaft = "over \"World\" {\n"
                               "    def Mesh \"Card\" {\n"
                               "        int[] faceVertexCounts = [4]\n"
                               "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                               "        point3f[] points = [(0, 3, -5), (10, 3, -5), (10, 3, 5), (0, 3, 5)]\n"
                               "        float3[] extent = [(0, 3, -5), (10, 3, 5)]\n"
                               "    }\n"
                               "    def SphereLight \"Spot\" (\n"
                               "        prepend apiSchemas = [\"ShapingAPI\"]\n"
                               "    ) {\n"
                               "        float inputs:intensity = 20000\n"
                               "        float inputs:radius = 0.1\n"
                               "        float inputs:shaping:cone:angle = 25\n"
                               "        double3 xformOp:translate = (0, 8, 0)\n"
                               "        float3 xformOp:rotateXYZ = (-90, 0, 0)\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                               "    }\n"
                               "}\n";

const char* const kDomeAndSun = "over \"World\" {\n"
                                "    def DomeLight \"Sky\" {\n"
                                "        float inputs:intensity = 1\n"
                                "    }\n"
                                "    def DistantLight \"Sun\" {\n"
                                "        float inputs:intensity = 1\n"
                                "        float3 xformOp:rotateXYZ = (0, 90, 0)\n"
                                "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
                                "    }\n"
                                "}\n";
} // anon namespace

TEST(NatronUtilityVolumeTest, GpuMatchesCpuInTheFogNoise)
{
    gpu::GpuRuntimeOptions options;
    std::unique_ptr<gpu::GpuRuntime> runtime;

    options.device = gputest::deviceOptions();

    const gpu::GpuStatus created = gpu::GpuRuntime::create(options, runtime);

    GPUTEST_DEVICE_OR_SKIP(created.ok(), created.message);

    gpu::GpuKernelDesc desc;

    desc.spirv = utility_test_fog_noise_spirv;
    desc.spirvWords = utility_test_fog_noise_spirv_words;
    desc.entry = utility_test_fog_noise_entry;
    desc.storageBufferCount = utility_test_fog_noise_storage_buffers;
    desc.pushConstantBytes = utility_test_fog_noise_push_bytes;
    desc.groupSize = { utility_test_fog_noise_group_size[0], utility_test_fog_noise_group_size[1], utility_test_fog_noise_group_size[2] };

    const gpu::GpuKernelId kernel = runtime->registerKernel(desc);
    const std::size_t count = std::size(kFogNoiseRecorded);
    const VkDeviceSize bytes = count * 4 * sizeof(float);
    std::vector<float> points;

    for (const FogNoiseRecorded& r : kFogNoiseRecorded) {
        points.insert(points.end(), { r.p[0], r.p[1], r.p[2], 0.f });
    }

    gpu::GpuBufferHandle pointBuffer;
    gpu::GpuBufferHandle valueBuffer;
    gpu::TimelineValue done;

    ASSERT_TRUE(runtime->acquire(bytes, pointBuffer).ok());
    ASSERT_TRUE(runtime->acquire(bytes, valueBuffer).ok());

    gpu::GpuStatus s = runtime->upload({ points.data(), bytes }, pointBuffer.buffer(), 0, done);

    if (s.ok()) {
        s = runtime->wait(done);
    }
    ASSERT_TRUE(s.ok()) << s.message;

    const FogNoiseProbeParams params { static_cast<std::uint32_t>(count), 3, 0.5f, 1.f, 1.5f, 0.2f, -0.4f, 1.1f };
    std::unique_ptr<gpu::GpuRecordContext> ctx;

    s = runtime->newRecordContext(ctx);
    ASSERT_TRUE(s.ok()) << s.message;
    s = ctx->dispatch(kernel, { &pointBuffer.buffer(), &valueBuffer.buffer() }, params, { static_cast<std::uint32_t>(count), 1u, 1u });
    if (s.ok()) {
        s = ctx->submitAndWait();
    }
    ctx.reset();
    ASSERT_TRUE(s.ok()) << s.message;

    std::vector<float> values(count * 4, -1.f);

    s = runtime->download(valueBuffer.buffer(), 0, { values.data(), bytes }, done);
    if (s.ok()) {
        s = runtime->wait(done);
    }
    ASSERT_TRUE(s.ok()) << s.message;

    for (std::size_t i = 0; i < count; ++i) {
        const FogNoiseRecorded& r = kFogNoiseRecorded[i];
        const float* gpu = &values[4 * i];

        // The march steps through the same density on both devices only if every bit agrees.
        EXPECT_EQ(utilityFogNoise(r.p[0], r.p[1], r.p[2]), gpu[0]) << "point " << i;
        EXPECT_EQ(utilityFogNoiseFbm(r.p[0], r.p[1], r.p[2], 4), gpu[1]) << "point " << i;
        EXPECT_EQ(utilityFogNoiseDensity(0.5f, 1.f, 1.5f, 3, 0.2f, -0.4f, 1.1f, r.p[0], r.p[1], r.p[2]), gpu[2]) << "point " << i;
        EXPECT_FLOAT_EQ(r.noise, gpu[0]) << "point " << i;
        EXPECT_FLOAT_EQ(r.fbm4, gpu[1]) << "point " << i;
        EXPECT_FLOAT_EQ(r.density, gpu[2]) << "point " << i;
    }
    pointBuffer = gpu::GpuBufferHandle();
    valueBuffer = gpu::GpuBufferHandle();
    runtime->waitIdle();
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuOnTheVolumeScene)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectSameImage(renderOnBothDevices(std::string(), NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda", 1.), "frame 1");
    expectSameImage(renderOnBothDevices(std::string(), NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda", 2.), "frame 2");
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuOnTheUniformFogBox)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    const DeviceImages images = renderOnBothDevices(std::string(), kFogBoxScene);

    expectSameImage(images, "uniform fog box");
    ASSERT_FALSE(images.gpu.empty());
    EXPECT_NEAR(1.f - std::exp(-kFogDensity * kFogDepth), images.gpu[kCamMiddleY * kCamSize + kCamSize / 2][3], 0.01f);
}

// The fog box over a card 2 behind its back face and wider than it, the box of density for the fog primvar.
std::string
fogOverCard(const char* density,
            bool card = true)
{
    return std::string("over \"World\" {\n"
                       "    over \"Fog\" {\n"
                       "        float primvars:natron:fog:density = ")
        + density + "\n    }\n"
        + (card ? "    def Mesh \"Card\" {\n"
                  "        float3[] extent = [(-3.5, -3.5, -3), (3.5, 3.5, -3)]\n"
                  "        int[] faceVertexCounts = [4]\n"
                  "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                  "        point3f[] points = [(-3.5, -3.5, -3), (3.5, -3.5, -3), (3.5, 3.5, -3), (-3.5, 3.5, -3)]\n"
                  "    }\n"
                : "")
        + "}\n";
}

// The fixture camera's window depth of a point distance in front of it, orthographic from 0.1 to 100.
double
fogWindowDepth(double distance)
{
    return (distance - 0.1) / (100. - 0.1);
}

// The camera sits at z 10, the box's front face at z 1, its middle at z 0 and the card at z -3.
constexpr double kFogFrontDistance = 9.;
constexpr double kFogMiddleDistance = 10.;
constexpr double kCardDistance = 13.;
// A pixel on the card left of the box.
constexpr int kCardOnlyX = 8;

int
fogPrimId(const CameraRender& render)
{
    UtilityScene* scene = render.scene();

    if (!scene) {
        return -2;
    }

    const UtilityScene::Snapshot snapshot = scene->snapshot();
    const UtilityScene::Volume* volume = volumeAt(snapshot, "/World/Fog");

    if (!volume) {
        ADD_FAILURE() << "no volume /World/Fog";

        return -2;
    }

    return volume->primId;
}

void
expectDenseFogIds(const CameraRender& render,
                  const char* device)
{
    const int fog = fogPrimId(render);
    const int card = render.pixelAt<std::int32_t>(HdAovTokens->primId, kCardOnlyX, kCamMiddleY);
    const float centreDepth = render.pixelAt<float>(HdAovTokens->depth, kCamSize / 2, kCamMiddleY);
    const float cardDepth = render.pixelAt<float>(HdAovTokens->depth, kCardOnlyX, kCamMiddleY);

    EXPECT_GE(fog, 0) << device;
    EXPECT_GE(card, 0) << device;
    EXPECT_NE(fog, card) << device;
    EXPECT_EQ(fog, render.pixelAt<std::int32_t>(HdAovTokens->primId, kCamSize / 2, kCamMiddleY)) << device;
    EXPECT_EQ(0, render.pixelAt<std::int32_t>(HdAovTokens->instanceId, kCamSize / 2, kCamMiddleY)) << device;
    EXPECT_NEAR(fogWindowDepth(kCardDistance), cardDepth, 1e-4) << device;
    EXPECT_GT(centreDepth, fogWindowDepth(kFogFrontDistance) - 1e-4) << device;
    EXPECT_LT(centreDepth, fogWindowDepth(kFogMiddleDistance)) << device;
}

TEST(NatronUtilityVolumeTest, ADenseVolumeTakesTheIdsAndDepthWhereItIsMoreOpaqueThanNot)
{
    CameraRender render(fogOverCard("5"), kFogBoxScene);

    render.setAovs({ HdAovTokens->depth, HdAovTokens->primId, HdAovTokens->instanceId });
    render.render(1.);
    EXPECT_EQ("CPU", render.textStat(kUtilityStatDevice));
    expectDenseFogIds(render, "CPU");
}

TEST(NatronUtilityVolumeTest, AThinVolumeKeepsTheSurfaceIdsAndDepth)
{
    CameraRender render(fogOverCard("0.2"), kFogBoxScene);

    render.setAovs({ HdAovTokens->depth, HdAovTokens->primId });
    render.render(1.);

    const int card = render.pixelAt<std::int32_t>(HdAovTokens->primId, kCardOnlyX, kCamMiddleY);

    EXPECT_GT(render.pixel(kCamSize / 2, kCamMiddleY)[3], 0.2f);
    EXPECT_GE(card, 0);
    EXPECT_EQ(card, render.pixelAt<std::int32_t>(HdAovTokens->primId, kCamSize / 2, kCamMiddleY));
    EXPECT_NEAR(fogWindowDepth(kCardDistance), render.pixelAt<float>(HdAovTokens->depth, kCamSize / 2, kCamMiddleY), 1e-4);
}

TEST(NatronUtilityVolumeTest, ADenseVolumeOverNothingTakesTheIdsAndDepth)
{
    CameraRender render(fogOverCard("5", false), kFogBoxScene);

    render.setAovs({ HdAovTokens->depth, HdAovTokens->primId });
    render.render(1.);

    const float centreDepth = render.pixelAt<float>(HdAovTokens->depth, kCamSize / 2, kCamMiddleY);

    EXPECT_EQ(fogPrimId(render), render.pixelAt<std::int32_t>(HdAovTokens->primId, kCamSize / 2, kCamMiddleY));
    EXPECT_GT(centreDepth, fogWindowDepth(kFogFrontDistance) - 1e-4);
    EXPECT_LT(centreDepth, fogWindowDepth(kFogMiddleDistance));
    EXPECT_EQ(-1, render.pixelAt<std::int32_t>(HdAovTokens->primId, 2, 2));
}

TEST(NatronUtilityVolumeTest, TheVolumeIsACryptomatteObject)
{
    CameraRender render(fogOverCard("5"), kFogBoxScene);

    render.render(1.);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene);
    EXPECT_EQ(1u, scene->cryptomatteNames()[0].count("/World/Fog"));
    EXPECT_EQ(1u, scene->cryptomatteNames()[0].count("/World/Card"));
}

TEST(NatronUtilityVolumeTest, GpuDenseVolumeTakesTheIdsAndDepth)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender render(fogOverCard("5"), kFogBoxScene);

    render.setAovs({ HdAovTokens->depth, HdAovTokens->primId, HdAovTokens->instanceId });
    render.setDevice(kUtilityDeviceGpu);
    render.render(1.);
    ASSERT_EQ(0u, render.textStat(kUtilityStatDevice).rfind("GPU", 0)) << render.textStat(kUtilityStatDevice) << ": " << render.textStat(kUtilityStatWarning);
    expectDenseFogIds(render, "GPU");

    CameraRender bare(fogOverCard("5", false), kFogBoxScene);

    bare.setAovs({ HdAovTokens->depth, HdAovTokens->primId });
    bare.setDevice(kUtilityDeviceGpu);
    bare.render(1.);
    ASSERT_EQ(0u, bare.textStat(kUtilityStatDevice).rfind("GPU", 0)) << bare.textStat(kUtilityStatDevice);
    EXPECT_EQ(fogPrimId(bare), bare.pixelAt<std::int32_t>(HdAovTokens->primId, kCamSize / 2, kCamMiddleY));
    EXPECT_EQ(-1, bare.pixelAt<std::int32_t>(HdAovTokens->primId, 2, 2));
    EXPECT_LT(bare.pixelAt<float>(HdAovTokens->depth, kCamSize / 2, kCamMiddleY), fogWindowDepth(kFogMiddleDistance));
}

TEST(NatronUtilityVolumeTest, GpuThinVolumeKeepsTheSurfaceIdsAndDepth)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender render(fogOverCard("0.2"), kFogBoxScene);

    render.setAovs({ HdAovTokens->depth, HdAovTokens->primId });
    render.setDevice(kUtilityDeviceGpu);
    render.render(1.);
    ASSERT_EQ(0u, render.textStat(kUtilityStatDevice).rfind("GPU", 0)) << render.textStat(kUtilityStatDevice);

    const int card = render.pixelAt<std::int32_t>(HdAovTokens->primId, kCardOnlyX, kCamMiddleY);

    EXPECT_GE(card, 0);
    EXPECT_EQ(card, render.pixelAt<std::int32_t>(HdAovTokens->primId, kCamSize / 2, kCamMiddleY));
    EXPECT_NEAR(fogWindowDepth(kCardDistance), render.pixelAt<float>(HdAovTokens->depth, kCamSize / 2, kCamMiddleY), 1e-4);
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuOnTheNoisyFogBox)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectSameImage(renderOnBothDevices("over \"World\" {\n"
                                        "    over \"Fog\" {\n"
                                        "        float primvars:natron:fog:noiseAmplitude = 1\n"
                                        "    }\n"
                                        "}\n",
                                        kFogBoxScene),
                    "noisy fog box");
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuOnTheSpotShaft)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    const DeviceImages images = renderOnBothDevices(kSpotShaft, kFogBoxScene);

    expectSameImage(images, "spot shaft");
    ASSERT_FALSE(images.gpu.empty());

    const GfVec4f shaft = images.gpu[kCamMiddleY * kCamSize + kCamLeftX];
    const GfVec4f shadow = images.gpu[kCamMiddleY * kCamSize + kCamRightX];

    EXPECT_GT(shaft[0], 0.01f);
    EXPECT_LT(shadow[0], 0.1f * shaft[0]) << "shaft " << shaft[0];
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuUnderADomeAndASun)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectSameImage(renderOnBothDevices(kDomeAndSun), "dome and sun");
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuInWhatTheMaterialControlsChange)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectDoubledDensitySquaresTheTransmittance(kUtilityDeviceGpu);
    expectColourChangesTheScatteredColourOnly(kUtilityDeviceGpu);
    expectEmissionLightsAnUnlitScene(kUtilityDeviceGpu);
}

TEST(NatronUtilityVolumeTest, GpuScattersForwardAndBackwardByTheSignOfTheAnisotropy)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectAnisotropyFollowsTheLightSide(kUtilityDeviceGpu);
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuWithAnisotropy)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    VolumeLookScene scene;

    scene.lit = true;
    scene.inputs = "                float inputs:anisotropy = 0.6\n";
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "anisotropy 0.6, light behind the camera");
    scene.sunFacesCamera = true;
    scene.inputs = "                float inputs:anisotropy = -0.8\n";
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "anisotropy -0.8, light facing the camera");
}

TEST(NatronUtilityVolumeTest, GpuAnAbsorptionColourTintsTheSurfaceBehindTheVolume)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectAbsorptionColourTintsTheTransmittedSurface(kUtilityDeviceGpu);
    expectNoAbsorptionColourIsTheGreyPath(kUtilityDeviceGpu);
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuWithAnAbsorptionColour)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    VolumeLookScene scene;

    scene.lit = true;
    scene.backdrop = true;
    scene.inputs = "                color3f inputs:absorptionColor = (0.81, 0.25, 0)\n"
                   "                float inputs:anisotropy = 0.4\n";
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "absorption colour, light behind the camera");
    scene.sunFacesCamera = true;
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "absorption colour, light facing the camera");
}

TEST(NatronUtilityVolumeTest, GpuAnEmissionRampColoursTheGlowFromItsEndStops)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectEmissionRampReachesItsEndStops(kUtilityDeviceGpu);
}

TEST(NatronUtilityVolumeTest, GpuMatchesCpuWithAnEmissionRamp)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    VolumeLookScene scene;

    scene.lit = true;
    scene.backdrop = true;
    scene.inputs = emissionRampInputs(kRampFirst, kRampLast, 0.f, 1.f);
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "emission ramp over 0 to 1, first stop not black");

    const float black[3] = { 0.f, 0.f, 0.f };

    scene.inputs = emissionRampInputs(black, kRampLast, 0.f, 0.5f);
    expectSameImage(renderOnBothDevices(volumeLookOverrides(scene)), "emission ramp over 0 to 0.5, first stop black");
}

// The sphere light's grid marches toward a point, the sun's along a direction.
TEST(NatronUtilityVolumeTest, GpuMatchesCpuUnderADistantAndASphereLight)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);
    expectSameImage(renderOnBothDevices(kTwoLights), "distant and sphere light");
}

TEST(NatronUtilityVolumeTest, GpuRenderPassesReuseShadowGridsUntilALightMoves)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender render(kTwoLights);

    render.setDevice(kUtilityDeviceGpu);
    render.render(1.);
    ASSERT_EQ(0u, render.textStat(kUtilityStatDevice).rfind("GPU", 0)) << render.textStat(kUtilityStatDevice) << ": " << render.textStat(kUtilityStatWarning);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene != nullptr);
    ASSERT_TRUE(scene->volumeShadows() != nullptr);
    EXPECT_EQ(2u, scene->volumeShadows()->gpuBuildCount());
    EXPECT_EQ(0u, scene->volumeShadows()->buildCount());

    render.render(1.);
    EXPECT_EQ(2u, scene->volumeShadows()->gpuBuildCount());

    const UsdAttribute rotate = render.stage()->GetPrimAtPath(SdfPath("/World/Sun")).GetAttribute(TfToken("xformOp:rotateXYZ"));

    ASSERT_TRUE(rotate.IsValid());
    ASSERT_TRUE(rotate.Set(GfVec3f(0.f, 45.f, 0.f)));
    render.render(1.);
    EXPECT_EQ(3u, scene->volumeShadows()->gpuBuildCount());
    EXPECT_EQ(0u, scene->volumeShadows()->buildCount());
}

namespace {
// The frame of overrides over base in Raster mode on the GPU, which must not fall back to Ray mode.
void
renderRasterOnGpu(CameraRender* render,
                  double frame = 1.)
{
    render->setDevice(kUtilityDeviceGpu);
    render->setSetting(kUtilitySettingRenderMode, VtValue(TfToken(kUtilityRenderModeRaster)));
    render->render(frame);
    EXPECT_EQ(0u, render->textStat(kUtilityStatDevice).rfind("GPU", 0)) << render->textStat(kUtilityStatDevice) << ": " << render->textStat(kUtilityStatWarning);
    EXPECT_EQ(std::string(), render->textStat(kUtilityStatWarning));
}

GfVec4f
rasterCentre(const VolumeLookScene& scene)
{
    CameraRender render(volumeLookOverrides(scene));

    renderRasterOnGpu(&render);

    return render.pixel(kCamLeftX, kCamMiddleY);
}
} // anon namespace

TEST(NatronUtilityVolumeTest, RasterVolumeDarkensTheCardBehindIt)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender card(kSceneMeshOnly);

    renderRasterOnGpu(&card);
    ASSERT_GT(card.leftOf(), 0.1f);
    ASSERT_GT(card.rightOf(), 0.1f);

    CameraRender smoke((std::string()));

    renderRasterOnGpu(&smoke, 1.);

    const float left1 = smoke.leftOf();
    const float right1 = smoke.rightOf();

    renderRasterOnGpu(&smoke, 2.);

    const float left2 = smoke.leftOf();
    const float right2 = smoke.rightOf();

    EXPECT_LT(left1, 0.6f * card.leftOf()) << "frame 1 left, card " << card.leftOf();
    EXPECT_GT(right1, 0.9f * card.rightOf()) << "frame 1 right, card " << card.rightOf();
    EXPECT_GT(left2, 0.9f * card.leftOf()) << "frame 2 left, card " << card.leftOf();
    EXPECT_LT(right2, 0.6f * card.rightOf()) << "frame 2 right, card " << card.rightOf();
}

TEST(NatronUtilityVolumeTest, RasterEmissiveVolumeGlows)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    VolumeLookScene dark;

    dark.inputs = "                float inputs:emissionStrength = 0\n"
                  "                color3f inputs:emissionColor = (1, 0.5, 0.25)\n";

    VolumeLookScene glowing;

    glowing.inputs = "                float inputs:emissionStrength = 1\n"
                     "                color3f inputs:emissionColor = (1, 0.5, 0.25)\n";

    const GfVec4f a = rasterCentre(dark);
    const GfVec4f b = rasterCentre(glowing);

    EXPECT_LT(std::max({ a[0], a[1], a[2] }), 1e-6f);
    EXPECT_GT(a[3], 0.05f);
    ASSERT_GT(b[0], 0.05f);
    EXPECT_NEAR(0.5f * b[0], b[1], 1e-4f);
    EXPECT_NEAR(0.25f * b[0], b[2], 1e-4f);
    EXPECT_NEAR(a[3], b[3], 1e-5f);
}

TEST(NatronUtilityVolumeTest, RasterSpotLightChangesNothing)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender ray(kSpotShaft, kFogBoxScene);

    ray.setDevice(kUtilityDeviceGpu);
    ray.render(1.);
    ASSERT_EQ(0u, ray.textStat(kUtilityStatDevice).rfind("GPU", 0)) << ray.textStat(kUtilityStatDevice) << ": " << ray.textStat(kUtilityStatWarning);
    ASSERT_GT(ray.pixel(kCamLeftX, kCamMiddleY)[0], 0.01f);

    CameraRender lit(kSpotShaft, kFogBoxScene);
    CameraRender dark(kSpotShaft, kFogBoxScene);

    renderRasterOnGpu(&lit);

    const UsdAttribute intensity = dark.stage()->GetPrimAtPath(SdfPath("/World/Spot")).GetAttribute(TfToken("inputs:intensity"));

    ASSERT_TRUE(intensity.IsValid());
    ASSERT_TRUE(intensity.Set(0.f));
    renderRasterOnGpu(&dark);

    const std::vector<GfVec4f> a = lit.pixels();
    const std::vector<GfVec4f> b = dark.pixels();

    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.empty());
    for (int y = kFogFirstInside; y <= kFogLastInside; ++y) {
        for (int x = kFogFirstInside; x <= kFogLastInside; ++x) {
            const GfVec4f& p = a[y * kCamSize + x];
            const GfVec4f& q = b[y * kCamSize + x];

            for (int c = 0; c < 4; ++c) {
                EXPECT_EQ(q[c], p[c]) << "pixel (" << x << ", " << y << ") channel " << c;
            }
        }
    }

    const GfVec4f shaft = a[kCamMiddleY * kCamSize + kCamLeftX];

    EXPECT_LT(std::max({ shaft[0], shaft[1], shaft[2] }), 1e-6f);
    EXPECT_NEAR(1.f - std::exp(-kFogDensity * kFogDepth), shaft[3], 0.01f);
}

TEST(NatronUtilityVolumeTest, RasterUniformFogBoxLetsThroughWhatBeerLambertSays)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender once("", kFogBoxScene);
    CameraRender passes("", kFogBoxScene);

    passes.setSetting(kUtilitySettingPixelSamples, VtValue(4));
    renderRasterOnGpu(&once);
    renderRasterOnGpu(&passes);

    const std::vector<float> a = fogAlphas(once);
    const std::vector<float> b = fogAlphas(passes);
    const float expected = 1.f - std::exp(-kFogDensity * kFogDepth);

    ASSERT_FALSE(a.empty());
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_NEAR(expected, a[i], 0.01f * expected) << "pixel " << i;
        EXPECT_NEAR(a[i], b[i], 1e-5f) << "pixel " << i;
    }
    EXPECT_EQ(0.f, once.pixel(4, 4)[3]);
}

TEST(NatronUtilityVolumeTest, RasterCameraInsideTheFogBoxMarchesFromTheNearPlane)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender inside("over \"World\" {\n"
                        "    over \"Cam\" {\n"
                        "        double3 xformOp:translate = (0, 0, 0)\n"
                        "    }\n"
                        "}\n",
                        kFogBoxScene);

    renderRasterOnGpu(&inside);

    // The orthographic rays start on the near plane, 0.1 in front of the camera, and leave the box at z = -1.
    const float expected = 1.f - std::exp(-kFogDensity * 0.9f);
    const std::vector<float> alphas = fogAlphas(inside);

    ASSERT_FALSE(alphas.empty());
    for (std::size_t i = 0; i < alphas.size(); ++i) {
        EXPECT_NEAR(expected, alphas[i], 0.02f * expected) << "pixel " << i;
    }
}

TEST(NatronUtilityVolumeTest, RasterBuildsNoShadowGrid)
{
    UtilityGpuRuntime runtime;

    VOLUME_GPU_OR_SKIP(runtime);

    CameraRender render(kTwoLights);

    renderRasterOnGpu(&render);

    UtilityScene* scene = render.scene();

    ASSERT_TRUE(scene != nullptr);
    if (const std::shared_ptr<UtilityVolumeShadowCache>& shadows = scene->volumeShadows()) {
        EXPECT_EQ(0u, shadows->gpuBuildCount());
        EXPECT_EQ(0u, shadows->buildCount());
    }
}
#endif // NATRON_HAVE_GPU

namespace {
// The fog box over a lit card 2 behind its back face and wider than it. fog: whether the box is active.
std::string
litFogOverCard(bool fog)
{
    return std::string("over \"World\" {\n")
        + (fog ? "" : "    over \"Fog\" (\n        active = false\n    ) {\n    }\n")
        + "    def Mesh \"Card\" {\n"
          "        float3[] extent = [(-3.5, -3.5, -3), (3.5, 3.5, -3)]\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = [(-3.5, -3.5, -3), (3.5, -3.5, -3), (3.5, 3.5, -3), (-3.5, 3.5, -3)]\n"
          "    }\n"
          "    def DomeLight \"Sky\" {\n"
          "        float inputs:intensity = 1\n"
          "    }\n"
          "    def DistantLight \"Sun\" {\n"
          "        float inputs:intensity = 2\n"
          "        float3 xformOp:rotateXYZ = (-30, 20, 0)\n"
          "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
          "    }\n"
          "}\n";
}

// How far a card inside the fog box, at z -0.0625, lies in front of the fixture's camera. It falls inside one of the
// box's deep samples rather than on a boundary between two, so the holdout has to cut that sample.
constexpr float kCardInFogDistance = 10.0625f;

// The card inside the fog box, and no fog.
const char* const kCardInsideTheBox = "over \"World\" {\n"
                                      "    over \"Fog\" (\n"
                                      "        active = false\n"
                                      "    ) {\n"
                                      "    }\n"
                                      "    def Mesh \"Card\" {\n"
                                      "        float3[] extent = [(-3.5, -3.5, -0.0625), (3.5, 3.5, -0.0625)]\n"
                                      "        int[] faceVertexCounts = [4]\n"
                                      "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                      "        point3f[] points = [(-3.5, -3.5, -0.0625), (3.5, -3.5, -0.0625), (3.5, 3.5, -0.0625), (-3.5, 3.5, -0.0625)]\n"
                                      "    }\n"
                                      "}\n";

// One sample per pixel through a box filter a pixel wide, so that a pixel's flat colour is its own sample's, as its
// deep samples are.
void
samplePixelsAlone(CameraRender* render)
{
    render->setSetting(kUtilitySettingPixelFilter, VtValue(TfToken(kUtilityFilterBox)));
    render->setSetting(kUtilitySettingFilterWidth, VtValue(1.f));
}

void
setCompactionOff(CameraRender* render)
{
    render->setSetting(kUtilitySettingDeepMergeDistance, VtValue(0.f));
    render->setSetting(kUtilitySettingDeepMaxSamples, VtValue(0));
    render->setSetting(kUtilitySettingDeepAlphaCull, VtValue(0.f));
    render->setSetting(kUtilitySettingDeepOcclusionCutoff, VtValue(1.f));
}

GfVec4f
flattenDeep(const HydraDeepBuffer& deep,
            int x,
            int y)
{
    const int a = deep.channelIndex("A");
    const int r = deep.channelIndex("R");
    const int g = deep.channelIndex("G");
    const int b = deep.channelIndex("B");
    GfVec4f out(0.f);

    EXPECT_TRUE(a >= 0 && r >= 0 && g >= 0 && b >= 0);
    if (a < 0 || r < 0 || g < 0 || b < 0) {
        return out;
    }

    const std::uint32_t px = static_cast<std::uint32_t>(x);
    const std::uint32_t py = static_cast<std::uint32_t>(y);

    for (std::uint32_t s = 0; s < deep.sampleCount(px, py); ++s) {
        const float remaining = 1.f - out[3];

        out[0] += deep.channel(r, px, py)[s] * remaining;
        out[1] += deep.channel(g, px, py)[s] * remaining;
        out[2] += deep.channel(b, px, py)[s] * remaining;
        out[3] += deep.channel(a, px, py)[s] * remaining;
    }

    return out;
}

// The pixels of the middle row the fog box covers, and some of the card beside it.
std::vector<int>
middleRowColumns()
{
    std::vector<int> columns;

    for (int x = 4; x < kCamSize - 4; x += 3) {
        columns.push_back(x);
    }

    return columns;
}

// Renders the fog box over the card with the deep AOV bound beside the colour, and checks that every pixel of the
// middle row flattens to its flat colour within tolerance and keeps no more than workingSamples samples.
void
expectDeepFlattensToTheBeauty(int workingSamples,
                              float stepRate,
                              float tolerance)
{
    CameraRender render(litFogOverCard(true), kFogBoxScene);

    samplePixelsAlone(&render);
    setCompactionOff(&render);
    render.setSetting(kUtilitySettingDeepWorkingSamples, VtValue(workingSamples));
    render.setSetting(kUtilitySettingVolumeStepRate, VtValue(stepRate));
    render.setAovs({ TfToken("deep") });
    render.render(1.);

    const HydraDeepBuffer deep = render.deep();

    ASSERT_TRUE(deep.valid()) << deep.invalidReason();
    ASSERT_GE(deep.channelIndex("ZBack"), 0);

    const int zback = deep.channelIndex("ZBack");
    const int z = deep.channelIndex("Z");
    const std::uint32_t middle = static_cast<std::uint32_t>(kCamSize / 2);
    bool volumetric = false;

    for (std::uint32_t s = 0; s < deep.sampleCount(middle, kCamMiddleY); ++s) {
        volumetric = volumetric || deep.channel(zback, middle, kCamMiddleY)[s] > deep.channel(z, middle, kCamMiddleY)[s];
    }
    EXPECT_TRUE(volumetric) << "the fog left no volumetric sample";
    for (int x : middleRowColumns()) {
        const GfVec4f flat = render.pixel(x, kCamMiddleY);
        const GfVec4f flattened = flattenDeep(deep, x, kCamMiddleY);

        EXPECT_LE(deep.sampleCount(static_cast<std::uint32_t>(x), kCamMiddleY), static_cast<std::uint32_t>(workingSamples)) << "pixel " << x;
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(flat[c], flattened[c], tolerance * std::max(1.f, std::abs(flat[c]))) << "channel " << c << " of pixel " << x;
        }
    }
}
} // anon namespace

TEST(NatronUtilityVolumeTest, TheBeautyIsTheSurfacesDimmedByTheVolumeAovOverThem)
{
    CameraRender fog(litFogOverCard(true), kFogBoxScene);
    CameraRender bare(litFogOverCard(false), kFogBoxScene);

    fog.setAovs({ TfToken("volume") });
    fog.render(1.);
    bare.render(1.);

    const std::uint32_t middle = static_cast<std::uint32_t>(kCamSize / 2);
    const GfVec4f middleVolume = fog.pixelAt<GfVec4f>(TfToken("volume"), middle, kCamMiddleY);

    EXPECT_NEAR(1.f - std::exp(-kFogDensity * kFogDepth), middleVolume[3], 0.01f);
    EXPECT_GT(middleVolume[0] + middleVolume[1] + middleVolume[2], 0.f) << "the fog took no light";
    EXPECT_GT(bare.pixel(middle, kCamMiddleY)[0], 0.f) << "the card took no light";
    for (int x : middleRowColumns()) {
        const GfVec4f beauty = fog.pixel(x, kCamMiddleY);
        const GfVec4f surfaces = bare.pixel(x, kCamMiddleY);
        const GfVec4f volume = fog.pixelAt<GfVec4f>(TfToken("volume"), x, kCamMiddleY);
        const float transmittance = 1.f - volume[3];

        for (int c = 0; c < 4; ++c) {
            const float expected = surfaces[c] * transmittance + volume[c];

            EXPECT_NEAR(expected, beauty[c], 1e-4f * std::max(1.f, std::abs(expected))) << "channel " << c << " of pixel " << x;
        }
    }
    EXPECT_EQ(GfVec4f(0.f), fog.pixelAt<GfVec4f>(TfToken("volume"), 1, 1)) << "a pixel the box misses";
}

TEST(NatronUtilityVolumeTest, TheDeepFogFlattensToTheBeauty)
{
    expectDeepFlattensToTheBeauty(static_cast<int>(kWavefrontDefaultDeepSlots), 1.f, 1e-4f);
}

TEST(NatronUtilityVolumeTest, ManyStepsOfDeepFogStayWithinTheWorkingSamples)
{
    // Steps a twentieth of the default long put some four hundred through the box, far more than the 8 bins each
    // pixel has.
    expectDeepFlattensToTheBeauty(8, 0.05f, 1e-3f);
}

TEST(NatronUtilityVolumeTest, ADeepHoldoutInsideTheFogCutsThePartBehindIt)
{
    CameraRender fog(std::string(), kFogBoxScene);
    CameraRender card(kCardInsideTheBox, kFogBoxScene);

    for (CameraRender* render : { &fog, &card }) {
        samplePixelsAlone(render);
        setCompactionOff(render);
        render->setAovs({ TfToken("deep") });
        render->render(1.);
    }

    const HydraDeepBuffer fogDeep = fog.deep();
    const HydraDeepBuffer cardDeep = card.deep();

    ASSERT_TRUE(fogDeep.valid()) << fogDeep.invalidReason();
    ASSERT_TRUE(cardDeep.valid()) << cardDeep.invalidReason();

    const std::uint32_t x = static_cast<std::uint32_t>(kCamSize / 2);
    const std::uint32_t y = kCamMiddleY;
    const auto viewOf = [x, y](const HydraDeepBuffer& deep, std::vector<const float*>* channels) {
        DeepPixelView view;

        channels->clear();
        for (std::size_t c = 2; c < deep.channelNames.size(); ++c) {
            channels->push_back(deep.channel(static_cast<int>(c), x, y));
        }
        view.z = deep.channel(deep.channelIndex("Z"), x, y);
        view.zback = deep.channel(deep.channelIndex("ZBack"), x, y);
        view.channels = channels->data();
        view.numChannels = static_cast<int>(channels->size());
        view.alphaChannelIndex = deep.channelIndex("A") - 2;
        view.numSamples = static_cast<int>(deep.sampleCount(x, y));

        return view;
    };
    std::vector<const float*> fogChannels;
    std::vector<const float*> cardChannels;
    const DeepPixelView fogPixel = viewOf(fogDeep, &fogChannels);
    const DeepPixelView cardPixel = viewOf(cardDeep, &cardChannels);

    ASSERT_EQ(0, fogDeep.channelIndex("Z"));
    ASSERT_EQ(1, fogDeep.channelIndex("ZBack"));
    ASSERT_EQ(1, cardPixel.numSamples);
    EXPECT_NEAR(kCardInFogDistance, cardPixel.z[0], 1e-3);
    EXPECT_NEAR(1.f, cardPixel.channels[cardPixel.alphaChannelIndex][0], 1e-4f);

    DeepHoldoutMatte holdout;

    DeepPixelOps::prepareHoldoutMatte(cardPixel, &holdout);

    const int count = DeepPixelOps::heldOutSampleCount(fogPixel, holdout);
    DeepPixelScratch out;

    out.reset(fogPixel.numChannels, fogPixel.alphaChannelIndex);
    out.setSampleCount(count);
    DeepPixelOps::holdOutSamples(fogPixel, &holdout, out.view());

    const float* alpha = out.channel(fogPixel.alphaChannelIndex);
    float whole = 0.f;
    float kept = 0.f;

    for (int s = 0; s < fogPixel.numSamples; ++s) {
        whole += fogPixel.channels[fogPixel.alphaChannelIndex][s] * (1.f - whole);
    }
    for (int s = 0; s < count; ++s) {
        if (out.z()[s] >= kCardInFogDistance + 1e-3) {
            EXPECT_NEAR(0.f, alpha[s], 1e-5f) << "a sample behind the card at " << out.z()[s];
        }
        kept += alpha[s] * (1.f - kept);
    }
    EXPECT_NEAR(1.f - std::exp(-kFogDensity * kFogDepth), whole, 0.01f);
    // The box's front face is at distance 9 and its density is constant.
    EXPECT_NEAR(1.f - std::exp(-kFogDensity * (kCardInFogDistance - 9.f)), kept, 0.01f);
}
