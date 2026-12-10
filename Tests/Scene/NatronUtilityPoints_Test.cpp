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
#include "Gpu/GpuTestSelector.h"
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

            _engine.reset(new UsdImagingGLEngine(parameters));
            // The engine builds its delegate in its constructor, so it is the last one made.
            _delegate = UtilityRenderDelegate::lastLive();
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

    // The distance from the camera's plane along its axis, from the window depth of the orthographic camera.
    double distanceAt(int x,
                      int y) const
    {
        return kNear + pixelAt<float>(HdAovTokens->depth, x, y) * (kFar - kNear);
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
        const T value = pixels[y * kSize + x];

        buffer->Unmap();

        return value;
    }

private:
    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
    UtilityRenderDelegate* _delegate = nullptr;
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

// One ray along -z from z = 5 through (x, y) at a shutter time.
struct PointRay {
    float x = 0.f;
    float y = 0.f;
    float tMin = 0.f;
    float time = 0.5f;
};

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
    std::vector<float> tMin(count), tMax(count, 100.f), time(count);

    for (std::size_t r = 0; r < count; ++r) {
        originX[r] = rays[r].x;
        originY[r] = rays[r].y;
        tMin[r] = rays[r].tMin;
        time[r] = rays[r].time;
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

// The row holding every covered pixel, or -1 when they lie on more than one or there are none.
int
coveredRow(const PointsRender& render)
{
    int row = -1;

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            if (render.coveredAt(x, y)) {
                if (row >= 0 && row != y) {
                    return -1;
                }
                row = y;
            }
        }
    }

    return row;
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
    PointsRender render(std::string(kTwoShadedPoints) + kEmitDisplayColor);

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.render(1.);

    const int row = coveredRow(render);

    ASSERT_GE(row, 0);

    int covered = 0;

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            covered += render.coveredAt(x, y) ? 1 : 0;
        }
    }
    EXPECT_EQ(2, covered);
    EXPECT_TRUE(render.coveredAt(8, row));
    EXPECT_TRUE(render.coveredAt(2, row));
    EXPECT_NEAR(kCameraZ, render.distanceAt(8, row), 1e-3);
    EXPECT_NEAR(kCameraZ, render.distanceAt(2, row), 1e-3);
    EXPECT_GE(render.primIdAt(8, row), 0);
    expectColor(GfVec4f(1.f, 0.5f, 0.25f, 1.f), render.colorAt(8, row));
    expectColor(GfVec4f(0.25f, 1.f, 0.5f, 1.f), render.colorAt(2, row));
    expectShadedNormal(GfVec3f(0.f, 0.f, 1.f), render.normalAt(8, row));
}

TEST(NatronUtilityPointsPixel, ASurfaceInFrontHidesAPixelPoint)
{
    PointsRender render(std::string(kTwoShadedPoints) + kEmitDisplayColor + kColumnInFront);

    render.setSetting(kUtilitySettingPointShape, kUtilityPointShapePixel);
    render.render(1.);

    int row = -1;

    for (int y = 0; y < kSize; ++y) {
        if (render.coveredAt(2, y)) {
            EXPECT_EQ(-1, row);
            row = y;
        }
    }
    ASSERT_GE(row, 0);
    EXPECT_NEAR(kCameraZ, render.distanceAt(2, row), 1e-3);
    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(8, row), 1e-3);
    EXPECT_NE(render.primIdAt(2, row), render.primIdAt(8, row));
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
    int row = -1;

    for (int y = 0; y < kSize; ++y) {
        if (alpha[static_cast<std::size_t>(y) * kSize + 10] > 0.f) {
            EXPECT_EQ(-1, row);
            row = y;
        }
    }
    ASSERT_GE(row, 0);

    const float* line = alpha.data() + static_cast<std::size_t>(row) * kSize;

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

TEST(NatronUtilityPointsAdditive, OverlappingPointsSumUnlitWithTheirAlphaUnclamped)
{
    for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere }) {
        SCOPED_TRACE(shape);

        PointsRender render(kOverlappingPoints);

        setAdditive(render, shape);
        render.render(1.);

        expectColor(kFirstAdds, render.colorAt(5, 8));
        expectColor(kFirstAdds + kSecondAdds, render.colorAt(8, 8));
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
        expectColor(kWallColor + kFirstAdds + kSecondAdds, render.colorAt(8, 8));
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
    int row = -1;

    {
        PointsRender render(dots);

        setAdditive(render, kUtilityPointShapePixel);
        render.render(1.);

        const std::vector<float> alpha = alphas(render);

        for (int y = 0; y < kSize; ++y) {
            if (alpha[static_cast<std::size_t>(y) * kSize + 8] > 0.f) {
                EXPECT_EQ(-1, row);
                row = y;
            }
        }
        ASSERT_GE(row, 0);
        EXPECT_NEAR(2.25, sumOf(alpha), 1e-4);
        expectColor(GfVec4f(0.5f, 0.75f, 1.f, 2.25f), render.colorAt(8, row));
        EXPECT_FALSE(render.coveredAt(8, row));
        EXPECT_EQ(-1, render.primIdAt(8, row));
    }

    const GfVec4f column = columnColor();
    PointsRender render(dots + kColumnInFront);

    setAdditive(render, kUtilityPointShapePixel);
    render.render(1.);

    expectColor(column + GfVec4f(0.f, 0.f, 1.f, 1.f), render.colorAt(8, row));
    EXPECT_NEAR(kCameraZ - 1., render.distanceAt(8, row), 1e-3);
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
    expectColor(kFirstAdds + kSecondAdds, render.colorAt(8, 8));
}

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

// Two points 6 wide, one 5 units behind the other, over pixels 5 to 10 of rows 5 to 10.
std::string
stackedPointsStage(const char* frontOpacity)
{
    return pointsStage(std::string("    point3f[] points = [(0, 0, 0), (0, 0, -5)]\n"
                                   "    float[] widths = [6] (interpolation = \"constant\")\n"
                                   "    float[] primvars:displayOpacity = [")
                       + frontOpacity + ", 0.5] (interpolation = \"vertex\")\n");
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
        EXPECT_NEAR(sphere ? std::sqrt(4. - 0.5) : 0., left[2], sphere ? 0.5 : 1e-3);
        EXPECT_NEAR(2. + (sphere ? std::sqrt(4. - 0.5) : 0.), right[2], sphere ? 0.5 : 1e-3);
        EXPECT_NEAR(-3.5, left[0], 0.51);
        EXPECT_NEAR(4.5, right[0], 0.51);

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

// Set NATRON_UTILITY_POINTS_BENCH to run: a million points, in each shape and blend.
TEST(NatronUtilityPointsBench, BenchAMillionPoints)
{
    if (!std::getenv("NATRON_UTILITY_POINTS_BENCH")) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_POINTS_BENCH to run the bench\n");

        return;
    }
    const int across = 1000;
    std::string points;

    points.reserve(static_cast<std::size_t>(across * across) * 28);
    for (int i = 0; i < across * across; ++i) {
        const double x = -kHalfSize + 2. * kHalfSize * (i % across) / across;
        const double y = -kHalfSize + 2. * kHalfSize * (i / across) / across;
        char point[64];

        std::snprintf(point, sizeof(point), "%s(%.3f,%.3f,%.3f)", i > 0 ? "," : "", x, y, 0.01 * (i % 97));
        points += point;
    }

    PointsRender render(pointsStage("    point3f[] points = [" + points + "]\n    float[] widths = [0.05] (interpolation = \"constant\")\n"));

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);

            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

            render.render(1.);

            const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

            std::printf("[   BENCH  ] %d points, %s %s: %.3f s\n", across * across, blend, shape, total);
        }
    }
}

#ifdef NATRON_HAVE_GPU
namespace {

// Puts a GPU context, on the test's device, where the delegate looks for one, and the old one back after.
class PointsGpuRuntime {
public:
    PointsGpuRuntime()
    {
        GpuContextOptions options;
        std::shared_ptr<std::string> logged = std::make_shared<std::string>();

        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        options.infoLog = [logged](const std::string& line) {
            *logged = line;
        };

        std::unique_ptr<GpuContext> own(new GpuContext(options));

        if (!own->waitForInit(std::chrono::seconds(60)) || !own->isAvailable()) {
            unavailable = logged->empty() ? std::string("the GPU context did not come up") : *logged;

            return;
        }
        _saved = appPTR->swapGpuContextForTests(std::move(own));
        _swapped = true;
    }

    ~PointsGpuRuntime()
    {
        if (_swapped) {
            appPTR->swapGpuContextForTests(std::move(_saved));
        }
    }

    std::string missingSupport() const
    {
        return WavefrontGpu::missingSupport(*appPTR->getGpuContext()->runtime());
    }

    std::string missingRasterSupport() const
    {
        return WavefrontGpu::missingRasterSupport(appPTR->getGpuContext()->runtime()->device().info());
    }

    std::string unavailable;

private:
    std::unique_ptr<GpuContext> _saved;
    bool _swapped = false;
};

class NatronUtilityPointsGpu : public ::testing::Test {
protected:
    void SetUp() OVERRIDE
    {
        _runtime.reset(new PointsGpuRuntime);
        GPUTEST_DEVICE_OR_SKIP(_runtime->unavailable.empty(), _runtime->unavailable);

        const std::string missing = _runtime->missingSupport();

        if (!missing.empty()) {
            GPUTEST_SKIP() << missing;
        }
        _ready = true;
    }

    bool ready() const
    {
        return _ready;
    }

    std::string missingRasterSupport() const
    {
        return _runtime->missingRasterSupport();
    }

private:
    bool _ready = false;
    std::unique_ptr<PointsGpuRuntime> _runtime;
};

struct PointPixel {
    GfVec4f color = GfVec4f(0.f);
    double distance = 0.;
    int primId = -1;
    GfVec3f normal = GfVec3f(0.f);
};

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
                 float tolerance)
{
    for (std::size_t i = 0; i < expected.size(); ++i) {
        SCOPED_TRACE("pixel " + std::to_string(i % kSize) + ", " + std::to_string(i / kSize));

        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[i].color[c], drawn[i].color[c], tolerance) << "channel " << c;
        }
        // Several samples' data may be taken from either of two that tie.
        if (tolerance <= 1e-3f) {
            EXPECT_NEAR(expected[i].distance, drawn[i].distance, 1e-3);
            EXPECT_EQ(expected[i].primId, drawn[i].primId);
            expectShadedNormal(expected[i].normal, drawn[i].normal);
        }
    }
}

// Draws the render's stage on both devices, expects the same pixels but for their colours being within tolerance,
// and returns the CPU's.
std::vector<PointPixel>
expectGpuDrawsAsCpu(PointsRender& render,
                    float tolerance = 1e-4f)
{
    const std::vector<PointPixel> cpu = drawOn(render, kUtilityDeviceCpu);
    const std::vector<PointPixel> gpu = drawOn(render, kUtilityDeviceGpu);

    expectSamePixels(cpu, gpu, tolerance);

    return cpu;
}

// Draws the render's stage on the GPU in both modes, expects the same pixels but for their colours being within
// tolerance, and returns Ray mode's. samplesPerSide squared samples are drawn of each pixel.
std::vector<PointPixel>
expectRasterDrawsAsRay(PointsRender& render,
                       int samplesPerSide = 1,
                       float tolerance = 1e-4f)
{
    render.setSetting(kUtilitySettingPixelSamples, samplesPerSide);
    render.setSetting(kUtilitySettingRasterSamples, samplesPerSide * samplesPerSide);
    render.setSetting(kUtilitySettingRenderMode, kUtilityRenderModeRay);

    const std::vector<PointPixel> ray = drawOn(render, kUtilityDeviceGpu);

    render.setSetting(kUtilitySettingRenderMode, kUtilityRenderModeRaster);
    expectSamePixels(ray, drawOn(render, kUtilityDeviceGpu), tolerance);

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
movingPointStage()
{
    return pointsStage("    point3f[] points.timeSamples = { 1: [(-1.5, 0.5, 0)] }\n"
                       "    vector3f[] velocities.timeSamples = { 1: [(96, 0, 0)] }\n"
                       "    float[] widths = [2.5] (interpolation = \"constant\")\n"
                       "    float[] primvars:displayOpacity = [0.5] (interpolation = \"constant\")\n");
}

} // anon namespace

// One render takes every mode in turn, so each also draws from the structures the one before it left.
TEST_F(NatronUtilityPointsGpu, EveryShapeAndBlendDrawsAsOnTheCpu)
{
    if (!ready()) {
        return;
    }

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

// What changing Point Shape or Point Blend must leave alone: the prims' syncs and the scene made of them.
TEST_F(NatronUtilityPointsGpu, SwitchingTheShapeOfALiveRenderResyncsNothing)
{
    if (!ready()) {
        return;
    }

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

TEST_F(NatronUtilityPointsGpu, SurfacesHideAndBackThePointsAsOnTheCpu)
{
    if (!ready()) {
        return;
    }

    PointsRender render(std::string(kOverlappingPoints) + kWallBehind + kColumnInFront + kEmitDisplayColor);

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            expectGpuDrawsAsCpu(render);
        }
    }
}

TEST_F(NatronUtilityPointsGpu, MovingPointsBlurAsOnTheCpu)
{
    if (!ready()) {
        return;
    }

    PointsRender render(movingPointStage(), GfVec2d(0., 1.));
    const int samples = 32;

    render.setSetting(kUtilitySettingPixelSamples, samples);
    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            // A ray at a point's edge may hit on one device alone.
            EXPECT_GE(paintedPixels(expectGpuDrawsAsCpu(render, 1.5f / samples)), 4u);
        }
    }
}

TEST_F(NatronUtilityPointsGpu, OpaquePointsCastShadowsAsOnTheCpu)
{
    if (!ready()) {
        return;
    }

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

TEST_F(NatronUtilityPointsGpu, RasterModeDrawsEveryShapeAndBlendAsRayMode)
{
    if (!ready()) {
        return;
    }
    if (!missingRasterSupport().empty()) {
        GPUTEST_SKIP() << missingRasterSupport();
    }

    PointsRender render(std::string(kTwoPointsOffTheirEdges) + kEmitDisplayColor);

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

TEST_F(NatronUtilityPointsGpu, RasterModeHidesAndBacksThePointsAsRayMode)
{
    if (!ready()) {
        return;
    }
    if (!missingRasterSupport().empty()) {
        GPUTEST_SKIP() << missingRasterSupport();
    }

    PointsRender render(std::string(kOverlappingPoints) + kWallBehind + kColumnInFront + kEmitDisplayColor);

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            expectRasterDrawsAsRay(render);
        }
    }
}

TEST_F(NatronUtilityPointsGpu, RasterModeBlursMovingPointsAsRayMode)
{
    if (!ready()) {
        return;
    }
    if (!missingRasterSupport().empty()) {
        GPUTEST_SKIP() << missingRasterSupport();
    }

    PointsRender render(movingPointStage(), GfVec2d(0., 1.));

    for (const char* blend : { kUtilityPointBlendOpaque, kUtilityPointBlendAdditive }) {
        for (const char* shape : { kUtilityPointShapeDisc, kUtilityPointShapeSphere, kUtilityPointShapePixel }) {
            SCOPED_TRACE(std::string(shape) + " " + blend);
            render.setSetting(kUtilitySettingPointShape, shape);
            render.setSetting(kUtilitySettingPointBlend, blend);
            // The modes take their samples at other times and places.
            EXPECT_GE(paintedPixels(expectRasterDrawsAsRay(render, 12, 0.1f)), 4u);
        }
    }
}
#endif // NATRON_HAVE_GPU
