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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/RotoStrokeDabs.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GlInterop.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LivePaintFeed.h"
#include "Engine/Nodes/Scene/StormLiveTextures.h"
#include "Gpu/GpuTestDevice.h"
#include "GpuPaintContext.h"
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

class ScopedEnv {
public:
    // A null value unsets the variable.
    ScopedEnv(const char* name,
              const char* value)
        : _name(name)
    {
        const char* old = std::getenv(name);
        _hadOld = old != nullptr;
        if (old) {
            _old = old;
        }
        if (value) {
            ::setenv(name, value, 1);
        } else {
            ::unsetenv(name);
        }
    }

    ~ScopedEnv()
    {
        if (_hadOld) {
            ::setenv(_name.c_str(), _old.c_str(), 1);
        } else {
            ::unsetenv(_name.c_str());
        }
    }

private:
    std::string _name;
    std::string _old;
    bool _hadOld = false;
};

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    // The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
    // the first EGL use, as the render thread's context is made once.
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0)
        && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::printf("[  SKIPPED ] live paint in GL: %s\n", error.c_str());

    return true;
}

// A Storm-like texture: a 2D array of the format Storm gives float UDIM tiles, with every mip level.
GLuint
makeTextureArray(int size,
                 int layers,
                 int levels,
                 bool half)
{
    GLuint texture = 0;
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &texture);
    glTextureStorage3D(texture, levels, half ? GL_RGBA16F : GL_RGBA32F, size, size, layers);
    const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
    for (int level = 0; level < levels; ++level) {
        glClearTexImage(texture, level, GL_RGBA, GL_FLOAT, zero);
    }

    return texture;
}

int
mipLevels(int size)
{
    int levels = 1;
    while ((size >> levels) > 0) {
        ++levels;
    }

    return levels;
}

std::vector<float>
readLayer(GLuint texture,
          int level,
          int layer,
          int size)
{
    const int width = std::max(1, size >> level);
    std::vector<float> texels(std::size_t(width) * std::size_t(width) * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTextureSubImage(texture, level, 0, 0, layer, width, width, 1, GL_RGBA, GL_FLOAT, GLsizei(texels.size() * sizeof(float)), texels.data());

    return texels;
}

// Fills layer of a texture array and checks that rewrite leaves every texel of it and every counter of
// live as they were, however the texture's rows and alpha are read. The context is current.
void
checkRewriteChangesNothing(LivePaintGl& live,
                           GLuint texture,
                           int layer,
                           int size,
                           bool half,
                           const std::function<std::size_t(const std::vector<LiveGlTexture>&)>& rewrite)
{
    const int levels = mipLevels(size);
    std::vector<float> texels(std::size_t(size) * std::size_t(size) * 4);
    for (std::size_t i = 0; i < texels.size(); ++i) {
        texels[i] = float((i * 31) % 257) / 64.f - 1.f;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTextureSubImage3D(texture, 0, 0, 0, layer, size, size, 1, GL_RGBA, GL_FLOAT, texels.data());
    // Unlike what a box filter of level 0 holds, so that a rebuilt level shows.
    for (int level = 1; level < levels; ++level) {
        const int width = std::max(1, size >> level);
        glTextureSubImage3D(texture, level, 0, 0, layer, width, width, 1, GL_RGBA, GL_FLOAT, texels.data());
    }
    std::vector<std::vector<float>> before;
    for (int level = 0; level < levels; ++level) {
        before.push_back(readLayer(texture, level, layer, size));
    }
    const uint64_t device = live.deviceDeliveries();
    const uint64_t host = live.hostDeliveries();
    const uint64_t stroke = live.strokeDeliveries();
    const uint64_t laid = live.laidDeliveries();

    for (int mode = 0; mode < 4; ++mode) {
        LiveGlTexture held;
        held.id = texture;
        held.layered = true;
        held.layer = layer;
        held.width = size;
        held.height = size;
        held.levels = levels;
        held.half = half;
        held.flip = (mode & 1) != 0;
        held.premultiply = (mode & 2) != 0;
        EXPECT_EQ(std::size_t(1), rewrite(std::vector<LiveGlTexture>(1, held)));
        for (int level = 0; level < levels; ++level) {
            const std::vector<float> after = readLayer(texture, level, layer, size);
            EXPECT_EQ(0, std::memcmp(before[std::size_t(level)].data(), after.data(), after.size() * sizeof(float))) << "level " << level << " mode " << mode;
        }
    }
    EXPECT_EQ(GLenum(GL_NO_ERROR), glGetError());
    EXPECT_FALSE(live.pending());
    EXPECT_EQ(device, live.deviceDeliveries());
    EXPECT_EQ(host, live.hostDeliveries());
    EXPECT_EQ(stroke, live.strokeDeliveries());
    EXPECT_EQ(laid, live.laidDeliveries());
    EXPECT_EQ(0u, live.lastDeliveryWrittenAtNs());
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

    // Lays a dab over the middle pages of a tile whose texture under the stroke has transparent
    // stripes, composes the changed pages on the device, and checks every texel of every rectangle
    // against what LiveTextureStore::rewriteFrozen() writes for the same pages. Through an exportable
    // buffer where the device has one, composed twice: the second compose takes the buffer back from
    // the first and waits for its semaphore. Straight sources compose without waiting, so the next
    // use of the device waits instead. A texture showing only window of the tile, when given, gets
    // the texels of the window, filled from within it.
    void checkCompose(bool premultiplied,
                      const std::optional<RectI>& subWindow = std::nullopt,
                      bool exact = false)
    {
        const int size = 320;
        const RectI window = subWindow ? *subWindow : RectI(0, 0, size, size);
        std::vector<MeshData> targets(1);
        addQuad(&targets[0], kFlat, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, std::vector<MeshData>()));
        const TestCamera camera = makeCamera(orthoCamera(5., kFlatViewHeight), kPaintSpace, kPaintSpace, 256);
        gpu::GpuStatus s = _paint->setCamera(camera.camera);
        ASSERT_TRUE(s.ok()) << s.message;
        _paint->setTileSize(size);

        // Premultiplied, every value a half.
        const auto under = [](int x, int y) {
            std::array<float, 4> texel = { 0.f, 0.f, 0.f, 0.f };
            if (((x / 6 + y / 9) % 3) != 0) {
                const float alpha = 0.25f * float(1 + (x + 2 * y) % 4);
                texel = { alpha * float((x * 3) % 8) / 8.f, alpha * float((y * 5) % 8) / 8.f, alpha * float((x + y) % 4) / 4.f, alpha };
            }
            return texel;
        };
        const auto readUnder = [&under](std::span<const Paint::PageKey> pageKeys, float* data) {
            for (std::size_t i = 0; i < pageKeys.size(); ++i) {
                float* page = data + i * std::size_t(Paint::kPageFloats);
                for (int t = 0; t < Paint::kPageTexels; ++t) {
                    const std::array<float, 4> texel = under(pageKeys[i].px * Paint::kPageSize + t % Paint::kPageSize,
                                                             pageKeys[i].py * Paint::kPageSize + t / Paint::kPageSize);
                    std::copy(texel.begin(), texel.end(), page + 4 * t);
                    page[4 * Paint::kPageTexels + t] = 0.f;
                }
            }
        };
        int belowReads = 0;
        const Paint::ReadPages readPages = [&readUnder](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            readUnder(pageKeys, data);
            return true;
        };
        const Paint::ReadPages readBelow = [&readUnder, &belowReads](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            readUnder(pageKeys, data);
            belowReads += int(pageKeys.size());
            return true;
        };

        std::vector<Paint::PageKey> middle;
        for (int py = 1; py <= 3; ++py) {
            for (int px = 1; px <= 3; ++px) {
                middle.push_back(Paint::PageKey { 1001, 0, px, py });
            }
        }
        Paint::Brush brush;
        brush.color = { 0.8f, 0.3f, 0.1f };
        brush.gutter = false;
        Paint::Dab dab;
        dab.centerX = 520.;
        dab.centerY = 480.;
        dab.internalRadius = 60.;
        dab.externalRadius = 120.;
        dab.opacity = 0.6;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), middle, readPages);
        ASSERT_TRUE(s.ok()) << s.message;
        const std::vector<Paint::PageKey> dirty = _paint->dirtyPages();
        EXPECT_EQ(middle.size(), dirty.size());

        const bool external = premultiplied ? false : _device->info().externalMemoryFd;
        VkSemaphore semaphore = VK_NULL_HANDLE;
        if (external && _device->info().externalSemaphoreFd) {
            s = gpu::createExportableSemaphore(*_device, &semaphore);
            ASSERT_TRUE(s.ok()) << s.message;
        }
        Paint::Compose request;
        request.premultiplied = premultiplied;
        request.below = readBelow;
        request.external = external;
        request.wait = premultiplied;
        if (subWindow) {
            request.windows[std::make_pair(1001, 0)] = { window.x1, window.y1, window.x2, window.y2 };
        }
        if (semaphore != VK_NULL_HANDLE) {
            request.signalSemaphores = std::span<const VkSemaphore>(&semaphore, 1);
        }
        std::vector<Paint::ComposedRect> rects;
        s = _paint->compose(request, rects);
        if (external && s.ok()) {
            const uint64_t generation = _paint->composedGeneration();
            request.pages = dirty;
            request.signalSemaphores = {};
            if (semaphore != VK_NULL_HANDLE) {
                request.waits = std::span<const VkSemaphore>(&semaphore, 1);
            }
            s = _paint->compose(request, rects);
            EXPECT_EQ(generation, _paint->composedGeneration()) << "the buffer is kept while it is large enough";
        }
        if (semaphore != VK_NULL_HANDLE) {
            _device->waitIdle();
            vkDestroySemaphore(_device->device(), semaphore, nullptr);
        }
        ASSERT_TRUE(s.ok()) << s.message;
        EXPECT_TRUE(_paint->dirtyPages().empty()) << "composed pages stop counting as changed";
        ASSERT_EQ(3u, rects.size()) << "a rectangle per row of changed pages";
        if (!subWindow) {
            EXPECT_EQ(premultiplied ? 0 : 16, belowReads) << "the pages around the changed ones are read once";
        }
        std::vector<float> texels;
        s = _paint->readComposed(texels);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_EQ(std::size_t(_paint->composedBytes() / sizeof(float)), texels.size());

        std::vector<uint8_t> laid;
        std::vector<float> published;
        const std::vector<Paint::PageKey> keys = tilePages(1001, size);
        s = _paint->readPages(keys, published, laid);
        ASSERT_TRUE(s.ok()) << s.message;
        const std::string colour = "rgba";
        Paint* const paint = _paint.get();
        const LiveTextureStore::TexelRender render = [&, paint](int tile, const std::string& layer, const RectI& rect, std::vector<float>* rgba) {
            EXPECT_EQ(1001, tile);
            EXPECT_EQ(colour, layer);
            rgba->assign(std::size_t(rect.width()) * std::size_t(rect.height()) * 4, 0.f);
            for (int y = std::max(rect.y1, 0); y < std::min(rect.y2, size); ++y) {
                for (int x = std::max(rect.x1, 0); x < std::min(rect.x2, size); ++x) {
                    const Paint::PageKey key { 1001, 0, x / Paint::kPageSize, y / Paint::kPageSize };
                    std::array<float, 4> texel = under(x, y);
                    if (paint->hasPage(key)) {
                        const std::size_t page = std::size_t(key.py * (size / Paint::kPageSize) + key.px);
                        const int local = (y % Paint::kPageSize) * Paint::kPageSize + x % Paint::kPageSize;
                        const float* from = published.data() + page * std::size_t(Paint::kPageFloats) + 4 * local;
                        texel = { from[0], from[1], from[2], from[3] };
                    }
                    std::copy(texel.begin(), texel.end(), rgba->data() + (std::size_t(y - rect.y1) * std::size_t(rect.width()) + std::size_t(x - rect.x1)) * 4);
                }
            }
            return true;
        };

        // Never dereferenced: the store keys frozen textures by the node's address alone.
        static const char nodeToken = 0;
        const Node* node = reinterpret_cast<const Node*>(&nodeToken);
        const U64 hash = 0xc0de;
        LiveTextureStore& store = LiveTextureStore::instance();
        struct Unfreeze {
            LiveTextureStore& store;
            const Node* node;
            ~Unfreeze()
            {
                (void)store.thaw(node);
                store.clear();
            }
        } unfreeze { store, node };
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(window.width(), window.height());
        ASSERT_TRUE(bool(buffer));
        LiveTextureOrigin origin;
        origin.node = node;
        origin.contentHash = hash;
        origin.layer = colour;
        origin.premultiplied = premultiplied;
        origin.window = window;
        store.insert("natron://gpu-compose-test/rgba", buffer, origin);
        store.freeze(node, hash);

        int compared = 0;
        int paintedFloats = 0;
        int filled = 0;
        for (std::size_t r = 0; r < rects.size(); ++r) {
            const Paint::ComposedRect& rect = rects[r];
            EXPECT_EQ(1001, rect.tile);
            EXPECT_EQ(0, rect.plane);
            const RectI row(Paint::kPageSize, int(r + 1) * Paint::kPageSize, 4 * Paint::kPageSize, int(r + 2) * Paint::kPageSize);
            const RectI expected = row.intersect(window);
            EXPECT_EQ(expected.x1, rect.painted[0]);
            EXPECT_EQ(expected.y1, rect.painted[1]);
            EXPECT_EQ(expected.x2, rect.painted[2]);
            EXPECT_EQ(expected.y2, rect.painted[3]);
            const RectI painted(rect.painted[0], rect.painted[1], rect.painted[2], rect.painted[3]);
            paintedFloats += painted.width() * painted.height() * 4;
            EXPECT_TRUE(RectI(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height).intersect(window) == RectI(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height))
                << "rect " << r << " stays within the window";
            RectI writtenRect;
            std::vector<float> written;
            const LiveTextureStore::Rewritten rewritten = [&writtenRect, &written](const LiveTextureTarget& /*target*/, const RectI& at, const std::vector<float>& rgba) {
                writtenRect = at;
                written = rgba;
            };
            ASSERT_EQ(1u, store.rewriteFrozen(node, 0., 1001, true, painted, render, rewritten));
            ASSERT_EQ(RectI(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height), writtenRect);
            const std::size_t count = std::size_t(rect.width) * std::size_t(rect.height) * 4;
            ASSERT_EQ(count, written.size());
            // What the stored texture holds is what rewritten heard.
            for (int y = writtenRect.y1; y < writtenRect.y2; ++y) {
                const float* stored = buffer->getRow(y - window.y1) + std::size_t(writtenRect.x1 - window.x1) * 4;
                const float* heard = written.data() + std::size_t(y - writtenRect.y1) * std::size_t(writtenRect.width()) * 4;
                ASSERT_TRUE(std::equal(heard, heard + std::size_t(writtenRect.width()) * 4, stored)) << "row " << y;
            }
            ASSERT_EQ(0u, rect.offset % sizeof(float));
            ASSERT_LE(rect.offset / sizeof(float) + count, texels.size());
            const float* got = texels.data() + rect.offset / sizeof(float);
            for (std::size_t i = 0; i < count; ++i) {
                const double want = written[i];
                if (exact) {
                    std::uint32_t gotBits = 0;
                    std::uint32_t wantBits = 0;
                    std::memcpy(&gotBits, got + i, sizeof(gotBits));
                    std::memcpy(&wantBits, written.data() + i, sizeof(wantBits));
                    EXPECT_EQ(wantBits, gotBits)
                        << "rect " << r << " texel " << (i / 4) % std::size_t(rect.width) << ", " << (i / 4) / std::size_t(rect.width) << " channel "
                        << i % 4 << ": " << got[i] << " against " << want;
                }
                EXPECT_LE(std::abs(double(got[i]) - want), halfUlp(want))
                    << "rect " << r << " texel " << (i / 4) % std::size_t(rect.width) << ", " << (i / 4) / std::size_t(rect.width) << " channel "
                    << i % 4 << ": " << got[i] << " against " << want;
                ++compared;
                if (HasFailure()) {
                    return;
                }
            }
            for (std::size_t t = 0; t < count; t += 4) {
                const float* texel = written.data() + t;
                const int x = rect.x + int(t / 4) % rect.width;
                const int y = rect.y + int(t / 4) / rect.width;
                const std::array<float, 4> was = under(x, y);
                if ((texel[3] == 0.f) && ((texel[0] != was[0]) || (texel[1] != was[1]) || (texel[2] != was[2]))) {
                    ++filled;
                }
            }
        }
        if (premultiplied) {
            EXPECT_EQ(compared, paintedFloats) << "a premultiplied texture composes the painted pages only";
        } else {
            EXPECT_GT(compared, paintedFloats) << "the fill band grows the rectangles past the painted pages";
        }
        if (premultiplied) {
            EXPECT_EQ(0, filled) << "a premultiplied texture is not filled";
        } else {
            EXPECT_GT(filled, 100) << "the transparent texels near covered ones are filled";
        }
    }

    /**
     * Paints two strokes into a tile, publishes each to two subscribers on the forced rung, each
     * writing a layer of its own texture array, and checks every texel the composes wrote against
     * what they composed. Both subscribers share the render thread's context, the only one a test
     * has, but each imports into it for itself. A plain GL texture array stands in for Storm's.
     **/
    void checkLivePaint(gpu::GlHandoffPath forced)
    {
        if (skipWithoutGL()) {
            return;
        }
        const ScopedEnv env("NATRON_VIEWER_HANDOFF", nullptr);
        LivePaintGl::setForcedRungForTests(forced);
        struct Unforce {
            ~Unforce() { LivePaintGl::setForcedRungForTests(std::nullopt); }
        } unforce;

        const int size = 320;
        std::vector<MeshData> meshes(1);
        addQuad(&meshes[0], kFlat, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(meshes, std::vector<MeshData>()));
        const TestCamera camera = makeCamera(orthoCamera(5., kFlatViewHeight), kPaintSpace, kPaintSpace, 256);
        gpu::GpuStatus s = _paint->setCamera(camera.camera);
        ASSERT_TRUE(s.ok()) << s.message;
        _paint->setTileSize(size);

        const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            for (std::size_t i = 0; i < pageKeys.size(); ++i) {
                float* page = data + i * std::size_t(Paint::kPageFloats);
                for (int t = 0; t < Paint::kPageTexels; ++t) {
                    const float alpha = ((t % 7) == 0) ? 0.f : 0.5f;
                    page[4 * t] = alpha * 0.25f;
                    page[4 * t + 1] = alpha * 0.5f;
                    page[4 * t + 2] = alpha * 0.75f;
                    page[4 * t + 3] = alpha;
                    page[4 * Paint::kPageTexels + t] = 0.f;
                }
            }
            return true;
        };
        std::vector<Paint::PageKey> middle;
        for (int py = 1; py <= 3; ++py) {
            for (int px = 1; px <= 3; ++px) {
                middle.push_back(Paint::PageKey { 1001, 0, px, py });
            }
        }

        const std::string uri = "natron://live-paint-test/rgba";
        LivePaintFeed::Targets targets;
        LivePaintFeed::Target target;
        target.uri = uri;
        target.layer = 0;
        target.width = size;
        target.height = size;
        target.window = RectI(0, 0, size, size);
        targets[std::make_pair(1001, 0)].push_back(target);

        const int levels = mipLevels(size);
        const int layers[2] = { 1, 0 };
        GLuint textures[2] = { 0, 0 };
        std::unique_ptr<LivePaintGl> consumers[2];
        for (std::unique_ptr<LivePaintGl>& consumer : consumers) {
            consumer.reset(new LivePaintGl([uri](const std::string& wanted) { return wanted == uri; }, []() {}));
        }
        const auto texturesOf = [&](int i) -> LiveGlTextures {
            return [&, i](const std::string& wanted, int layer, int width, int height) {
                std::vector<LiveGlTexture> found;
                if ((wanted == uri) && (layer == 0) && (width == size) && (height == size)) {
                    LiveGlTexture live;
                    live.id = textures[i];
                    live.layered = true;
                    live.layer = layers[i];
                    live.width = size;
                    live.height = size;
                    live.levels = levels;
                    found.push_back(live);
                }
                return found;
            };
        };

        static const char nodeToken = 0;
        const Node* node = reinterpret_cast<const Node*>(&nodeToken);
        LivePaintFeed& feed = LivePaintFeed::instance();
        std::string error;
        bool reached = true;
        std::string reason;
        ASSERT_TRUE(HydraRender::withContext([&](const std::function<void*(const char*)>& getProcAddress) {
            for (int i = 0; i < 2; ++i) {
                textures[i] = makeTextureArray(size, 2, levels, false);
                consumers[i]->prepare(*_device, getProcAddress);
                if (consumers[i]->rung() != gpu::overrideName(forced)) {
                    reached = false;
                    reason = consumers[i]->rungReason();
                }
            }
        },
                                             &error))
            << error;
        struct Release {
            std::unique_ptr<LivePaintGl>* consumers;
            GLuint* textures;
            const Node* node;
            ~Release()
            {
                std::string error;
                (void)HydraRender::withContext([this](const std::function<void*(const char*)>&) {
                    for (int i = 0; i < 2; ++i) {
                        consumers[i]->releaseGL();
                        glDeleteTextures(1, &textures[i]);
                    }
                },
                                               &error);
                LivePaintFeed::instance().endStroke(node);
                LivePaintFeed::instance().dropNode(node);
                consumers[0].reset();
                consumers[1].reset();
            }
        } release { consumers, textures, node };
        if (!reached) {
            std::printf("[  SKIPPED ] the %s rung is out of reach here: %s\n", gpu::overrideName(forced), reason.c_str());

            return;
        }

        ASSERT_TRUE(HydraRender::withContext([&](const std::function<void*(const char*)>&) {
            for (int i = 0; i < 2; ++i) {
                checkRewriteChangesNothing(*consumers[i], textures[i], layers[i], size, false, [&](const std::vector<LiveGlTexture>& held) {
                    return consumers[i]->rewriteHeld(held, _device.get());
                });
                EXPECT_EQ(gpu::overrideName(forced), consumers[i]->rung()) << consumers[i]->rungReason();
            }
        },
                                             &error))
            << error;

        Paint::Brush brush;
        brush.color = { 0.8f, 0.3f, 0.1f };
        brush.gutter = false;
        for (int round = 0; round < 2; ++round) {
            Paint::Dab dab;
            dab.centerX = 480. + 90. * round;
            dab.centerY = 470. + 30. * round;
            dab.internalRadius = 50.;
            dab.externalRadius = 110.;
            dab.opacity = 0.6;
            s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), middle, below);
            ASSERT_TRUE(s.ok()) << s.message;

            Paint::Compose request;
            request.below = below;
            std::vector<Paint::ComposedRect> rects;
            s = feed.publish(node, *_paint, request, targets, &rects);
            ASSERT_TRUE(s.ok()) << s.message;
            ASSERT_FALSE(rects.empty());
            EXPECT_TRUE(consumers[0]->pending() && consumers[1]->pending()) << "round " << round;

            std::vector<float> got[2];
            ASSERT_TRUE(HydraRender::withContext([&](const std::function<void*(const char*)>& getProcAddress) {
                for (int i = 0; i < 2; ++i) {
                    consumers[i]->consume(texturesOf(i), getProcAddress);
                }
                for (int i = 0; i < 2; ++i) {
                    got[i] = readLayer(textures[i], 0, layers[i], size);
                }
            },
                                                 &error))
                << error;
            std::vector<float> composed;
            s = _paint->readComposed(composed);
            ASSERT_TRUE(s.ok()) << s.message;

            for (int i = 0; i < 2; ++i) {
                EXPECT_EQ(gpu::overrideName(forced), consumers[i]->rung()) << consumers[i]->rungReason();
                EXPECT_FALSE(consumers[i]->pending());
                EXPECT_EQ(0u, consumers[i]->readbacks());
                int compared = 0;
                for (const Paint::ComposedRect& rect : rects) {
                    const RectI inside = RectI(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height).intersect(target.window);
                    for (int y = inside.y1; y < inside.y2; ++y) {
                        for (int x = inside.x1; x < inside.x2; ++x) {
                            const std::size_t from = std::size_t(rect.offset / sizeof(float)) + (std::size_t(y - rect.y) * std::size_t(rect.width) + std::size_t(x - rect.x)) * 4;
                            ASSERT_LE(from + 4, composed.size());
                            const float* texel = got[i].data() + (std::size_t(y) * std::size_t(size) + std::size_t(x)) * 4;
                            for (int c = 0; c < 4; ++c) {
                                ASSERT_EQ(composed[from + std::size_t(c)], texel[c])
                                    << "consumer " << i << " round " << round << " texel " << x << ", " << y << " channel " << c;
                            }
                            ++compared;
                        }
                    }
                }
                EXPECT_GT(compared, 3 * 3 * Paint::kPageTexels) << "consumer " << i << " round " << round;
            }
        }
    } // checkLivePaint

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

    // Lays a dab over the middle pages of a 320-texel tile and composes them straight. The pages under
    // it are opaque and transparent stripes; variant shifts those of the pages around the middle ones.
    // With around, the pages around are read with the dabs. belowReads counts the pages compose()
    // read itself. With defer, the dabs are laid deferred, and flushed before compose() with flush;
    // submits counts the submits from the lay through compose().
    void layAndCompose(int variant,
                       bool around,
                       std::vector<float>* texels,
                       int* belowReads,
                       bool defer = false,
                       bool flush = false,
                       uint64_t* submits = nullptr)
    {
        const int size = 320;
        _paint->setTileSize(size);
        const auto readUnder = [variant](std::span<const Paint::PageKey> pageKeys, float* data) {
            for (std::size_t i = 0; i < pageKeys.size(); ++i) {
                const bool middle = (pageKeys[i].px >= 1) && (pageKeys[i].px <= 3) && (pageKeys[i].py >= 1) && (pageKeys[i].py <= 3);
                const int shift = middle ? 0 : variant;
                float* page = data + i * std::size_t(Paint::kPageFloats);
                for (int t = 0; t < Paint::kPageTexels; ++t) {
                    const int x = pageKeys[i].px * Paint::kPageSize + t % Paint::kPageSize;
                    const int y = pageKeys[i].py * Paint::kPageSize + t / Paint::kPageSize;
                    const float alpha = (((x / 5 + y / 7 + shift) % 3) != 0) ? 0.5f : 0.f;
                    page[4 * t] = alpha * float((x + shift) % 4) / 4.f;
                    page[4 * t + 1] = alpha * float((y + 2 * shift) % 8) / 8.f;
                    page[4 * t + 2] = alpha * 0.25f;
                    page[4 * t + 3] = alpha;
                    page[4 * Paint::kPageTexels + t] = 0.f;
                }
            }
        };
        const Paint::ReadPages readPages = [&readUnder](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            readUnder(pageKeys, data);
            return true;
        };
        *belowReads = 0;
        const Paint::ReadPages readBelow = [&readUnder, belowReads](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
            readUnder(pageKeys, data);
            *belowReads += int(pageKeys.size());
            return true;
        };
        std::vector<Paint::PageKey> middle;
        for (int py = 1; py <= 3; ++py) {
            for (int px = 1; px <= 3; ++px) {
                middle.push_back(Paint::PageKey { 1001, 0, px, py });
            }
        }
        const std::vector<Paint::PageKey> ring = around ? _paint->gutterTargets(middle) : std::vector<Paint::PageKey>();
        Paint::Brush brush;
        brush.color = { 0.8f, 0.3f, 0.1f };
        brush.gutter = false;
        Paint::Dab dab;
        dab.centerX = 520.;
        dab.centerY = 480.;
        dab.internalRadius = 60.;
        dab.externalRadius = 120.;
        dab.opacity = 0.6;
        const uint64_t submitsBefore = _paint->counters().submits;
        gpu::GpuStatus s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), middle, readPages, {}, nullptr, ring, nullptr, defer);
        ASSERT_TRUE(s.ok()) << s.message;
        if (flush) {
            s = _paint->flush();
            ASSERT_TRUE(s.ok()) << s.message;
        }
        Paint::Compose request;
        request.below = readBelow;
        std::vector<Paint::ComposedRect> rects;
        s = _paint->compose(request, rects);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_EQ(3u, rects.size());
        if (submits) {
            *submits = _paint->counters().submits - submitsBefore;
        }
        s = _paint->readComposed(*texels);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_FALSE(texels->empty());
    }

    void setUpFlat()
    {
        std::vector<MeshData> targets(1);
        addQuad(&targets[0], kFlat, GfVec2d(0.), GfVec2d(1.));
        ASSERT_NO_FATAL_FAILURE(setMeshes(targets, std::vector<MeshData>()));
        const TestCamera camera = makeCamera(orthoCamera(5., kFlatViewHeight), kPaintSpace, kPaintSpace, 256);
        const gpu::GpuStatus s = _paint->setCamera(camera.camera);
        ASSERT_TRUE(s.ok()) << s.message;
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

GPU_TEST_F(GpuTexelPaintTest, ComposeStraightMatchesRewriteFrozen)
{
    checkCompose(false);
}

GPU_TEST_F(GpuTexelPaintTest, ComposePremultipliedMatchesRewriteFrozen)
{
    checkCompose(true);
}

// The window cuts through the painted pages and the fill band on every side.
GPU_TEST_F(GpuTexelPaintTest, ComposeStraightSubTileWindowMatchesRewriteFrozen)
{
    checkCompose(false, RectI(80, 70, 230, 250));
}

GPU_TEST_F(GpuTexelPaintTest, ComposePremultipliedSubTileWindowMatchesRewriteFrozen)
{
    checkCompose(true, RectI(80, 70, 230, 250));
}

// The device composes every texel the host would write for the same pages bit for bit, the fill band
// and a window cutting through pages included, so that a pen-up has no host texels left to publish.
GPU_TEST_F(GpuTexelPaintTest, ComposeStraightBitExactWithHost)
{
    checkCompose(false, std::nullopt, true);
}

GPU_TEST_F(GpuTexelPaintTest, ComposePremultipliedBitExactWithHost)
{
    checkCompose(true, std::nullopt, true);
}

GPU_TEST_F(GpuTexelPaintTest, ComposeStraightSubTileWindowBitExactWithHost)
{
    checkCompose(false, RectI(80, 70, 230, 250), true);
}

GPU_TEST_F(GpuTexelPaintTest, ComposePremultipliedSubTileWindowBitExactWithHost)
{
    checkCompose(true, RectI(80, 70, 230, 250), true);
}

// Texels a later publishHost() delivers land after a device delivery made before them, though the
// device one is taken from the composed buffer.
GPU_TEST_F(GpuTexelPaintTest, LivePaintHostAfterDeviceInOrder)
{
    if (!_device->info().externalMemoryFd) {
        std::printf("[  SKIPPED ] the device exports no memory\n");

        return;
    }
    const int size = 320;
    std::vector<MeshData> meshes(1);
    addQuad(&meshes[0], kFlat, GfVec2d(0.), GfVec2d(1.));
    ASSERT_NO_FATAL_FAILURE(setMeshes(meshes, std::vector<MeshData>()));
    const TestCamera camera = makeCamera(orthoCamera(5., kFlatViewHeight), kPaintSpace, kPaintSpace, 256);
    gpu::GpuStatus s = _paint->setCamera(camera.camera);
    ASSERT_TRUE(s.ok()) << s.message;
    _paint->setTileSize(size);
    const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        std::fill(data, data + pageKeys.size() * std::size_t(Paint::kPageFloats), 0.f);
        return true;
    };
    const std::vector<Paint::PageKey> pages = { Paint::PageKey { 1001, 0, 2, 2 } };

    const std::string uri = "natron://live-paint-order-test/rgba";
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = 0;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    LivePaintFeed& feed = LivePaintFeed::instance();
    struct Subscribed {
        int id;
        const Node* node;
        ~Subscribed()
        {
            LivePaintFeed::instance().dropNode(node);
            LivePaintFeed::instance().unsubscribe(id);
        }
    } const subscribed { feed.subscribe([uri](const std::string& wanted) { return wanted == uri; }, std::function<void()>()), node };
    feed.setPath(subscribed.id, gpu::GlHandoffPath::ZeroCopyHostSync);

    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    Paint::Dab dab;
    dab.centerX = 512.;
    dab.centerY = 512.;
    dab.internalRadius = 40.;
    dab.externalRadius = 80.;
    dab.opacity = 0.6;
    s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), pages, below);
    ASSERT_TRUE(s.ok()) << s.message;
    Paint::Compose request;
    request.below = below;
    std::vector<Paint::ComposedRect> rects;
    s = feed.publish(node, *_paint, request, targets, &rects);
    ASSERT_TRUE(s.ok()) << s.message;
    ASSERT_FALSE(rects.empty());

    std::vector<LivePaintFeed::ComposedRect> hostRects(1, rects.front());
    hostRects[0].offset = 0;
    feed.publishHost(node, hostRects, std::make_shared<const std::vector<float>>(std::size_t(rects.front().width) * std::size_t(rects.front().height) * 4, 1.f), targets);

    std::vector<bool> onDevice;
    std::vector<uint64_t> sequences;
    feed.consume(subscribed.id, [&](LivePaintFeed::Delivery& delivery) {
        onDevice.push_back(bool(delivery.path));
        sequences.push_back(delivery.sequence);
        LivePaintFeed::Consumed consumed;
        if (delivery.path) {
            EXPECT_TRUE(bool(delivery.lease)) << "a device delivery holds the buffer while the job runs";
        }

        return consumed;
    });
    ASSERT_EQ(2u, onDevice.size());
    EXPECT_TRUE(onDevice[0]) << "the device delivery was made first";
    EXPECT_FALSE(onDevice[1]);
    EXPECT_LT(sequences[0], sequences[1]);
}

// The pages around the painted ones, read with the dabs, compose as compose() reading them itself does.
GPU_TEST_F(GpuTexelPaintTest, ComposeAroundReadWithDabs)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> composed;
    int belowReads = 0;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, false, &composed, &belowReads));
    EXPECT_EQ(16, belowReads);
    _paint->dropPages();

    const uint64_t aroundBefore = _paint->counters().belowPagesRead;
    const uint64_t readBefore = _paint->counters().pagesRead;
    std::vector<float> aroundFirst;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, true, &aroundFirst, &belowReads));
    EXPECT_EQ(0, belowReads) << "compose() reads nothing the dabs read";
    EXPECT_EQ(16u, _paint->counters().belowPagesRead - aroundBefore);
    EXPECT_EQ(9u, _paint->counters().pagesRead - readBefore);
    EXPECT_TRUE(composed == aroundFirst);
}

// A deferred lay goes in the submit of the compose after it, or of a flush(), and composes as a lay
// submitted on its own does.
GPU_TEST_F(GpuTexelPaintTest, DeferredLayComposesInOneSubmit)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> alone;
    int belowReads = 0;
    uint64_t submits = 0;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, true, &alone, &belowReads, false, false, &submits));
    EXPECT_LE(2u, submits) << "a lay not deferred submits on its own";
    _paint->dropPages();

    const uint64_t deferredBefore = _paint->counters().deferredLays;
    std::vector<float> deferred;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, true, &deferred, &belowReads, true, false, &submits));
    EXPECT_EQ(1u, submits) << "the dabs are laid and composed in one submit";
    EXPECT_EQ(1u, _paint->counters().deferredLays - deferredBefore);
    EXPECT_TRUE(alone == deferred);
    _paint->dropPages();

    std::vector<float> flushed;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, true, &flushed, &belowReads, true, true, &submits));
    EXPECT_EQ(2u, submits) << "flush() submits the dabs alone";
    EXPECT_TRUE(alone == flushed);
}

// Pages that change with no paint on the device, after which the painter's pages are dropped as
// every such change drops them, compose from what they hold now, not what was read before.
GPU_TEST_F(GpuTexelPaintTest, ComposeAfterPagesChangeReadsThemAgain)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> before;
    int belowReads = 0;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(0, true, &before, &belowReads));
    _paint->dropPages();

    std::vector<float> after;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(1, true, &after, &belowReads));
    EXPECT_EQ(0, belowReads);
    _paint->dropPages();

    std::vector<float> expected;
    ASSERT_NO_FATAL_FAILURE(layAndCompose(1, false, &expected, &belowReads));
    EXPECT_EQ(16, belowReads);
    EXPECT_FALSE(before == after) << "the pages around changed";
    EXPECT_TRUE(expected == after);
}

// A page read around the stroke that a later dab paints is copied on the device rather than read
// again, and composes as reading it does.
GPU_TEST_F(GpuTexelPaintTest, RingPageLaterPaintedIsNotReadAgain)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    const int size = 320;
    _paint->setTileSize(size);
    const Paint::ReadPages readPages = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        for (std::size_t i = 0; i < pageKeys.size(); ++i) {
            float* page = data + i * std::size_t(Paint::kPageFloats);
            for (int t = 0; t < Paint::kPageTexels; ++t) {
                const float alpha = ((t + pageKeys[i].px) % 3 != 0) ? 0.5f : 0.f;
                page[4 * t] = alpha * 0.1f * float(pageKeys[i].px + 1);
                page[4 * t + 1] = alpha * 0.1f * float(pageKeys[i].py + 1);
                page[4 * t + 2] = alpha * 0.25f;
                page[4 * t + 3] = alpha;
                page[4 * Paint::kPageTexels + t] = 0.f;
            }
        }
        return true;
    };
    std::vector<Paint::PageKey> middle;
    for (int py = 1; py <= 3; ++py) {
        for (int px = 1; px <= 3; ++px) {
            middle.push_back(Paint::PageKey { 1001, 0, px, py });
        }
    }
    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    Paint::Dab dab;
    dab.centerX = 520.;
    dab.centerY = 480.;
    dab.internalRadius = 60.;
    dab.externalRadius = 120.;
    dab.opacity = 0.6;
    const Paint::PageKey edge { 1001, 0, 0, 2 };
    Paint::Dab edgeDab = dab;
    edgeDab.centerX = 0.5 * Paint::kPageSize * kPaintSpace / size;
    edgeDab.centerY = 2.5 * Paint::kPageSize * kPaintSpace / size;
    edgeDab.internalRadius = 20.;
    edgeDab.externalRadius = 40.;
    const auto paintBoth = [&](bool around, std::vector<float>* texels) {
        const std::vector<Paint::PageKey> ring = around ? _paint->gutterTargets(middle) : std::vector<Paint::PageKey>();
        ASSERT_TRUE(std::find(ring.begin(), ring.end(), edge) != ring.end() || !around);
        gpu::GpuStatus s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), middle, readPages, {}, nullptr, ring);
        ASSERT_TRUE(s.ok()) << s.message;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(&edgeDab, 1), std::span<const Paint::PageKey>(&edge, 1), readPages);
        ASSERT_TRUE(s.ok()) << s.message;
        Paint::Compose request;
        request.below = readPages;
        std::vector<Paint::ComposedRect> rects;
        s = _paint->compose(request, rects);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_FALSE(rects.empty());
        s = _paint->readComposed(*texels);
        ASSERT_TRUE(s.ok()) << s.message;
    };

    std::vector<float> expected;
    ASSERT_NO_FATAL_FAILURE(paintBoth(false, &expected));
    _paint->dropPages();
    const Paint::Counters before = _paint->counters();
    std::vector<float> got;
    ASSERT_NO_FATAL_FAILURE(paintBoth(true, &got));
    EXPECT_EQ(1u, _paint->counters().belowPagesReused - before.belowPagesReused);
    EXPECT_EQ(9u, _paint->counters().pagesRead - before.pagesRead) << "the edge page was read once, around the stroke";
    EXPECT_TRUE(expected == got);
}

namespace {
    // Caps every painter's atlases for the scope of a test.
    struct BudgetForTest {
        explicit BudgetForTest(uint64_t bytes)
        {
            Paint::setBudgetForTests(bytes);
        }

        ~BudgetForTest()
        {
            Paint::setBudgetForTests(0);
        }
    };

    const int kResidentSize = 320;
    const uint64_t kResidentIdentity = 7;

    // A base tile whose values halves hold exactly, so that host pages and the resident tile agree bit for bit.
    void residentBaseTexel(int x,
                           int y,
                           float* rgba)
    {
        const float alpha = (((x / 5 + y / 7) % 3) != 0) ? 0.5f : 0.f;
        rgba[0] = alpha * float(x % 4) / 4.f;
        rgba[1] = alpha * float(y % 8) / 8.f;
        rgba[2] = alpha * 0.25f;
        rgba[3] = alpha;
    }

    std::vector<uint16_t> residentBaseRows(int firstRow,
                                           int rows)
    {
        std::vector<uint16_t> halves(std::size_t(rows) * kResidentSize * 4);
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < kResidentSize; ++x) {
                float rgba[4];
                residentBaseTexel(x, firstRow + y, rgba);
                for (int c = 0; c < 4; ++c) {
                    halves[(std::size_t(y) * kResidentSize + x) * 4 + c] = GfHalf(rgba[c]).bits();
                }
            }
        }

        return halves;
    }
} // anonymous namespace

/**
 * @brief Lays layAndCompose()'s stroke over residentBaseTexel()'s tile and composes it, counting the
 * pages read on the host, around the stroke or under it.
 **/
static void
layOverResidentBase(Paint& paint,
                    std::vector<float>* texels,
                    int* hostReads)
{
    paint.setTileSize(kResidentSize);
    *hostReads = 0;
    const Paint::ReadPages readPages = [hostReads](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        for (std::size_t i = 0; i < pageKeys.size(); ++i) {
            float* page = data + i * std::size_t(Paint::kPageFloats);
            for (int t = 0; t < Paint::kPageTexels; ++t) {
                residentBaseTexel(pageKeys[i].px * Paint::kPageSize + t % Paint::kPageSize,
                                  pageKeys[i].py * Paint::kPageSize + t / Paint::kPageSize,
                                  page + 4 * t);
                page[4 * Paint::kPageTexels + t] = 0.f;
            }
        }
        *hostReads += int(pageKeys.size());

        return true;
    };
    std::vector<Paint::PageKey> middle;
    for (int py = 1; py <= 3; ++py) {
        for (int px = 1; px <= 3; ++px) {
            middle.push_back(Paint::PageKey { 1001, 0, px, py });
        }
    }
    const std::vector<Paint::PageKey> ring = paint.gutterTargets(middle);
    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    Paint::Dab dab;
    dab.centerX = 520.;
    dab.centerY = 480.;
    dab.internalRadius = 60.;
    dab.externalRadius = 120.;
    dab.opacity = 0.6;
    gpu::GpuStatus s = paint.layDabs(brush, std::span<const Paint::Dab>(&dab, 1), middle, readPages, {}, nullptr, ring);
    ASSERT_TRUE(s.ok()) << s.message;
    Paint::Compose request;
    request.below = readPages;
    std::vector<Paint::ComposedRect> rects;
    s = paint.compose(request, rects);
    ASSERT_TRUE(s.ok()) << s.message;
    ASSERT_FALSE(rects.empty());
    s = paint.readComposed(*texels);
    ASSERT_TRUE(s.ok()) << s.message;
    ASSERT_FALSE(texels->empty());
}

static void
readResidentAs(Paint& paint,
               uint64_t identity)
{
    paint.setResidentRead([identity](const Paint::PageKey&, uint64_t* out) {
        *out = identity;

        return true;
    });
}

// Pages expanded on the device from a resident tile compose bit for bit as the same pages read on the host.
GPU_TEST_F(GpuTexelPaintTest, ResidentFetchMatchesHostUpload)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> expected;
    int hostReads = 0;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &expected, &hostReads));
    EXPECT_LT(0, hostReads);
    _paint->dropPages();

    for (int row = 0; row < kResidentSize; row += 64) {
        const std::vector<uint16_t> halves = residentBaseRows(row, 64);
        const gpu::GpuStatus s = _paint->uploadResident(1001, 0, kResidentIdentity, kResidentSize, row, 64, halves);
        ASSERT_TRUE(s.ok()) << s.message;
    }
    ASSERT_TRUE(_paint->residentReady(1001, 0, kResidentIdentity));
    EXPECT_EQ(Paint::residentTileBytes(kResidentSize), _paint->residentBytes());
    readResidentAs(*_paint, kResidentIdentity);
    const Paint::Counters before = _paint->counters();
    std::vector<float> got;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &got, &hostReads));
    EXPECT_EQ(0, hostReads);
    EXPECT_EQ(0u, _paint->counters().pagesRead - before.pagesRead);
    EXPECT_LT(0u, _paint->counters().pagesFromResident - before.pagesFromResident);
    EXPECT_TRUE(expected == got);

    _paint->setResidentRead(nullptr);
    _paint->dropResidents();
    EXPECT_EQ(0u, _paint->residentBytes());
}

// A resident tile past the budget is refused holding nothing, and its pages are read on the host.
GPU_TEST_F(GpuTexelPaintTest, ResidentOverBudgetFallsBack)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> expected;
    int hostReads = 0;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &expected, &hostReads));
    const int expectedReads = hostReads;
    _paint->dropPages();

    {
        const BudgetForTest budget(_paint->atlasBytes() + Paint::residentTileBytes(kResidentSize) - 1);
        const std::vector<uint16_t> halves = residentBaseRows(0, 64);
        const gpu::GpuStatus s = _paint->uploadResident(1001, 0, kResidentIdentity, kResidentSize, 0, 64, halves);
        EXPECT_FALSE(s.ok());
    }
    EXPECT_EQ(0u, _paint->residentBytes());
    EXPECT_FALSE(_paint->residentReady(1001, 0, kResidentIdentity));

    readResidentAs(*_paint, kResidentIdentity);
    const Paint::Counters before = _paint->counters();
    std::vector<float> got;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &got, &hostReads));
    EXPECT_EQ(expectedReads, hostReads);
    EXPECT_EQ(0u, _paint->counters().pagesFromResident - before.pagesFromResident);
    EXPECT_TRUE(expected == got);
    _paint->setResidentRead(nullptr);
}

// A resident tile still uploading, or uploaded with another identity, is not read from.
GPU_TEST_F(GpuTexelPaintTest, ResidentNotReadyFallsBackPerPage)
{
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    std::vector<float> expected;
    int hostReads = 0;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &expected, &hostReads));
    const int expectedReads = hostReads;
    _paint->dropPages();

    const std::vector<uint16_t> first = residentBaseRows(0, 64);
    gpu::GpuStatus s = _paint->uploadResident(1001, 0, kResidentIdentity, kResidentSize, 0, 64, first);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_FALSE(_paint->residentReady(1001, 0, kResidentIdentity));
    readResidentAs(*_paint, kResidentIdentity);
    Paint::Counters before = _paint->counters();
    std::vector<float> partial;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &partial, &hostReads));
    EXPECT_EQ(expectedReads, hostReads);
    EXPECT_EQ(0u, _paint->counters().pagesFromResident - before.pagesFromResident);
    EXPECT_TRUE(expected == partial);
    _paint->dropPages();

    for (int row = 64; row < kResidentSize; row += 64) {
        const std::vector<uint16_t> halves = residentBaseRows(row, 64);
        s = _paint->uploadResident(1001, 0, kResidentIdentity, kResidentSize, row, 64, halves);
        ASSERT_TRUE(s.ok()) << s.message;
    }
    ASSERT_TRUE(_paint->residentReady(1001, 0, kResidentIdentity));
    readResidentAs(*_paint, kResidentIdentity + 1);
    before = _paint->counters();
    std::vector<float> stale;
    ASSERT_NO_FATAL_FAILURE(layOverResidentBase(*_paint, &stale, &hostReads));
    EXPECT_EQ(expectedReads, hostReads);
    EXPECT_EQ(0u, _paint->counters().pagesFromResident - before.pagesFromResident);
    EXPECT_TRUE(expected == stale);

    _paint->setResidentRead(nullptr);
    _paint->dropResidents();
}

namespace {
    // Holds how long a device delivery stays untaken before its subscriber is skipped.
    struct LaggingForTest {
        explicit LaggingForTest(std::chrono::milliseconds lag)
        {
            LivePaintFeed::setLaggingForTests(lag);
        }

        ~LaggingForTest()
        {
            LivePaintFeed::setLaggingForTests(std::chrono::milliseconds(0));
        }
    };

    struct Subscribed {
        int id;
        const Node* node;

        ~Subscribed()
        {
            LivePaintFeed::instance().dropNode(node);
            LivePaintFeed::instance().unsubscribe(id);
        }
    };
} // anonymous namespace

// A publish while a subscriber has not taken the last device delivery composes nothing; taking it wakes
// the node's drain, which composes the pages deferred with no further paint.
GPU_TEST_F(GpuTexelPaintTest, LivePaintComposesOncePerDelivery)
{
    if (!_device->info().externalMemoryFd) {
        std::printf("[  SKIPPED ] the device exports no memory\n");

        return;
    }
    const LaggingForTest lagging(std::chrono::hours(1));
    const int size = 320;
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    _paint->setTileSize(size);
    const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        std::fill(data, data + pageKeys.size() * std::size_t(Paint::kPageFloats), 0.f);
        return true;
    };

    const std::string uri = "natron://live-paint-once-test/rgba";
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = 0;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    LivePaintFeed& feed = LivePaintFeed::instance();
    const Subscribed subscribed { feed.subscribe([uri](const std::string& wanted) { return wanted == uri; }, std::function<void()>()), node };
    feed.setPath(subscribed.id, gpu::GlHandoffPath::ZeroCopyHostSync);

    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    const auto lay = [&](int px, int py) {
        Paint::Dab dab;
        dab.centerX = (double(px) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.centerY = (double(py) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.internalRadius = 20.;
        dab.externalRadius = 40.;
        dab.opacity = 0.6;
        const Paint::PageKey page { 1001, 0, px, py };
        return _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), std::span<const Paint::PageKey>(&page, 1), below);
    };
    std::vector<std::vector<Paint::PageKey>> delivered;
    const auto consume = [&]() {
        feed.consume(subscribed.id, [&](LivePaintFeed::Delivery& delivery) {
            delivered.push_back(delivery.pages);

            return LivePaintFeed::Consumed();
        });
    };
    Paint::Compose request;
    request.below = below;
    int drains = 0;
    gpu::GpuStatus drained;
    feed.setDrain(node, [&]() {
        ++drains;
        drained = feed.publish(node, *_paint, request, targets, nullptr);
    });

    gpu::GpuStatus s = lay(1, 1);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(1u, _paint->counters().composes);

    s = lay(3, 1);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(1u, _paint->counters().composes) << "the first delivery was not taken yet";
    EXPECT_FALSE(_paint->dirtyPages().empty()) << "the pages wait in the paint";
    EXPECT_TRUE(feed.owes(node));

    // The pen pauses: nothing is laid or published from here but by the drain.
    consume();
    ASSERT_EQ(1u, delivered.size());
    EXPECT_TRUE(delivered[0] == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 1, 1 } }));
    EXPECT_EQ(1, drains) << "taking the delivery wakes the drain";
    EXPECT_TRUE(drained.ok()) << drained.message;
    EXPECT_EQ(2u, _paint->counters().composes) << "the deferred tail composes with no further paint";
    EXPECT_FALSE(feed.owes(node));
    consume();
    ASSERT_EQ(2u, delivered.size());
    EXPECT_TRUE(delivered[1] == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 3, 1 } })) << "the deferred tail";
    EXPECT_EQ(1, drains) << "nothing was deferred meanwhile";

    s = lay(3, 3);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(3u, _paint->counters().composes);
    s = lay(1, 3);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(3u, _paint->counters().composes) << "the third delivery was not taken yet";
    consume();
    EXPECT_EQ(2, drains);
    EXPECT_EQ(4u, _paint->counters().composes);
    consume();
    ASSERT_EQ(4u, delivered.size());
    EXPECT_TRUE(delivered[2] == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 3, 3 } }));
    EXPECT_TRUE(delivered[3] == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 1, 3 } }));
    feed.setDrain(node, nullptr);
}

// A stroke's last publish composes over a delivery not taken yet instead of deferring, and endStroke()
// keeps it: the subscriber takes the stroke's final texels and only then forgets the node. A host
// rewrite of the pages it took is not delivered to it again, while a subscriber that took nothing,
// and pages it never took, still get theirs.
GPU_TEST_F(GpuTexelPaintTest, LivePaintStrokesLastDeliveryOutlivesEndStroke)
{
    if (!_device->info().externalMemoryFd) {
        std::printf("[  SKIPPED ] the device exports no memory\n");

        return;
    }
    const LaggingForTest lagging(std::chrono::hours(1));
    const int size = 320;
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    _paint->setTileSize(size);
    const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        std::fill(data, data + pageKeys.size() * std::size_t(Paint::kPageFloats), 0.f);
        return true;
    };

    const std::string uri = "natron://live-paint-last-test/rgba";
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = 0;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    LivePaintFeed& feed = LivePaintFeed::instance();
    const auto wants = [uri](const std::string& wanted) { return wanted == uri; };
    const Subscribed taker { feed.subscribe(wants, std::function<void()>()), node };
    const Subscribed idle { feed.subscribe(wants, std::function<void()>()), node };
    feed.setPath(taker.id, gpu::GlHandoffPath::ZeroCopyHostSync);
    feed.setPath(idle.id, gpu::GlHandoffPath::ZeroCopyHostSync);

    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    const auto lay = [&](int px, int py) {
        Paint::Dab dab;
        dab.centerX = (double(px) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.centerY = (double(py) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.internalRadius = 20.;
        dab.externalRadius = 40.;
        dab.opacity = 0.6;
        const Paint::PageKey page { 1001, 0, px, py };
        return _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), std::span<const Paint::PageKey>(&page, 1), below);
    };
    struct Taken {
        std::vector<Paint::PageKey> pages;
        bool device = false;
        bool last = false;
    };
    std::vector<std::string> events;
    const auto consume = [&](int id, std::vector<Taken>* taken) {
        feed.consume(id, [&](LivePaintFeed::Delivery& delivery) {
            Taken entry;
            entry.pages = delivery.pages;
            entry.device = delivery.path.has_value();
            entry.last = delivery.lastOfStroke;
            taken->push_back(entry);
            events.push_back("deliver");

            return LivePaintFeed::Consumed(); }, [&](const Node* forgotten) {
            if (forgotten == node) {
                events.push_back("forget");
            } });
    };
    Paint::Compose request;
    request.below = below;

    gpu::GpuStatus s = lay(1, 1);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(1u, _paint->counters().composes);
    s = lay(3, 1);
    ASSERT_TRUE(s.ok()) << s.message;
    s = feed.publish(node, *_paint, request, targets, nullptr, true);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(2u, _paint->counters().composes) << "the last publish composes over the delivery not taken yet";
    EXPECT_FALSE(feed.owes(node));

    feed.endStroke(node);
    EXPECT_TRUE(feed.pending(taker.id)) << "the stroke's last delivery outlives its end";
    std::vector<Taken> taken;
    consume(taker.id, &taken);
    ASSERT_EQ(1u, taken.size());
    EXPECT_TRUE(taken[0].device);
    EXPECT_TRUE(taken[0].last);
    EXPECT_TRUE(taken[0].pages == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 1, 1 }, Paint::PageKey { 1001, 0, 3, 1 } }));
    EXPECT_TRUE(events == std::vector<std::string>({ "deliver", "forget" })) << "the node is forgotten once its last delivery is taken";
    EXPECT_FALSE(feed.pending(taker.id));

    const auto pageRect = [](int px, int py) {
        LivePaintFeed::ComposedRect rect;
        rect.tile = 1001;
        rect.plane = 0;
        rect.x = px * Paint::kPageSize;
        rect.y = py * Paint::kPageSize;
        rect.width = Paint::kPageSize;
        rect.height = Paint::kPageSize;
        rect.painted = { rect.x, rect.y, rect.x + rect.width, rect.y + rect.height };
        return rect;
    };
    const std::shared_ptr<const std::vector<float>> texels = std::make_shared<const std::vector<float>>(std::size_t(Paint::kPageTexels) * 4, 0.5f);
    feed.publishHost(node, std::vector<LivePaintFeed::ComposedRect>(1, pageRect(1, 1)), texels, targets, true);
    EXPECT_FALSE(feed.pending(taker.id)) << "the subscriber shows the page's last texels already";
    feed.publishHost(node, std::vector<LivePaintFeed::ComposedRect>(1, pageRect(1, 3)), texels, targets, true);
    EXPECT_TRUE(feed.pending(taker.id)) << "a page no device delivery carried";
    taken.clear();
    consume(taker.id, &taken);
    ASSERT_EQ(1u, taken.size());
    EXPECT_FALSE(taken[0].device);
    feed.publishHost(node, std::vector<LivePaintFeed::ComposedRect>(1, pageRect(3, 1)), texels, targets);
    EXPECT_TRUE(feed.pending(taker.id)) << "a rewrite without unlessShown is delivered";
    consume(taker.id, &taken);

    // The idle subscriber took nothing of the stroke, so every rewrite reaches it after its delivery.
    taken.clear();
    consume(idle.id, &taken);
    ASSERT_EQ(4u, taken.size());
    EXPECT_TRUE(taken[0].device && taken[0].last);
    EXPECT_FALSE(taken[1].device || taken[2].device || taken[3].device);
}

// A subscriber that never takes its deliveries holds back no other: the one that takes them gets every
// publish, and once the first lags it no longer grows what each compose writes.
GPU_TEST_F(GpuTexelPaintTest, LivePaintSlowSubscriberDoesNotBlock)
{
    if (!_device->info().externalMemoryFd) {
        std::printf("[  SKIPPED ] the device exports no memory\n");

        return;
    }
    std::unique_ptr<LaggingForTest> lagging(new LaggingForTest(std::chrono::hours(1)));
    const int size = 320;
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    _paint->setTileSize(size);
    const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        std::fill(data, data + pageKeys.size() * std::size_t(Paint::kPageFloats), 0.f);
        return true;
    };

    const std::string uri = "natron://live-paint-slow-test/rgba";
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = 0;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    LivePaintFeed& feed = LivePaintFeed::instance();
    const auto wants = [uri](const std::string& wanted) { return wanted == uri; };
    const Subscribed shown { feed.subscribe(wants, std::function<void()>()), node };
    const Subscribed hidden { feed.subscribe(wants, std::function<void()>()), node };
    feed.setPath(shown.id, gpu::GlHandoffPath::ZeroCopyHostSync);
    feed.setPath(hidden.id, gpu::GlHandoffPath::ZeroCopyHostSync);
    int drains = 0;
    feed.setDrain(node, [&drains]() { ++drains; });

    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    Paint::Compose request;
    request.below = below;
    std::vector<std::vector<Paint::PageKey>> delivered;
    const auto paintPage = [&](int px, int py) {
        Paint::Dab dab;
        dab.centerX = (double(px) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.centerY = (double(py) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.internalRadius = 20.;
        dab.externalRadius = 40.;
        dab.opacity = 0.6;
        const Paint::PageKey page { 1001, 0, px, py };
        gpu::GpuStatus s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), std::span<const Paint::PageKey>(&page, 1), below);
        ASSERT_TRUE(s.ok()) << s.message;
        s = feed.publish(node, *_paint, request, targets, nullptr);
        ASSERT_TRUE(s.ok()) << s.message;
        const std::size_t before = delivered.size();
        feed.consume(shown.id, [&](LivePaintFeed::Delivery& delivery) {
            delivered.push_back(delivery.pages);

            return LivePaintFeed::Consumed();
        });
        ASSERT_EQ(before + 1, delivered.size()) << "the shown subscriber gets every publish";
        const std::vector<Paint::PageKey>& pages = delivered.back();
        EXPECT_TRUE(std::find(pages.begin(), pages.end(), page) != pages.end());
    };

    ASSERT_NO_FATAL_FAILURE(paintPage(1, 1));
    ASSERT_NO_FATAL_FAILURE(paintPage(3, 1));
    EXPECT_EQ(2u, _paint->counters().composes);
    EXPECT_TRUE(feed.pending(hidden.id));

    // The hidden subscriber's delivery is now past its lag: it is skipped, and owed the pages instead.
    lagging.reset();
    lagging.reset(new LaggingForTest(std::chrono::milliseconds(1)));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ASSERT_NO_FATAL_FAILURE(paintPage(3, 3));
    EXPECT_EQ(3u, _paint->counters().composes);
    EXPECT_TRUE(delivered.back() == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 3, 3 } }))
        << "the skipped subscriber's pages are no longer composed for it";
    ASSERT_NO_FATAL_FAILURE(paintPage(1, 3));
    EXPECT_EQ(4u, _paint->counters().composes);
    EXPECT_FALSE(feed.owes(node)) << "only the skipped subscriber is owed pages";
    EXPECT_EQ(0, drains);

    // Back, it is handed nothing stale and wakes the drain to compose what it is owed.
    EXPECT_TRUE(feed.pending(hidden.id));
    int stale = 0;
    feed.consume(hidden.id, [&stale](LivePaintFeed::Delivery&) {
        ++stale;

        return LivePaintFeed::Consumed();
    });
    EXPECT_EQ(0, stale);
    EXPECT_EQ(1, drains);
    EXPECT_TRUE(feed.owes(node));
    feed.setDrain(node, nullptr);
}

// A compose that fails once submitted leaves no delivery waiting on the ready semaphore it never
// signals: one not taken yet is dropped and owed, one being taken says so, and new semaphores follow.
GPU_TEST_F(GpuTexelPaintTest, LivePaintFailedAsyncComposeWaitsOnNothing)
{
    if (!_device->info().externalMemoryFd || !_device->info().externalSemaphoreFd) {
        std::printf("[  SKIPPED ] the device exports no memory or semaphores\n");

        return;
    }
    const LaggingForTest lagging(std::chrono::hours(1));
    const int size = 320;
    ASSERT_NO_FATAL_FAILURE(setUpFlat());
    _paint->setTileSize(size);
    const Paint::ReadPages below = [](std::span<const Paint::PageKey> pageKeys, float* data, std::string*) {
        std::fill(data, data + pageKeys.size() * std::size_t(Paint::kPageFloats), 0.f);
        return true;
    };

    const std::string uri = "natron://live-paint-failed-test/rgba";
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = 0;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);
    LivePaintFeed& feed = LivePaintFeed::instance();
    const Subscribed subscribed { feed.subscribe([uri](const std::string& wanted) { return wanted == uri; }, std::function<void()>()), node };
    feed.setPath(subscribed.id, gpu::GlHandoffPath::ZeroCopy);

    Paint::Brush brush;
    brush.color = { 0.8f, 0.3f, 0.1f };
    brush.gutter = false;
    Paint::Compose request;
    request.below = below;
    const auto paintPage = [&](int px, int py) {
        Paint::Dab dab;
        dab.centerX = (double(px) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.centerY = (double(py) + 0.5) * Paint::kPageSize * kPaintSpace / size;
        dab.internalRadius = 20.;
        dab.externalRadius = 40.;
        dab.opacity = 0.6;
        const Paint::PageKey page { 1001, 0, px, py };
        gpu::GpuStatus s = _paint->layDabs(brush, std::span<const Paint::Dab>(&dab, 1), std::span<const Paint::PageKey>(&page, 1), below);
        ASSERT_TRUE(s.ok()) << s.message;
        s = feed.publish(node, *_paint, request, targets, nullptr);
        ASSERT_TRUE(s.ok()) << s.message;
    };

    // Not taken yet when the failure is found.
    ASSERT_NO_FATAL_FAILURE(paintPage(1, 1));
    EXPECT_TRUE(feed.pending(subscribed.id));
    feed.composeFailed(node);
    EXPECT_FALSE(feed.pending(subscribed.id)) << "no delivery waits on the dead semaphore";
    EXPECT_TRUE(feed.owes(node));
    gpu::GpuStatus s = _paint->awaitCompose();
    ASSERT_TRUE(s.ok()) << s.message;

    // Being taken when the failure is found.
    ASSERT_NO_FATAL_FAILURE(paintPage(3, 1));
    uint64_t generation = 0;
    bool flaggedBefore = true;
    bool flaggedAfter = false;
    std::vector<Paint::PageKey> pages;
    feed.consume(subscribed.id, [&](LivePaintFeed::Delivery& delivery) {
        EXPECT_TRUE(delivery.path == gpu::GlHandoffPath::ZeroCopy);
        EXPECT_TRUE(delivery.waitReady);
        EXPECT_TRUE(delivery.composeFailed != nullptr);
        generation = delivery.semaphoreGeneration;
        pages = delivery.pages;
        flaggedBefore = delivery.composeFailed && delivery.composeFailed->load();
        feed.composeFailed(node);
        flaggedAfter = delivery.composeFailed && delivery.composeFailed->load();

        return LivePaintFeed::Consumed();
    });
    EXPECT_TRUE(pages == std::vector<Paint::PageKey>({ Paint::PageKey { 1001, 0, 1, 1 }, Paint::PageKey { 1001, 0, 3, 1 } }))
        << "the dropped delivery's pages are composed again";
    EXPECT_FALSE(flaggedBefore);
    EXPECT_TRUE(flaggedAfter) << "the GL side skips its wait on ready";
    s = _paint->awaitCompose();
    ASSERT_TRUE(s.ok()) << s.message;

    // A later compose has semaphores of its own, and one that finished is not marked.
    ASSERT_NO_FATAL_FAILURE(paintPage(3, 3));
    std::shared_ptr<const std::atomic<bool>> flag;
    uint64_t next = 0;
    feed.consume(subscribed.id, [&](LivePaintFeed::Delivery& delivery) {
        flag = delivery.composeFailed;
        next = delivery.semaphoreGeneration;

        return LivePaintFeed::Consumed();
    });
    EXPECT_NE(generation, next) << "the semaphores of the failed compose are not used again";
    ASSERT_TRUE(flag != nullptr);
    EXPECT_FALSE(flag->load()) << "a compose that finished is not marked";
    s = _paint->awaitCompose();
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_FALSE(flag->load());
}

GPU_TEST_F(GpuTexelPaintTest, LivePaintZeroCopy)
{
    checkLivePaint(gpu::GlHandoffPath::ZeroCopy);
}

GPU_TEST_F(GpuTexelPaintTest, LivePaintHostSync)
{
    checkLivePaint(gpu::GlHandoffPath::ZeroCopyHostSync);
}

GPU_TEST_F(GpuTexelPaintTest, LivePaintReadback)
{
    checkLivePaint(gpu::GlHandoffPath::Readback);
}

// Overlapping, unaligned host deliveries into a plain GL texture array of Storm's format: every level then
// matches the whole chain regenerated from the same level 0, with nothing read back to the host.
class LivePaintMipTest : public ::testing::TestWithParam<bool> {
};

TEST_P(LivePaintMipTest, DirtyRegionsMatchGeneratedMips)
{
    if (skipWithoutGL()) {
        return;
    }
    const bool half = GetParam();
    const int size = 256;
    const int levels = mipLevels(size);
    const int layer = 1;
    const auto texel = [](int x, int y, int c, int seed) {
        return float(((x * (7 + seed) + y * (13 + c) + c * 5 + seed * 3) % 37)) / 36.f;
    };
    const RectI rects[] = { RectI(13, 7, 61, 50), RectI(40, 33, 101, 90), RectI(99, 88, 100, 89), RectI(201, 200, 256, 256), RectI(0, 255, 3, 256) };
    const std::string uri = "natron://live-paint-mips/rgba";
    std::vector<LivePaintFeed::ComposedRect> composed;
    std::vector<float> rgba;
    for (std::size_t r = 0; r < sizeof(rects) / sizeof(rects[0]); ++r) {
        LivePaintFeed::ComposedRect rect;
        rect.tile = 1001;
        rect.plane = 0;
        rect.x = rects[r].x1;
        rect.y = rects[r].y1;
        rect.width = rects[r].width();
        rect.height = rects[r].height();
        rect.offset = rgba.size() * sizeof(float);
        composed.push_back(rect);
        for (int y = rects[r].y1; y < rects[r].y2; ++y) {
            for (int x = rects[r].x1; x < rects[r].x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    rgba.push_back(texel(x, y, c, int(r) + 1));
                }
            }
        }
    }
    LivePaintFeed::Targets targets;
    LivePaintFeed::Target target;
    target.uri = uri;
    target.layer = layer;
    target.width = size;
    target.height = size;
    target.window = RectI(0, 0, size, size);
    targets[std::make_pair(1001, 0)].push_back(target);
    // Never dereferenced: the feed keys deliveries by the node's address alone.
    static const char nodeToken = 0;
    const Node* node = reinterpret_cast<const Node*>(&nodeToken);

    std::string error;
    uint64_t readbacks = 1;
    ASSERT_TRUE(HydraRender::withContext([&](const std::function<void*(const char*)>& getProcAddress) {
        const GLuint painted = makeTextureArray(size, 2, levels, half);
        const GLuint generated = makeTextureArray(size, 2, levels, half);
        std::vector<float> base(std::size_t(size) * std::size_t(size) * 4);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                for (int c = 0; c < 4; ++c) {
                    base[(std::size_t(y) * std::size_t(size) + std::size_t(x)) * 4 + std::size_t(c)] = texel(x, y, c, 0);
                }
            }
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTextureSubImage3D(painted, 0, 0, 0, layer, size, size, 1, GL_RGBA, GL_FLOAT, base.data());
        glGenerateTextureMipmap(painted);

        LivePaintGl live([uri](const std::string& wanted) { return wanted == uri; }, []() {});
        LivePaintFeed::instance().publishHost(node, composed, std::make_shared<const std::vector<float>>(rgba), targets);
        EXPECT_TRUE(live.pending());
        live.consume([&](const std::string&, int at, int width, int height) {
            std::vector<LiveGlTexture> found;
            if ((at == layer) && (width == size) && (height == size)) {
                LiveGlTexture texture;
                texture.id = painted;
                texture.layered = true;
                texture.layer = layer;
                texture.width = size;
                texture.height = size;
                texture.levels = levels;
                texture.half = half;
                found.push_back(texture);
            }
            return found;
        },
                     getProcAddress);
        EXPECT_FALSE(live.pending());
        readbacks = live.readbacks();

        glCopyImageSubData(painted, GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, generated, GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, size, size, 2);
        glGenerateTextureMipmap(generated);
        for (int level = 0; level < levels; ++level) {
            const std::vector<float> got = readLayer(painted, level, layer, size);
            const std::vector<float> want = readLayer(generated, level, layer, size);
            ASSERT_EQ(want.size(), got.size());
            for (std::size_t i = 0; i < got.size(); ++i) {
                // Each rebuilt level is rounded to half before the next is built from it, so the
                // error can grow by one half-float step per level; the step is taken at the larger
                // of the two values because a pair straddling a binade boundary has the coarser one.
                const double tolerance = half ? halfUlp(std::max(std::abs(double(got[i])), std::abs(double(want[i])))) * std::max(level, 1) : 1e-6;
                ASSERT_LE(std::abs(double(got[i]) - double(want[i])), tolerance)
                    << "level " << level << " texel " << (i / 4) % std::size_t(std::max(1, size >> level)) << ", "
                    << (i / 4) / std::size_t(std::max(1, size >> level)) << " channel " << i % 4;
            }
        }
        live.releaseGL();
        glDeleteTextures(1, &painted);
        glDeleteTextures(1, &generated);
    },
                                         &error))
        << error;
    LivePaintFeed::instance().dropNode(node);
    EXPECT_EQ(0u, readbacks) << "mip levels are rebuilt on the GPU";
}

// What a preparation writes before any rung is chosen, as with the GPU off.
TEST_P(LivePaintMipTest, RewriteOnHostChangesNoTexel)
{
    if (skipWithoutGL()) {
        return;
    }
    const bool half = GetParam();
    const int size = 256;
    std::string error;
    ASSERT_TRUE(HydraRender::withContext([&](const std::function<void*(const char*)>&) {
        GLuint texture = makeTextureArray(size, 2, mipLevels(size), half);
        LivePaintGl live([](const std::string&) { return false; }, []() {});
        checkRewriteChangesNothing(live, texture, 1, size, half, [&live](const std::vector<LiveGlTexture>& held) { return live.rewriteHeld(held, nullptr); });
        EXPECT_TRUE(live.rung().empty());
        EXPECT_EQ(std::size_t(0), live.rewriteHeld(std::vector<LiveGlTexture>(), nullptr));
        live.releaseGL();
        glDeleteTextures(1, &texture);
    },
                                         &error))
        << error;
}

INSTANTIATE_TEST_CASE_P(Formats, LivePaintMipTest, ::testing::Values(false, true));

namespace {
    // Two strokes over a quad facing an orthographic camera, its st the whole of tile 1001.
    const int kCarryTileSize = 256;

    struct CarryScene {
        std::vector<SceneRaster::TriangulatedMesh> targets;
        std::vector<SceneRaster::TriangulatedMesh> occluders;
        SceneRaster::ExplicitCamera camera;
    };

    CarryScene
    carryScene()
    {
        CarryScene scene;
        SceneRaster::TriangulatedMesh mesh;
        mesh.path = SdfPath("/Quad");
        const GfVec3f p[4] = { GfVec3f(-1, -1, 0), GfVec3f(1, -1, 0), GfVec3f(1, 1, 0), GfVec3f(-1, 1, 0) };
        const GfVec2f st[4] = { GfVec2f(0, 0), GfVec2f(1, 0), GfVec2f(1, 1), GfVec2f(0, 1) };
        const GfVec3f normal(0, 0, 1);
        for (const GfVec3f& point : p) {
            mesh.worldPoints.push_back(point);
        }
        const int order[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
        for (const auto& triangle : order) {
            mesh.triangles.push_back(GfVec3i(triangle[0], triangle[1], triangle[2]));
            mesh.faceIndices.push_back(0);
            mesh.normals.push_back(normal);
            mesh.hasSt.push_back(1);
            for (int k : triangle) {
                mesh.st.push_back(st[k]);
            }
        }
        scene.targets.push_back(mesh);
        scene.camera.cameraToWorld[14] = 5.;
        scene.camera.viewHeight = 2.4;
        scene.camera.aspect = 1.;
        scene.camera.orthographic = true;

        return scene;
    }

    // The stroke through path as it grows, a few points at a time.
    std::vector<TexelSplat::Stroke>
    carryStages(const TexelSplat::PaintView& view,
                const std::vector<GfVec3d>& path,
                const float (&colour)[3])
    {
        std::vector<Point> projected;
        for (const GfVec3d& p : path) {
            Point point;
            EXPECT_TRUE(view.project(p, &point.x, &point.y));
            projected.push_back(point);
        }
        RotoStrokeDabs::StrokePoints line;
        for (std::size_t i = 0; i + 1 < projected.size(); ++i) {
            for (int k = 0; k < 4; ++k) {
                const double t = k / 4.;
                Point point;
                point.x = projected[i].x + t * (projected[i + 1].x - projected[i].x);
                point.y = projected[i].y + t * (projected[i + 1].y - projected[i].y);
                line.push_back(std::make_pair(point, 1.));
            }
        }
        line.push_back(std::make_pair(projected.back(), 1.));

        TexelSplat::Stroke stroke;
        stroke.type = eRotoStrokeTypeSolid;
        stroke.brush.brushSizePixel = 0.5 / view.worldPerUnit(path.front());
        stroke.brush.brushHardness = 0.5;
        stroke.brush.brushSpacing = 0.1;
        stroke.opacity = 0.8;
        std::copy(colour, colour + 3, stroke.color);
        std::vector<TexelSplat::Stroke> stages;
        for (std::size_t n = 2;; n = std::min(n + 3, line.size())) {
            stroke.points = RotoStrokeDabs::Strokes(1, RotoStrokeDabs::StrokePoints(line.begin(), std::next(line.begin(), (std::ptrdiff_t)n)));
            stages.push_back(stroke);
            if (n == line.size()) {
                break;
            }
        }

        return stages;
    }

    typedef std::vector<GfHalf> CarryTile;

    // Every texel of the tile as the pages store it, rgba then touched.
    void
    readCarryTile(TexelPages& pages,
                  CarryTile* tile)
    {
        tile->clear();
        const int side = kCarryTileSize / TexelPages::kPageSize;
        for (int py = 0; py < side; ++py) {
            for (int px = 0; px < side; ++px) {
                TexelPages::PageKey key;
                key.px = px;
                key.py = py;
                TexelPages::PageData page;
                std::string error;
                ASSERT_TRUE(pages.read(key, &page, &error)) << error;
                std::vector<GfHalf> halves;
                TexelPages::pack(page, &halves);
                tile->insert(tile->end(), halves.begin(), halves.end());
            }
        }
    }

    // Texels whose bits differ, the first few reported.
    int
    carryDiffers(const CarryTile& expected,
                 const CarryTile& got,
                 const char* what)
    {
        int count = 0;
        EXPECT_EQ(expected.size(), got.size()) << what;
        for (std::size_t i = 0; i < std::min(expected.size(), got.size()); ++i) {
            if ((expected[i].bits() != got[i].bits()) && (count++ < 8)) {
                ADD_FAILURE() << what << ": half " << i << " is " << float(got[i]) << ", not " << float(expected[i]);
            }
        }

        return count;
    }

    struct HeldPenUp {
        HeldPenUp() { TexelSplat::LiveStroke::holdPenUpReadbackForTests(true); }
        ~HeldPenUp() { TexelSplat::LiveStroke::holdPenUpReadbackForTests(false); }
    };
} // anonymous namespace

// LiveStroke on the application's GPU context, forced onto the CPU device when the context refuses it.
class GpuPaintCarryTest : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        _context.reset(new GpuPaintContext());
        if (!_context->active()) {
            GPUTEST_SKIP_TEST() << "no GPU context that can draw float and visibility attachments";
        }
        std::string error;
        ASSERT_TRUE(_index.build(_scene.targets, _scene.occluders, 1, &error)) << error;
        ASSERT_TRUE(_view.init(_scene.camera, &error)) << error;
        _coverage.reset(new TexelSplat::Coverage(_index, kCarryTileSize));
    }

    void TearDown() override
    {
        TexelSplat::LiveStroke::holdPenUpReadbackForTests(false);
        _coverage.reset();
        _context.reset();
        _check.expectClean("the test");
    }

    std::unique_ptr<TexelPages> makePages()
    {
        const TexelPages::BaseFill grey = [](int, int, const RectI& texels, float* rgba, std::string*) {
            std::fill_n(rgba, (std::size_t)texels.width() * (std::size_t)texels.height() * 4, 0.5f);

            return true;
        };

        return std::unique_ptr<TexelPages>(new TexelPages(kCarryTileSize, grey, std::size_t(1) << 28));
    }

    // Lays stroke a (0) or b (1) stage by stage, every stage but the last held on the device, and takes
    // its journal.
    void lay(int which,
             TexelPages* pages,
             const std::shared_ptr<TexelSplat::DeviceCache>& cache,
             std::vector<TexelPages::Snapshot>* journal,
             TexelSplat::DeviceStats* stats,
             bool penUp = false)
    {
        const float colours[2][3] = { { 0.9f, 0.35f, 0.15f }, { 0.1f, 0.6f, 0.95f } };
        const std::vector<GfVec3d> paths[2] = {
            { GfVec3d(-0.7, -0.5, 0.), GfVec3d(0., 0.3, 0.), GfVec3d(0.6, -0.2, 0.), GfVec3d(0.75, 0.6, 0.) },
            { GfVec3d(-0.6, 0.6, 0.), GfVec3d(0., 0.3, 0.), GfVec3d(0.5, -0.6, 0.) },
        };
        const std::vector<TexelSplat::Stroke> stages = carryStages(_view, paths[which], colours[which]);
        ASSERT_GT(stages.size(), 2u);
        TexelSplat::Context context;
        context.index = &_index;
        context.coverage = _coverage.get();
        context.camera = _scene.camera;
        context.footprint = TexelSplat::eFootprintView;
        context.pages = pages;
        context.depthBias = 0.01;
        context.threads = 4;
        context.gpu = true;
        context.device = cache;
        TexelSplat::LiveStroke live;
        std::string error;
        for (std::size_t i = 0; i < stages.size(); ++i) {
            context.holdOnDevice = penUp || (i + 1 < stages.size());
            ASSERT_TRUE(live.paint(context, stages[i], &error)) << "stroke " << which << ", stage " << i << ": " << error;
        }
        EXPECT_EQ(TexelSplat::eBackendGpu, live.backend()) << live.fallbackReason();
        if (penUp) {
            // As a pen-up hands the stroke over: the pages take it when the sync lands, which stroke 0
            // leaves to its journal and stroke 1 does here, as the sync worker would.
            const TexelSplat::PageSyncPtr sync = live.syncHeld();
            ASSERT_TRUE(sync != nullptr) << "stroke " << which << " hands its pages over";
            EXPECT_FALSE(sync->copyStarted()) << "stroke " << which << "'s hand-over records no device work";
            if (which == 1) {
                EXPECT_TRUE(sync->land(nullptr)) << "stroke " << which << " lands";
            }
        }
        *stats = live.deviceStats();
        *journal = live.takeJournal();
    }

    CarryScene _scene = carryScene();
    PaintMeshIndex _index;
    TexelSplat::PaintView _view;
    std::unique_ptr<TexelSplat::Coverage> _coverage;
    gputest::ValidationCheck _check;

private:
    std::unique_ptr<GpuPaintContext> _context;
};

// Stroke A ends still held on a shared device; B then paints over A's pages there. Neither reads a page
// back before its pen-up, B journals A's pages from the device as A left them, both land in the pages
// exactly as when A is read back at its own pen-up, and undoing B then A puts every texel back.
GPU_TEST_F(GpuPaintCarryTest, UndoCarriedStrokes)
{
    CarryTile initial;
    CarryTile afterA;
    CarryTile afterB;
    {
        std::unique_ptr<TexelPages> pages = makePages();
        const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
        std::vector<TexelPages::Snapshot> journal;
        TexelSplat::DeviceStats stats;
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &initial));
        ASSERT_NO_FATAL_FAILURE(lay(0, pages.get(), cache, &journal, &stats));
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &afterA));
        ASSERT_NO_FATAL_FAILURE(lay(1, pages.get(), cache, &journal, &stats));
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &afterB));
    }
    ASSERT_FALSE(std::equal(initial.begin(), initial.end(), afterA.begin(), afterA.end(),
                            [](const GfHalf& a, const GfHalf& b) { return a.bits() == b.bits(); }))
        << "stroke A paints";

    std::unique_ptr<TexelPages> pages = makePages();
    const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
    std::vector<TexelPages::Snapshot> journalA;
    std::vector<TexelPages::Snapshot> journalB;
    TexelSplat::DeviceStats statsA;
    TexelSplat::DeviceStats statsB;
    {
        const HeldPenUp held;
        ASSERT_NO_FATAL_FAILURE(lay(0, pages.get(), cache, &journalA, &statsA));
    }
    CarryTile got;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(initial, got, "the pages while A is held on the device"));
    ASSERT_NO_FATAL_FAILURE(lay(1, pages.get(), cache, &journalB, &statsB));
    EXPECT_EQ(0u, statsA.readBacks);
    EXPECT_EQ(0u, statsA.heldReadBacks);
    EXPECT_EQ(0u, statsB.heldReadBacks);
    EXPECT_GT(statsB.readBacks, 0u) << "B reads its pages back at its pen-up";
    EXPECT_GT(statsB.pagesJournalled, 0u) << "B journals A's pages from the device";
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(afterB, got, "A and B"));

    std::string error;
    ASSERT_TRUE(pages->restore(journalB, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(afterA, got, "B undone"));
    ASSERT_TRUE(pages->restore(journalA, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(initial, got, "A undone"));
}

// Stroke B is laid over A's pages right after A's pen-up, both handed to the pages by a sync that
// journals them as it lands: both land as when each is read back at once, and undoing B then A puts
// every texel back.
GPU_TEST_F(GpuPaintCarryTest, UndoStrokeLaidRightAfterPenUp)
{
    CarryTile initial;
    CarryTile afterA;
    CarryTile afterB;
    {
        std::unique_ptr<TexelPages> pages = makePages();
        const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
        std::vector<TexelPages::Snapshot> journal;
        TexelSplat::DeviceStats stats;
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &initial));
        ASSERT_NO_FATAL_FAILURE(lay(0, pages.get(), cache, &journal, &stats));
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &afterA));
        ASSERT_NO_FATAL_FAILURE(lay(1, pages.get(), cache, &journal, &stats));
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &afterB));
    }

    std::unique_ptr<TexelPages> pages = makePages();
    const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
    std::vector<TexelPages::Snapshot> journalA;
    std::vector<TexelPages::Snapshot> journalB;
    TexelSplat::DeviceStats stats;
    ASSERT_NO_FATAL_FAILURE(lay(0, pages.get(), cache, &journalA, &stats, true));
    ASSERT_NO_FATAL_FAILURE(lay(1, pages.get(), cache, &journalB, &stats, true));
    std::string error;
    ASSERT_TRUE(TexelSplat::landSyncs(pages.get(), nullptr, &error)) << error;
    EXPECT_FALSE(journalA.empty());
    EXPECT_FALSE(journalB.empty());
    CarryTile got;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(afterB, got, "A and B"));

    ASSERT_TRUE(pages->restore(journalB, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(afterA, got, "B undone"));
    ASSERT_TRUE(pages->restore(journalA, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(initial, got, "A undone"));
}

// A stroke handed over midway goes on on the device before its first sync's copy has started: the
// next paint starts that copy before it lays, both syncs land as the stroke read back at once, and its
// journal puts every texel back.
GPU_TEST_F(GpuPaintCarryTest, StrokeGoesOnBeforeItsSyncStarts)
{
    CarryTile initial;
    CarryTile afterA;
    {
        std::unique_ptr<TexelPages> pages = makePages();
        const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
        std::vector<TexelPages::Snapshot> journal;
        TexelSplat::DeviceStats stats;
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &initial));
        ASSERT_NO_FATAL_FAILURE(lay(0, pages.get(), cache, &journal, &stats));
        ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &afterA));
    }

    const float colour[3] = { 0.9f, 0.35f, 0.15f };
    const std::vector<GfVec3d> path = { GfVec3d(-0.7, -0.5, 0.), GfVec3d(0., 0.3, 0.), GfVec3d(0.6, -0.2, 0.), GfVec3d(0.75, 0.6, 0.) };
    const std::vector<TexelSplat::Stroke> stages = carryStages(_view, path, colour);
    ASSERT_GT(stages.size(), 2u);
    std::unique_ptr<TexelPages> pages = makePages();
    const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();
    TexelSplat::Context context;
    context.index = &_index;
    context.coverage = _coverage.get();
    context.camera = _scene.camera;
    context.footprint = TexelSplat::eFootprintView;
    context.pages = pages.get();
    context.depthBias = 0.01;
    context.threads = 4;
    context.gpu = true;
    context.device = cache;
    context.holdOnDevice = true;
    TexelSplat::LiveStroke live;
    std::string error;
    const std::size_t middle = stages.size() / 2;
    for (std::size_t i = 0; i < middle; ++i) {
        ASSERT_TRUE(live.paint(context, stages[i], &error)) << "stage " << i << ": " << error;
    }
    ASSERT_EQ(TexelSplat::eBackendGpu, live.backend()) << live.fallbackReason();
    const TexelSplat::PageSyncPtr first = live.syncHeld();
    ASSERT_TRUE(first != nullptr);
    EXPECT_FALSE(first->copyStarted()) << "the hand-over records no device work";
    ASSERT_TRUE(live.paint(context, stages[middle], &error)) << error;
    EXPECT_TRUE(first->copyStarted()) << "the next paint starts the copy before it lays";
    for (std::size_t i = middle + 1; i < stages.size(); ++i) {
        ASSERT_TRUE(live.paint(context, stages[i], &error)) << "stage " << i << ": " << error;
    }
    const TexelSplat::PageSyncPtr second = live.syncHeld();
    ASSERT_TRUE(second != nullptr);
    ASSERT_TRUE(TexelSplat::landSyncs(pages.get(), nullptr, &error)) << error;
    EXPECT_TRUE(first->landed());
    EXPECT_TRUE(second->landed());
    CarryTile got;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(afterA, got, "the stroke handed over twice"));

    const std::vector<TexelPages::Snapshot> journal = live.takeJournal();
    EXPECT_FALSE(journal.empty());
    ASSERT_TRUE(pages->restore(journal, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(readCarryTile(*pages, &got));
    EXPECT_EQ(0, carryDiffers(initial, got, "the stroke undone"));
}
} // namespace

#endif // NATRON_HAVE_GPU
