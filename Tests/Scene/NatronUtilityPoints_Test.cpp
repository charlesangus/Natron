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

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/EmbreeTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

// One world unit is one pixel.
constexpr int kSize = 16;
constexpr double kHalfSize = 8.;
constexpr double kCameraZ = 30.;
constexpr double kNear = 1.;
constexpr double kFar = 100.;

// The engine the node drives the delegate with, opened up so a test can read the scene its prims synced.
class PointsEngine : public UsdImagingGLEngine {
public:
    explicit PointsEngine(const Parameters& parameters)
        : UsdImagingGLEngine(parameters)
    {
    }

    UtilityScene* scene() const
    {
        HdRenderIndex* index = _GetRenderIndex();
        UtilityRenderDelegate* delegate = index ? dynamic_cast<UtilityRenderDelegate*>(index->GetRenderDelegate()) : nullptr;

        return delegate ? static_cast<UtilityRenderParam*>(delegate->GetRenderParam())->scene() : nullptr;
    }
};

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

            _engine.reset(new PointsEngine(parameters));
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
        UtilityScene* scene = _engine->scene();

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

    std::string sceneWarning() const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), kUtilityStatSceneWarning, VtDefault = std::string());
    }

    std::size_t stat(const char* key) const
    {
        return VtDictionaryGet<std::size_t>(_engine->GetRenderStats(), key, VtDefault = std::size_t(0));
    }

private:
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

    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<PointsEngine, EngineLifecycle::Deleter<PointsEngine>> _engine;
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
    EXPECT_EQ(std::string(), render.sceneWarning());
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
    EXPECT_EQ(std::string(), render.sceneWarning());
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

    const std::string warning = render.sceneWarning();

    EXPECT_NE(std::string::npos, warning.find(kDots)) << warning;
    EXPECT_NE(std::string::npos, warning.find("widths")) << warning;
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

    const std::string warning = render.sceneWarning();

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
