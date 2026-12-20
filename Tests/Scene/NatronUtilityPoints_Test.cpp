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
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/EmbreeTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityCryptomatte.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

// One world unit is one pixel.
constexpr int kSize = 16;
constexpr double kHalfSize = 8.;
constexpr double kCameraZ = 30.;
constexpr double kNear = 1.;
constexpr double kFar = 100.;

// In perspective the window covers 90 degrees, so one world unit at z = 0 is one pixel there too.
constexpr double kPerspectiveCameraZ = 8.;

// A stage synced through the delegate on the CPU in Ray mode at a frame.
class PointsRender {
public:
    PointsRender(const std::string& usda,
                 const GfVec2d& shutterInterval = GfVec2d(0., 0.))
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
        _engine->SetRendererSetting(TfToken(kRenderDelegateUtilityShutterSetting), VtValue(shutterInterval));
    }

    // Syncs the prims at frame; the frame the delegate then draws is not waited for.
    void sync(double frame)
    {
        GfFrustum camera;

        if (_perspective) {
            camera.SetPerspective(90., 1., kNear, kFar);
            camera.SetPosition(GfVec3d(_cameraX, 0., kPerspectiveCameraZ));
        } else {
            camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, kNear, kFar);
            camera.SetPosition(GfVec3d(_cameraX, 0., kCameraZ));
        }
        _engine->SetRenderBufferSize(GfVec2i(_size, _size));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), _size, _size)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.frame = UsdTimeCode(frame);
        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        _engine->Render(_stage->GetPseudoRoot(), params);
    }

    // Looks through the perspective camera from the next sync on.
    void setPerspective()
    {
        _perspective = true;
    }

    // Sets the camera's x from the next sync on.
    void setCameraX(double x)
    {
        _cameraX = x;
    }

    // Sets the window's side in pixels from the next sync on; the pixel readers follow it.
    void setSize(int size)
    {
        _size = size;
    }

    void setSetting(const char* key,
                    const char* value)
    {
        _engine->SetRendererSetting(TfToken(key), VtValue(TfToken(value)));
    }

    void setSetting(const char* key,
                    int value)
    {
        _engine->SetRendererSetting(TfToken(key), VtValue(value));
    }

    void setSetting(const char* key,
                    float value)
    {
        _engine->SetRendererSetting(TfToken(key), VtValue(value));
    }

    // Draws the frame at frame to the end; Render() only starts it on the delegate's thread.
    void render(double frame)
    {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

        sync(frame);
        while (!_engine->IsConverged() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            sync(frame);
        }
        EXPECT_TRUE(_engine->IsConverged());
    }

    GfVec4f colorAt(int x,
                    int y) const
    {
        return pixelAt<GfVec4f>(HdAovTokens->color, x, y);
    }

    // The distance from the camera's plane along its axis, from the window depth.
    double distanceAt(int x,
                      int y) const
    {
        const double depth = pixelAt<float>(HdAovTokens->depth, x, y);

        if (_perspective) {
            return kNear * kFar / (kFar - depth * (kFar - kNear));
        }

        return kNear + depth * (kFar - kNear);
    }

    bool coveredAt(int x,
                   int y) const
    {
        return pixelAt<float>(HdAovTokens->depth, x, y) < 1.f;
    }

    int primIdAt(int x,
                 int y) const
    {
        return pixelAt<std::int32_t>(HdAovTokens->primId, x, y);
    }

    GfVec3f normalAt(int x,
                     int y) const
    {
        return pixelAt<GfVec3f>(HdAovTokens->Neye, x, y);
    }

    // The synced geometry of the prim at path; a default one, with a failure, when there is none.
    UtilityScene::Geometry geometry(const char* path) const
    {
        UtilityScene* scene = _delegate ? static_cast<UtilityRenderParam*>(_delegate->GetRenderParam())->scene() : nullptr;

        if (!scene) {
            ADD_FAILURE() << "the engine has no utility scene";

            return UtilityScene::Geometry();
        }
        const UtilityScene::Snapshot snapshot = scene->snapshot();

        for (const auto& entry : snapshot.geometries) {
            if (entry.second.path == SdfPath(path)) {
                return entry.second;
            }
        }
        ADD_FAILURE() << "no geometry for " << path;

        return UtilityScene::Geometry();
    }

    std::string warning() const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), kUtilityStatWarning, VtDefault = std::string());
    }

    std::string textStat(const char* key) const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), key, VtDefault = std::string());
    }

    std::size_t stat(const char* key) const
    {
        return VtDictionaryGet<std::size_t>(_engine->GetRenderStats(), key, VtDefault = std::size_t(0));
    }

    // Adds aovs to the color and depth that the pixel readers need.
    void setAovs(const TfTokenVector& aovs)
    {
        TfTokenVector all = { HdAovTokens->color, HdAovTokens->depth };

        all.insert(all.end(), aovs.begin(), aovs.end());
        EXPECT_TRUE(_engine->SetRendererAovs(all));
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

        const T* pixels = static_cast<const T*>(buffer->Map());
        const T value = pixels[y * _size + x];

        buffer->Unmap();

        return value;
    }

private:
    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
    bool _perspective = false;
    double _cameraX = 0.;
    int _size = kSize;
};

std::string
pointsStage(const std::string& body)
{
    return std::string("#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n") + "def Points \"Dots\" {\n" + body + "}\n";
}

const char* const kThreePoints = "    point3f[] points = [(-2, 0, 0), (0, 0, 0), (2, 0, 0)]\n";
const char* const kDots = "/Dots";

} // anon namespace

TEST(NatronUtilityPointsScene, APointsPrimIsAPointsGeometry)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths = [0.5] (interpolation = \"constant\")\n"));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eGeometryPoints, geometry.kind);
    EXPECT_EQ(std::size_t(3), geometry.points.size());
    EXPECT_TRUE(geometry.triangles.empty());
    EXPECT_EQ(std::size_t(3), render.stat(kUtilityStatPointCount));
    EXPECT_EQ(std::size_t(0), render.stat(kUtilityStatTriangleCount));
}

TEST(NatronUtilityPointsScene, AConstantWidthIsOneRadiusOfHalfIt)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths = [0.5] (interpolation = \"constant\")\n"));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eColorBindingConstant, geometry.radiusBinding);
    ASSERT_EQ(std::size_t(1), geometry.radii.size());
    EXPECT_FLOAT_EQ(0.25f, geometry.radii[0]);
    for (std::size_t p = 0; p < 3; ++p) {
        EXPECT_FLOAT_EQ(0.25f, UtilityScene::radiusAt(geometry, 0, p)) << "point " << p;
    }
    EXPECT_EQ(std::string(), render.warning());
}

TEST(NatronUtilityPointsScene, VertexWidthsAreARadiusPerPoint)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths = [1, 2, 4] (interpolation = \"vertex\")\n"));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eColorBindingVertex, geometry.radiusBinding);
    ASSERT_EQ(std::size_t(3), geometry.radii.size());
    EXPECT_FLOAT_EQ(0.5f, UtilityScene::radiusAt(geometry, 0, 0));
    EXPECT_FLOAT_EQ(1.f, UtilityScene::radiusAt(geometry, 0, 1));
    EXPECT_FLOAT_EQ(2.f, UtilityScene::radiusAt(geometry, 0, 2));
    EXPECT_EQ(std::string(), render.warning());
}

TEST(NatronUtilityPointsScene, MissingWidthsDrawOneWideAndWarn)
{
    PointsRender render(pointsStage(kThreePoints));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eColorBindingConstant, geometry.radiusBinding);
    for (std::size_t p = 0; p < 3; ++p) {
        EXPECT_FLOAT_EQ(0.5f, UtilityScene::radiusAt(geometry, 0, p)) << "point " << p;
    }

    const std::string warning = render.warning();

    EXPECT_NE(std::string::npos, warning.find(kDots)) << warning;
    EXPECT_NE(std::string::npos, warning.find("widths")) << warning;
}

// A frame's own warning tells that the GPU could not draw it, which what its prims lack must not.
TEST(NatronUtilityPointsScene, AMissingWidthsWarningIsNotTheFrames)
{
    PointsRender render(pointsStage(kThreePoints));

    render.render(1.);

    EXPECT_NE(std::string::npos, render.warning().find("widths")) << render.warning();
    EXPECT_EQ(std::string(), render.textStat(kUtilityStatFrameWarning));
}

TEST(NatronUtilityPointsScene, WidthsOfTheWrongCountDrawOneWideAndWarn)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths = [1, 2] (interpolation = \"vertex\")\n"));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eColorBindingConstant, geometry.radiusBinding);
    for (std::size_t p = 0; p < 3; ++p) {
        EXPECT_FLOAT_EQ(0.5f, UtilityScene::radiusAt(geometry, 0, p)) << "point " << p;
    }

    const std::string warning = render.warning();

    EXPECT_NE(std::string::npos, warning.find(kDots)) << warning;
    EXPECT_NE(std::string::npos, warning.find("2 widths")) << warning;
}

TEST(NatronUtilityPointsScene, PerPointDisplayColorIsAColorPerPoint)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths = [1] (interpolation = \"constant\")\n"
                                                                "    color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1)] (interpolation = \"vertex\")\n"));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    EXPECT_EQ(UtilityScene::eColorBindingVertex, geometry.colorBinding);
    ASSERT_EQ(std::size_t(3), geometry.colors.size());
    EXPECT_EQ(GfVec4f(0.f, 1.f, 0.f, 1.f), geometry.colors[1]);
    EXPECT_TRUE(geometry.hasDisplayColor);
}

TEST(NatronUtilityPointsScene, AVelocitiesOnlyPrimGainsPointMotion)
{
    // 96 units a second at 24 frames a second: 4 units a frame.
    PointsRender render(pointsStage("    point3f[] points.timeSamples = { 1: [(-2, 0, 0), (0, 0, 0), (2, 0, 0)] }\n"
                                    "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0), (96, 0, 0), (96, 0, 0)] }\n"
                                    "    float[] widths = [1] (interpolation = \"constant\")\n"),
                        GfVec2d(0., 1.));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    ASSERT_TRUE(geometry.pointMotion != nullptr);
    ASSERT_LE(std::size_t(2), geometry.pointMotion->points.size());

    const VtVec3fArray& first = geometry.pointMotion->points.front();
    const VtVec3fArray& last = geometry.pointMotion->points.back();

    ASSERT_EQ(std::size_t(3), first.size());
    ASSERT_EQ(std::size_t(3), last.size());
    EXPECT_NEAR(4.f, last[0][0] - first[0][0], 1e-3f);
    EXPECT_NEAR(0.f, last[0][1] - first[0][1], 1e-6f);
}

TEST(NatronUtilityPointsScene, TimeSampledWidthsGainRadiusSteps)
{
    PointsRender render(pointsStage(std::string(kThreePoints) + "    float[] widths.timeSamples = { 1: [1], 2: [3] }\n"),
                        GfVec2d(0., 1.));

    render.sync(1.);

    const UtilityScene::Geometry geometry = render.geometry(kDots);

    ASSERT_TRUE(geometry.pointMotion != nullptr);
    ASSERT_EQ(geometry.pointMotion->times.size(), geometry.pointMotion->radii.size());
    EXPECT_FLOAT_EQ(0.5f, geometry.pointMotion->radii.front()[0]);
    EXPECT_FLOAT_EQ(1.5f, geometry.pointMotion->radii.back()[0]);

    UtilityScene::Snapshot snapshot;
    UtilityScene::Instance instance;

    snapshot.geometries[1] = geometry;
    instance.geometry = 1;
    snapshot.instances.push_back(instance);

    const UtilityScene::Snapshot shutter = UtilityScene::atShutter(snapshot, 0., 1., 2);
    const UtilityScene::Geometry& stepped = shutter.geometries.at(1);

    ASSERT_EQ(std::size_t(3), stepped.radiusSteps.size());
    EXPECT_FLOAT_EQ(0.5f, UtilityScene::radiusAt(stepped, 0, 2));
    EXPECT_FLOAT_EQ(1.f, UtilityScene::radiusAt(stepped, 1, 2));
    EXPECT_FLOAT_EQ(1.5f, UtilityScene::radiusAt(stepped, 2, 2));
}

namespace {

constexpr float kTracerTolerance = 1e-4f;

// One ray along -z from z = 5 through (x, y) at a shutter time, leaving the hit fromInstance and fromPrimitive name.
struct PointRay {
    float x = 0.f;
    float y = 0.f;
    float tMin = 0.f;
    float time = 0.5f;
    std::uint32_t fromInstance = Tracer::kNoHit;
    std::uint32_t fromPrimitive = Tracer::kNoHit;
};

// As packRayFrom() in Kernels/UtilityTypes.slang stores an id.
float
packedRayFrom(std::uint32_t id)
{
    const std::uint32_t word = id + 1u;
    float stored;

    std::memcpy(&stored, &word, sizeof(stored));

    return stored;
}

struct PointHit {
    float t = 0.f;
    GfVec3f normal = GfVec3f(0.f);
    std::uint32_t primitive = Tracer::kNoHit;
};

std::vector<PointHit>
tracePoints(const Tracer& tracer,
            const std::vector<PointRay>& rays)
{
    const std::size_t count = rays.size();
    std::vector<float> originX(count), originY(count), originZ(count, 5.f);
    std::vector<float> directionX(count, 0.f), directionY(count, 0.f), directionZ(count, -1.f);
    std::vector<float> tMin(count), tMax(count, 100.f), time(count), fromInstance(count), fromPrimitive(count);

    for (std::size_t r = 0; r < count; ++r) {
        originX[r] = rays[r].x;
        originY[r] = rays[r].y;
        tMin[r] = rays[r].tMin;
        time[r] = rays[r].time;
        fromInstance[r] = packedRayFrom(rays[r].fromInstance);
        fromPrimitive[r] = packedRayFrom(rays[r].fromPrimitive);
    }

    Tracer::RayBatch batch;

    batch.originX = originX.data();
    batch.originY = originY.data();
    batch.originZ = originZ.data();
    batch.directionX = directionX.data();
    batch.directionY = directionY.data();
    batch.directionZ = directionZ.data();
    batch.tMin = tMin.data();
    batch.tMax = tMax.data();
    batch.time = time.data();
    batch.fromInstance = fromInstance.data();
    batch.fromPrimitive = fromPrimitive.data();
    batch.count = count;

    std::vector<float> t(count), u(count), v(count);
    std::vector<std::uint32_t> geometry(count), instance(count), primitive(count);
    Tracer::HitBatch hits;

    hits.t = t.data();
    hits.u = u.data();
    hits.v = v.data();
    hits.geometry = geometry.data();
    hits.instance = instance.data();
    hits.primitive = primitive.data();
    tracer.intersect(batch, hits);

    std::vector<PointHit> result(count);

    for (std::size_t r = 0; r < count; ++r) {
        result[r].t = t[r];
        result[r].primitive = primitive[r];
        if (std::isfinite(t[r])) {
            result[r].normal = Tracer::decodePointNormal(u[r], v[r]);
        }
    }

    return result;
}

// A point of radius 1 at the origin, and one of width 0 at (5, 0, 0), which is never traced.
UtilityScene::GeometryId
addUnitPoint(UtilityScene& scene)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Dots"), 1);

    scene.setPointTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(5.f, 0.f, 0.f) }, UtilityScene::eColorBindingVertex, VtFloatArray { 1.f, 0.f });
    scene.setInstances(id, { GfMatrix4d(1.) });

    return id;
}

void
expectNormal(const GfVec3f& expected,
             const GfVec3f& normal)
{
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(expected[axis], normal[axis], kTracerTolerance) << "axis " << axis;
    }
}

} // anon namespace

TEST(NatronUtilityPointsTracer, ThePointNormalPackingRoundTrips)
{
    const GfVec3f normals[] = {
        GfVec3f(0.f, 0.f, 1.f),
        GfVec3f(0.f, 0.f, -1.f),
        GfVec3f(0.6f, 0.f, 0.8f),
        GfVec3f(-0.48f, 0.6f, -0.64f),
        GfVec3f(1.f, 0.f, 0.f),
    };

    for (const GfVec3f& normal : normals) {
        const GfVec2f packed = Tracer::encodePointNormal(normal);

        EXPECT_LE(std::fabs(packed[0]), 1.f);
        EXPECT_LE(std::fabs(packed[1]), 1.f);
        expectNormal(normal, Tracer::decodePointNormal(packed[0], packed[1]));
    }
}

TEST(NatronUtilityPointsTracer, ASphereIsHitAtItsSurfaceWithItsOutwardNormal)
{
    UtilityScene scene;

    addUnitPoint(scene);

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Sphere, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));

    PointRay centre;
    PointRay side;
    PointRay inside;
    PointRay past;
    PointRay zeroWidth;

    side.x = 0.6f;
    inside.tMin = 4.5f;
    past.x = 1.5f;
    zeroWidth.x = 5.f;

    const std::vector<PointHit> hits = tracePoints(tracer, { centre, side, inside, past, zeroWidth });

    EXPECT_NEAR(4.f, hits[0].t, kTracerTolerance);
    EXPECT_EQ(0u, hits[0].primitive);
    expectNormal(GfVec3f(0.f, 0.f, 1.f), hits[0].normal);

    EXPECT_NEAR(4.2f, hits[1].t, kTracerTolerance);
    expectNormal(GfVec3f(0.6f, 0.f, 0.8f), hits[1].normal);

    // A ray starting inside the sphere meets its far side.
    EXPECT_NEAR(6.f, hits[2].t, kTracerTolerance);
    expectNormal(GfVec3f(0.f, 0.f, -1.f), hits[2].normal);

    EXPECT_TRUE(std::isinf(hits[3].t));
    EXPECT_EQ(Tracer::kNoHit, hits[3].primitive);
    EXPECT_TRUE(std::isinf(hits[4].t));
}

TEST(NatronUtilityPointsTracer, ADiscIsHitInItsPlaneFacingTheRay)
{
    UtilityScene scene;

    addUnitPoint(scene);

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Disc, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));

    PointRay centre;
    PointRay side;
    PointRay past;
    PointRay zeroWidth;

    side.x = 0.6f;
    side.y = -0.6f;
    past.x = 1.5f;
    zeroWidth.x = 5.f;

    const std::vector<PointHit> hits = tracePoints(tracer, { centre, side, past, zeroWidth });

    EXPECT_NEAR(5.f, hits[0].t, kTracerTolerance);
    EXPECT_EQ(0u, hits[0].primitive);
    expectNormal(GfVec3f(0.f, 0.f, 1.f), hits[0].normal);

    EXPECT_NEAR(5.f, hits[1].t, kTracerTolerance);
    expectNormal(GfVec3f(0.f, 0.f, 1.f), hits[1].normal);

    EXPECT_TRUE(std::isinf(hits[2].t));
    EXPECT_TRUE(std::isinf(hits[3].t));
}

TEST(NatronUtilityPointsTracer, ARayLeavingADiscPassesThroughThatDiscAlone)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Dots"), 1);

    scene.setPointTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(0.f, 0.f, -2.f) }, UtilityScene::eColorBindingConstant, VtFloatArray { 1.f });
    scene.setInstances(id, { GfMatrix4d(1.), GfMatrix4d(1.).SetTranslate(GfVec3d(0., 0., -10.)) });

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Disc, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));

    PointRay fromNowhere;
    PointRay fromFirst;
    PointRay fromSecond;
    PointRay fromFirstOfOtherCopy;

    fromFirst.fromInstance = 0;
    fromFirst.fromPrimitive = 0;
    fromSecond.fromInstance = 0;
    fromSecond.fromPrimitive = 1;
    fromFirstOfOtherCopy.fromInstance = 1;
    fromFirstOfOtherCopy.fromPrimitive = 0;

    const std::vector<PointHit> hits = tracePoints(tracer, { fromNowhere, fromFirst, fromSecond, fromFirstOfOtherCopy });

    EXPECT_NEAR(5.f, hits[0].t, kTracerTolerance);
    EXPECT_EQ(0u, hits[0].primitive);
    EXPECT_NEAR(7.f, hits[1].t, kTracerTolerance);
    EXPECT_EQ(1u, hits[1].primitive);
    EXPECT_NEAR(5.f, hits[2].t, kTracerTolerance);
    EXPECT_EQ(0u, hits[2].primitive);
    EXPECT_NEAR(5.f, hits[3].t, kTracerTolerance);
    EXPECT_EQ(0u, hits[3].primitive);
}

TEST(NatronUtilityPointsTracer, ARayLeavingASphereStillMeetsItsFarSide)
{
    UtilityScene scene;

    addUnitPoint(scene);

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Sphere, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));

    PointRay inside;

    inside.tMin = 4.5f;
    inside.fromInstance = 0;
    inside.fromPrimitive = 0;

    EXPECT_NEAR(6.f, tracePoints(tracer, { inside })[0].t, kTracerTolerance);
}

TEST(NatronUtilityPointsTracer, PixelAndAdditivePointsAreNeverIntersected)
{
    UtilityScene scene;

    addUnitPoint(scene);

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Pixel, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));
    EXPECT_TRUE(std::isinf(tracePoints(tracer, { PointRay() })[0].t));

    tracer.setPointMode(Tracer::PointShape::Sphere, true);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));
    EXPECT_TRUE(std::isinf(tracePoints(tracer, { PointRay() })[0].t));

    tracer.setPointMode(Tracer::PointShape::Sphere, false);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));
    EXPECT_NEAR(4.f, tracePoints(tracer, { PointRay() })[0].t, kTracerTolerance);
}

TEST(NatronUtilityPointsTracer, AMovingPointIsHitWhereItIsAtTheRaysTime)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Dots"), 1);
    std::shared_ptr<UtilityScene::PointMotion> motion(new UtilityScene::PointMotion);

    scene.setPointTopology(id, VtVec3fArray { GfVec3f(0.f) }, UtilityScene::eColorBindingConstant, VtFloatArray { 0.5f });
    scene.setInstances(id, { GfMatrix4d(1.) });
    motion->times = { 0., 1. };
    motion->points = { VtVec3fArray { GfVec3f(0.f) }, VtVec3fArray { GfVec3f(4.f, 0.f, 0.f) } };
    scene.setPointMotion(id, motion);

    const UtilityScene::Snapshot shutter = UtilityScene::atShutter(scene.snapshot(), 0., 1., 1);
    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Disc, false);
    ASSERT_TRUE(tracer.update(shutter, 1));

    PointRay startHere;
    PointRay startThere;
    PointRay endThere;

    startHere.time = 0.f;
    startThere.x = 4.f;
    startThere.time = 0.f;
    endThere.x = 4.f;
    endThere.time = 1.f;

    const std::vector<PointHit> hits = tracePoints(tracer, { startHere, startThere, endThere });

    EXPECT_NEAR(5.f, hits[0].t, kTracerTolerance);
    EXPECT_TRUE(std::isinf(hits[1].t));
    EXPECT_NEAR(5.f, hits[2].t, kTracerTolerance);
}

namespace {

// With no light, a surface shows only what it emits: the display colour, through this material.
const char* const kEmitDisplayColor = R"(
def Material "EmitDisplayColor" {
    token outputs:surface.connect = </EmitDisplayColor/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor = (0, 0, 0)
        color3f inputs:emissiveColor.connect = </EmitDisplayColor/Color.outputs:result>
        token outputs:surface
    }
    def Shader "Color" {
        uniform token info:id = "UsdPrimvarReader_float3"
        string inputs:varname = "displayColor"
        float3 outputs:result
    }
}
)";

// A point 6 wide centred on pixel (8, 8) and one 2 wide on pixel (2, 8), each its own colour.
const char* const kTwoShadedPoints = R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0.5, 0.5, 0), (-5.5, 0.5, 0)]
    float[] widths = [6, 2] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(1, 0.5, 0.25), (0.25, 1, 0.5)] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)";

void
expectColor(const GfVec4f& expected,
            const GfVec4f& color)
{
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(expected[c], color[c], 1e-4f) << "channel " << c;
    }
}

void
expectShadedNormal(const GfVec3f& expected,
                   const GfVec3f& normal)
{
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(expected[axis], normal[axis], 1e-3f) << "axis " << axis;
    }
}

// Renders the two points as shape and checks what both shapes share: the ids, the colours and the misses.
void
renderTwoPoints(PointsRender& render,
                const char* shape)
{
    render.setSetting(kUtilitySettingPointShape, shape);
    render.render(1.);

    const int big = render.primIdAt(8, 8);

    EXPECT_GE(big, 0);
    EXPECT_EQ(big, render.primIdAt(2, 8));
    EXPECT_EQ(-1, render.primIdAt(12, 8));
    EXPECT_FALSE(render.coveredAt(12, 8));
    EXPECT_FALSE(render.coveredAt(4, 8));

    expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(8, 8));
    expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(10, 8));
    expectColor(GfVec4f(0.25f, 1.f, 0.5f, 1.f), render.colorAt(2, 8));
    expectColor(GfVec4f(0.f), render.colorAt(12, 8));
}

} // anon namespace

TEST(NatronUtilityPointsShading, ADiscShowsItsPointFlatAtItsCentre)
{
    PointsRender render(std::string(kTwoShadedPoints) + kEmitDisplayColor);

    renderTwoPoints(render, kUtilityPointShapeDisc);

    EXPECT_NEAR(kCameraZ, render.distanceAt(8, 8), 1e-3);
    EXPECT_NEAR(kCameraZ, render.distanceAt(10, 8), 1e-3);
    EXPECT_NEAR(kCameraZ, render.distanceAt(2, 8), 1e-3);
    expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(8, 8));
    expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(10, 8));
}

TEST(NatronUtilityPointsShading, ASphereShowsItsPointRoundAtItsSurface)
{
    PointsRender render(std::string(kTwoShadedPoints) + kEmitDisplayColor);

    renderTwoPoints(render, kUtilityPointShapeSphere);

    const double side = std::sqrt(5.);

    EXPECT_NEAR(kCameraZ - 3., render.distanceAt(8, 8), 1e-3);
    EXPECT_NEAR(kCameraZ - side, render.distanceAt(10, 8), 1e-3);
    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(2, 8), 1e-3);
    expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(8, 8));
    expectShadedNormal(GfVec3f(2.f / 3.f, 0.f, static_cast<float>(side / 3.)), render.normalAt(10, 8));
}

namespace {

// Every pixel's alpha, row after row.
std::vector<float>
alphas(const PointsRender& render)
{
    std::vector<float> values;

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            values.push_back(render.colorAt(x, y)[3]);
        }
    }

    return values;
}

// A quad at z = 1 over the column of pixel x = 8, in front of the points.
const char* const kColumnInFront = R"(
def Mesh "Front" {
    point3f[] points = [(0, -8, 1), (1, -8, 1), (1, 8, 1), (0, 8, 1)]
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
}
)";

} // anon namespace

TEST(NatronUtilityPointsPixel, APixelPointCoversOnlyThePixelItsCentreIsIn)
{
    // The second and third points lie in rows and columns a flip would show.
    PointsRender render(std::string(R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0.5, 0.5, 0), (-5.5, 3.5, 0), (4.5, -6.5, 0)]
    float[] widths = [6, 2, 2] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(1, 0.5, 0.25), (0.25, 1, 0.5), (0.5, 0.25, 1)] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)") + kEmitDisplayColor);

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.render(1.);

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const bool expected = (x == 8 && y == 8) || (x == 2 && y == 11) || (x == 12 && y == 1);

            EXPECT_EQ(expected, render.coveredAt(x, y)) << "pixel " << x << ", " << y;
        }
    }
    EXPECT_NEAR(kCameraZ, render.distanceAt(8, 8), 1e-3);
    EXPECT_NEAR(kCameraZ, render.distanceAt(2, 11), 1e-3);
    EXPECT_GE(render.primIdAt(8, 8), 0);
    expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(8, 8));
    expectColor(GfVec4f(0.25f, 1.f, 0.5f, 1.f), render.colorAt(2, 11));
    expectColor(GfVec4f(0.5f, 0.25f, 1.f, 1.f), render.colorAt(12, 1));
    expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(8, 8));
}

TEST(NatronUtilityPointsPixel, ASurfaceInFrontHidesAPixelPoint)
{
    PointsRender render(std::string(kTwoShadedPoints) + kEmitDisplayColor + kColumnInFront);

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.render(1.);

    for (int y = 0; y < kSize; ++y) {
        EXPECT_EQ(y == 8, render.coveredAt(2, y)) << "row " << y;
    }
    EXPECT_NEAR(kCameraZ, render.distanceAt(2, 8), 1e-3);
    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(8, 8), 1e-3);
    EXPECT_NE(render.primIdAt(2, 8), render.primIdAt(8, 8));
}

TEST(NatronUtilityPointsPixel, AMovingPixelPointSmearsAlongItsPathOverTheShutter)
{
    // 96 units a second at 24 frames a second: from x = 0.5 to 4.5 over the shutter, pixels 8 to 12.
    PointsRender render(pointsStage("    point3f[] points.timeSamples = { 1: [(0.5, 0.5, 0)] }\n"
                                    "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0)] }\n"
                                    "    float[] widths = [1] (interpolation = \"constant\")\n"),
                        GfVec2d(0., 1.));

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.setSetting(kUtilitySettingPixelSamples, 64);
    render.render(1.);

    const std::vector<float> alpha = alphas(render);

    for (int y = 0; y < kSize; ++y) {
        EXPECT_EQ(y == 8, alpha[static_cast<std::size_t>(y) * kSize + 10] > 0.f) << "row " << y;
    }

    const float* line = alpha.data() + 8 * kSize;

    for (int x = 9; x <= 11; ++x) {
        EXPECT_GT(line[x], 0.f) << "pixel " << x;
        EXPECT_LT(line[x], 1.f) << "pixel " << x;
    }
    EXPECT_EQ(0.f, line[6]);
    EXPECT_EQ(0.f, line[14]);
}

TEST(NatronUtilityPointsTracer, AccumulatingVisitsEveryPointOfARayOnceInPointOrder)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Dots"), 1);

    scene.setPointTopology(id, VtVec3fArray { GfVec3f(0.f), GfVec3f(0.f, 0.f, -2.f), GfVec3f(0.f, 0.f, 2.f) }, UtilityScene::eColorBindingVertex,
                           VtFloatArray { 1.f, 1.f, 0.5f });
    scene.setInstances(id, { GfMatrix4d(1.) });

    EmbreeTracer tracer;

    tracer.setPointMode(Tracer::PointShape::Sphere, true);
    ASSERT_TRUE(tracer.update(scene.snapshot(), 1));

    // More rays than one packet, each ending between the first two points, whose far sides it also crosses.
    const std::size_t count = 20;
    const std::vector<float> zero(count, 0.f), originZ(count, 5.f), directionZ(count, -1.f), tMax(count, 5.5f);
    Tracer::RayBatch batch;

    batch.originX = zero.data();
    batch.originY = zero.data();
    batch.originZ = originZ.data();
    batch.directionX = zero.data();
    batch.directionY = zero.data();
    batch.directionZ = directionZ.data();
    batch.tMin = zero.data();
    batch.tMax = tMax.data();
    batch.time = zero.data();
    batch.count = count;

    std::vector<std::size_t> rays;
    std::vector<std::uint32_t> points;
    std::vector<float> distances;

    tracer.accumulatePoints(batch, [&](std::size_t ray, std::uint32_t /*geometry*/, std::uint32_t /*instance*/, std::uint32_t point, float t) {
        rays.push_back(ray);
        points.push_back(point);
        distances.push_back(t);
    });

    ASSERT_EQ(2 * count, points.size());
    for (std::size_t r = 0; r < count; ++r) {
        EXPECT_EQ(r, rays[2 * r]);
        EXPECT_EQ(r, rays[2 * r + 1]);
        EXPECT_EQ(0u, points[2 * r]);
        EXPECT_EQ(2u, points[2 * r + 1]);
        EXPECT_NEAR(4.f, distances[2 * r], kTracerTolerance);
        EXPECT_NEAR(2.5f, distances[2 * r + 1], kTracerTolerance);
    }
}

namespace {

// Two points 6 wide, the second to the right of the first and behind it: pixel 5 is in the first alone, 8 in
// both and 11 in the second alone.
const char* const kOverlappingPoints = R"(#usda 1.0
def Points "Dots" {
    point3f[] points = [(-1, 0, 0), (2, 0, -1)]
    float[] widths = [6, 6] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(0.5, 0.25, 0.125), (0.25, 0.5, 1)] (interpolation = "vertex")
    float[] primvars:displayOpacity = [0.75, 0.5] (interpolation = "vertex")
}
)";

const GfVec4f kFirstAdds(0.375f, 0.1875f, 0.09375f, 0.75f);
const GfVec4f kSecondAdds(0.125f, 0.25f, 0.5f, 0.5f);

// A quad over the whole window at z = -5, behind the points.
const char* const kWallBehind = R"(
def Mesh "Wall" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(-8, -8, -5), (8, -8, -5), (8, 8, -5), (-8, 8, -5)]
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    color3f[] primvars:displayColor = [(0.0625, 0.125, 0.25)] (interpolation = "constant")
    rel material:binding = </EmitDisplayColor>
}
)";

const GfVec4f kWallColor(0.0625f, 0.125f, 0.25f, 1.f);

// The colour additive points sum to, with the alpha stopped at 1 as the film stops it.
GfVec4f
alphaAtMostOne(GfVec4f color)
{
    color[3] = std::min(color[3], 1.f);

    return color;
}

void
setAdditive(PointsRender& render,
            const char* shape)
{
    render.setSetting(kUtilitySettingPointShape, shape);
    render.setSetting(kUtilitySettingPointBlend, kUtilityPointBlendAdditive);
}

// The colour of pixel (8, 8) with nothing in the stage but kColumnInFront.
GfVec4f
columnColor()
{
    PointsRender render(std::string("#usda 1.0\n") + kColumnInFront);

    render.render(1.);
    EXPECT_TRUE(render.coveredAt(8, 8));

    return render.colorAt(8, 8);
}

double
sumOf(const std::vector<float>& values)
{
    double sum = 0.;

    for (const float value : values) {
        sum += value;
    }

    return sum;
}

float
largestOf(const std::vector<float>& values)
{
    float largest = 0.f;

    for (const float value : values) {
        largest = std::max(largest, value);
    }

    return largest;
}

} // anon namespace

TEST(NatronUtilityPointsAdditive, OverlappingPointsSumUnlitWithTheirAlphaStoppedAtOne)
{
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(kOverlappingPoints);

        setAdditive(render, shape);
        render.render(1.);

        expectColor(kFirstAdds, render.colorAt(5, 8));
        expectColor(alphaAtMostOne(kFirstAdds + kSecondAdds), render.colorAt(8, 8));
        expectColor(kSecondAdds, render.colorAt(11, 8));
        expectColor(GfVec4f(0.f), render.colorAt(1, 8));
        EXPECT_FALSE(render.coveredAt(8, 8));
        EXPECT_EQ(-1, render.primIdAt(8, 8));
    }
}

TEST(NatronUtilityPointsAdditive, ThePointsIgnoreTheirMaterial)
{
    PointsRender render(std::string(kTwoShadedPoints) + R"(
def Material "EmitDisplayColor" {
    token outputs:surface.connect = </EmitDisplayColor/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:emissiveColor = (7, 7, 7)
        token outputs:surface
    }
}
)");

    setAdditive(render, kUtilityPointShapeDisc);
    render.render(1.);

    expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(8, 8));
}

TEST(NatronUtilityPointsAdditive, TheDataAovsShowOnlyTheSurfaceBehindThePoints)
{
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(std::string(kOverlappingPoints) + kWallBehind + kEmitDisplayColor);

        setAdditive(render, shape);
        render.render(1.);

        const int wall = render.primIdAt(1, 8);

        EXPECT_GE(wall, 0);
        EXPECT_EQ(wall, render.primIdAt(8, 8));
        EXPECT_NEAR(kCameraZ + 5., render.distanceAt(8, 8), 1e-3);
        expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(10, 8));
        expectColor(kWallColor, render.colorAt(1, 8));
        expectColor(alphaAtMostOne(kWallColor + kFirstAdds + kSecondAdds), render.colorAt(8, 8));
    }
}

TEST(NatronUtilityPointsAdditive, ASurfaceInFrontHidesThePoints)
{
    const GfVec4f column = columnColor();
    PointsRender render(std::string(kOverlappingPoints) + kColumnInFront);

    setAdditive(render, kUtilityPointShapeDisc);
    render.render(1.);

    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(8, 8), 1e-3);
    expectColor(column, render.colorAt(8, 8));
    expectColor(kFirstAdds, render.colorAt(5, 8));
}

TEST(NatronUtilityPointsAdditive, EveryPixelPointInAPixelNearerThanItsSurfaceIsSummed)
{
    // Three points in pixel x = 8, the last in front of the column at z = 1.
    const std::string dots = R"(#usda 1.0
def Points "Dots" {
    point3f[] points = [(0.5, 0.5, 0), (0.4, 0.6, -1), (0.6, 0.4, 2)]
    float[] widths = [0.1] (interpolation = "constant")
    color3f[] primvars:displayColor = [(1, 0, 0), (0, 1, 0), (0, 0, 1)] (interpolation = "vertex")
    float[] primvars:displayOpacity = [0.5, 0.75, 1] (interpolation = "vertex")
}
)";

    {
        PointsRender render(dots);

        setAdditive(render, kUtilityPointShapePixel);
        render.render(1.);

        const std::vector<float> alpha = alphas(render);

        EXPECT_NEAR(1., sumOf(alpha), 1e-4);
        expectColor(GfVec4f(0.5f, 0.75f, 1.f, 1.f), render.colorAt(8, 8));
        EXPECT_FALSE(render.coveredAt(8, 8));
        EXPECT_EQ(-1, render.primIdAt(8, 8));
    }

    const GfVec4f column = columnColor();
    PointsRender render(dots + kColumnInFront);

    setAdditive(render, kUtilityPointShapePixel);
    render.render(1.);

    expectColor(alphaAtMostOne(column + GfVec4f(0.f, 0.f, 1.f, 1.f)), render.colorAt(8, 8));
    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(8, 8), 1e-3);
}

TEST(NatronUtilityPointsAdditive, MotionSpreadsAPointWithoutChangingItsTotal)
{
    // 96 units a second at 24 frames a second: 4 pixels over the shutter.
    const std::string dot = pointsStage("    point3f[] points.timeSamples = { 1: [(-1.5, 0.5, 0)] }\n"
                                        "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0)] }\n"
                                        "    float[] widths = [2] (interpolation = \"constant\")\n"
                                        "    float[] primvars:displayOpacity = [0.5] (interpolation = \"constant\")\n");

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
        SCOPED_TRACE(shape);

        std::vector<float> still;
        std::vector<float> moving;

        {
            PointsRender render(dot);

            setAdditive(render, shape);
            render.setSetting(kUtilitySettingPixelSamples, 32);
            render.render(1.);
            still = alphas(render);
        }
        {
            PointsRender render(dot, GfVec2d(0., 1.));

            setAdditive(render, shape);
            render.setSetting(kUtilitySettingPixelSamples, 32);
            render.render(1.);
            moving = alphas(render);
        }

        const double total = sumOf(still);

        EXPECT_GT(total, 0.);
        EXPECT_NEAR(total, sumOf(moving), 0.05 * total);
        EXPECT_LT(largestOf(moving), 0.75f * largestOf(still));
    }
}

TEST(NatronUtilityPointsAdditive, SwitchingTheBlendRedrawsAFinishedFrame)
{
    PointsRender render(kOverlappingPoints);

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapeDisc);
    render.render(1.);
    EXPECT_TRUE(render.coveredAt(8, 8));

    setAdditive(render, kUtilityPointShapeDisc);
    render.render(1.);
    EXPECT_FALSE(render.coveredAt(8, 8));
    expectColor(alphaAtMostOne(kFirstAdds + kSecondAdds), render.colorAt(8, 8));
}

namespace {

// Three points one behind the other, centred in pixel (8, 8) and clear of every pixel's centre at their edges, each
// adding (0.75, 0.375, 0.1875, 0.75).
const char* const kStackedPoints = R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0.5, 0.5, 0), (0.5, 0.5, -1), (0.5, 0.5, -2)]
    float[] widths = [5.5] (interpolation = "constant")
    color3f[] primvars:displayColor = [(1, 0.5, 0.25)] (interpolation = "constant")
    float[] primvars:displayOpacity = [0.75] (interpolation = "constant")
    rel material:binding = </EmitDisplayColor>
}
)";

const GfVec4f kStackedAdds(2.25f, 1.125f, 0.5625f, 1.f);

void
expectAlphasAtMostOne(const std::vector<float>& values)
{
    for (std::size_t i = 0; i < values.size(); ++i) {
        EXPECT_LE(values[i], 1.f) << "pixel " << i % kSize << ", " << i / kSize;
        EXPECT_GE(values[i], 0.f) << "pixel " << i % kSize << ", " << i / kSize;
    }
}

class NatronUtilityPointsAdditiveAlpha : public ::testing::TestWithParam<const char*> {
};

} // anon namespace

TEST_P(NatronUtilityPointsAdditiveAlpha, OverlappingPointsAddTheirColourButNoMoreThanOneAlpha)
{
    PointsRender render(std::string(kStackedPoints) + kEmitDisplayColor);

    setAdditive(render, GetParam());
    render.render(1.);

    expectAlphasAtMostOne(alphas(render));
    expectColor(kStackedAdds, render.colorAt(8, 8));
}

TEST_P(NatronUtilityPointsAdditiveAlpha, OverlappingPointsOverASurfaceKeepItsAlphaAtOne)
{
    PointsRender render(std::string(kStackedPoints) + kWallBehind + kEmitDisplayColor);

    setAdditive(render, GetParam());
    render.render(1.);

    expectAlphasAtMostOne(alphas(render));
    expectColor(kWallColor, render.colorAt(1, 1));
    expectColor(alphaAtMostOne(kWallColor + kStackedAdds), render.colorAt(8, 8));
}

TEST_P(NatronUtilityPointsAdditiveAlpha, ManySamplesOfOverlappingPointsKeepAlphaAtMostOne)
{
    PointsRender render(std::string(kStackedPoints) + kEmitDisplayColor);

    setAdditive(render, GetParam());
    // A box one pixel wide keeps every sample of pixel (8, 8) inside it, so all of them meet the points.
    render.setSetting(kUtilitySettingPixelFilter, kUtilityFilterBox);
    render.setSetting(kUtilitySettingFilterWidth, 1.f);
    render.setSetting(kUtilitySettingPixelSamples, 4);
    render.render(1.);

    expectAlphasAtMostOne(alphas(render));
    EXPECT_NEAR(1.f, render.colorAt(8, 8)[3], 1e-4f);
    EXPECT_GT(render.colorAt(8, 8)[0], 1.f);
}

INSTANTIATE_TEST_CASE_P(EveryShape,
                        NatronUtilityPointsAdditiveAlpha,
                        ::testing::Values(kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel));

namespace {

std::uint32_t
idBits(float id)
{
    std::uint32_t bits = 0;

    std::memcpy(&bits, &id, sizeof(bits));

    return bits;
}

// The samples of one channel of pixel (x, y), nearest first.
std::vector<float>
deepValues(const HydraDeepBuffer& deep,
           const char* name,
           int x,
           int y)
{
    const int channel = deep.channelIndex(name);

    if (channel < 0) {
        ADD_FAILURE() << "no deep channel " << name;

        return std::vector<float>();
    }

    const float* values = deep.channel(channel, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));

    return std::vector<float>(values, values + deep.sampleCount(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y)));
}

// Two points 6 wide, one 5 units behind the other, over pixels 5 to 10 of rows 5 to 10. Their material has an ior of
// 1: at the fallback material's 1.5 a see-through point refracts, and a refracted ray is no longer the deep chain.
std::string
stackedPointsStage(const char* frontOpacity)
{
    return std::string("#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                       "def Points \"Dots\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                       "    point3f[] points = [(0, 0, 0), (0, 0, -5)]\n"
                       "    float[] widths = [6] (interpolation = \"constant\")\n"
                       "    float[] primvars:displayOpacity = [")
        + frontOpacity + R"(, 0.5] (interpolation = "vertex")
    rel material:binding = </SeeThrough>
}
def Material "SeeThrough" {
    token outputs:surface.connect = </SeeThrough/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        float inputs:ior = 1
        float inputs:opacity.connect = </SeeThrough/Opacity.outputs:result>
        token outputs:surface
    }
    def Shader "Opacity" {
        uniform token info:id = "UsdPrimvarReader_float"
        string inputs:varname = "displayOpacity"
        float outputs:result
    }
}
)";
}

// 4 units a frame, with nothing but its velocities to say so.
const char* const kVelocitiesOnlyPoint = "    point3f[] points.timeSamples = { 1: [(-2, 0, 0)] }\n"
                                         "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0)] }\n"
                                         "    float[] widths = [6] (interpolation = \"constant\")\n";

} // anon namespace

TEST(NatronUtilityPointsAovs, OpaquePointsFillTheDataAovsAndCryptomatte)
{
    const TfToken primvar("primvars:displayColor");
    const TfToken crypto("CryptoObject00");

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(pointsStage("    point3f[] points = [(-4, 0, 0), (4, 0, 2)]\n"
                                        "    float[] widths = [4] (interpolation = \"constant\")\n"
                                        "    color3f[] primvars:displayColor = [(0.5, 0.25, 0.125), (0.25, 0.5, 1)] (interpolation = \"vertex\")\n"));

        render.setSetting(kUtilitySettingPointShape, shape);
        render.setAovs({ HdAovTokens->primId, HdAovTokens->instanceId, TfToken("P"), primvar, crypto });
        render.render(1.);

        const int primId = render.primIdAt(4, 8);

        EXPECT_GE(primId, 0);
        EXPECT_EQ(primId, render.primIdAt(12, 8));
        EXPECT_EQ(-1, render.primIdAt(8, 8));
        EXPECT_EQ(-1, render.pixelAt<std::int32_t>(HdAovTokens->instanceId, 8, 8));

        const bool sphere = shape == std::string(kUtilityPointShapeSphere);
        const GfVec3f left = render.pixelAt<GfVec3f>(TfToken("P"), 4, 8);
        const GfVec3f right = render.pixelAt<GfVec3f>(TfToken("P"), 12, 8);

        // A disc lies at its point's centre; a sphere's surface is up to its radius nearer.
        const double rise = sphere ? std::sqrt(4. - 0.5) : 0.;

        EXPECT_NEAR(rise, left[2], 1e-3);
        EXPECT_NEAR(2. + rise, right[2], 1e-3);
        EXPECT_NEAR(-3.5, left[0], 1e-3);
        EXPECT_NEAR(4.5, right[0], 1e-3);

        const GfVec3f leftColor = render.pixelAt<GfVec3f>(primvar, 4, 8);
        const GfVec3f rightColor = render.pixelAt<GfVec3f>(primvar, 12, 8);

        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(GfVec3f(0.5f, 0.25f, 0.125f)[c], leftColor[c], 1e-4f) << "channel " << c;
            EXPECT_NEAR(GfVec3f(0.25f, 0.5f, 1.f)[c], rightColor[c], 1e-4f) << "channel " << c;
        }

        const GfVec4f ids = render.pixelAt<GfVec4f>(crypto, 4, 8);

        EXPECT_EQ(utilityCryptomatteHash(kDots), idBits(ids[0]));
        EXPECT_FLOAT_EQ(1.f, ids[1]);
        EXPECT_EQ(GfVec4f(0.f), render.pixelAt<GfVec4f>(crypto, 8, 8));
    }
}

TEST(NatronUtilityPointsAovs, AdditivePointsLeaveTheDataAovsAndCryptomatteClear)
{
    const TfToken primvar("primvars:displayColor");
    const TfToken crypto("CryptoObject00");

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
        SCOPED_TRACE(shape);

        PointsRender render(kOverlappingPoints);

        setAdditive(render, shape);
        render.setAovs({ HdAovTokens->primId, HdAovTokens->instanceId, TfToken("N"), primvar, crypto });
        render.render(1.);

        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                SCOPED_TRACE("pixel " + std::to_string(x) + ", " + std::to_string(y));
                EXPECT_EQ(-1, render.primIdAt(x, y));
                EXPECT_EQ(-1, render.pixelAt<std::int32_t>(HdAovTokens->instanceId, x, y));
                EXPECT_EQ(GfVec3f(0.f), render.pixelAt<GfVec3f>(TfToken("N"), x, y));
                EXPECT_EQ(GfVec3f(0.f), render.pixelAt<GfVec3f>(primvar, x, y));
                EXPECT_EQ(GfVec4f(0.f), render.pixelAt<GfVec4f>(crypto, x, y));
            }
        }
    }
}

TEST(NatronUtilityPointsAovs, EachCopyOfAnInstancedPointsPrimHasAnInstanceIdOfItsOwn)
{
    PointsRender render(R"(#usda 1.0
def PointInstancer "Copies" {
    int[] protoIndices = [0, 0]
    point3f[] positions = [(-4, 0, 0), (4, 0, 0)]
    rel prototypes = </Copies/Dots>
    def Points "Dots" {
        point3f[] points = [(0, 0, 0)]
        float[] widths = [4] (interpolation = "constant")
    }
}
)");

    render.setAovs({ HdAovTokens->primId, HdAovTokens->instanceId });
    render.render(1.);

    EXPECT_GE(render.primIdAt(4, 8), 0);
    EXPECT_EQ(render.primIdAt(4, 8), render.primIdAt(11, 8));

    const int left = render.pixelAt<std::int32_t>(HdAovTokens->instanceId, 4, 8);
    const int right = render.pixelAt<std::int32_t>(HdAovTokens->instanceId, 11, 8);

    EXPECT_GE(left, 0);
    EXPECT_GE(right, 0);
    EXPECT_NE(left, right);
}

TEST(NatronUtilityPointsDeep, TranslucentDiscsAreASampleEach)
{
    PointsRender render(stackedPointsStage("0.5"));

    // A deep camera ray goes on through a see-through surface as a bounce, which a depth of 0 leaves out.
    render.setSetting(kUtilitySettingMaxRayDepth, 8);
    render.setAovs({ TfToken("deep") });
    render.render(1.);

    const HydraDeepBuffer deep = render.deep();

    ASSERT_TRUE(deep.valid()) << deep.invalidReason();

    const std::vector<float> z = deepValues(deep, "Z", 8, 8);
    const std::vector<float> alpha = deepValues(deep, "A", 8, 8);

    ASSERT_EQ(std::size_t(2), z.size());
    EXPECT_NEAR(30.f, z[0], 0.01f);
    EXPECT_NEAR(35.f, z[1], 0.01f);
    EXPECT_NEAR(0.5f, alpha[0], 1e-3f);
    EXPECT_NEAR(0.5f, alpha[1], 1e-3f);
    EXPECT_EQ(0u, deep.sampleCount(1, 1));
}

TEST(NatronUtilityPointsDeep, AnOpaquePointHidesWhatIsBehindIt)
{
    PointsRender render(stackedPointsStage("1"));

    render.setSetting(kUtilitySettingMaxRayDepth, 8);
    render.setAovs({ TfToken("deep") });
    render.render(1.);

    const HydraDeepBuffer deep = render.deep();

    ASSERT_TRUE(deep.valid()) << deep.invalidReason();

    const std::vector<float> z = deepValues(deep, "Z", 8, 8);

    ASSERT_EQ(std::size_t(1), z.size());
    EXPECT_NEAR(30.f, z[0], 0.01f);
    EXPECT_NEAR(1.f, deepValues(deep, "A", 8, 8)[0], 1e-3f);
}

TEST(NatronUtilityPointsDeep, AdditivePointsAreNotInTheDeep)
{
    PointsRender render(stackedPointsStage("0.5"));

    setAdditive(render, kUtilityPointShapeDisc);
    render.setAovs({ TfToken("deep") });
    render.render(1.);

    EXPECT_GT(render.colorAt(8, 8)[3], 0.f);

    const HydraDeepBuffer deep = render.deep();

    ASSERT_TRUE(deep.valid()) << deep.invalidReason();
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            EXPECT_EQ(0u, deep.sampleCount(x, y)) << "pixel " << x << ", " << y;
        }
    }
}

TEST(NatronUtilityPointsMotion, AVelocitiesOnlyPrimHasItsMotionVectors)
{
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(pointsStage(kVelocitiesOnlyPoint), GfVec2d(0., 0.1));

        render.setSetting(kUtilitySettingPointShape, shape);
        render.setAovs({ TfToken("motionFwd") });
        render.render(1.);

        // The vectors are in pixels a frame, however short the shutter.
        const GfVec2f motion = render.pixelAt<GfVec2f>(TfToken("motionFwd"), 6, 8);

        EXPECT_NEAR(4.f, motion[0], 0.02f);
        EXPECT_NEAR(0.f, motion[1], 0.02f);
        EXPECT_EQ(GfVec2f(0.f), render.pixelAt<GfVec2f>(TfToken("motionFwd"), 14, 8));
    }
}

TEST(NatronUtilityPointsMotion, AVelocitiesOnlyPrimSmearsOverTheShutter)
{
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(pointsStage(kVelocitiesOnlyPoint), GfVec2d(0., 1.));

        render.setSetting(kUtilitySettingPointShape, shape);
        render.setSetting(kUtilitySettingPixelFilter, kUtilityFilterBox);
        render.setSetting(kUtilitySettingPixelSamples, 32);
        render.render(1.);

        // Half the chord of the 3-unit circle, averaged over the row from its middle to 1 unit up.
        const double halfChord = 2.94;

        for (int x = 0; x < kSize; ++x) {
            const double fromStart = x + 0.5 - kHalfSize + 2.;
            const double open = std::max(0., (fromStart - halfChord) / 4.);
            const double close = std::min(1., (fromStart + halfChord) / 4.);

            EXPECT_NEAR(std::max(0., close - open), render.colorAt(x, 8)[3], 0.08) << "pixel " << x;
        }
        // At any one time of the shutter the point covers its own area.
        EXPECT_NEAR(9. * 3.14159265, sumOf(alphas(render)), 0.5);
    }
}

namespace {

// A light travelling along -x, a wall facing it and the camera alike over the window's left half, and a point 4.4
// wide whose shadow on the wall the camera sees as a disc as wide, centred at (-4, 0.5).
const char* const kSideLitPoint = R"(#usda 1.0
def Points "Dots" {
    point3f[] points = [(3, 0.5, -2)]
    float[] widths = [4.4] (interpolation = "constant")
}
def Mesh "Wall" {
    point3f[] points = [(-8, -8, 2), (0, -8, -6), (0, 8, -6), (-8, 8, 2)]
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
}
def DistantLight "Sun" {
    float inputs:angle = 0
    float inputs:intensity = 3
    float xformOp:rotateY = 90
    uniform token[] xformOpOrder = ["xformOp:rotateY"]
}
)";

struct PerspectiveDot {
    GfVec3d centre;
    double radius;
    GfVec3f color;
};

// At varied depths off the axis of the perspective camera, with no pixel's ray near an edge. The fourth lies
// behind the camera; the near plane cuts the last.
const PerspectiveDot kPerspectiveDots[] = {
    { GfVec3d(-8.6, 6.2, -4.), 2.545, GfVec3f(1.f, 0.5f, 0.25f) },
    { GfVec3d(5.1, -4.3, 1.), 1.535, GfVec3f(0.25f, 1.f, 0.5f) },
    { GfVec3d(0.7, 0.5, -12.), 4.8, GfVec3f(0.5f, 0.25f, 1.f) },
    { GfVec3d(0.5, 0.5, 11.), 1.14, GfVec3f(1.f, 0.f, 0.f) },
    { GfVec3d(2.2, 1.9, 6.4), 2.05, GfVec3f(0.125f, 0.25f, 0.375f) },
};

std::string
perspectiveStage()
{
    std::string points;
    std::string widths;
    std::string colors;

    for (const PerspectiveDot& dot : kPerspectiveDots) {
        const char* separator = points.empty() ? "" : ", ";
        char text[96];

        std::snprintf(text, sizeof(text), "%s(%g, %g, %g)", separator, dot.centre[0], dot.centre[1], dot.centre[2]);
        points += text;
        std::snprintf(text, sizeof(text), "%s%g", separator, 2. * dot.radius);
        widths += text;
        std::snprintf(text, sizeof(text), "%s(%g, %g, %g)", separator, static_cast<double>(dot.color[0]), static_cast<double>(dot.color[1]), static_cast<double>(dot.color[2]));
        colors += text;
    }

    return std::string("#usda 1.0\ndef Points \"Dots\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n") + "    point3f[] points = [" + points
        + "]\n    float[] widths = [" + widths + "] (interpolation = \"vertex\")\n    color3f[] primvars:displayColor = [" + colors
        + "] (interpolation = \"vertex\")\n    rel material:binding = </EmitDisplayColor>\n}\n" + kEmitDisplayColor;
}

// What the ray through the middle of pixel (x, y) of the perspective camera meets of the dots.
struct PerspectiveHits {
    int count = 0;
    GfVec4f sum = GfVec4f(0.f);
    // Of the disc whose hit is nearest the camera.
    double distance = 0.;
    GfVec3f color = GfVec3f(0.f);
    GfVec3f normal = GfVec3f(0.f);
};

PerspectiveHits
perspectiveHitsAt(int x,
                  int y)
{
    const GfVec3d towards((x + 0.5 - kHalfSize) / kHalfSize, (y + 0.5 - kHalfSize) / kHalfSize, -1.);
    const GfVec3d direction = towards.GetNormalized();
    const GfVec3d origin = GfVec3d(0., 0., kPerspectiveCameraZ) + kNear * towards;
    PerspectiveHits hits;

    for (const PerspectiveDot& dot : kPerspectiveDots) {
        const double t = GfDot(dot.centre - origin, direction);

        if (t < 0. || (dot.centre - origin - t * direction).GetLength() > dot.radius) {
            continue;
        }
        const double distance = kNear + t / towards.GetLength();

        if (hits.count == 0 || distance < hits.distance) {
            hits.distance = distance;
            hits.color = dot.color;
            hits.normal = GfVec3f(-direction);
        }
        ++hits.count;
        hits.sum += GfVec4f(dot.color[0], dot.color[1], dot.color[2], 1.f);
    }

    return hits;
}

} // anon namespace

// Whatever its shape, a point shows a ray its outline around the ray, and a disc the ray at its centre's distance.
TEST(NatronUtilityPointsPerspective, DiscsAndSpheresFaceEachRay)
{
    PointsRender render(perspectiveStage());

    render.setPerspective();
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            render.render(1.);

            const bool additive = blend == std::string(kUtilityPointBlendAdditive);
            const bool disc = shape == std::string(kUtilityPointShapeDisc);

            for (int y = 0; y < kSize; ++y) {
                for (int x = 0; x < kSize; ++x) {
                    SCOPED_TRACE("pixel " + std::to_string(x) + ", " + std::to_string(y));

                    const PerspectiveHits hits = perspectiveHitsAt(x, y);

                    if (additive) {
                        expectColor(alphaAtMostOne(hits.sum), render.colorAt(x, y));
                        continue;
                    }
                    EXPECT_EQ(hits.count > 0, render.coveredAt(x, y));
                    if (disc && hits.count > 0 && render.coveredAt(x, y)) {
                        expectColor(GfVec4f(hits.color[0], hits.color[1], hits.color[2], 1.f), render.colorAt(x, y));
                        expectShadedNormal(hits.normal, render.normalAt(x, y));
                        EXPECT_NEAR(hits.distance, render.distanceAt(x, y), 1e-2);
                    }
                }
            }
        }
    }
}

TEST(NatronUtilityPointsPerspective, PixelPointsProjectThroughTheCamera)
{
    PointsRender render(perspectiveStage());

    render.setPerspective();
    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        SCOPED_TRACE(blend);
        render.setSetting(kUtilitySettingPointBlend, blend);
        render.render(1.);

        // The point behind the camera and the one the window's edge leaves out draw nowhere.
        EXPECT_NEAR(3., sumOf(alphas(render)), 1e-4);
        expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(2, 12));
        expectColor(GfVec4f(0.25f, 1.f, 0.5f, 1.f), render.colorAt(13, 3));
        expectColor(GfVec4f(0.5f, 0.25f, 1.f, 1.f), render.colorAt(8, 8));
    }
}

TEST(NatronUtilityPointsShadows, OnlyOpaqueDiscsAndSpheresCastThem)
{
    PointsRender render(kSideLitPoint);

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            render.render(1.);

            const bool casts = blend == std::string(kUtilityPointBlendOpaque) && shape != std::string(kUtilityPointShapePixel);
            const float lit = render.colorAt(1, 1)[1];

            EXPECT_GT(lit, 0.f);
            for (int y = 0; y < kSize; ++y) {
                for (int x = 0; x < kSize / 2; ++x) {
                    SCOPED_TRACE("pixel " + std::to_string(x) + ", " + std::to_string(y));

                    const double fromCentreX = x + 0.5 - kHalfSize + 4.;
                    const double fromCentreY = y + 0.5 - kHalfSize - 0.5;

                    // A disc facing the camera instead would be edge-on to the light.
                    if (casts && fromCentreX * fromCentreX + fromCentreY * fromCentreY < 2.2 * 2.2) {
                        EXPECT_LT(render.colorAt(x, y)[1], 0.5f * lit);
                    } else {
                        EXPECT_NEAR(lit, render.colorAt(x, y)[1], 1e-3f);
                    }
                }
            }
        }
    }
}

namespace {

// Lit from the right and in front. The point on pixel (8, 8) lies in the shadow of the one in front of it on its way
// to the light, while the one on pixel (3, 8) has nothing between it and the light.
const char* const kFrontLitPoints = R"(#usda 1.0
def Points "Dots" {
    point3f[] points = [(0.5, 0.5, 0), (4.5, 0.5, 4), (-4.5, 0.5, 0)]
    float[] widths = [2.5] (interpolation = "constant")
}
def DistantLight "Sun" {
    float inputs:angle = 0
    float inputs:intensity = 3
    float xformOp:rotateY = 45
    uniform token[] xformOpOrder = ["xformOp:rotateY"]
}
)";

} // anon namespace

TEST(NatronUtilityPointsShadows, APointIsInTheShadowOfOthersButNotItsOwn)
{
    PointsRender render(kFrontLitPoints);

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);
        render.setSetting(kUtilitySettingPointShape, shape);
        render.render(1.);

        const float lit = render.colorAt(3, 8)[1];

        EXPECT_GT(lit, 0.f);
        EXPECT_LT(render.colorAt(8, 8)[1], 0.5f * lit);
    }
}

namespace {

// One point 4.5 wide centred on pixel (8, 8) among points whose widths are no size to draw.
const char* const kPointsOfOddWidths = "    point3f[] points = [(0.5, 0.5, 0), (-5.5, 0.5, 0), (4.5, 3.5, 0), (-3.5, -5.5, 0), (5.5, -4.5, 0)]\n"
                                       "    float[] widths = [4.5, 0, -4, inf, nan] (interpolation = \"vertex\")\n";

} // anon namespace

TEST(NatronUtilityPointsWidths, AWidthThatIsNoSizeDrawsNoDiscOrSphere)
{
    PointsRender render(pointsStage(kPointsOfOddWidths));

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);
        render.setSetting(kUtilitySettingPointShape, shape);
        render.render(1.);

        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                EXPECT_EQ((x - 8) * (x - 8) + (y - 8) * (y - 8) < 2.25 * 2.25, render.coveredAt(x, y)) << "pixel " << x << ", " << y;
            }
        }
    }
}

TEST(NatronUtilityPointsWidths, APixelPointOfNoWidthStillDraws)
{
    PointsRender render(pointsStage(kPointsOfOddWidths));

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.render(1.);

    EXPECT_TRUE(render.coveredAt(8, 8));
    EXPECT_TRUE(render.coveredAt(2, 8));
    EXPECT_TRUE(render.coveredAt(12, 11));
}

TEST(NatronUtilityPointsMotion, PointsWhoseCountChangesInsideTheShutterHoldStill)
{
    PointsRender render(pointsStage("    point3f[] points.timeSamples = { 1: [(0.5, 0.5, 0)], 2: [(5.5, 0.5, 0), (-4.5, 0.5, 0)] }\n"
                                    "    float[] widths = [1] (interpolation = \"constant\")\n"),
                        GfVec2d(0., 1.));

    render.render(1.);

    EXPECT_TRUE(render.geometry(kDots).pointSteps.empty());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            EXPECT_FLOAT_EQ(x == 8 && y == 8 ? 1.f : 0.f, render.colorAt(x, y)[3]) << "pixel " << x << ", " << y;
        }
    }
}

// Set NATRON_UTILITY_POINTS_BENCH to run: a million points, in each shape and blend, on each renderer there is.
TEST(NatronUtilityPointsBench, BenchAMillionPoints)
{
    if (!std::getenv("NATRON_UTILITY_POINTS_BENCH")) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_POINTS_BENCH to run the bench\n");

        return;
    }

    struct Renderer {
        const char* device;
        const char* mode;
    };

    const int size = 256;
    const int across = 1000;
    std::vector<Renderer> renderers(1, Renderer { kUtilityDeviceCpu, kUtilityRenderModeRay });
    std::string points;

#ifdef NATRON_HAVE_GPU
    const UtilityGpuRuntime runtime;

    if (runtime.unavailable.empty() && runtime.missingSupport().empty()) {
        renderers.push_back(Renderer { kUtilityDeviceGpu, kUtilityRenderModeRay });
        if (runtime.missingRasterSupport().empty()) {
            renderers.push_back(Renderer { kUtilityDeviceGpu, kUtilityRenderModeRaster });
        }
    }
#endif

    points.reserve(static_cast<std::size_t>(across * across) * 28);
    for (int i = 0; i < across * across; ++i) {
        const double x = -kHalfSize + 2. * kHalfSize * (i % across) / across;
        const double y = -kHalfSize + 2. * kHalfSize * (i / across) / across;
        char point[64];

        std::snprintf(point, sizeof(point), "%s(%.3f,%.3f,%.3f)", i > 0 ? "," : "", x, y, 0.01 * (i % 97));
        points += point;
    }

    PointsRender render(pointsStage("    point3f[] points = [" + points + "]\n    float[] widths = [0.05] (interpolation = \"constant\")\n"));
    const auto seconds = [&render]() {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        render.render(1.);

        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };

    render.setSize(size);
    // Composing the stage and syncing the prims would otherwise fall to the first line of the table.
    render.render(1.);
    for (const Renderer& renderer : renderers) {
        render.setSetting(kUtilitySettingDevice, renderer.device);
        render.setSetting(kUtilitySettingRenderMode, renderer.mode);
        for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
            for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
                render.setSetting(kUtilitySettingPointShape, shape);
                render.setSetting(kUtilitySettingPointBlend, blend);
                render.setCameraX(0.);

                const double first = seconds();

                render.setCameraX(0.1);

                const double redraw = seconds();

                EXPECT_GT(render.colorAt(size / 2, size / 2)[3], 0.f);
                std::printf("[   BENCH  ] %d points at %d x %d, %s %s, %s %s: first %.3f s, redraw %.3f s\n", across * across, size, size, renderer.device, renderer.mode, blend, shape, first, redraw);
            }
        }
    }
}

#ifdef NATRON_HAVE_GPU
namespace {

// Draws on a GPU context that the suite's tests share, so that the kernels compile once.
class NatronUtilityPointsGpu : public gputest::SkippableTest {
protected:
    static void SetUpTestCase()
    {
        _runtime.reset(new UtilityGpuRuntime);
    }

    static void TearDownTestCase()
    {
        _runtime.reset();
    }

    void SetUp() override
    {
        GPUTEST_DEVICE_OR_SKIP_TEST(_runtime->unavailable.empty(), _runtime->unavailable);

        const std::string missing = _runtime->missingSupport();

        GPUTEST_DEVICE_OR_SKIP_TEST(missing.empty(), missing);
    }

    static const UtilityGpuRuntime& runtime()
    {
        return *_runtime;
    }

private:
    static std::unique_ptr<UtilityGpuRuntime> _runtime;
};

std::unique_ptr<UtilityGpuRuntime> NatronUtilityPointsGpu::_runtime;

class NatronUtilityPointsRaster : public NatronUtilityPointsGpu {
protected:
    void SetUp() override
    {
        NatronUtilityPointsGpu::SetUp();
        if (!runtime().unavailable.empty() || !runtime().missingSupport().empty()) {
            return;
        }

        const std::string missing = runtime().missingRasterSupport();

        GPUTEST_DEVICE_OR_SKIP_TEST(missing.empty(), missing);
    }
};

struct PointPixel {
    GfVec4f color = GfVec4f(0.f);
    double distance = 0.;
    int primId = -1;
    GfVec3f normal = GfVec3f(0.f);
};

// Has the render draw samplesPerSide squared samples that count alike of each pixel, all inside it.
void
setEvenSamples(PointsRender& render,
               int samplesPerSide)
{
    render.setSetting(kUtilitySettingPixelFilter, kUtilityFilterBox);
    render.setSetting(kUtilitySettingFilterWidth, 1.f);
    render.setSetting(kUtilitySettingPixelSamples, samplesPerSide);
    render.setSetting(kUtilitySettingRasterSamples, samplesPerSide * samplesPerSide);
}

std::vector<PointPixel>
drawOn(PointsRender& render,
       const char* device)
{
    render.setSetting(kUtilitySettingDevice, device);
    render.render(1.);

    const std::string drawnOn = render.textStat(kUtilityStatDevice);

    EXPECT_EQ(0u, drawnOn.rfind(device == std::string(kUtilityDeviceGpu) ? "GPU" : "CPU", 0)) << drawnOn;
    EXPECT_EQ(std::string(), render.textStat(kUtilityStatWarning));

    std::vector<PointPixel> pixels;

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            PointPixel pixel;

            pixel.color = render.colorAt(x, y);
            pixel.distance = render.distanceAt(x, y);
            pixel.primId = render.primIdAt(x, y);
            pixel.normal = render.normalAt(x, y);
            pixels.push_back(pixel);
        }
    }

    return pixels;
}

void
expectSamePixels(const std::vector<PointPixel>& expected,
                 const std::vector<PointPixel>& drawn,
                 float tolerance,
                 double distanceTolerance)
{
    for (std::size_t i = 0; i < expected.size(); ++i) {
        SCOPED_TRACE("pixel " + std::to_string(i % kSize) + ", " + std::to_string(i / kSize));

        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[i].color[c], drawn[i].color[c], tolerance) << "channel " << c;
        }
        // Several samples' data may be taken from either of two that tie.
        if (tolerance <= 1e-3f) {
            EXPECT_NEAR(expected[i].distance, drawn[i].distance, distanceTolerance);
            EXPECT_EQ(expected[i].primId, drawn[i].primId);
            expectShadedNormal(expected[i].normal, drawn[i].normal);
        }
    }
}

double
alphaSum(const std::vector<PointPixel>& pixels)
{
    double sum = 0.;

    for (const PointPixel& pixel : pixels) {
        sum += pixel.color[3];
    }

    return sum;
}

// The window depth of the perspective camera resolves the distance less finely than the orthographic one's.
const double kDistanceTolerance = 1e-3;
const double kPerspectiveDistanceTolerance = 1e-2;

// Draws the render's stage on both devices, expects the same pixels but for their colours being within tolerance,
// and returns the CPU's.
std::vector<PointPixel>
expectGpuDrawsAsCpu(PointsRender& render,
                    float tolerance = 1e-4f,
                    double distanceTolerance = kDistanceTolerance)
{
    const std::vector<PointPixel> cpu = drawOn(render, kUtilityDeviceCpu);
    const std::vector<PointPixel> gpu = drawOn(render, kUtilityDeviceGpu);

    expectSamePixels(cpu, gpu, tolerance, distanceTolerance);

    return cpu;
}

// Draws the render's stage on the GPU in both modes, expects the same pixels but for their colours being within
// tolerance, and returns Ray mode's.
std::vector<PointPixel>
expectRasterDrawsAsRay(PointsRender& render,
                       float tolerance = 1e-4f,
                       double distanceTolerance = kDistanceTolerance)
{
    render.setSetting(kUtilitySettingRenderMode, kUtilityRenderModeRay);

    const std::vector<PointPixel> ray = drawOn(render, kUtilityDeviceGpu);

    render.setSetting(kUtilitySettingRenderMode, kUtilityRenderModeRaster);

    const std::vector<PointPixel> raster = drawOn(render, kUtilityDeviceGpu);

    expectSamePixels(ray, raster, tolerance, distanceTolerance);
    // Coverage that goes missing a little in every pixel is within a blur's tolerance.
    EXPECT_NEAR(alphaSum(ray), alphaSum(raster), 0.04 * alphaSum(ray));

    return ray;
}

std::size_t
paintedPixels(const std::vector<PointPixel>& pixels)
{
    std::size_t painted = 0;

    for (const PointPixel& pixel : pixels) {
        painted += pixel.color[3] > 0.f ? 1 : 0;
    }

    return painted;
}

// No pixel's centre lies on the edge of a point, where the devices may round differently.
const char* const kTwoPointsOffTheirEdges = R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(0.5, 0.5, 0), (-5.4, 0.6, 0)]
    float[] widths = [5.5, 2.5] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(1, 0.5, 0.25), (0.25, 1, 0.5)] (interpolation = "vertex")
    float[] primvars:displayOpacity = [0.75, 0.5] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)";

// 96 units a second at 24 frames a second: 4 pixels over the shutter.
std::string
movingPointStage(double opacity = 0.5)
{
    return pointsStage(std::string("    point3f[] points.timeSamples = { 1: [(-1.5, 0.5, 0)] }\n"
                                   "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0)] }\n"
                                   "    float[] widths = [2.5] (interpolation = \"constant\")\n"
                                   "    float[] primvars:displayOpacity = [")
                       + std::to_string(opacity) + "] (interpolation = \"constant\")\n");
}

} // anon namespace

// One render takes every mode in turn, so each also draws from the structures the one before it left.
GPU_TEST_F(NatronUtilityPointsGpu, EveryShapeAndBlendDrawsAsOnTheCpu)
{
    PointsRender render(std::string(kTwoPointsOffTheirEdges) + kEmitDisplayColor);

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);

            const std::size_t painted = paintedPixels(expectGpuDrawsAsCpu(render));

            if (shape == std::string(kUtilityPointShapePixel)) {
                EXPECT_EQ(2u, painted);
            } else {
                EXPECT_GT(painted, 20u);
            }
        }
    }
    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapeDisc);
    render.setSetting(kUtilitySettingPointBlend, kUtilityPointBlendOpaque);
    EXPECT_GT(paintedPixels(expectGpuDrawsAsCpu(render)), 20u);
}

GPU_TEST_F(NatronUtilityPointsGpu, EveryShapeAndBlendDrawsAsOnTheCpuInPerspective)
{
    PointsRender render(perspectiveStage());

    render.setPerspective();
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            EXPECT_GE(paintedPixels(expectGpuDrawsAsCpu(render, 1e-4f, kPerspectiveDistanceTolerance)), 3u);
        }
    }
}

GPU_TEST_F(NatronUtilityPointsGpu, OddWidthsDrawAsOnTheCpu)
{
    PointsRender render(pointsStage(kPointsOfOddWidths));

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);
        render.setSetting(kUtilitySettingPointShape, shape);
        EXPECT_EQ(21u, paintedPixels(expectGpuDrawsAsCpu(render)));
    }
}

// What changing Point Shape or Point Blend must leave alone: the prims' syncs and the scene made of them.
GPU_TEST_F(NatronUtilityPointsGpu, SwitchingTheShapeOfALiveRenderResyncsNothing)
{
    PointsRender render(std::string(kTwoPointsOffTheirEdges) + kEmitDisplayColor);
    const char* const kept[] = { kUtilityStatPrimSyncs, kUtilityStatTopologyBuilds, kUtilityStatPointUpdates, kUtilityStatColorUpdates, kUtilityStatSceneVersion };
    std::vector<std::size_t> before;

    drawOn(render, kUtilityDeviceGpu);
    for (const char* key : kept) {
        before.push_back(render.stat(key));
    }
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeSphere, kUtilityPointShapePixel, kUtilityPointShapeDisc }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            // Each switch but the last lands while the frame of the one before it may still be drawing.
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            render.sync(1.);
        }
    }
    EXPECT_GT(paintedPixels(drawOn(render, kUtilityDeviceGpu)), 20u);
    EXPECT_FALSE(render.coveredAt(8, 8));
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(before[i], render.stat(kept[i])) << kept[i];
    }
}

GPU_TEST_F(NatronUtilityPointsGpu, SurfacesHideAndBackThePointsAsOnTheCpu)
{
    const GfVec4f column = columnColor();
    const GfVec4f left(0.5f, 0.25f, 0.125f, 1.f);
    const GfVec4f right(0.25f, 0.5f, 1.f, 1.f);

    // The last point lies behind the column alone.
    PointsRender render(std::string(R"(#usda 1.0
def Points "Dots" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    point3f[] points = [(-0.5, 0.5, -3), (2.5, 0.5, -2), (0.5, 0.5, 0)]
    float[] widths = [5.5, 5.5, 1] (interpolation = "vertex")
    color3f[] primvars:displayColor = [(0.5, 0.25, 0.125), (0.25, 0.5, 1), (1, 1, 1)] (interpolation = "vertex")
    rel material:binding = </EmitDisplayColor>
}
)") + kWallBehind
                        + kColumnInFront + kEmitDisplayColor);

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);

            const std::vector<PointPixel> drawn = expectGpuDrawsAsCpu(render);
            const bool pixel = shape == std::string(kUtilityPointShapePixel);
            const GfVec4f behind = blend == std::string(kUtilityPointBlendAdditive) ? kWallColor : GfVec4f(0.f);
            const std::size_t row = 8 * kSize;

            expectColor(column, drawn[row + 8].color);
            expectColor(alphaAtMostOne(left + behind), drawn[row + (pixel ? 7 : 5)].color);
            expectColor(alphaAtMostOne(right + behind), drawn[row + (pixel ? 10 : 11)].color);
            expectColor(kWallColor, drawn[row + 1].color);
        }
    }
}

GPU_TEST_F(NatronUtilityPointsGpu, MovingPointsBlurAsOnTheCpu)
{
    PointsRender render(movingPointStage(), GfVec2d(0., 1.));
    const int samplesPerSide = 8;

    setEvenSamples(render, samplesPerSide);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            // One ray of a pixel, at a point's edge, may hit on one device alone.
            EXPECT_GE(paintedPixels(expectGpuDrawsAsCpu(render, 1.5f / (samplesPerSide * samplesPerSide))), 4u);
        }
    }
}

GPU_TEST_F(NatronUtilityPointsGpu, OpaquePointsCastShadowsAsOnTheCpu)
{
    // The light comes from the right, so the point's shadow falls 5 pixels to the left of it on the wall.
    PointsRender render(R"(#usda 1.0
def Points "Dots" {
    point3f[] points = [(0.5, 0.5, 0)]
    float[] widths = [2.5] (interpolation = "constant")
}
def Mesh "Wall" {
    point3f[] points = [(-8, -8, -5), (8, -8, -5), (8, 8, -5), (-8, 8, -5)]
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
}
def DistantLight "Sun" {
    float inputs:angle = 0
    float inputs:intensity = 3
    float xformOp:rotateY = 45
    uniform token[] xformOpOrder = ["xformOp:rotateY"]
}
)");
    const std::size_t shadowed = 8 * kSize + 3;
    const std::size_t lit = 8 * kSize + 13;

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapeSphere);

    const std::vector<PointPixel> opaque = expectGpuDrawsAsCpu(render, 1e-3f);

    EXPECT_LT(opaque[shadowed].color[1], 0.5f * opaque[lit].color[1]);

    render.setSetting(kUtilitySettingPointBlend, kUtilityPointBlendAdditive);

    const std::vector<PointPixel> additive = expectGpuDrawsAsCpu(render, 1e-3f);

    EXPECT_NEAR(additive[lit].color[1], additive[shadowed].color[1], 1e-3f);
}

GPU_TEST_F(NatronUtilityPointsGpu, APointIsInTheShadowOfOthersButNotItsOwnAsOnTheCpu)
{
    PointsRender render(kFrontLitPoints);

    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);
        render.setSetting(kUtilitySettingPointShape, shape);

        const std::vector<PointPixel> pixels = expectGpuDrawsAsCpu(render, 1e-3f);
        const float lit = pixels[8 * kSize + 3].color[1];

        EXPECT_GT(lit, 0.f);
        EXPECT_LT(pixels[8 * kSize + 8].color[1], 0.5f * lit);
    }
}

GPU_TEST_F(NatronUtilityPointsRaster, RasterModeDrawsEveryShapeAndBlendAsRayMode)
{
    PointsRender render(std::string(kTwoPointsOffTheirEdges) + kEmitDisplayColor);

    render.setSetting(kUtilitySettingRasterSamples, 1);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);

            const std::size_t painted = paintedPixels(expectRasterDrawsAsRay(render));

            if (shape == std::string(kUtilityPointShapePixel)) {
                EXPECT_EQ(2u, painted);
            } else {
                EXPECT_GT(painted, 20u);
            }
        }
    }
}

GPU_TEST_F(NatronUtilityPointsRaster, RasterModeDrawsEveryShapeAndBlendAsRayModeInPerspective)
{
    PointsRender render(perspectiveStage());

    render.setPerspective();
    render.setSetting(kUtilitySettingRasterSamples, 1);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            EXPECT_GE(paintedPixels(expectRasterDrawsAsRay(render, 1e-4f, kPerspectiveDistanceTolerance)), 3u);
        }
    }
}

GPU_TEST_F(NatronUtilityPointsRaster, RasterModeDrawsNoDiscOfAnOddWidth)
{
    PointsRender render(pointsStage(kPointsOfOddWidths));

    render.setSetting(kUtilitySettingRasterSamples, 1);
    EXPECT_EQ(21u, paintedPixels(expectRasterDrawsAsRay(render)));
}

GPU_TEST_F(NatronUtilityPointsRaster, RasterModeHidesAndBacksThePointsAsRayMode)
{
    PointsRender render(std::string(kOverlappingPoints) + kWallBehind + kColumnInFront + kEmitDisplayColor);

    render.setSetting(kUtilitySettingRasterSamples, 1);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            expectRasterDrawsAsRay(render);
        }
    }
}

GPU_TEST_F(NatronUtilityPointsRaster, RasterModeBlursMovingPointsAsRayMode)
{
    // Opaque, as a difference in coverage shows in proportion to the opacity.
    PointsRender render(movingPointStage(1.), GfVec2d(0., 1.));

    setEvenSamples(render, 16);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            // The modes take their samples at other times and places.
            EXPECT_GE(paintedPixels(expectRasterDrawsAsRay(render, 0.06f)), 4u);
        }
    }
}
namespace {

void
expectPixelAlphasAtMostOne(const std::vector<PointPixel>& pixels)
{
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        EXPECT_LE(pixels[i].color[3], 1.f) << "pixel " << i % kSize << ", " << i / kSize;
    }
}

} // anon namespace

GPU_TEST_F(NatronUtilityPointsGpu, OverlappingAdditivePointsKeepAlphaAtMostOneAsOnTheCpu)
{
    PointsRender render(std::string(kStackedPoints) + kWallBehind + kEmitDisplayColor);

    setEvenSamples(render, 2);
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
        SCOPED_TRACE(shape);
        setAdditive(render, shape);

        const std::vector<PointPixel> cpu = drawOn(render, kUtilityDeviceCpu);
        const std::vector<PointPixel> gpu = drawOn(render, kUtilityDeviceGpu);

        expectSamePixels(cpu, gpu, 1e-4f, kDistanceTolerance);
        expectPixelAlphasAtMostOne(gpu);
        EXPECT_GT(gpu[8 * kSize + 8].color[0], 1.f);
    }
}

GPU_TEST_F(NatronUtilityPointsRaster, OverlappingAdditivePointsKeepAlphaAtMostOneInRasterMode)
{
    PointsRender render(std::string(kStackedPoints) + kWallBehind + kEmitDisplayColor);

    setEvenSamples(render, 2);
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
        SCOPED_TRACE(shape);
        setAdditive(render, shape);
        render.setSetting(kUtilitySettingRenderMode, kUtilityRenderModeRaster);

        const std::vector<PointPixel> raster = drawOn(render, kUtilityDeviceGpu);

        expectPixelAlphasAtMostOne(raster);
        // Raster passes jitter elsewhere in the pixel than Ray mode's samples, so only pixels the points cover
        // whole draw alike in both modes.
        expectColor(alphaAtMostOne(kWallColor + kStackedAdds), raster[8 * kSize + 8].color);
    }
}

#endif // NATRON_HAVE_GPU
