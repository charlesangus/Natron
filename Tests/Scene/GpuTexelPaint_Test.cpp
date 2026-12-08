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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Gpu/GpuTestDevice.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {
using Paint = gpu::GpuTexelPaint;

static_assert(Paint::kPageSize == TexelPages::kPageSize, "the device pages are TexelPages' pages");
static_assert(Paint::kPageTexels == TexelPages::kPageTexels, "the device pages are TexelPages' pages");
static_assert(Paint::kSeamGutter == TexelPages::kSeamGutter, "the device gutter is TexelPages' gutter");
static_assert(std::size_t(Paint::kPageFloats) == TexelPages::kPageHalves, "the device pages are TexelPages' pages");

// The parallelogram origin + a * u + b * v for a, b in [0, 1].
struct Quad {
    GfVec3d origin;
    GfVec3d u;
    GfVec3d v;
};

struct MeshData {
    std::vector<float> points;
    std::vector<int32_t> triangles;
    std::vector<float> normals;
    std::vector<float> st;
    std::vector<uint8_t> hasSt;

    Paint::Mesh view() const { return Paint::Mesh { points, triangles, normals, st, hasSt }; }

    int triangleCount() const { return int(triangles.size() / 3); }

    GfVec3d corner(int triangle,
                   int k) const
    {
        const std::size_t p = std::size_t(triangles[std::size_t(3 * triangle + k)]);
        return GfVec3d(points[3 * p], points[3 * p + 1], points[3 * p + 2]);
    }
};

// The quad's st runs from (s0, t0) at its origin to (s1, t1) at origin + u + v.
void
addQuad(MeshData* mesh,
        const Quad& quad,
        const GfVec2d& st0,
        const GfVec2d& st1)
{
    const int32_t base = int32_t(mesh->points.size() / 3);
    const GfVec3d corners[4] = { quad.origin, quad.origin + quad.u, quad.origin + quad.u + quad.v, quad.origin + quad.v };
    const GfVec2d st[4] = { st0, GfVec2d(st1[0], st0[1]), st1, GfVec2d(st0[0], st1[1]) };
    const GfVec3d normal = GfGetNormalized(GfCross(quad.u, quad.v));

    for (const GfVec3d& c : corners) {
        mesh->points.insert(mesh->points.end(), { float(c[0]), float(c[1]), float(c[2]) });
    }
    const int order[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    for (const auto& triangle : order) {
        for (int k : triangle) {
            mesh->triangles.push_back(base + k);
            mesh->st.insert(mesh->st.end(), { float(st[k][0]), float(st[k][1]) });
        }
        mesh->normals.insert(mesh->normals.end(), { float(normal[0]), float(normal[1]), float(normal[2]) });
        mesh->hasSt.push_back(1);
    }
}

MeshData
fromTriangulated(const SceneRaster::TriangulatedMesh& source)
{
    MeshData mesh;

    for (const GfVec3f& p : source.worldPoints) {
        mesh.points.insert(mesh.points.end(), { p[0], p[1], p[2] });
    }
    for (const GfVec3i& t : source.triangles) {
        mesh.triangles.insert(mesh.triangles.end(), { t[0], t[1], t[2] });
    }
    for (const GfVec3f& n : source.normals) {
        mesh.normals.insert(mesh.normals.end(), { n[0], n[1], n[2] });
    }
    for (const GfVec2f& st : source.st) {
        mesh.st.insert(mesh.st.end(), { st[0], st[1] });
    }
    mesh.hasSt = source.hasSt;

    return mesh;
}

struct TestCamera {
    Paint::Camera camera;
    GfFrustum frustum;
    GfMatrix4d view;
    GfMatrix4d viewProjection;
};

TestCamera
makeCamera(const SceneRaster::ExplicitCamera& explicitCamera,
           double paintWidth,
           double paintHeight,
           uint32_t mapSize)
{
    TestCamera result;
    SceneRaster::CameraArgs args;

    args.explicitCamera = explicitCamera;
    args.width = int(mapSize);
    args.height = int(mapSize);
    GfFrustum frustum;
    std::string error;
    EXPECT_TRUE(SceneRaster::cameraFrustum(UsdStageRefPtr(), args, &frustum, &error)) << error;
    result.frustum = frustum;
    result.view = frustum.ComputeViewMatrix();
    result.viewProjection = result.view * frustum.ComputeProjectionMatrix();
    std::copy(result.view.data(), result.view.data() + 16, result.camera.worldToCamera.begin());
    std::copy(result.viewProjection.data(), result.viewProjection.data() + 16, result.camera.viewProjection.begin());
    result.camera.perspective = !explicitCamera.orthographic;
    const GfVec3d eye = frustum.GetPosition();
    const GfVec3d toward = -frustum.ComputeViewDirection();
    result.camera.eye = { eye[0], eye[1], eye[2] };
    result.camera.towardCamera = { toward[0], toward[1], toward[2] };
    result.camera.viewWidth = paintWidth;
    result.camera.viewHeight = paintHeight;
    result.camera.mapWidth = mapSize;
    result.camera.mapHeight = mapSize;

    return result;
}

SceneRaster::ExplicitCamera
orthoCamera(double z,
            double viewHeight)
{
    SceneRaster::ExplicitCamera camera;

    camera.cameraToWorld[14] = z;
    camera.viewHeight = viewHeight;
    camera.aspect = 1.;
    camera.orthographic = true;

    return camera;
}

// Looking from eye at the origin, Y up, 2 * tan(fovY / 2) = 1.
SceneRaster::ExplicitCamera
lookAtCamera(const GfVec3d& eye)
{
    SceneRaster::ExplicitCamera camera;

    const GfMatrix4d cameraToWorld = GfMatrix4d().SetLookAt(eye, GfVec3d(0.), GfVec3d(0., 1., 0.)).GetInverse();
    std::copy(cameraToWorld.data(), cameraToWorld.data() + 16, camera.cameraToWorld);
    camera.viewHeight = 1.;
    camera.aspect = 1.;
    camera.orthographic = false;

    return camera;
}

GfVec3d
unproject(const GfMatrix4d& inverse,
          double ndcX,
          double ndcY,
          double ndcZ)
{
    const GfVec4d p = GfVec4d(ndcX, ndcY, ndcZ, 1.) * inverse;

    return GfVec3d(p[0], p[1], p[2]) / p[3];
}

double
viewDepth(const TestCamera& camera,
          const GfVec3d& p)
{
    return -(GfVec4d(p[0], p[1], p[2], 1.) * camera.view)[2];
}

SceneRaster::TriangulatedMesh
toTriangulated(const MeshData& mesh)
{
    SceneRaster::TriangulatedMesh result;

    for (std::size_t i = 0; i + 2 < mesh.points.size(); i += 3) {
        result.worldPoints.emplace_back(mesh.points[i], mesh.points[i + 1], mesh.points[i + 2]);
    }
    for (int t = 0; t < mesh.triangleCount(); ++t) {
        const std::size_t i = std::size_t(3 * t);
        result.triangles.emplace_back(mesh.triangles[i], mesh.triangles[i + 1], mesh.triangles[i + 2]);
        result.faceIndices.push_back(t / 2);
        result.normals.emplace_back(mesh.normals[i], mesh.normals[i + 1], mesh.normals[i + 2]);
        for (std::size_t k = 0; k < 3; ++k) {
            result.st.emplace_back(mesh.st[2 * (i + k)], mesh.st[2 * (i + k) + 1]);
        }
    }
    result.hasSt = mesh.hasSt;

    return result;
}

// A box from a to b, each face's st the cell of a 4 x 3 grid over [0, 1]^2 from firstCell on, inset
// so that no two faces share an st edge.
void
addBox(MeshData* mesh,
       const GfVec3d& a,
       const GfVec3d& b,
       int firstCell)
{
    const GfVec3d size = b - a;
    const GfVec3d x(size[0], 0., 0.);
    const GfVec3d y(0., size[1], 0.);
    const GfVec3d z(0., 0., size[2]);
    const Quad faces[6] = {
        { a + z, x, y },
        { a + x + z, -z, y },
        { a + y + z, x, -z },
        { a, z, y },
        { a, x, z },
        { a + x, -x, y },
    };
    const double margin = 0.03;
    for (int f = 0; f < 6; ++f) {
        const int cell = firstCell + f;
        const GfVec2d st0((cell % 4) / 4. + margin, (cell / 4) / 3. + margin);
        const GfVec2d st1((cell % 4 + 1) / 4. - margin, (cell / 4 + 1) / 3. - margin);
        addQuad(mesh, faces[f], st0, st1);
    }
}

// What Setup::raycast() finds: a target with st in a UDIM tile.
bool
cpuViewHit(const PaintMeshIndex& index,
           const GfFrustum& frustum,
           double u,
           double v,
           PaintMeshIndex::Hit* hit)
{
    return index.raycast(frustum, u, v, hit) && hit->hasSt && (hit->udimTile >= 1001);
}

// Whether the CPU finds another triangle, or none, within reach of (u, v) in the view, so that a
// rasteriser may give that point to either.
bool
nearViewEdge(const PaintMeshIndex& index,
             const GfFrustum& frustum,
             double u,
             double v,
             double reach)
{
    PaintMeshIndex::Hit centre;
    const bool found = cpuViewHit(index, frustum, u, v, &centre);
    bool near = false;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            PaintMeshIndex::Hit other;
            const bool otherFound = cpuViewHit(index, frustum, u + dx * reach, v + dy * reach, &other);
            near = near || (otherFound != found) || (found && ((other.mesh != centre.mesh) || (other.triangle != centre.triangle)));
        }
    }

    return near;
}

// 1 where the ray through the pixel hits the quad more than margin world units inside its edges, 0
// where it misses by more, -1 in between.
int
hitQuad(const Quad& quad,
        const GfVec3d& from,
        const GfVec3d& direction,
        double margin,
        GfVec3d* hit)
{
    const GfVec3d normal = GfCross(quad.u, quad.v);
    const double facing = GfDot(direction, normal);
    if (std::abs(facing) < 1e-12) {
        return 0;
    }
    *hit = from + direction * (GfDot(quad.origin - from, normal) / facing);
    const double lengthU = quad.u.GetLength();
    const double lengthV = quad.v.GetLength();
    const double a = GfDot(*hit - quad.origin, quad.u) / lengthU;
    const double b = GfDot(*hit - quad.origin, quad.v) / lengthV;
    if ((a > margin) && (a < lengthU - margin) && (b > margin) && (b < lengthV - margin)) {
        return 1;
    }
    if ((a < -margin) || (a > lengthU + margin) || (b < -margin) || (b > lengthV + margin)) {
        return 0;
    }

    return -1;
}

struct Cover {
    int mesh = -1;
    int triangle = -1;
    std::array<float, 3> weights {};
};

// Per texel of a size x size UDIM tile, every target triangle covering it by rasterizeTexels(), in
// mesh then triangle order, with its weights.
std::vector<std::vector<Cover>>
cpuSurface(const std::vector<MeshData>& meshes,
           int tile,
           int size)
{
    std::vector<std::vector<Cover>> covers(std::size_t(size) * std::size_t(size));

    for (std::size_t m = 0; m < meshes.size(); ++m) {
        const MeshData& mesh = meshes[m];
        for (int t = 0; t < mesh.triangleCount(); ++t) {
            if (!mesh.hasSt[std::size_t(t)]) {
                continue;
            }
            GfVec2f st[3];
            for (int k = 0; k < 3; ++k) {
                st[k] = GfVec2f(mesh.st[std::size_t(6 * t + 2 * k)], mesh.st[std::size_t(6 * t + 2 * k + 1)]);
            }
            SceneRaster::rasterizeTexels(st, tile, size, 0, 0, size, size, [&](int x, int y, const float* weights) {
                Cover cover;
                cover.mesh = int(m);
                cover.triangle = t;
                std::copy(weights, weights + 3, cover.weights.begin());
                covers[std::size_t(x) + std::size_t(y) * std::size_t(size)].push_back(cover);
            });
        }
    }

    return covers;
}

struct EdgePlacement {
    // Signed, positive inside, in texels.
    std::array<double, 3> distances {};
    std::array<double, 3> weights {};
};

// Texel (x, y)'s centre against the triangle's three edges, placed in the tile as rasterizeTexels()
// places it; false for a degenerate triangle.
bool
placeOnEdges(const MeshData& mesh,
             int triangle,
             int tile,
             int size,
             int x,
             int y,
             EdgePlacement* placement)
{
    const float tileU = float((tile - 1001) % 10);
    const float tileV = float((tile - 1001) / 10);
    double tx[3];
    double ty[3];

    for (int k = 0; k < 3; ++k) {
        tx[k] = (mesh.st[std::size_t(6 * triangle + 2 * k)] - tileU) * double(size);
        ty[k] = (mesh.st[std::size_t(6 * triangle + 2 * k + 1)] - tileV) * double(size);
    }
    const double area = (tx[1] - tx[0]) * (ty[2] - ty[0]) - (ty[1] - ty[0]) * (tx[2] - tx[0]);
    if (area == 0.) {
        return false;
    }
    const double sign = (area > 0.) ? 1. : -1.;
    const double px = x + 0.5;
    const double py = y + 0.5;
    double sum = 0.;
    for (int i = 0; i < 3; ++i) {
        const int a = (i + 1) % 3;
        const int b = (i + 2) % 3;
        const double length = std::hypot(tx[b] - tx[a], ty[b] - ty[a]);
        if (!(length > 0.)) {
            return false;
        }
        const double e = sign * ((tx[b] - tx[a]) * (py - ty[a]) - (ty[b] - ty[a]) * (px - tx[a]));
        placement->distances[std::size_t(i)] = e / length;
        placement->weights[std::size_t(i)] = e;
        sum += e;
    }
    if (!(sum > 0.)) {
        return false;
    }
    for (double& w : placement->weights) {
        w /= sum;
    }

    return true;
}

/**
 * Whether two owners of a texel are both right: its centre lies on an edge of each, within the
 * difference between the device's float corners and rasterizeTexels()' double ones of the same float
 * st, so the edge rule's tie-break falls on whichever side rounding put it. The device's weights
 * are checked against its own triangle.
 **/
bool
edgeTie(const std::vector<MeshData>& meshes,
        const Cover& expected,
        const Paint::SurfaceTexel& got,
        int tile,
        int size,
        int x,
        int y)
{
    const double kTieTexels = 1e-4;

    if ((got.mesh < 0) || (std::size_t(got.mesh) >= meshes.size()) || (got.triangle < 0) || (got.triangle >= meshes[std::size_t(got.mesh)].triangleCount())) {
        return false;
    }
    EdgePlacement cpu;
    EdgePlacement device;
    if (!placeOnEdges(meshes[std::size_t(expected.mesh)], expected.triangle, tile, size, x, y, &cpu) || !placeOnEdges(meshes[std::size_t(got.mesh)], got.triangle, tile, size, x, y, &device)) {
        return false;
    }
    const auto onEdge = [kTieTexels](const EdgePlacement& p) {
        const double nearest = std::min({ std::abs(p.distances[0]), std::abs(p.distances[1]), std::abs(p.distances[2]) });
        const double deepestOut = std::min({ p.distances[0], p.distances[1], p.distances[2] });

        return (nearest <= kTieTexels) && (deepestOut >= -kTieTexels);
    };
    if (!onEdge(cpu) || !onEdge(device)) {
        return false;
    }
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(device.weights[std::size_t(k)], got.weights[std::size_t(k)], 1e-5)
            << "edge tie in tile " << tile << " at texel " << x << ", " << y;
    }

    return true;
}

std::vector<Paint::PageKey>
tilePages(int tile,
          int size)
{
    std::vector<Paint::PageKey> keys;
    const int side = (size + Paint::kPageSize - 1) / Paint::kPageSize;

    for (int py = 0; py < side; ++py) {
        for (int px = 0; px < side; ++px) {
            keys.push_back(Paint::PageKey { tile, 0, px, py });
        }
    }

    return keys;
}

// The step between v and the next half-float of the same sign.
double
halfUlp(double v)
{
    const double magnitude = std::abs(v);
    if (magnitude < std::ldexp(1., -14)) {
        return std::ldexp(1., -24);
    }

    return std::ldexp(1., int(std::floor(std::log2(magnitude))) - 10);
}

double
roundToHalf(double v)
{
    return double(float(GfHalf(float(v))));
}

// The dab's opacity at r from its centre, as TexelSplat's dabAlpha() finds it.
double
dabAlpha(const Paint::Dab& dab,
         double r)
{
    if (!(r <= dab.externalRadius)) {
        return 0.;
    }
    const std::vector<std::pair<double, double>>& stops = dab.opacityStops;
    if (stops.empty()) {
        return dab.opacity;
    }
    const double span = dab.externalRadius - dab.internalRadius;
    double t = (span > 0.) ? (r - dab.internalRadius) / span : ((r < dab.internalRadius) ? 0. : 1.);
    t = std::max(0., std::min(1., t));
    if (t <= stops.front().first) {
        return stops.front().second;
    }
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (t <= stops[i].first) {
            const std::pair<double, double>& a = stops[i - 1];
            const std::pair<double, double>& b = stops[i];
            const double w = (b.first > a.first) ? (t - a.first) / (b.first - a.first) : 1.;

            return a.second + (b.second - a.second) * w;
        }
    }

    return stops.back().second;
}

const std::array<float, 4> kPreColour = { 0.2f, 0.3f, 0.4f, 0.5f };
const float kPreTouched = 0.1f;

void
fillPre(float* data)
{
    for (int t = 0; t < Paint::kPageTexels; ++t) {
        std::copy(kPreColour.begin(), kPreColour.end(), data + 4 * t);
        data[4 * Paint::kPageTexels + t] = kPreTouched;
    }
}

// The flat quad the stroke tests paint: [-1, 1]^2 at z = 0 facing +Z, its st [0, 1]^2, seen whole
// by an orthographic camera at z = 5 over a kPaintSpace x kPaintSpace paint space.
const Quad kFlat = { GfVec3d(-1., -1., 0.), GfVec3d(2., 0., 0.), GfVec3d(0., 2., 0.) };
const double kFlatViewHeight = 2.5;
const double kPaintSpace = 1000.;
const int kFlatTileSize = 128;

GfVec3d
flatWorldAt(double viewX,
            double viewY)
{
    return GfVec3d((viewX / kPaintSpace - 0.5) * kFlatViewHeight, (viewY / kPaintSpace - 0.5) * kFlatViewHeight, 0.);
}

class GpuTexelPaintTest : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);

        if (!Paint::supported(*_device)) {
            GPUTEST_SKIP_TEST() << "the device cannot draw float or visibility attachments";
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _paint.reset(new Paint(*_registry));
    }

    void TearDown() override
    {
        if (_device) {
            _device->waitIdle();
        }
        _paint.reset();
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
    }

    void setMeshes(const std::vector<MeshData>& targets,
                   const std::vector<MeshData>& occluders)
    {
        std::vector<Paint::Mesh> targetViews;
        std::vector<Paint::Mesh> occluderViews;
        for (const MeshData& mesh : targets) {
            targetViews.push_back(mesh.view());
        }
        for (const MeshData& mesh : occluders) {
            occluderViews.push_back(mesh.view());
        }
        const gpu::GpuStatus s = _paint->setMeshes(targetViews, occluderViews);
        ASSERT_TRUE(s.ok()) << s.message;
    }

    // The depth map against rays through each pixel's centre at a target quad turned away from the
    // camera and an occluder in front of it, off-centre so that a flipped row order shows.
    void checkDepthMap(const SceneRaster::ExplicitCamera& explicitCamera)
    {
        const double c = std::cos(30. * M_PI / 180.);
        const double s = std::sin(30. * M_PI / 180.);
        const Quad target = { GfVec3d(-c, -1., s), GfVec3d(2. * c, 0., -2. * s), GfVec3d(0., 2., 0.) };
        const Quad occluder = { GfVec3d(-0.2, 0.1, 1.5), GfVec3d(0.8, 0., 0.), GfVec3d(0., 0.6, 0.) };
        std::vector<MeshData> targets(1);
        std::vector<MeshData> occluders(1);
        addQuad(&targets[0], target, GfVec2d(0.), GfVec2d(1.));
        addQuad(&occluders[0], occluder, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, occluders));

        const uint32_t mapSize = 64;
        const TestCamera camera = makeCamera(explicitCamera, kPaintSpace, kPaintSpace, mapSize);
        gpu::GpuStatus status = _paint->setCamera(camera.camera);
        ASSERT_TRUE(status.ok()) << status.message;
        std::vector<float> depth;
        status = _paint->readDepthMap(depth);
        ASSERT_TRUE(status.ok()) << status.message;
        ASSERT_EQ(std::size_t(mapSize) * mapSize, depth.size());

        const GfMatrix4d inverse = camera.viewProjection.GetInverse();
        const double margin = 0.1;
        int onTarget = 0;
        int onOccluder = 0;
        int empty = 0;
        for (uint32_t y = 0; y < mapSize; ++y) {
            for (uint32_t x = 0; x < mapSize; ++x) {
                const double ndcX = (x + 0.5) / mapSize * 2. - 1.;
                const double ndcY = (y + 0.5) / mapSize * 2. - 1.;
                const GfVec3d from = unproject(inverse, ndcX, ndcY, -1.);
                const GfVec3d direction = unproject(inverse, ndcX, ndcY, 1.) - from;
                GfVec3d targetHit;
                GfVec3d occluderHit;
                const int inTarget = hitQuad(target, from, direction, margin, &targetHit);
                const int inOccluder = hitQuad(occluder, from, direction, margin, &occluderHit);
                const float got = depth[x + y * mapSize];
                if (inOccluder == 1) {
                    const double expected = viewDepth(camera, occluderHit);
                    EXPECT_NEAR(expected, got, 1e-5 * std::max(1., expected)) << "occluder at " << x << ", " << y;
                    ++onOccluder;
                } else if ((inOccluder == 0) && (inTarget == 1)) {
                    const double expected = viewDepth(camera, targetHit);
                    EXPECT_NEAR(expected, got, 1e-5 * std::max(1., expected)) << "target at " << x << ", " << y;
                    ++onTarget;
                } else if ((inOccluder == 0) && (inTarget == 0)) {
                    EXPECT_TRUE(std::isinf(got) && (got > 0.f)) << "nothing at " << x << ", " << y << " holds " << got;
                    ++empty;
                }
            }
        }
        EXPECT_GT(onTarget, 100);
        EXPECT_GT(onOccluder, 20);
        EXPECT_GT(empty, 100);
    }

    // Every texel of every page of the tiles against rasterizeTexels() over the same triangles: the
    // device keeps the last triangle covering a texel, with its weights. A texel whose centre lies
    // on a shared edge within rounding may go to either triangle; edgeTie() checks those and they
    // are not counted against the bound.
    void checkSurface(const std::vector<MeshData>& targets,
                      const std::vector<int>& tiles,
                      int size)
    {
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, std::vector<MeshData>()));
        _paint->setTileSize(size);
        int covered = 0;
        int differing = 0;
        int ties = 0;
        for (int tile : tiles) {
            const std::vector<Paint::PageKey> keys = tilePages(tile, size);
            gpu::GpuStatus s = _paint->prepareSurface(keys);
            ASSERT_TRUE(s.ok()) << s.message;
            const std::vector<std::vector<Cover>> expected = cpuSurface(targets, tile, size);
            for (const Paint::PageKey& key : keys) {
                std::vector<Paint::SurfaceTexel> texels;
                s = _paint->readSurface(key, texels);
                ASSERT_TRUE(s.ok()) << s.message;
                ASSERT_EQ(std::size_t(Paint::kPageTexels), texels.size());
                for (int local = 0; local < Paint::kPageTexels; ++local) {
                    const int x = key.px * Paint::kPageSize + local % Paint::kPageSize;
                    const int y = key.py * Paint::kPageSize + local / Paint::kPageSize;
                    const Paint::SurfaceTexel& got = texels[std::size_t(local)];
                    if ((x >= size) || (y >= size)) {
                        EXPECT_EQ(-1, got.mesh) << "past the tile at " << x << ", " << y;
                        continue;
                    }
                    const std::vector<Cover>& covers = expected[std::size_t(x) + std::size_t(y) * std::size_t(size)];
                    if (!covers.empty()) {
                        ++covered;
                    }
                    const bool sameOwner = covers.empty() ? (got.mesh == -1)
                                                          : ((got.mesh == covers.back().mesh) && (got.triangle == covers.back().triangle));
                    if (!sameOwner) {
                        if (!covers.empty() && edgeTie(targets, covers.back(), got, tile, size, x, y)) {
                            ++ties;
                        } else {
                            ++differing;
                        }
                    }
                    for (const Cover& cover : covers) {
                        if ((cover.mesh == got.mesh) && (cover.triangle == got.triangle)) {
                            for (int k = 0; k < 3; ++k) {
                                EXPECT_NEAR(cover.weights[std::size_t(k)], got.weights[std::size_t(k)], 1e-5)
                                    << "tile " << tile << " texel " << x << ", " << y;
                            }
                        }
                    }
                }
            }
        }
        EXPECT_GT(covered, 0);
        EXPECT_LE(differing, std::max(4, covered / 200)) << "of " << covered << " covered texels, " << ties << " more on shared edges";
    }

    // Lays the dabs on the flat quad, split into batches of `batch` dabs over successive calls, and
    // checks every texel of its four pages within a half-float step of the same formulas in double.
    void checkStroke(const Paint::Brush& brush,
                     const std::vector<Paint::Dab>& dabs,
                     std::size_t batch)
    {
        std::vector<MeshData> targets(1);
        addQuad(&targets[0], kFlat, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, std::vector<MeshData>()));
        const TestCamera camera = makeCamera(orthoCamera(5., kFlatViewHeight), kPaintSpace, kPaintSpace, 256);
        gpu::GpuStatus s = _paint->setCamera(camera.camera);
        ASSERT_TRUE(s.ok()) << s.message;
        _paint->setTileSize(kFlatTileSize);

        const std::vector<Paint::PageKey> keys = tilePages(1001, kFlatTileSize);
        const Paint::ReadPages readPages = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            for (std::size_t i = 0; i < pageKeys.size(); ++i) {
                fillPre(data + i * (std::size_t)Paint::kPageFloats);
            }
            return true;
        };
        for (std::size_t first = 0; first < dabs.size(); first += batch) {
            const std::size_t count = std::min(batch, dabs.size() - first);
            s = _paint->layDabs(brush, std::span<const Paint::Dab>(dabs.data() + first, count), keys, readPages);
            ASSERT_TRUE(s.ok()) << s.message;
        }
        std::vector<float> data;
        std::vector<uint8_t> laid;
        s = _paint->readPages(keys, data, laid);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_EQ(keys.size() * std::size_t(Paint::kPageFloats), data.size());

        int painted = 0;
        int compared = 0;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            std::vector<Paint::SurfaceTexel> surface;
            s = _paint->readSurface(keys[i], surface);
            ASSERT_TRUE(s.ok()) << s.message;
            const float* page = data.data() + i * std::size_t(Paint::kPageFloats);
            bool pageLaid = false;
            for (int local = 0; local < Paint::kPageTexels; ++local) {
                const Paint::SurfaceTexel& texel = surface[std::size_t(local)];
                ASSERT_EQ(0, texel.mesh) << "the quad covers its whole tile";
                GfVec3d p(0.);
                for (int k = 0; k < 3; ++k) {
                    p += targets[0].corner(texel.triangle, k) * double(texel.weights[std::size_t(k)]);
                }
                const GfVec4d clip = GfVec4d(p[0], p[1], p[2], 1.) * camera.viewProjection;
                const double viewX = (clip[0] / clip[3] + 1.) * 0.5 * kPaintSpace;
                const double viewY = (clip[1] / clip[3] + 1.) * 0.5 * kPaintSpace;

                double mask = 0.;
                bool hit = false;
                bool nearEdge = false;
                for (const Paint::Dab& dab : dabs) {
                    double r = 0.;
                    double scale = 1.;
                    if (brush.surfaceFootprint) {
                        const GfVec3d centre(dab.centre[0], dab.centre[1], dab.centre[2]);
                        scale = dab.worldPerUnit;
                        r = (p - centre).GetLength() / scale;
                    } else {
                        r = std::hypot(viewX - dab.centerX, viewY - dab.centerY);
                    }
                    nearEdge = nearEdge || (dab.opacityStops.empty() && (std::abs(r - dab.externalRadius) < 1e-3));
                    const double alpha = dabAlpha(dab, r);
                    if (alpha > 0.) {
                        mask = brush.buildUp ? alpha + mask * (1. - alpha) : std::max(mask, alpha);
                        hit = true;
                    }
                }
                std::array<double, 5> expected = { kPreColour[0], kPreColour[1], kPreColour[2], kPreColour[3], kPreTouched };
                if (hit && (mask > 0.)) {
                    const std::array<double, 4> to = { brush.color[0], brush.color[1], brush.color[2], 1. };
                    for (int c = 0; c < 4; ++c) {
                        if (brush.channels[std::size_t(c)]) {
                            expected[std::size_t(c)] += (to[std::size_t(c)] - expected[std::size_t(c)]) * mask;
                        }
                    }
                    expected[4] = mask + expected[4] * (1. - mask);
                    pageLaid = true;
                    ++painted;
                }
                if (nearEdge) {
                    continue;
                }
                ++compared;
                const float got[5] = { page[4 * local], page[4 * local + 1], page[4 * local + 2], page[4 * local + 3],
                                       page[4 * Paint::kPageTexels + local] };
                for (int c = 0; c < 5; ++c) {
                    const double want = roundToHalf(expected[std::size_t(c)]);
                    EXPECT_LE(std::abs(double(got[c]) - want), halfUlp(want))
                        << "page " << keys[i].px << ", " << keys[i].py << " texel " << local << " channel " << c << ": " << got[c]
                        << " against " << want;
                }
            }
            EXPECT_EQ(pageLaid ? 1 : 0, int(laid[i])) << "page " << keys[i].px << ", " << keys[i].py;
        }
        EXPECT_GT(painted, 200);
        EXPECT_GT(compared, Paint::kPageTexels * 3);
    }

    // The view map and its lookups against PaintMeshIndex::raycast() over a grid of view points on
    // a box standing in front of a larger one, a corner of the larger behind an occluder.
    void checkViewMap(const SceneRaster::ExplicitCamera& explicitCamera)
    {
        std::vector<MeshData> targets(1);
        std::vector<MeshData> occluders(1);
        addBox(&targets[0], GfVec3d(-1.), GfVec3d(1.), 0);
        addBox(&targets[0], GfVec3d(-0.35, -0.2, 1.5), GfVec3d(0.35, 0.5, 2.1), 6);
        addQuad(&occluders[0], { GfVec3d(-1.3, -1.3, 2.4), GfVec3d(0.9, 0., 0.), GfVec3d(0., 0.7, 0.) }, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, occluders));
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build({ toTriangulated(targets[0]) }, { toTriangulated(occluders[0]) }, 1, &error)) << error;

        const uint32_t mapSize = 256;
        const int tileSize = 512;
        const TestCamera camera = makeCamera(explicitCamera, kPaintSpace, kPaintSpace, mapSize);
        gpu::GpuStatus status = _paint->setCamera(camera.camera);
        ASSERT_TRUE(status.ok()) << status.message;
        _paint->setTileSize(tileSize);
        const double reach = 1.5 / mapSize;

        std::vector<Paint::ViewPixel> pixels;
        status = _paint->readViewMap(pixels);
        ASSERT_TRUE(status.ok()) << status.message;
        ASSERT_EQ(std::size_t(mapSize) * mapSize, pixels.size());
        int pixelsCompared = 0;
        for (uint32_t y = 0; y < mapSize; y += 3) {
            for (uint32_t x = 0; x < mapSize; x += 3) {
                const double u = (x + 0.5) / mapSize;
                const double v = (y + 0.5) / mapSize;
                if (nearViewEdge(index, camera.frustum, u, v, reach)) {
                    continue;
                }
                PaintMeshIndex::Hit hit;
                const bool found = index.raycast(camera.frustum, u, v, &hit);
                const Paint::ViewPixel& pixel = pixels[std::size_t(x + y * mapSize)];
                EXPECT_EQ(found ? hit.mesh : -1, pixel.mesh) << "pixel " << x << ", " << y;
                EXPECT_EQ(found ? hit.triangle : -1, pixel.triangle) << "pixel " << x << ", " << y;
                for (int k = 0; found && (k < 3); ++k) {
                    EXPECT_NEAR(hit.barycentrics[k], pixel.weights[std::size_t(k)], 1e-3) << "pixel " << x << ", " << y;
                }
                ++pixelsCompared;
            }
        }
        EXPECT_GT(pixelsCompared, int(mapSize * mapSize / 9 / 2));

        const int grid = 97;
        std::vector<std::array<double, 2>> points;
        for (int j = 0; j < grid; ++j) {
            for (int i = 0; i < grid; ++i) {
                points.push_back({ (i + 0.37) / grid * kPaintSpace, (j + 0.61) / grid * kPaintSpace });
            }
        }
        std::vector<Paint::ViewHit> hits;
        status = _paint->probeView(points, hits);
        ASSERT_TRUE(status.ok()) << status.message;
        ASSERT_EQ(points.size(), hits.size());
        int found = 0;
        int missed = 0;
        int ties = 0;
        for (std::size_t p = 0; p < points.size(); ++p) {
            const double u = points[p][0] / kPaintSpace;
            const double v = points[p][1] / kPaintSpace;
            PaintMeshIndex::Hit hit;
            const bool cpuFound = cpuViewHit(index, camera.frustum, u, v, &hit);
            const Paint::ViewHit& gpu = hits[p];
            const bool same = cpuFound ? ((gpu.mesh == hit.mesh) && (gpu.triangle == hit.triangle)) : (gpu.mesh < 0);
            if (!same) {
                EXPECT_TRUE(nearViewEdge(index, camera.frustum, u, v, reach))
                    << "at " << points[p][0] << ", " << points[p][1] << ": " << gpu.mesh << "/" << gpu.triangle << " against "
                    << (cpuFound ? hit.mesh : -1) << "/" << (cpuFound ? hit.triangle : -1);
                ++ties;
                continue;
            }
            if (!cpuFound) {
                ++missed;
                continue;
            }
            ++found;
            for (int k = 0; k < 3; ++k) {
                EXPECT_NEAR(hit.position[k], gpu.position[std::size_t(k)], 1e-4) << "at " << points[p][0] << ", " << points[p][1];
            }
            for (int k = 0; k < 2; ++k) {
                EXPECT_NEAR(hit.st[k], gpu.st[std::size_t(k)], 1e-5) << "at " << points[p][0] << ", " << points[p][1];
            }
            EXPECT_EQ(hit.udimTile, gpu.tile);
            const double fx = (double(hit.st[0]) - (hit.udimTile - 1001) % 10) * tileSize - 0.5;
            const double fy = (double(hit.st[1]) - (hit.udimTile - 1001) / 10) * tileSize - 0.5;
            const bool onTexelX = std::abs(fx - std::round(fx)) < 1e-2;
            const bool onTexelY = std::abs(fy - std::round(fy)) < 1e-2;
            if (!onTexelX) {
                EXPECT_EQ(int(std::floor(fx)), gpu.bilinearX);
                EXPECT_NEAR(fx - std::floor(fx), gpu.bilinearWeights[0], 1e-2);
            }
            if (!onTexelY) {
                EXPECT_EQ(int(std::floor(fy)), gpu.bilinearY);
                EXPECT_NEAR(fy - std::floor(fy), gpu.bilinearWeights[1], 1e-2);
            }
        }
        // The boxes fill about a fifth of the perspective view.
        EXPECT_GT(found, grid * grid / 6);
        EXPECT_GT(missed, grid * 2);
        EXPECT_LT(ties, grid * grid / 50);
    }

    std::vector<Paint::Dab> strokeDabs(bool surface) const
    {
        std::vector<Paint::Dab> dabs;
        for (int i = 0; i < 10; ++i) {
            Paint::Dab dab;
            dab.centerX = 300. + 45. * i;
            dab.centerY = 450. + 7. * i;
            dab.internalRadius = 40.;
            dab.externalRadius = 80.;
            dab.opacityStops = { { 0., 0.9 }, { 0.5, 0.6 }, { 1., 0. } };
            if (surface) {
                const GfVec3d centre = flatWorldAt(dab.centerX, dab.centerY);
                dab.centre = { centre[0], centre[1], centre[2] };
                dab.worldPerUnit = kFlatViewHeight / kPaintSpace;
            }
            dabs.push_back(dab);
        }

        return dabs;
    }

    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<Paint> _paint;
};

GPU_TEST_F(GpuTexelPaintTest, DepthMapOrthographic)
{
    checkDepthMap(orthoCamera(5., 4.));
}

GPU_TEST_F(GpuTexelPaintTest, DepthMapPerspective)
{
    checkDepthMap(lookAtCamera(GfVec3d(0.4, 0.3, 5.)));
}

GPU_TEST_F(GpuTexelPaintTest, ViewMapOrthographic)
{
    checkViewMap(orthoCamera(5., 3.));
}

GPU_TEST_F(GpuTexelPaintTest, ViewMapPerspective)
{
    checkViewMap(lookAtCamera(GfVec3d(1.8, 1.4, 5.)));
}

GPU_TEST_F(GpuTexelPaintTest, SurfaceAcrossTwoTilesWithOverlap)
{
    std::vector<MeshData> targets(2);
    const Quad wide = { GfVec3d(-1., -1., 0.), GfVec3d(2., 0., 0.), GfVec3d(0., 2., 0.) };
    const Quad small = { GfVec3d(-0.5, -0.5, 0.5), GfVec3d(1., 0.2, 0.), GfVec3d(-0.1, 1., 0.) };
    addQuad(&targets[0], wide, GfVec2d(0.6, 0.1), GfVec2d(1.4, 0.9));
    addQuad(&targets[1], small, GfVec2d(0.2, 0.3), GfVec2d(0.7, 0.6));
    checkSurface(targets, { 1001, 1002 }, 160);
}

GPU_TEST_F(GpuTexelPaintTest, SurfaceOfSeamCube)
{
    UsdStageRefPtr stage = UsdStage::Open(NATRON_TESTS_FIXTURES_DIR "/texture-paint-seam-cube.usda");
    ASSERT_TRUE(bool(stage));
    PaintMeshIndex index;
    PaintMeshIndex::Key key;
    key.meshes.push_back(SdfPath("/Cube"));
    key.stName = TfToken("st");
    std::string error;
    ASSERT_TRUE(index.buildFromStage(stage, key, 1, &error)) << error;
    ASSERT_EQ(1u, index.targets().size());
    checkSurface({ fromTriangulated(index.targets()[0]) }, { 1001 }, 160);
}

GPU_TEST_F(GpuTexelPaintTest, OneDab)
{
    Paint::Brush brush;
    brush.color = { 0.9f, 0.6f, 0.1f };
    brush.channels = { true, true, false, true };
    brush.gutter = false;
    Paint::Dab dab;
    dab.centerX = 520.;
    dab.centerY = 480.;
    dab.internalRadius = 150.;
    dab.externalRadius = 300.;
    dab.opacity = 0.8;
    checkStroke(brush, { dab }, 1);
}

GPU_TEST_F(GpuTexelPaintTest, StrokeBuildUpOverTwoCalls)
{
    Paint::Brush brush;
    brush.color = { 0.1f, 0.7f, 0.95f };
    brush.buildUp = true;
    checkStroke(brush, strokeDabs(false), 5);
}

GPU_TEST_F(GpuTexelPaintTest, StrokeSurfaceFootprint)
{
    Paint::Brush brush;
    brush.color = { 0.7f, 0.2f, 0.4f };
    brush.surfaceFootprint = true;
    checkStroke(brush, strokeDabs(true), 10);
}
} // namespace

#endif // NATRON_HAVE_GPU
