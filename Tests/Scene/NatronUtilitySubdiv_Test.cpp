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
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/pxOsd/meshTopology.h>
#include <pxr/imaging/pxOsd/subdivTags.h>
#include <pxr/imaging/pxOsd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityCamera.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const VtIntArray kCubeCounts = { 4, 4, 4, 4, 4, 4 };
const VtIntArray kCubeIndices = { 0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4 };
const VtVec3fArray kCubePoints = { GfVec3f(-1, -1, 1), GfVec3f(1, -1, 1), GfVec3f(-1, 1, 1), GfVec3f(1, 1, 1),
                                   GfVec3f(-1, 1, -1), GfVec3f(1, 1, -1), GfVec3f(-1, -1, -1), GfVec3f(1, -1, -1) };

const char* const kCubeGeometry = R"(
    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
    int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]
    point3f[] points = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)]
)";

// Catmull-Clark triangles of the cube: six quads, four per quad per level, two triangles each.
std::size_t
cubeTriangles(int level)
{
    return level == 0 ? 12 : 12 * static_cast<std::size_t>(std::pow(4., level));
}

PxOsdMeshTopology
cube(const TfToken& scheme,
     const PxOsdSubdivTags& tags = PxOsdSubdivTags(),
     const VtIntArray& holes = VtIntArray())
{
    return PxOsdMeshTopology(scheme, PxOsdOpenSubdivTokens->rightHanded, kCubeCounts, kCubeIndices, holes, tags);
}

UtilitySubdivSurfacesPtr
surfacesOf(const PxOsdMeshTopology& topology,
           const std::vector<VtIntArray>& faceVarying = std::vector<VtIntArray>())
{
    std::string error;
    UtilitySubdivSurfacesPtr surfaces = UtilitySubdivSurfaces::get(topology, faceVarying, &error);

    EXPECT_TRUE(surfaces != nullptr) << error;

    return surfaces;
}

UtilitySubdivTessellationPtr
diceAt(const UtilitySubdivSurfacesPtr& surfaces,
       const std::vector<int>& edgeRates)
{
    std::string error;
    UtilitySubdivSurfaces::Outcome outcome = UtilitySubdivSurfaces::Outcome::Failed;
    UtilitySubdivTessellationPtr tessellation = UtilitySubdivTessellation::make(surfaces, edgeRates, std::vector<int>(), UtilitySubdivSurfaces::StopCheck(), &outcome, &error);

    EXPECT_TRUE(tessellation != nullptr) << error;

    return tessellation;
}

// Every edge of the topology diced into 2^level segments.
UtilitySubdivTessellationPtr
dice(const PxOsdMeshTopology& topology,
     int level,
     const std::vector<VtIntArray>& faceVarying = std::vector<VtIntArray>())
{
    std::string error;
    const UtilitySubdivSurfacesPtr surfaces = UtilitySubdivSurfaces::get(topology, faceVarying, &error);

    EXPECT_TRUE(surfaces != nullptr) << error;
    if (!surfaces) {
        return UtilitySubdivTessellationPtr();
    }

    return diceAt(surfaces, std::vector<int>(surfaces->edgeCount(), 1 << level));
}

// The dicing's estimate of every edge of the topology diced into 2^level segments.
std::size_t
estimateAt(const PxOsdMeshTopology& topology,
           int level)
{
    std::string error;
    const UtilitySubdivSurfacesPtr surfaces = UtilitySubdivSurfaces::get(topology, std::vector<VtIntArray>(), &error);

    EXPECT_TRUE(surfaces != nullptr) << error;
    if (!surfaces) {
        return 0;
    }

    return UtilityDicing::estimateTriangles(surfaces->dicingTopology(), std::vector<int>(surfaces->edgeCount(), 1 << level));
}

// Whether the triangles close a surface: no triangle repeats a point and every edge between two
// points is used by exactly two triangles, so no crack or T-junction opens anywhere.
bool
watertight(const VtVec3iArray& triangles)
{
    std::map<std::pair<int, int>, int> uses;

    for (const GfVec3i& t : triangles) {
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) {
            return false;
        }
        for (int corner = 0; corner < 3; ++corner) {
            const int a = t[corner];
            const int b = t[(corner + 1) % 3];

            ++uses[std::make_pair(std::min(a, b), std::max(a, b))];
        }
    }

    return !uses.empty() && std::all_of(uses.begin(), uses.end(), [](const std::pair<const std::pair<int, int>, int>& use) { return use.second == 2; });
}

// For a closed cage around the origin: unit limit normals pointing out, and triangles wound to face them.
void
expectOutward(const UtilitySubdivTessellation& tessellation,
              const VtVec3fArray& coarse)
{
    VtVec3fArray points;
    VtVec3fArray normals;

    tessellation.evaluate(coarse, &points, &normals);
    ASSERT_EQ(tessellation.refinedPointCount(), points.size());
    ASSERT_EQ(points.size(), normals.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        EXPECT_NEAR(1.f, normals[i].GetLength(), 1e-4f);
        EXPECT_GT(GfDot(points[i], normals[i]), 0.f) << "point " << i;
    }
    for (const GfVec3i& t : tessellation.triangles()) {
        const GfVec3f facing = GfCross(points[t[1]] - points[t[0]], points[t[2]] - points[t[0]]);

        EXPECT_GT(GfDot(facing, normals[t[0]]), 0.f);
    }
}

const VtVec3fArray kTetrahedronPoints = { GfVec3f(1, 1, 1), GfVec3f(-1, -1, 1), GfVec3f(-1, 1, -1), GfVec3f(1, -1, -1) };

PxOsdMeshTopology
tetrahedron()
{
    return PxOsdMeshTopology(PxOsdOpenSubdivTokens->loop, PxOsdOpenSubdivTokens->rightHanded, VtIntArray { 3, 3, 3, 3 }, VtIntArray { 0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3 });
}

// A grid whose surfaces take longer to build than the stop tests wait before stopping.
const int kSlowGrid = 1024;

const std::size_t kDefaultCacheBudget = std::size_t(1) << 30;
// Room for the slow grid's surfaces.
const std::size_t kRoomyCacheBudget = std::size_t(16) << 30;

// Holds the surface cache to a budget while it lives.
class CacheBudget {
public:
    explicit CacheBudget(std::size_t bytes)
    {
        UtilitySubdivSurfaces::setCacheBudget(bytes);
    }

    ~CacheBudget()
    {
        UtilitySubdivSurfaces::setCacheBudget(kDefaultCacheBudget);
    }
};

bool
near(const GfVec3f& a,
     const GfVec3f& b,
     float tolerance = 1e-5f)
{
    return (a - b).GetLength() < tolerance;
}

std::string
cubeAt(const char* name,
       const std::string& attributes)
{
    return std::string("def Mesh \"") + name + "\" {" + kCubeGeometry + attributes + "}\n";
}

const double kCameraZ = 30.;
const double kFieldOfView = 45.;

// The stage through the engine the node drives the delegate with, at a chosen image size.
class SubdivRender {
public:
    SubdivRender(const std::string& usda,
                 int size = 16)
        : _size(size)
    {
        RenderDelegates::list();
        _layer = SdfLayer::CreateAnonymous(".usda");
        EXPECT_TRUE(_layer->ImportFromString(usda));
        stage = UsdStage::Open(_layer);

        UsdImagingGLEngine::Parameters parameters;

        parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
        parameters.gpuEnabled = false;
        {
            const EngineLifecycle::Section section;

            _engine.reset(new UsdImagingGLEngine(parameters));
        }
        _engine->SetEnablePresentation(false);
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color }));
        // Direct lighting only, which the expected values are worked out for.
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
        // Ray draws the pixels these tests read; Raster is the delegate's default.
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(kUtilityRenderModeRay)));
    }

    void setSetting(const char* key,
                    int value)
    {
        _engine->SetRendererSetting(TfToken(key), VtValue(value));
    }

    void setSetting(const char* key,
                    const VtValue& value)
    {
        _engine->SetRendererSetting(TfToken(key), value);
    }

    // The stage's time the engine renders at, which a shutter interval is measured from.
    void setFrame(double frame)
    {
        _frame = UsdTimeCode(frame);
    }

    // Subdivides the meshes, dicing every edge into its length over rate segments, measured in the mesh's
    // own units, up to 2^maxLevel.
    void setObjectDicing(float rate,
                         int maxLevel = kUtilityDefaultMaxSubdivisionLevel)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(true));
        _engine->SetRendererSetting(TfToken(kUtilitySettingAdaptiveSpace), VtValue(TfToken(kUtilityAdaptiveSpaceObject)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDicingRate), VtValue(rate));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxSubdivisionLevel), VtValue(maxLevel));
    }

    // Subdivides the meshes, dicing every edge into its length on the image over rate pixels.
    void setPixelDicing(float rate)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(true));
        _engine->SetRendererSetting(TfToken(kUtilitySettingAdaptiveSpace), VtValue(TfToken(kUtilityAdaptiveSpacePixel)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDicingRate), VtValue(rate));
    }

    void setSubdivisionSurfaces(bool on)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(on));
    }

    // The viewer's complexity, which the engine turns into the refine level of every prim's repr.
    void setComplexity(float complexity)
    {
        _complexity = complexity;
    }

    void addPrimIdAov()
    {
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color, HdAovTokens->primId }));
    }

    // Every edge diced into 2^level segments: a rate finer than any edge here, capped at level. Level 0
    // renders the cage.
    void setLevel(int level)
    {
        if (level == 0) {
            _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivisionSurfaces), VtValue(false));
        } else {
            setObjectDicing(1e-4f, level);
        }
    }

    void setDevice(const char* device)
    {
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(device)));
    }

    // The first GPU frame in a process compiles the wavefront kernels, which on a loaded software
    // Vulkan device has taken longer than 30 s.
    void render()
    {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

        renderOnce();
        while (!_engine->IsConverged() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            renderOnce();
        }
        EXPECT_TRUE(_engine->IsConverged());
    }

    std::size_t stat(const char* key) const
    {
        return VtDictionaryGet<std::size_t>(_engine->GetRenderStats(), key, VtDefault = std::size_t(0));
    }

    // Stops the delegate, from any thread, as an abort does.
    bool stop()
    {
        return _engine->StopRenderer();
    }

    void restart()
    {
        EXPECT_TRUE(_engine->RestartRenderer());
    }

    bool isConverged() const
    {
        return _engine->IsConverged();
    }

    std::string warning() const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), kUtilityStatWarning, VtDefault = std::string());
    }

    std::string device() const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), kUtilityStatDevice, VtDefault = std::string());
    }

    std::vector<GfVec4f> pixels() const
    {
        std::vector<GfVec4f> all;

        for (int y = 0; y < _size; ++y) {
            for (int x = 0; x < _size; ++x) {
                all.push_back(colorAt(x, y));
            }
        }

        return all;
    }

    GfVec4f colorAt(int x,
                    int y) const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);

        if (!buffer) {
            ADD_FAILURE() << "no color buffer";

            return GfVec4f(0.f);
        }
        const GfVec4f* pixels = static_cast<const GfVec4f*>(buffer->Map());
        const GfVec4f color = pixels[y * _size + x];

        buffer->Unmap();

        return color;
    }

    int primIdAt(int x,
                 int y) const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->primId);

        if (!buffer) {
            ADD_FAILURE() << "no primId buffer";

            return -1;
        }
        EXPECT_EQ(sizeof(std::int32_t), HdDataSizeOfFormat(buffer->GetFormat()));

        const std::int32_t* ids = static_cast<const std::int32_t*>(buffer->Map());
        const int id = ids[y * _size + x];

        buffer->Unmap();

        return id;
    }

    float alphaAt(int x,
                  int y) const
    {
        return colorAt(x, y)[3];
    }

    void movePoint(const char* path,
                   int point,
                   const GfVec3f& position)
    {
        const UsdGeomMesh mesh(stage->GetPrimAtPath(SdfPath(path)));
        VtVec3fArray points;

        ASSERT_TRUE(mesh.GetPointsAttr().Get(&points));
        points[point] = position;
        ASSERT_TRUE(mesh.GetPointsAttr().Set(points));
    }

    void renderOnce()
    {
        GfFrustum camera;

        camera.SetPerspective(kFieldOfView, 1., 0.1, 1000.);
        camera.SetPosition(GfVec3d(0., 0., kCameraZ));
        _engine->SetRenderBufferSize(GfVec2i(_size, _size));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), _size, _size)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        params.complexity = _complexity;
        params.frame = _frame;
        _engine->Render(stage->GetPseudoRoot(), params);
    }

    UsdStageRefPtr stage;

private:
    int _size;
    float _complexity = 1.f;
    UsdTimeCode _frame = UsdImagingGLRenderParams().frame;
    SdfLayerRefPtr _layer;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
};

// A sphere cage of radius about the origin, its poles on the view axis so the silhouette runs along
// the equator.
void
defineSphereCage(const UsdStageRefPtr& stage,
                 double radius,
                 int segments,
                 int rings)
{
    VtVec3fArray points;
    VtIntArray counts;
    VtIntArray indices;
    const auto ringPoint = [segments](int ring, int segment) { return 1 + (ring - 1) * segments + segment % segments; };

    points.push_back(GfVec3f(0.f, 0.f, static_cast<float>(radius)));
    for (int ring = 1; ring < rings; ++ring) {
        const double theta = M_PI * ring / rings;

        for (int segment = 0; segment < segments; ++segment) {
            const double phi = 2. * M_PI * segment / segments;

            points.push_back(GfVec3f(static_cast<float>(radius * std::sin(theta) * std::cos(phi)),
                                     static_cast<float>(radius * std::sin(theta) * std::sin(phi)),
                                     static_cast<float>(radius * std::cos(theta))));
        }
    }
    points.push_back(GfVec3f(0.f, 0.f, static_cast<float>(-radius)));

    const int south = static_cast<int>(points.size()) - 1;

    for (int segment = 0; segment < segments; ++segment) {
        counts.push_back(3);
        indices.push_back(0);
        indices.push_back(ringPoint(1, segment));
        indices.push_back(ringPoint(1, segment + 1));
    }
    for (int ring = 1; ring + 1 < rings; ++ring) {
        for (int segment = 0; segment < segments; ++segment) {
            counts.push_back(4);
            indices.push_back(ringPoint(ring, segment));
            indices.push_back(ringPoint(ring + 1, segment));
            indices.push_back(ringPoint(ring + 1, segment + 1));
            indices.push_back(ringPoint(ring, segment + 1));
        }
    }
    for (int segment = 0; segment < segments; ++segment) {
        counts.push_back(3);
        indices.push_back(south);
        indices.push_back(ringPoint(rings - 1, segment + 1));
        indices.push_back(ringPoint(rings - 1, segment));
    }

    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Sphere"));

    mesh.CreatePointsAttr(VtValue(points));
    mesh.CreateFaceVertexCountsAttr(VtValue(counts));
    mesh.CreateFaceVertexIndicesAttr(VtValue(indices));
    mesh.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->catmullClark));
}

// A Catmull-Clark grid of n by n quads, its points row by row.
PxOsdMeshTopology
gridTopology(int n)
{
    VtIntArray counts(n * n, 4);
    VtIntArray indices;

    indices.reserve(n * n * 4);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int corner = y * (n + 1) + x;

            indices.push_back(corner);
            indices.push_back(corner + 1);
            indices.push_back(corner + n + 2);
            indices.push_back(corner + n + 1);
        }
    }

    return PxOsdMeshTopology(PxOsdOpenSubdivTokens->catmullClark, PxOsdOpenSubdivTokens->rightHanded, counts, indices);
}

// The grid topology of n, 20 units wide and facing the camera.
void
defineGridCage(const UsdStageRefPtr& stage,
               int n)
{
    const PxOsdMeshTopology topology = gridTopology(n);
    VtVec3fArray points;

    points.reserve((n + 1) * (n + 1));
    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            points.push_back(GfVec3f(-10.f + 20.f * x / n, -10.f + 20.f * y / n, 0.f));
        }
    }

    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Grid"));

    mesh.CreatePointsAttr(VtValue(points));
    mesh.CreateFaceVertexCountsAttr(VtValue(topology.GetFaceVertexCounts()));
    mesh.CreateFaceVertexIndicesAttr(VtValue(topology.GetFaceVertexIndices()));
    mesh.CreateSubdivisionSchemeAttr(VtValue(UsdGeomTokens->catmullClark));
}

const int kRampWidth = 256;

// Grey rising from 0 at the left edge to 1 at the right, as many rows as needed for a 2D texture.
bool
writeRampTexture(const std::string& path)
{
    const int height = 4;
    std::vector<unsigned char> bytes;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < kRampWidth; ++x) {
            const unsigned char value = static_cast<unsigned char>(x * 255 / (kRampWidth - 1));

            bytes.push_back(value);
            bytes.push_back(value);
            bytes.push_back(value);
            bytes.push_back(255);
        }
    }

    HioImage::StorageSpec spec;

    spec.width = kRampWidth;
    spec.height = height;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// Two quads wider than the frame, side by side across its centre, emitting the ramp at path through
// an unindexed face-varying st: two UV islands that meet at u = 0.5 along the shared edge, so the
// edge is a UV seam with the same value on both sides of it.
std::string
rampSeamCage(const std::string& path,
             const TfToken& rule)
{
    return std::string("#usda 1.0\n"
                       "def Material \"Tex\" {\n"
                       "    token outputs:surface.connect = </Tex/Surface.outputs:surface>\n"
                       "    def Shader \"Surface\" {\n"
                       "        uniform token info:id = \"UsdPreviewSurface\"\n"
                       "        color3f inputs:diffuseColor = (0, 0, 0)\n"
                       "        color3f inputs:emissiveColor.connect = </Tex/Image.outputs:rgb>\n"
                       "        token outputs:surface\n"
                       "    }\n"
                       "    def Shader \"Image\" {\n"
                       "        uniform token info:id = \"UsdUVTexture\"\n"
                       "        asset inputs:file = @")
        + path + "@\n"
                 "        token inputs:sourceColorSpace = \"raw\"\n"
                 "        token inputs:wrapS = \"clamp\"\n"
                 "        token inputs:wrapT = \"clamp\"\n"
                 "        float2 inputs:st.connect = </Tex/St.outputs:result>\n"
                 "        float3 outputs:rgb\n"
                 "    }\n"
                 "    def Shader \"St\" {\n"
                 "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                 "        string inputs:varname = \"st\"\n"
                 "        float2 outputs:result\n"
                 "    }\n"
                 "}\n"
                 "def Mesh \"Seam\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                 "    int[] faceVertexCounts = [4, 4]\n"
                 "    int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                 "    point3f[] points = [(-14, -14, 0), (0, -14, 0), (14, -14, 0), (-14, 14, 0), (0, 14, 0), (14, 14, 0)]\n"
                 "    uniform token faceVaryingLinearInterpolation = \""
        + rule.GetString() + "\"\n"
                             "    texCoord2f[] primvars:st = [(0, 0), (0.5, 0), (0.5, 1), (0, 1), (0.5, 0), (1, 0), (1, 1), (0.5, 1)] "
                             "(interpolation = \"faceVarying\")\n"
                             "    rel material:binding = </Tex>\n"
                             "}\n";
}

const int kCheckerSize = 1024;

// Black and white texels alternating, so that any coarser level of the image is a flat grey.
bool
writeCheckerTexture(const std::string& path)
{
    std::vector<unsigned char> bytes;

    bytes.reserve(std::size_t(kCheckerSize) * kCheckerSize * 4);
    for (int y = 0; y < kCheckerSize; ++y) {
        for (int x = 0; x < kCheckerSize; ++x) {
            const unsigned char value = ((x + y) & 1) ? 255 : 0;

            bytes.insert(bytes.end(), { value, value, value, 255 });
        }
    }

    HioImage::StorageSpec spec;

    spec.width = kCheckerSize;
    spec.height = kCheckerSize;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// A quad wider than the frame emitting the image at path, its st spanning extent of the image on each
// axis: at 0.05, the frame sees under one texel of the full-size image per pixel, so only that level is read.
std::string
checkerCard(const std::string& path,
            double extent)
{
    const std::string e = std::to_string(extent);

    return std::string("#usda 1.0\n"
                       "def Material \"Tex\" {\n"
                       "    token outputs:surface.connect = </Tex/Surface.outputs:surface>\n"
                       "    def Shader \"Surface\" {\n"
                       "        uniform token info:id = \"UsdPreviewSurface\"\n"
                       "        color3f inputs:diffuseColor = (0, 0, 0)\n"
                       "        color3f inputs:emissiveColor.connect = </Tex/Image.outputs:rgb>\n"
                       "        token outputs:surface\n"
                       "    }\n"
                       "    def Shader \"Image\" {\n"
                       "        uniform token info:id = \"UsdUVTexture\"\n"
                       "        asset inputs:file = @")
        + path + "@\n"
                 "        token inputs:sourceColorSpace = \"raw\"\n"
                 "        float2 inputs:st.connect = </Tex/St.outputs:result>\n"
                 "        float3 outputs:rgb\n"
                 "    }\n"
                 "    def Shader \"St\" {\n"
                 "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                 "        string inputs:varname = \"st\"\n"
                 "        float2 outputs:result\n"
                 "    }\n"
                 "}\n"
                 "def Mesh \"Card\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                 "    int[] faceVertexCounts = [4]\n"
                 "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                 "    point3f[] points = [(-14, -14, 0), (14, -14, 0), (14, 14, 0), (-14, 14, 0)]\n"
                 "    uniform token subdivisionScheme = \"none\"\n"
                 "    texCoord2f[] primvars:st = [(0, 0), ("
        + e + ", 0), (" + e + ", " + e + "), (0, " + e + ")] (interpolation = \"vertex\")\n"
                                                         "    rel material:binding = </Tex>\n"
                                                         "}\n";
}

// Pure diffuse white under a distant light of intensity pi along -Z, so that a pixel's value is the
// cosine between its shading normal and the view axis.
const char* const kLitWhite = R"(
def Material "White" {
    token outputs:surface.connect = </White/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor = (1, 1, 1)
        int inputs:useSpecularWorkflow = 1
        color3f inputs:specularColor = (0, 0, 0)
        token outputs:surface
    }
}
def DistantLight "Sun" {
    float inputs:angle = 0
    float inputs:intensity = 3.14159265
}
)";

void
bindWhite(const UsdStageRefPtr& stage,
          const char* path)
{
    UsdPrim prim = stage->GetPrimAtPath(SdfPath(path));

    prim.AddAppliedSchema(TfToken("MaterialBindingAPI"));
    prim.CreateRelationship(TfToken("material:binding")).SetTargets({ SdfPath("/White") });
}

const int kShadedSize = 64;

// The largest red step between horizontal or vertical neighbours, both fully covered and within
// fraction of the frame's half-width of its centre.
float
largestStep(const std::vector<GfVec4f>& pixels,
            double fraction)
{
    const double reach = fraction * kShadedSize / 2.;
    float largest = 0.f;

    for (int y = 0; y < kShadedSize; ++y) {
        for (int x = 0; x < kShadedSize; ++x) {
            const GfVec4f& here = pixels[y * kShadedSize + x];
            const double dx = x + 0.5 - kShadedSize / 2.;
            const double dy = y + 0.5 - kShadedSize / 2.;

            if (here[3] < 0.999f || std::sqrt(dx * dx + dy * dy) > reach) {
                continue;
            }
            for (int step = 0; step < 2; ++step) {
                const int nx = x + (step == 0 ? 1 : 0);
                const int ny = y + (step == 1 ? 1 : 0);

                if (nx >= kShadedSize || ny >= kShadedSize) {
                    continue;
                }

                const GfVec4f& next = pixels[ny * kShadedSize + nx];

                if (next[3] >= 0.999f) {
                    largest = std::max(largest, std::fabs(here[0] - next[0]));
                }
            }
        }
    }

    return largest;
}

// A cube of side 16 facing the camera, each corner's normal pointing out along its diagonal through a
// face-varying primvar, as a cage would carry them to look rounded.
std::string
cornerNormalCube(const char* scheme)
{
    return std::string("#usda 1.0\n") + kLitWhite
        + "def Mesh \"Cube\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "    int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
          "    int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
          "    point3f[] points = [(-8, -8, 8), (8, -8, 8), (-8, 8, 8), (8, 8, 8), (-8, 8, -8), (8, 8, -8), (-8, -8, -8), (8, -8, -8)]\n"
          "    normal3f[] primvars:normals = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)] "
          "(interpolation = \"faceVarying\")\n"
          "    int[] primvars:normals:indices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
          "    uniform token subdivisionScheme = \""
        + scheme + "\"\n"
                   "    rel material:binding = </White>\n"
                   "}\n";
}

#ifdef NATRON_HAVE_GPU
// Holds the GPU's storage buffer range at bytes while it lives.
class StorageRangeCap {
public:
    explicit StorageRangeCap(std::uint64_t bytes)
    {
        gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(bytes);
    }

    ~StorageRangeCap()
    {
        gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
    }

    StorageRangeCap(const StorageRangeCap&) = delete;
    StorageRangeCap& operator=(const StorageRangeCap&) = delete;
};
#endif // NATRON_HAVE_GPU
} // anon namespace

// The cube diced at rate 2 has a point per corner, per edge and per face, all on the limit surface,
// which by the cube's symmetry puts every corner's point on a diagonal and every face's on an axis.
TEST(NatronUtilitySubdiv, ACubeAtRateTwoIsTwentyFourQuadsOnTheLimitSurface)
{
    const UtilitySubdivTessellationPtr tessellation = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 1);

    ASSERT_TRUE(tessellation != nullptr);
    EXPECT_EQ(48u, tessellation->triangles().size());
    EXPECT_EQ(26u, tessellation->refinedPointCount());

    VtVec3fArray points;
    VtVec3fArray normals;

    tessellation->evaluate(kCubePoints, &points, &normals);
    ASSERT_EQ(26u, points.size());

    int corners = 0;
    int faces = 0;

    for (const GfVec3f& p : points) {
        const float x = std::fabs(p[0]);
        const float y = std::fabs(p[1]);
        const float z = std::fabs(p[2]);

        corners += x > 0.1f && std::fabs(x - y) < 1e-5f && std::fabs(x - z) < 1e-5f;
        faces += (x < 1e-5f) + (y < 1e-5f) + (z < 1e-5f) == 2;
        EXPECT_LT(std::max({ x, y, z }), 1.f);
    }
    EXPECT_EQ(8, corners);
    EXPECT_EQ(6, faces);
    EXPECT_TRUE(watertight(tessellation->triangles()));
}

TEST(NatronUtilitySubdiv, LimitNormalsPointOutOfTheCubeAndAgreeWithTheWinding)
{
    const UtilitySubdivTessellationPtr tessellation = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 2);

    ASSERT_TRUE(tessellation != nullptr);
    expectOutward(*tessellation, kCubePoints);
}

// Each edge diced at its own rate, from 1 to 8 segments, still closes the cube: every point along an
// edge is shared by both faces beside it, so every triangle edge is used exactly twice.
TEST(NatronUtilitySubdiv, MixedEdgeRatesLeaveTheCubeWatertight)
{
    const UtilitySubdivSurfacesPtr surfaces = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    ASSERT_TRUE(surfaces != nullptr);
    ASSERT_EQ(12u, surfaces->edgeCount());

    std::vector<int> rates(surfaces->edgeCount());

    for (std::size_t e = 0; e < rates.size(); ++e) {
        rates[e] = 1 << (e % 4);
    }

    const UtilitySubdivTessellationPtr tessellation = diceAt(surfaces, rates);

    ASSERT_TRUE(tessellation != nullptr);
    EXPECT_TRUE(watertight(tessellation->triangles()));
    // Eight corners, then the points inside each edge.
    EXPECT_GE(tessellation->refinedPointCount(), 8u + (0 + 1 + 3 + 7) * 3u);
    expectOutward(*tessellation, kCubePoints);

    // A uniform rate of 1 is the cage's own faces, two triangles each.
    const UtilitySubdivTessellationPtr cage = diceAt(surfaces, std::vector<int>(surfaces->edgeCount(), 1));

    ASSERT_TRUE(cage != nullptr);
    EXPECT_EQ(12u, cage->triangles().size());
    EXPECT_EQ(8u, cage->refinedPointCount());
}

TEST(NatronUtilitySubdiv, LoopDicesTrianglesAsTriangles)
{
    const PxOsdMeshTopology topology = tetrahedron();
    const UtilitySubdivTessellationPtr uniform = dice(topology, 2);

    ASSERT_TRUE(uniform != nullptr);
    // Sixteen per face; Catmull-Clark would split each triangle into three quads and make 24.
    EXPECT_EQ(64u, uniform->triangles().size());
    EXPECT_EQ(estimateAt(topology, 2), uniform->triangles().size());
    EXPECT_TRUE(watertight(uniform->triangles()));
    expectOutward(*uniform, kTetrahedronPoints);

    VtVec3fArray points;
    VtVec3fArray normals;

    uniform->evaluate(kTetrahedronPoints, &points, &normals);

    // The limit pulls the corners in, so no point reaches the cage's corners.
    for (const GfVec3f& p : points) {
        EXPECT_LT(p.GetLength(), std::sqrt(3.f) - 0.1f);
    }

    const UtilitySubdivSurfacesPtr surfaces = surfacesOf(topology);

    ASSERT_TRUE(surfaces != nullptr);

    std::vector<int> rates(surfaces->edgeCount());

    for (std::size_t e = 0; e < rates.size(); ++e) {
        rates[e] = 1 + static_cast<int>(e % 3) * 2;
    }

    const UtilitySubdivTessellationPtr mixed = diceAt(surfaces, rates);

    ASSERT_TRUE(mixed != nullptr);
    EXPECT_TRUE(watertight(mixed->triangles()));
}

// The four top edges creased at 10 stay sharp at the limit, so the top face's border stays in its
// plane; each top corner sits on the crease curve's limit, (p- + 4 p + p+) / 6 along the loop. With
// the top corners made sharp as well, the crease runs straight between them, along the cage's edges.
TEST(NatronUtilitySubdiv, ACreaseOfSharpnessTenKeepsItsEdgeOnTheLimit)
{
    PxOsdSubdivTags tags;

    tags.SetCreaseIndices(VtIntArray { 2, 3, 5, 4, 2 });
    tags.SetCreaseLengths(VtIntArray { 5 });
    tags.SetCreaseWeights(VtFloatArray { 10.f });

    const UtilitySubdivTessellationPtr creased = dice(cube(PxOsdOpenSubdivTokens->catmullClark, tags), 2);

    ASSERT_TRUE(creased != nullptr);
    VtVec3fArray points;
    VtVec3fArray normals;

    creased->evaluate(kCubePoints, &points, &normals);

    bool cornerOnCrease = false;
    float top = -1.f;

    for (const GfVec3f& p : points) {
        cornerOnCrease = cornerOnCrease || near(p, GfVec3f(2.f / 3.f, 1.f, 2.f / 3.f));
        top = std::max(top, p[1]);
    }
    EXPECT_TRUE(cornerOnCrease);
    EXPECT_NEAR(1.f, top, 1e-5f);

    tags.SetCornerIndices(VtIntArray { 2, 3, 4, 5 });
    tags.SetCornerWeights(VtFloatArray { 10.f, 10.f, 10.f, 10.f });

    const UtilitySubdivTessellationPtr cornered = dice(cube(PxOsdOpenSubdivTokens->catmullClark, tags), 2);

    ASSERT_TRUE(cornered != nullptr);
    cornered->evaluate(kCubePoints, &points, &normals);

    // The edge from (-1, 1, 1) to (1, 1, 1), diced into four.
    std::vector<float> alongEdge;

    for (const GfVec3f& p : points) {
        if (std::fabs(p[1] - 1.f) < 1e-5f && std::fabs(p[2] - 1.f) < 1e-5f) {
            alongEdge.push_back(p[0]);
        }
    }
    std::sort(alongEdge.begin(), alongEdge.end());
    ASSERT_EQ(5u, alongEdge.size());
    EXPECT_NEAR(-1.f, alongEdge.front(), 1e-5f);
    EXPECT_NEAR(1.f, alongEdge.back(), 1e-5f);

    // Uncreased, the same corner is pulled well inside.
    const UtilitySubdivTessellationPtr smooth = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 2);

    ASSERT_TRUE(smooth != nullptr);
    smooth->evaluate(kCubePoints, &points, &normals);
    for (const GfVec3f& p : points) {
        EXPECT_LT(p[1], 0.9f);
    }
}

TEST(NatronUtilitySubdiv, AHoleFaceProducesNoTriangles)
{
    const UtilitySubdivTessellationPtr tessellation = dice(cube(PxOsdOpenSubdivTokens->catmullClark, PxOsdSubdivTags(), VtIntArray { 0 }), 1);

    ASSERT_TRUE(tessellation != nullptr);
    EXPECT_EQ(40u, tessellation->triangles().size());
    ASSERT_EQ(tessellation->triangles().size(), tessellation->coarseFaces().size());
    for (const int face : tessellation->coarseFaces()) {
        EXPECT_NE(0, face);
    }
}

TEST(NatronUtilitySubdiv, TheSameTopologyComesFromTheCache)
{
    const UtilitySubdivSurfacesPtr first = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));
    const std::size_t builds = UtilitySubdivSurfaces::stats().surfaceBuilds;
    const UtilitySubdivSurfacesPtr again = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    EXPECT_EQ(first.get(), again.get());
    EXPECT_EQ(builds, UtilitySubdivSurfaces::stats().surfaceBuilds);

    const UtilitySubdivSurfacesPtr withChannel = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark), { kCubeIndices });

    EXPECT_NE(first.get(), withChannel.get());
    EXPECT_EQ(builds + 1, UtilitySubdivSurfaces::stats().surfaceBuilds);

    // Dicing at another rate reuses the surfaces.
    const UtilitySubdivTessellationPtr coarse = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 1);
    const UtilitySubdivTessellationPtr fine = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 3);

    ASSERT_TRUE(coarse != nullptr);
    ASSERT_TRUE(fine != nullptr);
    EXPECT_EQ(first.get(), coarse->surfaces().get());
    EXPECT_EQ(first.get(), fine->surfaces().get());
    EXPECT_EQ(builds + 1, UtilitySubdivSurfaces::stats().surfaceBuilds);
}

TEST(NatronUtilitySubdiv, EvictedSurfacesLiveOnWhileHeld)
{
    const UtilitySubdivTessellationPtr held = dice(cube(PxOsdOpenSubdivTokens->catmullClark), 4);

    ASSERT_TRUE(held != nullptr);
    {
        const CacheBudget none(0);

        EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedEntries);
        EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedBytes);

        const std::size_t builds = UtilitySubdivSurfaces::stats().surfaceBuilds;
        const UtilitySubdivSurfacesPtr other = surfacesOf(cube(PxOsdOpenSubdivTokens->bilinear));

        EXPECT_TRUE(other != nullptr);
        EXPECT_EQ(builds + 1, UtilitySubdivSurfaces::stats().surfaceBuilds);
        EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedEntries);
    }

    VtVec3fArray points;
    VtVec3fArray normals;

    held->evaluate(kCubePoints, &points, &normals);
    EXPECT_EQ(held->refinedPointCount(), points.size());
}

TEST(NatronUtilitySubdiv, SurfacesOverTheBudgetAreReturnedButNotCached)
{
    UtilitySubdivSurfaces::clearCache();

    const UtilitySubdivSurfacesPtr first = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    ASSERT_TRUE(first != nullptr);
    EXPECT_EQ(1u, UtilitySubdivSurfaces::stats().cachedEntries);

    const CacheBudget tooSmall(first->memoryBytes() - 1);

    EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedEntries);

    const std::size_t builds = UtilitySubdivSurfaces::stats().surfaceBuilds;
    const UtilitySubdivSurfacesPtr second = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    ASSERT_TRUE(second != nullptr);
    EXPECT_NE(first.get(), second.get());
    EXPECT_EQ(first->faceCount(), second->faceCount());
    EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedEntries);
    EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().cachedBytes);

    const UtilitySubdivSurfacesPtr third = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    EXPECT_EQ(builds + 2, UtilitySubdivSurfaces::stats().surfaceBuilds);
}

// The surfaces count at least their coarse topology, and more with a face-varying channel, whose
// indices and surfaces they also keep; a tessellation counts at least its triangles.
TEST(NatronUtilitySubdiv, TheCountedBytesCoverWhatIsKept)
{
    const PxOsdMeshTopology topology = cube(PxOsdOpenSubdivTokens->catmullClark);
    const UtilitySubdivSurfacesPtr plain = surfacesOf(topology);
    const UtilitySubdivSurfacesPtr channel = surfacesOf(topology, { kCubeIndices });

    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(channel != nullptr);

    const std::size_t coarse = (kCubeCounts.size() + kCubeIndices.size()) * sizeof(int);

    EXPECT_GT(plain->memoryBytes(), coarse);
    EXPECT_GT(channel->memoryBytes(), plain->memoryBytes() + kCubeIndices.size() * sizeof(int));

    const UtilitySubdivTessellationPtr tessellation = diceAt(plain, std::vector<int>(plain->edgeCount(), 8));

    ASSERT_TRUE(tessellation != nullptr);
    EXPECT_GT(tessellation->memoryBytes(), tessellation->triangles().size() * (2 * sizeof(GfVec3i) + sizeof(int)));
}

TEST(NatronUtilitySubdiv, TheEstimateMatchesTheDicing)
{
    const PxOsdMeshTopology topology = cube(PxOsdOpenSubdivTokens->catmullClark);

    for (int level = 0; level <= 3; ++level) {
        EXPECT_EQ(cubeTriangles(level), estimateAt(topology, level));
    }
    const UtilitySubdivTessellationPtr tessellation = dice(topology, 2);

    ASSERT_TRUE(tessellation != nullptr);
    EXPECT_EQ(cubeTriangles(2), tessellation->triangles().size());
}

TEST(NatronUtilitySubdiv, NoneAndLoopOnQuadsAreNotDiced)
{
    std::string none;
    std::string loop;

    EXPECT_TRUE(UtilitySubdivSurfaces::get(cube(PxOsdOpenSubdivTokens->none), std::vector<VtIntArray>(), &none) == nullptr);
    EXPECT_TRUE(UtilitySubdivSurfaces::get(cube(PxOsdOpenSubdivTokens->loop), std::vector<VtIntArray>(), &loop) == nullptr);
    EXPECT_FALSE(none.empty());
    EXPECT_FALSE(loop.empty());
}

TEST(NatronUtilitySubdiv, RatesThatDoNotFitTheCageAreRefused)
{
    const UtilitySubdivSurfacesPtr surfaces = surfacesOf(cube(PxOsdOpenSubdivTokens->catmullClark));

    ASSERT_TRUE(surfaces != nullptr);

    std::string error;
    UtilitySubdivSurfaces::Outcome outcome = UtilitySubdivSurfaces::Outcome::Done;

    EXPECT_TRUE(UtilitySubdivTessellation::make(surfaces, std::vector<int>(3, 2), std::vector<int>(), UtilitySubdivSurfaces::StopCheck(), &outcome, &error) == nullptr);
    EXPECT_EQ(UtilitySubdivSurfaces::Outcome::Failed, outcome);
    EXPECT_FALSE(error.empty());
}

TEST(NatronUtilitySubdiv, BilinearKeepsTheCubeFlatWithoutNormals)
{
    const UtilitySubdivTessellationPtr tessellation = dice(cube(PxOsdOpenSubdivTokens->bilinear), 2);

    ASSERT_TRUE(tessellation != nullptr);
    VtVec3fArray points;
    VtVec3fArray normals;

    tessellation->evaluate(kCubePoints, &points, &normals);
    EXPECT_EQ(tessellation->refinedPointCount(), points.size());
    EXPECT_TRUE(normals.empty());
    for (const GfVec3f& p : points) {
        EXPECT_NEAR(1.f, std::max({ std::fabs(p[0]), std::fabs(p[1]), std::fabs(p[2]) }), 1e-5f);
    }
}

// Two quads side by side, x from 0 to 2, whose UV islands meet along x = 1: the left one's u runs
// 0 to 1 and the right one's 5 to 6, with v from 0 to 1 on both. The seam's points are shared, but
// each side keeps its own UVs there.
TEST(NatronUtilitySubdiv, AUvSeamStaysSplitPerTheInterpolationRule)
{
    const VtIntArray counts = { 4, 4 };
    const VtIntArray indices = { 0, 1, 4, 3, 1, 2, 5, 4 };
    const VtVec3fArray points = { GfVec3f(0, 0, 0), GfVec3f(1, 0, 0), GfVec3f(2, 0, 0), GfVec3f(0, 1, 0), GfVec3f(1, 1, 0), GfVec3f(2, 1, 0) };
    const VtIntArray uvIndices = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const VtVec2fArray uvs = { GfVec2f(0, 0), GfVec2f(1, 0), GfVec2f(1, 1), GfVec2f(0, 1), GfVec2f(5, 0), GfVec2f(6, 0), GfVec2f(6, 1), GfVec2f(5, 1) };

    for (const TfToken& rule : { PxOsdOpenSubdivTokens->all, PxOsdOpenSubdivTokens->cornersPlus1, PxOsdOpenSubdivTokens->none }) {
        SCOPED_TRACE(rule.GetString());
        PxOsdSubdivTags tags;

        tags.SetFaceVaryingInterpolationRule(rule);

        const PxOsdMeshTopology topology(PxOsdOpenSubdivTokens->catmullClark, PxOsdOpenSubdivTokens->rightHanded, counts, indices, VtIntArray(), tags);
        const UtilitySubdivTessellationPtr tessellation = dice(topology, 2, { uvIndices });

        ASSERT_TRUE(tessellation != nullptr);
        ASSERT_EQ(1, tessellation->faceVaryingChannelCount());

        VtVec3fArray refined;
        VtVec3fArray normals;
        const VtVec2fArray refinedUvs = tessellation->interpolateFaceVarying(0, uvs);
        const VtVec3iArray& corners = tessellation->faceVaryingTriangles(0);

        tessellation->evaluate(points, &refined, &normals);
        ASSERT_EQ(tessellation->refinedPointCount(), refined.size());
        ASSERT_EQ(tessellation->refinedFaceVaryingCount(0), refinedUvs.size());
        ASSERT_EQ(tessellation->triangles().size(), corners.size());

        // Per seam point, the UV each side gives it.
        std::map<int, GfVec2f> left;
        std::map<int, GfVec2f> right;

        for (std::size_t t = 0; t < corners.size(); ++t) {
            for (int corner = 0; corner < 3; ++corner) {
                const int point = tessellation->triangles()[t][corner];

                if (std::fabs(refined[point][0] - 1.f) < 1e-5f) {
                    (tessellation->coarseFaces()[t] == 0 ? left : right)[point] = refinedUvs[corners[t][corner]];
                }
            }
        }
        ASSERT_EQ(5u, left.size());
        ASSERT_EQ(left.size(), right.size());

        bool cornersMoved = false;

        for (const auto& entry : left) {
            const GfVec2f& a = entry.second;
            const GfVec2f& b = right[entry.first];

            EXPECT_GT(b[0] - a[0], 3.f) << "the two sides of the seam share a UV";
            EXPECT_NEAR(a[1], b[1], 1e-5f);
            EXPECT_NEAR(a[0] - 1.f, 5.f - b[0], 1e-5f);
            if (rule == PxOsdOpenSubdivTokens->none) {
                cornersMoved = cornersMoved || a[0] < 1.f - 1e-3f;
            } else {
                EXPECT_NEAR(1.f, a[0], 1e-5f);
                EXPECT_NEAR(5.f, b[0], 1e-5f);
            }
        }
        if (rule == PxOsdOpenSubdivTokens->none) {
            EXPECT_TRUE(cornersMoved) << "smoothing every UV boundary should pull the island corners in";
        }
    }
}

// The grid's surfaces take a while to build. A caller that stops must let go within the bound while
// the build goes on, unrepeated, for the caller still waiting on it.
TEST(NatronUtilitySubdiv, AStoppedCallerLeavesASharedBuildToTheOthers)
{
    typedef std::chrono::steady_clock Clock;
    typedef UtilitySubdivSurfaces::Outcome Outcome;
    const PxOsdMeshTopology topology = gridTopology(kSlowGrid);
    const std::chrono::milliseconds bound(500);
    const CacheBudget roomy(kRoomyCacheBudget);

    UtilitySubdivSurfaces::clearCache();

    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    std::atomic<bool> stop { false };
    std::atomic<bool> stoppingReturned { false };
    Outcome stoppingOutcome = Outcome::Done;
    UtilitySubdivSurfacesPtr stoppingGot;
    Clock::time_point stoppingReturnedAt;
    std::thread stopping([&]() {
        std::string error;

        stoppingGot = UtilitySubdivSurfaces::get(topology, std::vector<VtIntArray>(), [&]() { return stop.load(); }, &stoppingOutcome, &error);
        stoppingReturnedAt = Clock::now();
        stoppingReturned.store(true);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    Outcome waitingOutcome = Outcome::Failed;
    UtilitySubdivSurfacesPtr waited;
    std::thread waiting([&]() {
        std::string error;

        waited = UtilitySubdivSurfaces::get(topology, std::vector<VtIntArray>(), UtilitySubdivSurfaces::StopCheck(), &waitingOutcome, &error);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    const bool building = !stoppingReturned.load();
    const Clock::time_point stoppedAt = Clock::now();

    stop.store(true);
    stopping.join();
    waiting.join();
    ASSERT_TRUE(building) << "the grid builds too fast to test this";
    EXPECT_EQ(Outcome::Stopped, stoppingOutcome);
    EXPECT_TRUE(stoppingGot == nullptr);
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(stoppingReturnedAt - stoppedAt).count(), bound.count());

    const UtilitySubdivSurfaces::Stats after = UtilitySubdivSurfaces::stats();

    EXPECT_EQ(Outcome::Done, waitingOutcome);
    ASSERT_TRUE(waited != nullptr);
    EXPECT_EQ(static_cast<std::size_t>(kSlowGrid) * kSlowGrid, waited->faceCount());
    EXPECT_EQ(before.buildsStarted + 1, after.buildsStarted);
    EXPECT_EQ(before.surfaceBuilds + 1, after.surfaceBuilds);
    EXPECT_EQ(1u, after.cachedEntries);
}

// With no one else waiting, the build a stopped caller leaves behind is dropped once it ends, not
// kept for a join that cannot come.
TEST(NatronUtilitySubdiv, ALoneStoppedCallerLeavesNoBuildingJob)
{
    typedef UtilitySubdivSurfaces::Outcome Outcome;
    const PxOsdMeshTopology topology = gridTopology(kSlowGrid);
    const CacheBudget roomy(kRoomyCacheBudget);

    UtilitySubdivSurfaces::clearCache();

    std::atomic<bool> stop { false };
    Outcome outcome = Outcome::Done;
    std::thread caller([&]() {
        std::string error;

        UtilitySubdivSurfaces::get(topology, std::vector<VtIntArray>(), [&]() { return stop.load(); }, &outcome, &error);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop.store(true);
    caller.join();
    EXPECT_EQ(Outcome::Stopped, outcome);

    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(120);

    while (UtilitySubdivSurfaces::stats().buildingJobs != 0 && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(0u, UtilitySubdivSurfaces::stats().buildingJobs);
}

// A stop seen partway through dicing ends it with nothing made, and one seen before evaluating
// leaves the caller's arrays alone.
TEST(NatronUtilitySubdiv, AStopEndsDicingAndEvaluation)
{
    typedef UtilitySubdivSurfaces::Outcome Outcome;
    const int grid = 64;
    const VtVec3fArray points(static_cast<std::size_t>(grid + 1) * (grid + 1), GfVec3f(0.f));
    const UtilitySubdivSurfacesPtr surfaces = surfacesOf(gridTopology(grid));

    ASSERT_TRUE(surfaces != nullptr);

    std::atomic<int> checks { 0 };
    Outcome outcome = Outcome::Done;
    std::string error;
    const UtilitySubdivTessellationPtr stopped
        = UtilitySubdivTessellation::make(surfaces, std::vector<int>(surfaces->edgeCount(), 4), std::vector<int>(), [&]() { return ++checks > 2; }, &outcome, &error);

    EXPECT_EQ(Outcome::Stopped, outcome);
    EXPECT_TRUE(stopped == nullptr);
    EXPECT_GT(checks.load(), 2);

    const UtilitySubdivTessellationPtr tessellation = diceAt(surfaces, std::vector<int>(surfaces->edgeCount(), 4));

    ASSERT_TRUE(tessellation != nullptr);

    VtVec3fArray refined(1, GfVec3f(7.f));
    VtVec3fArray normals;

    EXPECT_FALSE(tessellation->evaluate(points, &refined, &normals, []() { return true; }));
    ASSERT_EQ(1u, refined.size());
    EXPECT_EQ(GfVec3f(7.f), refined[0]);
    EXPECT_TRUE(tessellation->evaluate(points, &refined, &normals, []() { return false; }));
    EXPECT_EQ(tessellation->refinedPointCount(), refined.size());
}

TEST(NatronUtilitySubdivRender, MeshesDiceAtTheSettingsRate)
{
    SubdivRender render(std::string("#usda 1.0\n") + cubeAt("Cube", ""));

    render.render();
    EXPECT_EQ(cubeTriangles(0), render.stat(kUtilityStatTriangleCount));
    render.setLevel(2);
    render.render();
    EXPECT_EQ(cubeTriangles(2), render.stat(kUtilityStatTriangleCount));
    render.setLevel(0);
    render.render();
    EXPECT_EQ(cubeTriangles(0), render.stat(kUtilityStatTriangleCount));
    render.setLevel(3);
    render.render();
    EXPECT_EQ(cubeTriangles(3), render.stat(kUtilityStatTriangleCount));
}

TEST(NatronUtilitySubdivRender, EditingACagePointEvaluatesAgainWithoutNewSurfacesOrDicing)
{
    SubdivRender render(std::string("#usda 1.0\n") + cubeAt("Cube", ""));

    render.setLevel(2);
    render.render();
    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();
    const std::size_t topologyBuilds = render.stat(kUtilityStatTopologyBuilds);
    const std::size_t pointUpdates = render.stat(kUtilityStatPointUpdates);

    render.movePoint("/Cube", 0, GfVec3f(-1.5f, -1.f, 1.f));
    render.render();

    const UtilitySubdivSurfaces::Stats after = UtilitySubdivSurfaces::stats();

    EXPECT_EQ(before.surfaceBuilds, after.surfaceBuilds);
    EXPECT_EQ(before.tessellations, after.tessellations);
    EXPECT_GT(after.evaluations, before.evaluations);
    EXPECT_EQ(topologyBuilds, render.stat(kUtilityStatTopologyBuilds));
    EXPECT_EQ(pointUpdates + 1, render.stat(kUtilityStatPointUpdates));
}

// The cube's edges are 2 long: at a rate of 0.25 each dices into 8, and the primvar's 4 makes that 2.
TEST(NatronUtilitySubdivRender, ThePrimvarMultipliesTheDicingRate)
{
    SubdivRender render(std::string("#usda 1.0\n")
                        + cubeAt("Coarser", "    float primvars:natron:dicingRate = 4 (interpolation = \"constant\")\n")
                        + cubeAt("Setting", ""));

    render.setObjectDicing(0.25f);
    render.render();
    EXPECT_EQ(cubeTriangles(1) + cubeTriangles(3), render.stat(kUtilityStatTriangleCount));
}

TEST(NatronUtilitySubdivRender, SchemeNoneIgnoresADicingRate)
{
    SubdivRender render(std::string("#usda 1.0\n")
                        + cubeAt("Cube", "    uniform token subdivisionScheme = \"none\"\n"
                                         "    float primvars:natron:dicingRate = 0.5 (interpolation = \"constant\")\n"));

    render.setObjectDicing(0.25f);
    render.render();
    EXPECT_EQ(cubeTriangles(0), render.stat(kUtilityStatTriangleCount));
}

TEST(NatronUtilitySubdivRender, TheTriangleBudgetCoarsensTheDicingAndWarns)
{
    SubdivRender render(std::string("#usda 1.0\n") + cubeAt("Cube", ""));

    render.setLevel(3);
    render.setSetting(kUtilitySettingMaxSubdivTriangles, 100);
    render.render();
    EXPECT_EQ(cubeTriangles(1), render.stat(kUtilityStatTriangleCount));

    const std::string warning = render.warning();

    EXPECT_NE(std::string::npos, warning.find("Max Subdiv Triangles")) << warning;
    EXPECT_NE(std::string::npos, warning.find("4 times coarser")) << warning;
}

TEST(NatronUtilitySubdivRender, TopologyOpenSubdivRejectsRendersTheCageAndWarns)
{
    SubdivRender render(std::string("#usda 1.0\n") + cubeAt("Cube", "    uniform token subdivisionScheme = \"loop\"\n"));

    render.setLevel(2);
    render.render();
    EXPECT_EQ(cubeTriangles(0), render.stat(kUtilityStatTriangleCount));
    EXPECT_NE(std::string::npos, render.warning().find("/Cube")) << render.warning();
}

// Every pixel whose centre the render calls covered, or not, against the analytic sphere the cage
// samples must sit within half a pixel of that sphere's outline.
TEST(NatronUtilitySubdivRender, ACatmullClarkSphereCageDicedIntoEightMatchesTheSphereSilhouette)
{
    const int size = 128;
    const double radius = 8.;
    SubdivRender render("#usda 1.0\n", size);

    defineSphereCage(render.stage, radius, 64, 48);
    render.setLevel(3);
    render.render();
    ASSERT_GT(render.stat(kUtilityStatTriangleCount), 100000u);

    const double halfHeight = std::tan(kFieldOfView * M_PI / 360.);
    const double outline = std::tan(std::asin(radius / kCameraZ)) / halfHeight * size / 2.;
    double worst = 0.;
    int covered = 0;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double dx = x + 0.5 - size / 2.;
            const double dy = y + 0.5 - size / 2.;
            const double fromCentre = std::sqrt(dx * dx + dy * dy);
            const bool inside = fromCentre < outline;
            const bool hit = render.alphaAt(x, y) > 0.5f;

            covered += hit;
            if (hit != inside) {
                worst = std::max(worst, std::fabs(fromCentre - outline));
            }
        }
    }
    EXPECT_GT(covered, 0);
    EXPECT_LT(worst, 0.5);
}

// Limit normals carry the lighting smoothly across the level-1 facets of a coarse sphere cage, while
// the bilinear cage, which has none, shades each facet flat and steps at its edges.
TEST(NatronUtilitySubdivRender, ASubdividedSphereShadesSmoothlyAndTheFlatCageDoesNot)
{
    SubdivRender render(std::string("#usda 1.0\n") + kLitWhite, kShadedSize);

    defineSphereCage(render.stage, 8., 8, 6);
    bindWhite(render.stage, "/Sphere");
    render.setSetting(kUtilitySettingPixelSamples, 1);
    render.setLevel(1);
    render.render();

    const float smooth = largestStep(render.pixels(), 0.5);

    EXPECT_GT(render.colorAt(kShadedSize / 2, kShadedSize / 2)[0], 0.9f);
    EXPECT_LT(smooth, 0.1f);

    UsdGeomMesh(render.stage->GetPrimAtPath(SdfPath("/Sphere"))).GetSubdivisionSchemeAttr().Set(UsdGeomTokens->bilinear);
    render.render();

    const float flat = largestStep(render.pixels(), 0.5);

    EXPECT_GT(flat, 0.15f);
    EXPECT_GT(flat, 2.f * smooth);
}

// Authored corner normals shade the cage itself: the face toward the camera is brightest at its
// centre and falls off smoothly toward its corners, with or without a subdivision scheme.
TEST(NatronUtilitySubdivRender, AuthoredCornerNormalsShadeTheUnsubdividedCageSmoothly)
{
    for (const char* scheme : { "catmullClark", "none" }) {
        SubdivRender render(cornerNormalCube(scheme), kShadedSize);

        render.setSetting(kUtilitySettingPixelSamples, 1);
        render.render();
        ASSERT_EQ(12u, render.stat(kUtilityStatTriangleCount)) << scheme;

        const float centre = render.colorAt(kShadedSize / 2, kShadedSize / 2)[0];
        const float nearCorner = render.colorAt(kShadedSize / 2 + 20, kShadedSize / 2 + 20)[0];

        EXPECT_GT(centre, 0.95f) << scheme;
        EXPECT_LT(nearCorner, centre - 0.2f) << scheme;
        EXPECT_LT(largestStep(render.pixels(), 1.), 0.08f) << scheme;
    }
}

#ifdef NATRON_HAVE_GPU
TEST(NatronUtilitySubdivRender, GpuShadesTheSubdividedSphereAsTheCpuDoes)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    SubdivRender render(std::string("#usda 1.0\n") + kLitWhite, kShadedSize);

    defineSphereCage(render.stage, 8., 8, 6);
    bindWhite(render.stage, "/Sphere");
    render.setSetting(kUtilitySettingPixelSamples, 1);
    render.setLevel(1);
    render.setDevice(kUtilityDeviceCpu);
    render.render();
    EXPECT_EQ("CPU", render.device());

    const std::vector<GfVec4f> cpu = render.pixels();

    render.setDevice(kUtilityDeviceGpu);
    render.render();
    EXPECT_EQ(0u, render.device().rfind("GPU", 0)) << render.device();
    EXPECT_EQ(std::string(), render.warning());

    const std::vector<GfVec4f> gpu = render.pixels();

    EXPECT_LT(largestStep(gpu, 0.5), 0.1f);
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(cpu[i][c], gpu[i][c], 1e-4f) << "pixel " << i % kShadedSize << ", " << i / kShadedSize;
        }
    }
}

TEST(NatronUtilitySubdivRender, GpuShadesAMeshWhoseTablesRunPastTheStorageBufferRangeAsWithinIt)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    // The ray queues of a row still bind under the cap: the pool's smallest buffer is 64 KiB, so a cap that small
    // leaves no scratch buffer a dispatch may bind.
    const std::uint64_t range = 1024 * 1024;
    // Each render has a delegate and so a GPU executor of its own, which uploads the scene afresh.
    const auto renderSphere = [](std::size_t& triangles, std::string& device, std::string& warning) {
        SubdivRender render(std::string("#usda 1.0\n") + kLitWhite, kShadedSize);

        defineSphereCage(render.stage, 8., 48, 36);
        bindWhite(render.stage, "/Sphere");
        render.setSetting(kUtilitySettingPixelSamples, 1);
        render.setLevel(4);
        render.setDevice(kUtilityDeviceGpu);
        render.render();
        triangles = render.stat(kUtilityStatTriangleCount);
        device = render.device();
        warning = render.warning();

        return render.pixels();
    };
    std::size_t triangles = 0;
    std::string device, warning;
    const std::vector<GfVec4f> within = renderSphere(triangles, device, warning);

    ASSERT_EQ(0u, device.rfind("GPU", 0)) << device;
    ASSERT_EQ(std::string(), warning);
    // The index table alone, three four-byte indices a triangle, is many times the capped range.
    ASSERT_GT(triangles * 3 * sizeof(std::int32_t), 8 * range);

    std::vector<GfVec4f> past;
    {
        const StorageRangeCap cap(range);

        past = renderSphere(triangles, device, warning);
    }
    EXPECT_EQ(0u, device.rfind("GPU", 0)) << device;
    EXPECT_EQ(std::string(), warning);
    ASSERT_EQ(within.size(), past.size());
    EXPECT_LT(largestStep(past, 0.5), 0.1f);
    for (std::size_t i = 0; i < within.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(within[i][c], past[i][c], 1e-5f) << "pixel " << i % kShadedSize << ", " << i / kShadedSize;
        }
    }
}

// The texel table is read through its address, so the full-size image renders on the GPU with no binding
// able to take it whole.
TEST(NatronUtilitySubdivRender, GpuReadsATextureLargerThanTheStorageBufferRangeAtFullSize)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("checker.png")).toStdString();

    ASSERT_TRUE(writeCheckerTexture(path));

    const std::uint64_t range = 1024 * 1024;
    const auto renderCard = [&path](std::string& device, std::string& warning) {
        SubdivRender render(checkerCard(path, 0.05), kShadedSize);

        render.setSetting(kUtilitySettingPixelSamples, 1);
        render.setDevice(kUtilityDeviceGpu);
        render.render();
        device = render.device();
        warning = render.warning();

        return render.pixels();
    };
    const auto largestRedStep = [](const std::vector<GfVec4f>& pixels) {
        float largest = 0.f;

        for (int y = 0; y < kShadedSize; ++y) {
            for (int x = 0; x + 1 < kShadedSize; ++x) {
                largest = std::max(largest, std::fabs(pixels[y * kShadedSize + x + 1][0] - pixels[y * kShadedSize + x][0]));
            }
        }

        return largest;
    };
    std::string device, warning;
    const std::vector<GfVec4f> within = renderCard(device, warning);

    ASSERT_EQ(0u, device.rfind("GPU", 0)) << device;
    ASSERT_EQ(std::string(), warning);
    ASSERT_EQ(std::size_t(kShadedSize) * kShadedSize, within.size());
    // Any level past the full-size one is a flat grey.
    ASSERT_GT(largestRedStep(within), 0.25f);
    // The full-size level alone, four floats a texel, is many times the capped range.
    ASSERT_GT(std::uint64_t(kCheckerSize) * kCheckerSize * 4 * sizeof(float), 8 * range);

    std::vector<GfVec4f> past;
    {
        const StorageRangeCap cap(range);

        past = renderCard(device, warning);
    }
    EXPECT_EQ(0u, device.rfind("GPU", 0)) << device;
    EXPECT_EQ(std::string(), warning);
    ASSERT_EQ(within.size(), past.size());
    EXPECT_GT(largestRedStep(past), 0.25f);
    for (std::size_t i = 0; i < within.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(within[i][c], past[i][c], 1e-5f) << "pixel " << i % kShadedSize << ", " << i / kShadedSize;
        }
    }
}

TEST(NatronUtilitySubdivRender, GpuShadesAuthoredCornerNormalsAsTheCpuDoes)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }

    SubdivRender render(cornerNormalCube("none"), kShadedSize);

    render.setSetting(kUtilitySettingPixelSamples, 1);
    render.setDevice(kUtilityDeviceCpu);
    render.render();

    const std::vector<GfVec4f> cpu = render.pixels();

    render.setDevice(kUtilityDeviceGpu);
    render.render();
    EXPECT_EQ(0u, render.device().rfind("GPU", 0)) << render.device();

    const std::vector<GfVec4f> gpu = render.pixels();

    for (std::size_t i = 0; i < cpu.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(cpu[i][c], gpu[i][c], 1e-4f) << "pixel " << i % kShadedSize << ", " << i / kShadedSize;
        }
    }
}
#endif // NATRON_HAVE_GPU

namespace {
const int kStopGrid = 96;
// Each of the stop grid's edges diced into 16, which takes far longer than a stop takes to land.
const std::size_t kStopGridTriangles = static_cast<std::size_t>(kStopGrid) * kStopGrid * 2 * 16 * 16;

// Renders the stop grid coarsely to build and cache its surfaces, then has dice() switch it to the fine
// dicing and stops the render once that dicing has begun, so the stop can only land in dicing. The
// render must end within the bound, keep the coarse dicing in the scene, and dice in full once the
// delegate restarts, never building the surfaces again. The bound is loose for loaded runners: a stop
// is polled per batch of faces, which takes a few milliseconds.
void
expectAStopDuringDicingReturnsWithinTheBound(SubdivRender& render,
                                             const std::function<void()>& coarse,
                                             const std::function<void()>& fine)
{
    typedef std::chrono::steady_clock Clock;
    const std::chrono::milliseconds bound(2000);

    coarse();
    render.render();

    const std::size_t coarseTriangles = render.stat(kUtilityStatTriangleCount);
    const std::size_t topologyBuilds = render.stat(kUtilityStatTopologyBuilds);
    const UtilitySubdivSurfaces::Stats before = UtilitySubdivSurfaces::stats();

    ASSERT_LT(coarseTriangles, kStopGridTriangles);
    ASSERT_EQ(1u, before.cachedEntries);

    fine();

    std::atomic<bool> returned { false };
    Clock::time_point returnedAt;
    std::thread thread([&]() {
        render.renderOnce();
        returnedAt = Clock::now();
        returned.store(true);
    });
    const Clock::time_point giveUp = Clock::now() + std::chrono::seconds(60);

    while (UtilitySubdivSurfaces::stats().tessellationsStarted == before.tessellationsStarted && !returned.load() && Clock::now() < giveUp) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }

    const bool dicing = UtilitySubdivSurfaces::stats().tessellationsStarted > before.tessellationsStarted && !returned.load();
    const Clock::time_point stoppedAt = Clock::now();
    const bool stopped = render.stop();

    thread.join();
    ASSERT_TRUE(dicing) << "the render ended without starting to dice";
    EXPECT_TRUE(stopped);

    const UtilitySubdivSurfaces::Stats after = UtilitySubdivSurfaces::stats();

    ASSERT_EQ(before.tessellations, after.tessellations) << "the fine dicing finished before the stop landed";
    EXPECT_EQ(before.buildsStarted, after.buildsStarted);

    const long took = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(returnedAt - stoppedAt).count());

    std::cout << "[   NOTE   ] the render returned " << took << " ms after the stop" << std::endl;
    EXPECT_LT(took, static_cast<long>(bound.count()));
    EXPECT_FALSE(render.isConverged());
    EXPECT_EQ(coarseTriangles, render.stat(kUtilityStatTriangleCount));
    EXPECT_EQ(topologyBuilds, render.stat(kUtilityStatTopologyBuilds));

    render.restart();
    render.render();
    EXPECT_EQ(1u, UtilitySubdivSurfaces::stats().cachedEntries);
    EXPECT_EQ(before.surfaceBuilds, UtilitySubdivSurfaces::stats().surfaceBuilds);
    EXPECT_EQ(kStopGridTriangles, render.stat(kUtilityStatTriangleCount));
}
} // anon namespace

TEST(NatronUtilitySubdivRender, AStopDuringDicingReturnsWithinTheBoundAndKeepsThePreviousDicing)
{
    const CacheBudget roomy(kRoomyCacheBudget);

    UtilitySubdivSurfaces::clearCache();

    SubdivRender render("#usda 1.0\n");

    defineGridCage(render.stage, kStopGrid);
    expectAStopDuringDicingReturnsWithinTheBound(render, [&]() { render.setLevel(1); }, [&]() { render.setLevel(4); });
}

// The grid's edges are 0.134 pixels long on the 16 pixel image, so a rate of 0.0125 pixels dices each
// into 16, as the Object space test does, and a rate of 1 leaves them whole.
TEST(NatronUtilitySubdivRender, AStopDuringPixelSpaceDicingOfAHugeCageReturnsWithinTheBound)
{
    const CacheBudget roomy(kRoomyCacheBudget);

    UtilitySubdivSurfaces::clearCache();

    SubdivRender render("#usda 1.0\n");

    defineGridCage(render.stage, kStopGrid);
    expectAStopDuringDicingReturnsWithinTheBound(render, [&]() { render.setPixelDicing(1.f); }, [&]() { render.setPixelDicing(0.0125f); });
}

// The texture reads the refined face-varying st. With every UV linear, u runs on across the seam at
// the image's centre as it does elsewhere. With none linear, each island's border is smoothed on its
// own, pulling the two sides of the seam apart in u, so the ramp jumps there.
TEST(NatronUtilitySubdivRender, ATexturedUvSeamStaysContinuousPerTheInterpolationRule)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("ramp.png")).toStdString();

    ASSERT_TRUE(writeRampTexture(path));

    const int size = 64;
    const int row = size / 2;
    const int seam = size / 2;
    std::map<TfToken, float> rises;

    for (const TfToken& rule : { PxOsdOpenSubdivTokens->all, PxOsdOpenSubdivTokens->none }) {
        SCOPED_TRACE(rule.GetString());
        SubdivRender render(rampSeamCage(path, rule), size);

        render.setDevice(kUtilityDeviceCpu);
        render.setLevel(3);
        render.render();
        EXPECT_EQ(std::string(), render.warning());

        std::vector<float> grey(size);

        for (int x = 0; x < size; ++x) {
            grey[x] = render.colorAt(x, row)[0];
        }
        EXPECT_LT(grey[2], 0.25f);
        EXPECT_GT(grey[size - 3], 0.75f);
        for (int x = 2; x + 3 < size; ++x) {
            EXPECT_GE(grey[x + 1], grey[x] - 0.004f) << "column " << x;
        }
        rises[rule] = grey[seam + 1] - grey[seam - 2];
        if (rule == PxOsdOpenSubdivTokens->all) {
            std::vector<float> steps;

            for (int x = 8; x < seam - 6; ++x) {
                steps.push_back(grey[x + 1] - grey[x]);
                steps.push_back(grey[size - x] - grey[size - x - 1]);
            }
            std::nth_element(steps.begin(), steps.begin() + steps.size() / 2, steps.end());

            const float typical = steps[steps.size() / 2];

            EXPECT_GT(typical, 0.f);
            EXPECT_LT(rises[rule], 3.f * typical + 0.012f) << "three steps across the seam, typically " << typical << " each";
        }
    }
    EXPECT_GT(rises[PxOsdOpenSubdivTokens->none], rises[PxOsdOpenSubdivTokens->all] + 0.02f);
}

namespace {
const int kScreenSize = 128;

std::string
translatedTo(double z)
{
    const std::string order = "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";

    return "    double3 xformOp:translate = (0, 0, " + std::to_string(z) + ")\n" + order;
}

std::size_t
pixelDicedTriangles(const std::string& usda,
                    float rate)
{
    SubdivRender render(usda, kScreenSize);

    render.setPixelDicing(rate);
    render.setDevice(kUtilityDeviceCpu);
    render.render();
    EXPECT_EQ(std::string(), render.warning());

    return render.stat(kUtilityStatTriangleCount);
}

std::size_t
pixelDicedGridTriangles(int n)
{
    SubdivRender render("#usda 1.0\n", kScreenSize);

    defineGridCage(render.stage, n);
    render.setPixelDicing(1.f);
    render.setDevice(kUtilityDeviceCpu);
    render.render();
    EXPECT_EQ(std::string(), render.warning());

    return render.stat(kUtilityStatTriangleCount);
}

// A square well behind the sphere and wider than the view, never subdivided.
const char* const kBackdrop = R"(
def Mesh "Backdrop" {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-100, -100, -50), (100, -100, -50), (100, 100, -50), (-100, 100, -50)]
    uniform token subdivisionScheme = "none"
}
)";

// Diced at 2 pixels, the sphere's edges take rates from 2 at its back pole to 16 around its
// silhouette, so faces of unequal rates meet all over it. Each row and column of the image crosses
// its convex outline once, so between the first and last pixel the sphere covers there, any pixel
// showing the backdrop sees it through a crack.
void
expectNoBackdropInsideADicedSphere(const char* device)
{
    SubdivRender render(std::string("#usda 1.0\n") + kBackdrop, kScreenSize);

    defineSphereCage(render.stage, 8., 16, 12);
    render.addPrimIdAov();
    render.setSetting(kUtilitySettingPixelSamples, 1);
    render.setPixelDicing(2.f);
    render.setDevice(device);
    render.render();
    EXPECT_EQ(std::string(), render.warning());
    EXPECT_GT(render.stat(kUtilityStatTriangleCount), static_cast<std::size_t>(16 * 12 * 2 * 4));

    const int sphere = render.primIdAt(kScreenSize / 2, kScreenSize / 2);
    const int backdrop = render.primIdAt(0, 0);

    ASSERT_GE(sphere, 0);
    ASSERT_GE(backdrop, 0);
    ASSERT_NE(sphere, backdrop);

    int lines = 0;
    int leaks = 0;
    std::string firstLeak;

    for (int across = 0; across < 2; ++across) {
        for (int line = 0; line < kScreenSize; ++line) {
            const auto idAt = [&](int i) { return across ? render.primIdAt(line, i) : render.primIdAt(i, line); };
            std::vector<int> ids(kScreenSize);
            int first = -1;
            int last = -1;

            for (int i = 0; i < kScreenSize; ++i) {
                ids[i] = idAt(i);
                if (ids[i] == sphere) {
                    first = first < 0 ? i : first;
                    last = i;
                }
            }
            if (first < 0) {
                continue;
            }
            ++lines;
            for (int i = first; i <= last; ++i) {
                if (ids[i] != sphere) {
                    if (leaks == 0) {
                        firstLeak = "pixel " + std::to_string(across ? line : i) + ", " + std::to_string(across ? i : line) + " has primId " + std::to_string(ids[i]);
                    }
                    ++leaks;
                }
            }
        }
    }
    // The sphere is about 85 pixels across.
    EXPECT_GT(lines, 2 * 75);
    EXPECT_EQ(0, leaks) << firstLeak;
}
} // anon namespace

// The near cube's edges are about 30 pixels long and the far one's about 3, so the near one dices
// each edge into at least 32 and the far one into at most 4.
TEST(NatronUtilitySubdivRender, TheNearCopyOfACageDicesFinerThanTheFarOne)
{
    const std::string nearCube = cubeAt("Near", translatedTo(20.));
    const std::string farCube = cubeAt("Far", translatedTo(-70.));
    const std::size_t nearTriangles = pixelDicedTriangles("#usda 1.0\n" + nearCube, 1.f);
    const std::size_t farTriangles = pixelDicedTriangles("#usda 1.0\n" + farCube, 1.f);

    EXPECT_GE(nearTriangles, cubeTriangles(5));
    EXPECT_GT(farTriangles, cubeTriangles(0));
    EXPECT_LE(farTriangles, cubeTriangles(2));
    EXPECT_EQ(nearTriangles + farTriangles, pixelDicedTriangles("#usda 1.0\n" + nearCube + farCube, 1.f));
}

// Both grids are 103 pixels wide. The sparse one's edges are 25.8 pixels long and the dense one's 3.2,
// eight times shorter, so each dices to the same triangles per pixel: within a factor of 1.5.
TEST(NatronUtilitySubdivRender, ADenseAndASparseCageOfOneScreenSizeDiceToSimilarCounts)
{
    const std::size_t sparse = pixelDicedGridTriangles(4);
    const std::size_t dense = pixelDicedGridTriangles(32);

    EXPECT_GT(sparse, static_cast<std::size_t>(4 * 4 * 2 * 16 * 16));
    EXPECT_GT(dense, static_cast<std::size_t>(32 * 32 * 2));
    EXPECT_LT(static_cast<double>(std::max(sparse, dense)), 1.5 * static_cast<double>(std::min(sparse, dense)));
}

TEST(NatronUtilitySubdivRender, ADicedSphereShowsNoCracksOnTheCpu)
{
    expectNoBackdropInsideADicedSphere(kUtilityDeviceCpu);
}

#ifdef NATRON_HAVE_GPU
TEST(NatronUtilitySubdivRender, ADicedSphereShowsNoCracksOnTheGpu)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }
    expectNoBackdropInsideADicedSphere(kUtilityDeviceGpu);
}
#endif // NATRON_HAVE_GPU

// The sphere cage has a triangle fan at each pole and quads between.
TEST(NatronUtilitySubdivRender, WithSubdivisionSurfacesOffTheCageRenders)
{
    const int segments = 16;
    const int rings = 12;
    const std::size_t cage = static_cast<std::size_t>(2 * segments + 2 * (rings - 2) * segments);
    SubdivRender render("#usda 1.0\n", kScreenSize);

    defineSphereCage(render.stage, 8., segments, rings);
    render.render();
    EXPECT_EQ(cage, render.stat(kUtilityStatTriangleCount));

    render.setPixelDicing(1.f);
    render.render();
    EXPECT_GT(render.stat(kUtilityStatTriangleCount), 4 * cage);

    render.setSubdivisionSurfaces(false);
    render.render();
    EXPECT_EQ(cage, render.stat(kUtilityStatTriangleCount));
}

// Complexity 2 asks the engine for refine level 8 and the refined repr, which the dicing ignores.
TEST(NatronUtilitySubdivRender, TheRefineLevelLeavesTheDicingAlone)
{
    SubdivRender render(std::string("#usda 1.0\n") + cubeAt("Cube", ""));

    render.setComplexity(2.f);
    render.render();
    EXPECT_EQ(cubeTriangles(0), render.stat(kUtilityStatTriangleCount));

    render.setObjectDicing(0.5f);
    render.setComplexity(1.f);
    render.render();
    EXPECT_EQ(cubeTriangles(2), render.stat(kUtilityStatTriangleCount));

    render.setComplexity(2.f);
    render.render();
    EXPECT_EQ(cubeTriangles(2), render.stat(kUtilityStatTriangleCount));

    render.setComplexity(1.5f);
    render.render();
    EXPECT_EQ(cubeTriangles(2), render.stat(kUtilityStatTriangleCount));
}

namespace {
// Syncs /DicingCam through a render index the delegate owns directly because the engine does not expose
// its own. The stage feeds it through the UsdImaging scene indices as the engine's does:
// UsdImagingDelegate samples only inside its sampling camera's shutter, so with none it would hand the
// camera one sample whatever the interval asked.
struct DicingCameraHarness {
    DicingCameraHarness(const std::string& translate,
                        bool cameraMotionBlur,
                        double frame = 0.)
        : layer(SdfLayer::CreateAnonymous(".usda"))
    {
        EXPECT_TRUE(layer->ImportFromString("#usda 1.0\ndef Camera \"DicingCam\" {\n" + translate
                                            + "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n"));

        stage = UsdStage::Open(layer);
        delegate.SetRenderSetting(TfToken(kRenderDelegateUtilityShutterSetting), VtValue(GfVec2d(0., 1.)));
        delegate.SetRenderSetting(TfToken(kUtilitySettingCameraMotionBlur), VtValue(cameraMotionBlur));
        index.reset(HdRenderIndex::New(&delegate, HdDriverVector()));
        EXPECT_TRUE(index != nullptr);
        if (!index) {
            return;
        }
        indices = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
        index->InsertSceneIndex(indices.finalSceneIndex, SdfPath::AbsoluteRootPath());
        indices.stageSceneIndex->SetStage(stage);
        indices.stageSceneIndex->SetTime(UsdTimeCode(frame));
        sync();
    }

    void sync()
    {
        HdTaskSharedPtrVector tasks;
        HdTaskContext context;

        indices.stageSceneIndex->ApplyPendingUpdates();
        index->SyncAll(&tasks, &context);
    }

    std::vector<GfMatrix4d> motion() const
    {
        const UtilityCamera* camera = index ? dynamic_cast<const UtilityCamera*>(index->GetSprim(HdPrimTypeTokens->camera, SdfPath("/DicingCam")))
                                            : nullptr;

        EXPECT_TRUE(camera != nullptr);

        return camera ? camera->transformMotion() : std::vector<GfMatrix4d>();
    }

    SdfLayerRefPtr layer;
    UsdStageRefPtr stage;
    UtilityRenderDelegate delegate;
    std::unique_ptr<HdRenderIndex> index;
    UsdImagingSceneIndices indices;
};

std::vector<GfMatrix4d>
dicingCameraMotion(const std::string& translate,
                   bool cameraMotionBlur,
                   double frame = 0.)
{
    return DicingCameraHarness(translate, cameraMotionBlur, frame).motion();
}

const char* const kMovingTranslate = "    double3 xformOp:translate.timeSamples = { 0: (0, 0, 0), 0.5: (0, 0, 5), 1: (0, 0, 10) }\n";
} // namespace

TEST(NatronUtilitySubdivRender, ADicingCameraRecordsItsTransformOverTheShutter)
{
    const std::vector<GfMatrix4d> moving = dicingCameraMotion(kMovingTranslate, true);

    ASSERT_GT(moving.size(), 1u);
    EXPECT_EQ(GfVec3d(0., 0., 0.), moving.front().ExtractTranslation());
    EXPECT_EQ(GfVec3d(0., 0., 10.), moving.back().ExtractTranslation());
    EXPECT_TRUE(dicingCameraMotion("    double3 xformOp:translate = (0, 0, 3)\n", true).empty());
    EXPECT_TRUE(dicingCameraMotion("    double3 xformOp:translate.timeSamples = { 0: (0, 0, 8), 1: (0, 0, 8) }\n", true).empty());
    EXPECT_TRUE(dicingCameraMotion(kMovingTranslate, false).empty());
}

// The shutter times are relative to the frame, so samples authored around frame 10 give the same motion.
TEST(NatronUtilitySubdivRender, ADicingCameraSamplesTheShutterRelativeToTheFrame)
{
    const std::vector<GfMatrix4d> moving
        = dicingCameraMotion("    double3 xformOp:translate.timeSamples = { 10: (0, 0, 0), 10.5: (0, 0, 5), 11: (0, 0, 10) }\n", true, 10.);

    ASSERT_GT(moving.size(), 1u);
    EXPECT_EQ(GfVec3d(0., 0., 0.), moving.front().ExtractTranslation());
    EXPECT_EQ(GfVec3d(0., 0., 10.), moving.back().ExtractTranslation());
}

TEST(NatronUtilitySubdivRender, ADicingCameraResyncsItsSamplesWithItsTransform)
{
    DicingCameraHarness harness(kMovingTranslate, true);

    ASSERT_GT(harness.motion().size(), 1u);

    const UsdPrim prim = harness.stage->GetPrimAtPath(SdfPath("/DicingCam"));

    ASSERT_TRUE(prim.IsValid());
    ASSERT_TRUE(UsdGeomCamera(prim).GetFocalLengthAttr().Set(60.f));
    harness.sync();
    EXPECT_GT(harness.motion().size(), 1u);

    const UsdAttribute translate = prim.GetAttribute(TfToken("xformOp:translate"));

    ASSERT_TRUE(translate.IsValid());
    translate.Clear();
    ASSERT_TRUE(translate.Set(GfVec3d(0., 0., 3.)));
    harness.sync();
    EXPECT_TRUE(harness.motion().empty());
}

namespace {
const char* const kDicingCamOrder = "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
const char* const kDicingCamAtStart = "    double3 xformOp:translate = (0, 0, 30)\n";
const char* const kDicingCamClose = "    double3 xformOp:translate = (0, 0, 8)\n";
const char* const kDicingCamHeldClose = "    double3 xformOp:translate.timeSamples = { 0: (0, 0, 8), 1: (0, 0, 8) }\n";
const char* const kDicingCamApproaching = "    double3 xformOp:translate.timeSamples = { 0: (0, 0, 30), 0.5: (0, 0, 8), 1: (0, 0, 30) }\n";

struct DicingCamRender {
    std::size_t triangles = 0;
    std::vector<GfVec4f> pixels;
};

// The shutter is (0, 1) at frame 0, so the sample times are the authored times.
DicingCamRender
renderDicedByDicingCam(const char* translate,
                       bool cameraMotionBlur)
{
    SubdivRender render(std::string("#usda 1.0\n") + kLitWhite + cubeAt("Cube", std::string()) + "def Camera \"DicingCam\" {\n" + translate
                            + kDicingCamOrder + "}\n",
                        kScreenSize);
    DicingCamRender result;

    bindWhite(render.stage, "/Cube");
    render.setPixelDicing(4.f);
    render.setDevice(kUtilityDeviceCpu);
    render.setSetting(kUtilitySettingPixelSamples, 1);
    render.setSetting(kUtilitySettingSeed, 1);
    render.setSetting(kUtilitySettingDicingCamera, VtValue(std::string("/DicingCam")));
    render.setSetting(kRenderDelegateUtilityShutterSetting, VtValue(GfVec2d(0., 1.)));
    render.setSetting(kUtilitySettingCameraMotionBlur, VtValue(cameraMotionBlur));
    render.setFrame(0.);
    render.render();
    EXPECT_EQ(std::string(), render.warning()) << translate;
    result.triangles = render.stat(kUtilityStatTriangleCount);
    result.pixels = render.pixels();

    return result;
}
} // namespace

// Its edges are several times longer on the image from the close pose than from the start, so it
// dices finer there, and the shutter's largest rate is the close pose's.
TEST(NatronUtilitySubdivRender, AMovingDicingCameraDicesAtItsNearestApproachWithinTheShutter)
{
    const std::size_t start = renderDicedByDicingCam(kDicingCamAtStart, true).triangles;
    const std::size_t close = renderDicedByDicingCam(kDicingCamClose, true).triangles;

    ASSERT_GT(start, cubeTriangles(0));
    EXPECT_GT(close, start);
    EXPECT_EQ(close, renderDicedByDicingCam(kDicingCamApproaching, true).triangles);
    EXPECT_EQ(start, renderDicedByDicingCam(kDicingCamApproaching, false).triangles);
}

TEST(NatronUtilitySubdivRender, AStillDicingCameraRendersAsBefore)
{
    const DicingCamRender still = renderDicedByDicingCam(kDicingCamClose, true);
    const DicingCamRender held = renderDicedByDicingCam(kDicingCamHeldClose, true);
    const DicingCamRender unblurred = renderDicedByDicingCam(kDicingCamHeldClose, false);
    bool lit = false;

    for (const GfVec4f& pixel : still.pixels) {
        lit = lit || pixel[0] > 0.f;
    }
    EXPECT_TRUE(lit);
    EXPECT_GT(still.triangles, cubeTriangles(0));
    EXPECT_EQ(still.triangles, held.triangles);
    EXPECT_EQ(still.triangles, unblurred.triangles);
    ASSERT_EQ(still.pixels.size(), held.pixels.size());
    ASSERT_EQ(still.pixels.size(), unblurred.pixels.size());

    std::size_t heldDiffers = 0;
    std::size_t unblurredDiffers = 0;

    for (std::size_t i = 0; i < still.pixels.size(); ++i) {
        heldDiffers += still.pixels[i] != held.pixels[i] ? 1 : 0;
        unblurredDiffers += still.pixels[i] != unblurred.pixels[i] ? 1 : 0;
    }
    EXPECT_EQ(0u, heldDiffers);
    EXPECT_EQ(0u, unblurredDiffers);
}
