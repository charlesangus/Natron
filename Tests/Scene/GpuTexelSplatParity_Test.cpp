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
#include <cstdlib>
#include <iostream>
#include <memory>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/RotoStrokeDabs.h"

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
using Mesh = SceneRaster::TriangulatedMesh;

const int kTileSize = 256;
const uint32_t kDepthMapSize = 1024;
const double kDepthBias = 0.01;
const double kHardness = 0.5;
const double kSpacing = 0.1;
const float kColour[3] = { 0.9f, 0.35f, 0.15f };

// p[0..3] counter-clockwise seen from the front; st[k] at p[k].
void
addQuad(Mesh* mesh,
        const GfVec3f (&p)[4],
        const GfVec2f (&st)[4])
{
    const int base = (int)mesh->worldPoints.size();
    const GfVec3f normal = GfGetNormalized(GfCross(p[1] - p[0], p[2] - p[0]));
    const int face = mesh->faceIndices.empty() ? 0 : mesh->faceIndices.back() + 1;

    for (int k = 0; k < 4; ++k) {
        mesh->worldPoints.push_back(p[k]);
    }
    const int order[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    for (int t = 0; t < 2; ++t) {
        mesh->triangles.push_back(GfVec3i(base + order[t][0], base + order[t][1], base + order[t][2]));
        mesh->faceIndices.push_back(face);
        mesh->normals.push_back(normal);
        mesh->hasSt.push_back(1);
        for (int k = 0; k < 3; ++k) {
            mesh->st.push_back(st[order[t][k]]);
        }
    }
}

struct UvRect {
    float s0;
    float t0;
    float s1;
    float t1;
};

void
addFace(Mesh* mesh,
        const GfVec3f (&p)[4],
        const UvRect& uv)
{
    const GfVec2f st[4] = { GfVec2f(uv.s0, uv.t0), GfVec2f(uv.s1, uv.t0), GfVec2f(uv.s1, uv.t1), GfVec2f(uv.s0, uv.t1) };
    addQuad(mesh, p, st);
}

// The faces of the box from a to b facing out, in the order +Z, +X, +Y, -X, -Y, -Z, each laid on
// its own rectangle of uv. +Z's right edge and +X's left edge are the same edge of the box.
void
addBox(Mesh* mesh,
       const GfVec3f& a,
       const GfVec3f& b,
       const UvRect (&uv)[6])
{
    const GfVec3f faces[6][4] = {
        { GfVec3f(a[0], a[1], b[2]), GfVec3f(b[0], a[1], b[2]), GfVec3f(b[0], b[1], b[2]), GfVec3f(a[0], b[1], b[2]) },
        { GfVec3f(b[0], a[1], b[2]), GfVec3f(b[0], a[1], a[2]), GfVec3f(b[0], b[1], a[2]), GfVec3f(b[0], b[1], b[2]) },
        { GfVec3f(a[0], b[1], b[2]), GfVec3f(b[0], b[1], b[2]), GfVec3f(b[0], b[1], a[2]), GfVec3f(a[0], b[1], a[2]) },
        { GfVec3f(a[0], a[1], a[2]), GfVec3f(a[0], a[1], b[2]), GfVec3f(a[0], b[1], b[2]), GfVec3f(a[0], b[1], a[2]) },
        { GfVec3f(a[0], a[1], a[2]), GfVec3f(b[0], a[1], a[2]), GfVec3f(b[0], a[1], b[2]), GfVec3f(a[0], a[1], b[2]) },
        { GfVec3f(b[0], a[1], a[2]), GfVec3f(a[0], a[1], a[2]), GfVec3f(a[0], b[1], a[2]), GfVec3f(b[0], b[1], a[2]) },
    };
    for (int f = 0; f < 6; ++f) {
        addFace(mesh, faces[f], uv[f]);
    }
}

// Cell `cell` of a columns x rows grid over [0, 1]^2, inset by margin on every side.
UvRect
gridCell(int cell,
         int columns,
         int rows,
         float margin)
{
    const float w = 1.f / (float)columns;
    const float h = 1.f / (float)rows;
    const float s = (float)(cell % columns) * w;
    const float t = (float)(cell / columns) * h;

    return UvRect { s + margin, t + margin, s + w - margin, t + h - margin };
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

// Y up, 2 * tan(fovY / 2) = 1.
SceneRaster::ExplicitCamera
lookAtCamera(const GfVec3d& eye,
             const GfVec3d& centre)
{
    SceneRaster::ExplicitCamera camera;

    const GfMatrix4d cameraToWorld = GfMatrix4d().SetLookAt(eye, centre, GfVec3d(0., 1., 0.)).GetInverse();
    std::copy(cameraToWorld.data(), cameraToWorld.data() + 16, camera.cameraToWorld);
    camera.viewHeight = 1.;
    camera.aspect = 1.;
    camera.orthographic = false;

    return camera;
}

// The paint space and frustum TexelSplat works in for a camera, and the device camera made from
// them.
struct PaintView {
    GfFrustum frustum;
    GfMatrix4d worldToCamera;
    double viewHeight = 1.;
    double width = 1.;
    double height = 1.;
    bool perspective = true;
    Paint::Camera camera;

    void project(const GfVec3d& p,
                 double* x,
                 double* y) const
    {
        const GfVec4d clip = GfVec4d(p[0], p[1], p[2], 1.) * worldToCamera * frustum.ComputeProjectionMatrix();
        *x = (clip[0] / clip[3] + 1.) * 0.5 * width;
        *y = (clip[1] / clip[3] + 1.) * 0.5 * height;
    }

    double worldPerUnit(const GfVec3d& p) const
    {
        if (!perspective) {
            return viewHeight / height;
        }
        const double depth = -(GfVec4d(p[0], p[1], p[2], 1.) * worldToCamera)[2];

        return (depth > 0.) ? viewHeight * depth / height : 0.;
    }
};

PaintView
paintView(const SceneRaster::ExplicitCamera& explicitCamera)
{
    PaintView view;
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(explicitCamera.aspect);

    view.width = bounds.width();
    view.height = bounds.height();
    view.viewHeight = explicitCamera.viewHeight;
    SceneRaster::CameraArgs args;
    args.explicitCamera = explicitCamera;
    args.width = (int)view.width;
    args.height = (int)view.height;
    std::string error;
    EXPECT_TRUE(SceneRaster::cameraFrustum(UsdStageRefPtr(), args, &view.frustum, &error)) << error;
    view.worldToCamera = view.frustum.ComputeViewMatrix();
    view.perspective = view.frustum.GetProjectionType() == GfFrustum::Perspective;

    const GfMatrix4d viewProjection = view.worldToCamera * view.frustum.ComputeProjectionMatrix();
    std::copy(view.worldToCamera.data(), view.worldToCamera.data() + 16, view.camera.worldToCamera.begin());
    std::copy(viewProjection.data(), viewProjection.data() + 16, view.camera.viewProjection.begin());
    view.camera.perspective = view.perspective;
    const GfVec3d eye = view.frustum.GetPosition();
    const GfVec3d toward = -view.frustum.ComputeViewDirection();
    view.camera.eye = { eye[0], eye[1], eye[2] };
    view.camera.towardCamera = { toward[0], toward[1], toward[2] };
    view.camera.viewWidth = view.width;
    view.camera.viewHeight = view.height;
    view.camera.mapWidth = kDepthMapSize;
    view.camera.mapHeight = kDepthMapSize;

    return view;
}

struct Scene {
    std::string name;
    std::vector<Mesh> targets;
    std::vector<Mesh> occluders;
    SceneRaster::ExplicitCamera camera;
    std::vector<int> tiles;
    // The stroke's points in world space, and its width there at the first of them.
    std::vector<GfVec3d> path;
    double diameter = 0.5;
};

// [-1, 1]^2 at z = 0 facing an orthographic camera, its st the whole of tile 1001.
Scene
quadScene()
{
    Scene scene;

    scene.name = "Quad";
    Mesh mesh;
    mesh.path = SdfPath("/Quad");
    const GfVec3f p[4] = { GfVec3f(-1, -1, 0), GfVec3f(1, -1, 0), GfVec3f(1, 1, 0), GfVec3f(-1, 1, 0) };
    addFace(&mesh, p, UvRect { 0.f, 0.f, 1.f, 1.f });
    scene.targets.push_back(mesh);
    scene.camera = orthoCamera(5., 2.4);
    scene.tiles = { 1001 };
    scene.path = { GfVec3d(-0.7, -0.5, 0.), GfVec3d(0., 0.3, 0.), GfVec3d(0.6, -0.2, 0.), GfVec3d(0.75, 0.6, 0.) };
    scene.diameter = 0.6;

    return scene;
}

// One mesh of two boxes, the small one floating in front of the large one's +Z face so that, from
// the camera, it hides part of that face; every face is its own island.
Scene
selfOccludingScene()
{
    Scene scene;

    scene.name = "SelfOccludingCube";
    Mesh mesh;
    mesh.path = SdfPath("/Boxes");
    UvRect large[6];
    UvRect small[6];
    for (int f = 0; f < 6; ++f) {
        large[f] = gridCell(f, 4, 3, 0.03f);
        small[f] = gridCell(6 + f, 4, 3, 0.03f);
    }
    addBox(&mesh, GfVec3f(-1.f), GfVec3f(1.f), large);
    addBox(&mesh, GfVec3f(-0.35f, -0.2f, 1.5f), GfVec3f(0.35f, 0.5f, 2.1f), small);
    scene.targets.push_back(mesh);
    scene.camera = lookAtCamera(GfVec3d(1.8, 1.4, 5.), GfVec3d(0., 0., 0.6));
    scene.tiles = { 1001 };
    scene.path = { GfVec3d(-0.8, -0.6, 1.), GfVec3d(0., 0.1, 1.), GfVec3d(0.8, 0.7, 1.) };
    scene.diameter = 0.7;

    return scene;
}

// A cube seen across its +X +Y +Z corner. +Z and +X share their edge in st too; the other faces
// are islands four texels apart, so their gutters meet.
Scene
seamedScene()
{
    Scene scene;

    scene.name = "SeamedCube";
    Mesh mesh;
    mesh.path = SdfPath("/Cube");
    const float gap = 4.f / (float)kTileSize;
    const float side = 0.2f;
    const float s0 = 0.05f;
    const float t0 = 0.05f;
    const float t1 = t0 + side + gap;
    const UvRect uv[6] = {
        UvRect { s0, t0, s0 + side, t0 + side },
        UvRect { s0 + side, t0, s0 + 2.f * side, t0 + side },
        UvRect { s0, t1, s0 + side, t1 + side },
        UvRect { s0 + side + gap, t1, s0 + 2.f * side + gap, t1 + side },
        UvRect { s0 + 2.f * side + gap, t0, s0 + 3.f * side + gap, t0 + side },
        UvRect { s0 + 2.f * side + 2.f * gap, t1, s0 + 3.f * side + 2.f * gap, t1 + side },
    };
    addBox(&mesh, GfVec3f(-1.f), GfVec3f(1.f), uv);
    scene.targets.push_back(mesh);
    scene.camera = lookAtCamera(GfVec3d(3.2, 2.6, 3.8), GfVec3d(0.));
    scene.tiles = { 1001 };
    scene.path = { GfVec3d(-0.3, 0.5, 1.), GfVec3d(0.7, 0.95, 1.), GfVec3d(1., 1., 0.6), GfVec3d(1., 0.4, -0.2) };
    scene.diameter = 0.6;

    return scene;
}

// A quad turned away from the camera whose st runs across tiles 1001 and 1002, partly hidden behind
// an occluder that is not painted.
Scene
twoTileScene()
{
    Scene scene;

    scene.name = "TwoUdimTiles";
    const float c = (float)std::cos(25. * M_PI / 180.);
    const float s = (float)std::sin(25. * M_PI / 180.);
    Mesh target;
    target.path = SdfPath("/Wide");
    const GfVec3f p[4] = { GfVec3f(-c, -1, s), GfVec3f(c, -1, -s), GfVec3f(c, 1, -s), GfVec3f(-c, 1, s) };
    addFace(&target, p, UvRect { 0.5f, 0.1f, 1.5f, 0.9f });
    scene.targets.push_back(target);
    Mesh occluder;
    occluder.path = SdfPath("/Occluder");
    const GfVec3f q[4] = { GfVec3f(-0.2f, -0.5f, 1.2f), GfVec3f(0.3f, -0.5f, 1.2f), GfVec3f(0.3f, 0.2f, 1.2f), GfVec3f(-0.2f, 0.2f, 1.2f) };
    addFace(&occluder, q, UvRect { 0.f, 0.f, 1.f, 1.f });
    scene.occluders.push_back(occluder);
    scene.camera = lookAtCamera(GfVec3d(0.5, 0.3, 4.5), GfVec3d(0.));
    scene.tiles = { 1001, 1002 };
    const auto onQuad = [c, s](double a, double b) { return GfVec3d(a * c, b, -a * s); };
    scene.path = { onQuad(-0.7, -0.6), onQuad(0., 0.), onQuad(0.7, 0.5) };
    scene.diameter = 0.6;

    return scene;
}

struct Case {
    bool surface = false;
    bool buildUp = false;
    double opacity = 1.;
    bool allChannels = true;
};

void
PrintTo(const Case& c,
        std::ostream* os)
{
    *os << (c.surface ? "Surface" : "View") << (c.buildUp ? "BuildUp" : "") << "Opacity" << c.opacity << (c.allChannels ? "Rgba" : "RB");
}

std::string
caseName(const Case& c)
{
    std::ostringstream os;
    PrintTo(c, &os);

    return os.str();
}

std::vector<Case>
allCases()
{
    std::vector<Case> cases;
    for (int surface = 0; surface < 2; ++surface) {
        for (int buildUp = 0; buildUp < 2; ++buildUp) {
            for (int opaque = 0; opaque < 2; ++opaque) {
                for (int all = 0; all < 2; ++all) {
                    Case c;
                    c.surface = surface != 0;
                    c.buildUp = buildUp != 0;
                    c.opacity = opaque ? 1. : 0.6;
                    c.allChannels = all != 0;
                    cases.push_back(c);
                }
            }
        }
    }

    return cases;
}

TexelSplat::Stroke
makeStroke(const Scene& scene,
           const PaintView& view,
           const Case& c)
{
    TexelSplat::Stroke stroke;

    stroke.type = eRotoStrokeTypeSolid;
    RotoStrokeDabs::StrokePoints line;
    for (const GfVec3d& p : scene.path) {
        Point point;
        view.project(p, &point.x, &point.y);
        line.push_back(std::make_pair(point, 1.));
    }
    stroke.points = RotoStrokeDabs::Strokes(1, line);
    stroke.brush.brushSizePixel = scene.diameter / view.worldPerUnit(scene.path.front());
    stroke.brush.brushHardness = kHardness;
    stroke.brush.brushSpacing = kSpacing;
    stroke.buildUp = c.buildUp;
    stroke.opacity = c.opacity;
    std::copy(kColour, kColour + 3, stroke.color);
    const bool channels[4] = { true, c.allChannels, true, c.allChannels };
    std::copy(channels, channels + 4, stroke.channels);

    return stroke;
}

// The stroke's dabs as TexelSplat walks them, each with the surface point under its centre that
// TexelSplat's Surface footprint finds.
std::vector<Paint::Dab>
deviceDabs(const TexelSplat::Stroke& stroke,
           const PaintMeshIndex& index,
           const PaintView& view)
{
    std::vector<Paint::Dab> dabs;

    RotoStrokeDabs::walk(stroke.points, 0., stroke.brush, stroke.buildUp, stroke.opacity, [&](const RotoStrokeDabs::Dab& walked) {
        Paint::Dab dab;
        dab.centerX = walked.center.x;
        dab.centerY = walked.center.y;
        dab.internalRadius = walked.internalRadius;
        dab.externalRadius = walked.externalRadius;
        dab.opacity = walked.opacity;
        dab.opacityStops = walked.opacityStops;
        PaintMeshIndex::Hit hit;
        dab.valid = index.raycast(view.frustum, walked.center.x / view.width, walked.center.y / view.height, &hit);
        if (dab.valid) {
            const GfVec3d centre(hit.position);
            dab.centre = { centre[0], centre[1], centre[2] };
            dab.worldPerUnit = view.worldPerUnit(centre);
        }
        dabs.push_back(dab);
    });

    return dabs;
}

struct MeshData {
    std::vector<float> points;
    std::vector<int32_t> triangles;
    std::vector<float> normals;
    std::vector<float> st;
    std::vector<uint8_t> hasSt;

    Paint::Mesh view() const { return Paint::Mesh { points, triangles, normals, st, hasSt }; }
};

MeshData
deviceMesh(const Mesh& source)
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

TexelPages::PageKey
pagesKey(const Paint::PageKey& key)
{
    TexelPages::PageKey out;
    out.tile = key.tile;
    out.plane = key.plane;
    out.px = key.px;
    out.py = key.py;

    return out;
}

std::vector<Paint::PageKey>
tilePages(int tile)
{
    std::vector<Paint::PageKey> keys;
    const int side = kTileSize / Paint::kPageSize;

    for (int py = 0; py < side; ++py) {
        for (int px = 0; px < side; ++px) {
            keys.push_back(Paint::PageKey { tile, 0, px, py });
        }
    }

    return keys;
}

TexelPages::BaseFill
greyBase()
{
    return [](int, int, const RectI& texels, float* rgba, std::string*) {
        std::fill_n(rgba, (std::size_t)texels.width() * (std::size_t)texels.height() * 4, 0.5f);

        return true;
    };
}

// Paint laid before the stroke, the same in both page sets. A touched value of 0 would leave the
// brush's rim, where the mask falls to 0, comparing float against double rounding in absolute
// terms far below the smallest half step, so every texel starts touched.
bool
layPrior(TexelPages* pages,
         const std::vector<int>& tiles,
         std::string* error)
{
    for (int tile : tiles) {
        for (const Paint::PageKey& key : tilePages(tile)) {
            TexelPages::PageData page;
            for (int local = 0; local < Paint::kPageTexels; ++local) {
                const float u = (float)(key.px * Paint::kPageSize + local % Paint::kPageSize) / (float)kTileSize;
                const float v = (float)(key.py * Paint::kPageSize + local / Paint::kPageSize) / (float)kTileSize;
                const float rgba[4] = { 0.2f + 0.5f * u, 0.7f - 0.4f * v, 0.3f + 0.1f * (float)(tile - 1001), 0.6f + 0.3f * u * v };
                std::copy(rgba, rgba + 4, page.rgba.begin() + 4 * local);
                page.touched[(std::size_t)local] = 0.15f + 0.3f * v;
            }
            if (!pages->write(pagesKey(key), page, error)) {
                return false;
            }
        }
    }

    return true;
}

typedef std::array<float, 5> Texel;

bool
readTile(TexelPages& pages,
         int tile,
         std::vector<Texel>* texels,
         std::string* error)
{
    texels->assign((std::size_t)kTileSize * kTileSize, Texel());
    for (const Paint::PageKey& key : tilePages(tile)) {
        TexelPages::PageData page;
        if (!pages.read(pagesKey(key), &page, error)) {
            return false;
        }
        for (int local = 0; local < Paint::kPageTexels; ++local) {
            const int x = key.px * Paint::kPageSize + local % Paint::kPageSize;
            const int y = key.py * Paint::kPageSize + local / Paint::kPageSize;
            Texel& texel = (*texels)[(std::size_t)x + (std::size_t)y * kTileSize];
            std::copy_n(page.rgba.begin() + 4 * local, 4, texel.begin());
            texel[4] = page.touched[(std::size_t)local];
        }
    }

    return true;
}

// How many half-float steps apart two values TexelPages stored are.
int
halfSteps(float a,
          float b)
{
    const auto ordered = [](float v) -> long long {
        const double magnitude = std::abs((double)v);
        long long n = 0;
        if (magnitude < std::ldexp(1., -14)) {
            n = std::llround(std::ldexp(magnitude, 24));
        } else {
            int exponent = 0;
            const double fraction = std::frexp(magnitude, &exponent);
            n = (long long)(exponent + 14) * 1024 + std::llround((2. * fraction - 1.) * 1024.);
        }
        return (v < 0.f) ? -n : n;
    };

    return (int)std::min<long long>(std::llabs(ordered(a) - ordered(b)), 1 << 20);
}

// Whether flags holds a set texel within radius texels of (x, y), in either direction.
bool
anyWithin(const std::vector<uint8_t>& flags,
          int x,
          int y,
          int radius)
{
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const int nx = x + dx;
            const int ny = y + dy;
            if ((nx >= 0) && (ny >= 0) && (nx < kTileSize) && (ny < kTileSize) && flags[(std::size_t)nx + (std::size_t)ny * kTileSize]) {
                return true;
            }
        }
    }

    return false;
}

// Per texel of a tile, whether a target covers it and, where one does, whether the camera sees the
// point of the last triangle covering it, by PaintMeshIndex::visible() as TexelSplat tests it.
void
cpuVisibility(const PaintMeshIndex& index,
              const PaintView& view,
              int tile,
              std::vector<uint8_t>* covered,
              std::vector<uint8_t>* visible)
{
    const std::size_t count = (std::size_t)kTileSize * kTileSize;
    std::vector<GfVec3f> points(count, GfVec3f(0.f));
    std::vector<GfVec3f> normals(count, GfVec3f(0.f));
    covered->assign(count, 0);
    const std::vector<Mesh>& targets = index.targets();
    for (const Mesh& mesh : targets) {
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
            if (!mesh.hasSt[t]) {
                continue;
            }
            const GfVec3i& corners = mesh.triangles[t];
            SceneRaster::rasterizeTexels(&mesh.st[3 * t], tile, kTileSize, 0, 0, kTileSize, kTileSize, [&](int x, int y, const float* weights) {
                const std::size_t i = (std::size_t)x + (std::size_t)y * kTileSize;
                points[i] = mesh.worldPoints[corners[0]] * weights[0] + mesh.worldPoints[corners[1]] * weights[1] + mesh.worldPoints[corners[2]] * weights[2];
                normals[i] = mesh.normals[t];
                (*covered)[i] = 1;
            });
        }
    }
    visible->assign(count, 0);
    index.visible(points.data(), normals.data(), count, view.frustum, kDepthBias, visible->data());
    for (std::size_t i = 0; i < count; ++i) {
        (*visible)[i] = (*visible)[i] && (*covered)[i];
    }
}

struct Tally {
    int covered = 0;
    int painted = 0;
    int compared = 0;
    int maxSteps = 0;
    double maxAbs = 0.;
    int coverageDiffs = 0;
    int coverageFollowers = 0;
    int visibilityDiffs = 0;
    int visibilityOnEdge = 0;
    int visibilityBesideEdge = 0;
    int gutterFollowers = 0;
    int failures = 0;
};

class GpuTexelSplatParity : public ::testing::TestWithParam<Case> {
public:
    static void TearDownTestCase()
    {
        if (sDevice) {
            sDevice->waitIdle();
        }
        sRegistry.reset();
        sDevice.reset();
    }

protected:
    void SetUp() override
    {
        if (!sTried) {
            sTried = true;
            sStatus = gputest::createDevice(sDevice);
            if (sStatus.ok()) {
                sRegistry.reset(new gpu::GpuKernelRegistry(*sDevice));
            }
        }

        GPUTEST_DEVICE_OR_SKIP(sStatus.ok(), sStatus.message);

        if (!Paint::supported(*sDevice)) {
            GPUTEST_SKIP() << "the device cannot draw float or visibility attachments";
        }
        _paint.reset(new Paint(*sRegistry));
        _available = true;
    }

    void TearDown() override
    {
        if (sDevice) {
            sDevice->waitIdle();
        }
        _paint.reset();
        _check.expectClean("the test");
    }

    // Lays the case's stroke over the scene through TexelSplat::paint() and through the device, each
    // into pages of its own, then compares the pages texel by texel.
    void checkParity(const Scene& scene)
    {
        if (!_available) {
            return;
        }
        const Case c = GetParam();
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
        const PaintView view = paintView(scene.camera);
        const TexelSplat::Stroke stroke = makeStroke(scene, view, c);

        TexelPages cpuPages(kTileSize, greyBase());
        TexelPages gpuPages(kTileSize, greyBase());
        ASSERT_TRUE(layPrior(&cpuPages, scene.tiles, &error)) << error;
        ASSERT_TRUE(layPrior(&gpuPages, scene.tiles, &error)) << error;

        TexelSplat::Coverage coverage(index, kTileSize);
        TexelSplat::Context context;
        context.index = &index;
        context.coverage = &coverage;
        context.camera = scene.camera;
        context.footprint = c.surface ? TexelSplat::eFootprintSurface : TexelSplat::eFootprintView;
        context.pages = &cpuPages;
        context.depthBias = kDepthBias;
        context.threads = 4;
        ASSERT_TRUE(TexelSplat::paint(context, stroke, &error)) << error;

        ASSERT_NO_FATAL_FAILURE(layOnDevice(index, view, stroke, c, scene.tiles, &gpuPages));

        Tally tally;
        for (int tile : scene.tiles) {
            ASSERT_NO_FATAL_FAILURE(compareTile(index, view, tile, cpuPages, gpuPages, &tally));
        }

        std::cout << "[ parity   ] " << scene.name << "/" << caseName(c) << ": painted " << tally.painted << " of " << tally.covered
                  << " covered; max " << tally.maxSteps << " half steps, max |delta| " << tally.maxAbs << " over " << tally.compared
                  << " texels; visibility differs on " << tally.visibilityDiffs << " (" << tally.visibilityOnEdge << " on an occlusion edge, "
                  << tally.visibilityBesideEdge << " beside one), gutter texels following them " << tally.gutterFollowers
                  << "; coverage differs on " << tally.coverageDiffs << ", texels following it " << tally.coverageFollowers << std::endl;

        EXPECT_GT(tally.painted, 500) << "the stroke should paint a fair part of the scene";
        EXPECT_LE(tally.maxSteps, 1);
        EXPECT_EQ(0, tally.failures);
        EXPECT_LE(tally.visibilityDiffs, (int)(0.005 * tally.painted)) << "of " << tally.painted << " painted texels";
        EXPECT_LE(tally.coverageDiffs, (int)(0.005 * tally.covered)) << "of " << tally.covered << " covered texels";
    }

    // As TexelSplat::paint() lays the stroke, in two calls, with the pages read from and written back
    // to pages.
    void layOnDevice(const PaintMeshIndex& index,
                     const PaintView& view,
                     const TexelSplat::Stroke& stroke,
                     const Case& c,
                     const std::vector<int>& tiles,
                     TexelPages* pages)
    {
        std::vector<MeshData> targets;
        std::vector<MeshData> occluders;
        for (const Mesh& mesh : index.targets()) {
            targets.push_back(deviceMesh(mesh));
        }
        for (const Mesh& mesh : index.occluders()) {
            occluders.push_back(deviceMesh(mesh));
        }
        std::vector<Paint::Mesh> targetViews;
        std::vector<Paint::Mesh> occluderViews;
        for (const MeshData& mesh : targets) {
            targetViews.push_back(mesh.view());
        }
        for (const MeshData& mesh : occluders) {
            occluderViews.push_back(mesh.view());
        }
        gpu::GpuStatus s = _paint->setMeshes(targetViews, occluderViews);
        ASSERT_TRUE(s.ok()) << s.message;
        s = _paint->setCamera(view.camera);
        ASSERT_TRUE(s.ok()) << s.message;
        _paint->setTileSize(kTileSize);

        Paint::Brush brush;
        brush.surfaceFootprint = c.surface;
        brush.buildUp = stroke.buildUp;
        brush.color = { (float)stroke.color[0], (float)stroke.color[1], (float)stroke.color[2] };
        brush.channels = { stroke.channels[0], stroke.channels[1], stroke.channels[2], stroke.channels[3] };
        brush.depthBias = kDepthBias;
        brush.gutter = true;

        std::vector<Paint::PageKey> keys;
        for (int tile : tiles) {
            const std::vector<Paint::PageKey> tileKeys = tilePages(tile);
            keys.insert(keys.end(), tileKeys.begin(), tileKeys.end());
        }
        const Paint::ReadPage readPage = [pages](const Paint::PageKey& key, float* data, std::string* error) {
            TexelPages::PageData page;
            if (!pages->read(pagesKey(key), &page, error)) {
                return false;
            }
            std::copy(page.rgba.begin(), page.rgba.end(), data);
            std::copy(page.touched.begin(), page.touched.end(), data + 4 * Paint::kPageTexels);

            return true;
        };

        const std::vector<Paint::Dab> dabs = deviceDabs(stroke, index, view);
        ASSERT_GT(dabs.size(), 2u);
        const std::size_t half = dabs.size() / 2;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(dabs.data(), half), keys, readPage);
        ASSERT_TRUE(s.ok()) << s.message;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(dabs.data() + half, dabs.size() - half), keys, readPage);
        ASSERT_TRUE(s.ok()) << s.message;

        std::vector<Paint::PageKey> uploaded;
        for (const Paint::PageKey& key : keys) {
            if (_paint->hasPage(key)) {
                uploaded.push_back(key);
            }
        }
        std::vector<float> data;
        std::vector<uint8_t> laid;
        s = _paint->readPages(uploaded, data, laid);
        ASSERT_TRUE(s.ok()) << s.message;
        for (std::size_t i = 0; i < uploaded.size(); ++i) {
            if (!laid[i]) {
                continue;
            }
            const float* values = data.data() + i * (std::size_t)Paint::kPageFloats;
            TexelPages::PageData page;
            std::copy(values, values + 4 * Paint::kPageTexels, page.rgba.begin());
            std::copy(values + 4 * Paint::kPageTexels, values + Paint::kPageFloats, page.touched.begin());
            std::string error;
            ASSERT_TRUE(pages->write(pagesKey(uploaded[i]), page, &error)) << error;
        }
        _paint->dropPages();
    }

    // Every texel of the tile: equal within a half step, or explained by a visibility difference
    // beside an occlusion edge, a coverage difference on an island's edge, or the gutter grown from
    // either.
    void compareTile(const PaintMeshIndex& index,
                     const PaintView& view,
                     int tile,
                     TexelPages& cpuPages,
                     TexelPages& gpuPages,
                     Tally* tally)
    {
        const std::size_t count = (std::size_t)kTileSize * kTileSize;
        std::string error;
        std::vector<Texel> prior;
        std::vector<Texel> cpu;
        std::vector<Texel> gpu;
        {
            TexelPages priorPages(kTileSize, greyBase());
            ASSERT_TRUE(layPrior(&priorPages, std::vector<int>(1, tile), &error)) << error;
            ASSERT_TRUE(readTile(priorPages, tile, &prior, &error)) << error;
        }
        ASSERT_TRUE(readTile(cpuPages, tile, &cpu, &error)) << error;
        ASSERT_TRUE(readTile(gpuPages, tile, &gpu, &error)) << error;

        std::vector<int> owner(count, -1);
        coverage(index, tile, owner.data());
        std::vector<uint8_t> deviceCovered(count, 0);
        const std::vector<Paint::PageKey> keys = tilePages(tile);
        gpu::GpuStatus s = _paint->prepareSurface(keys);
        ASSERT_TRUE(s.ok()) << s.message;
        for (const Paint::PageKey& key : keys) {
            std::vector<Paint::SurfaceTexel> texels;
            s = _paint->readSurface(key, texels);
            ASSERT_TRUE(s.ok()) << s.message;
            for (int local = 0; local < Paint::kPageTexels; ++local) {
                const int x = key.px * Paint::kPageSize + local % Paint::kPageSize;
                const int y = key.py * Paint::kPageSize + local / Paint::kPageSize;
                deviceCovered[(std::size_t)x + (std::size_t)y * kTileSize] = texels[(std::size_t)local].mesh >= 0;
            }
        }

        std::vector<uint8_t> covered;
        std::vector<uint8_t> visible;
        cpuVisibility(index, view, tile, &covered, &visible);
        std::vector<uint8_t> edge(count, 0);
        std::vector<uint8_t> coverageDiff(count, 0);
        for (int y = 0; y < kTileSize; ++y) {
            for (int x = 0; x < kTileSize; ++x) {
                const std::size_t i = (std::size_t)x + (std::size_t)y * kTileSize;
                const bool cpuCovered = owner[i] >= 0;
                if (cpuCovered != (bool)deviceCovered[i]) {
                    coverageDiff[i] = 1;
                    ++tally->coverageDiffs;
                }
                if (cpuCovered) {
                    ++tally->covered;
                }
                if (!covered[i]) {
                    continue;
                }
                for (int dy = -1; (dy <= 1) && !edge[i]; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        const int ny = y + dy;
                        if ((nx < 0) || (ny < 0) || (nx >= kTileSize) || (ny >= kTileSize)) {
                            continue;
                        }
                        const std::size_t j = (std::size_t)nx + (std::size_t)ny * kTileSize;
                        if (covered[j] && (visible[j] != visible[i])) {
                            edge[i] = 1;
                            break;
                        }
                    }
                }
            }
        }

        std::vector<uint8_t> visibilityDiff(count, 0);
        std::vector<std::size_t> gutter;
        int reported = 0;
        const auto report = [&](std::size_t i, const char* why) {
            ++tally->failures;
            if (reported++ < 8) {
                const Texel& a = cpu[i];
                const Texel& b = gpu[i];
                ADD_FAILURE() << why << " at tile " << tile << " texel " << i % kTileSize << ", " << i / kTileSize << ": cpu (" << a[0] << ", " << a[1]
                              << ", " << a[2] << ", " << a[3] << ", " << a[4] << ") gpu (" << b[0] << ", " << b[1] << ", " << b[2] << ", " << b[3]
                              << ", " << b[4] << ")";
            }
        };
        for (int y = 0; y < kTileSize; ++y) {
            for (int x = 0; x < kTileSize; ++x) {
                const std::size_t i = (std::size_t)x + (std::size_t)y * kTileSize;
                const bool cpuPainted = cpu[i] != prior[i];
                const bool gpuPainted = gpu[i] != prior[i];
                if ((owner[i] >= 0) && cpuPainted) {
                    ++tally->painted;
                }
                int steps = 0;
                double delta = 0.;
                for (int k = 0; k < 5; ++k) {
                    steps = std::max(steps, halfSteps(cpu[i][k], gpu[i][k]));
                    delta = std::max(delta, std::abs((double)cpu[i][k] - (double)gpu[i][k]));
                }
                if (steps <= 1) {
                    ++tally->compared;
                    tally->maxSteps = std::max(tally->maxSteps, steps);
                    tally->maxAbs = std::max(tally->maxAbs, delta);
                    continue;
                }
                if (anyWithin(coverageDiff, x, y, Paint::kSeamGutter)) {
                    ++tally->coverageFollowers;
                    continue;
                }
                if (owner[i] < 0) {
                    gutter.push_back(i);
                    continue;
                }
                if (cpuPainted == gpuPainted) {
                    ++tally->compared;
                    tally->maxSteps = std::max(tally->maxSteps, steps);
                    tally->maxAbs = std::max(tally->maxAbs, delta);
                    report(i, "the backends paint different values");
                    continue;
                }
                visibilityDiff[i] = 1;
                ++tally->visibilityDiffs;
                if (edge[i]) {
                    ++tally->visibilityOnEdge;
                } else if (anyWithin(edge, x, y, 1)) {
                    ++tally->visibilityBesideEdge;
                } else {
                    report(i, cpuPainted ? "only the CPU paints, away from any occlusion edge" : "only the GPU paints, away from any occlusion edge");
                }
            }
        }
        for (std::size_t i : gutter) {
            if (anyWithin(visibilityDiff, (int)(i % kTileSize), (int)(i / kTileSize), Paint::kSeamGutter)) {
                ++tally->gutterFollowers;
            } else {
                report(i, "the gutter differs away from any visibility difference");
            }
        }
    }

    void coverage(const PaintMeshIndex& index,
                  int tile,
                  int* owner) const
    {
        const TexelSplat::Coverage cover(index, kTileSize);
        cover.owners(tile, RectI(0, 0, kTileSize, kTileSize), owner);
    }

    static std::unique_ptr<gpu::GpuDevice> sDevice;
    static std::unique_ptr<gpu::GpuKernelRegistry> sRegistry;
    static gpu::GpuStatus sStatus;
    static bool sTried;

    gputest::ValidationCheck _check;
    std::unique_ptr<Paint> _paint;
    bool _available = false;
};

std::unique_ptr<gpu::GpuDevice> GpuTexelSplatParity::sDevice;
std::unique_ptr<gpu::GpuKernelRegistry> GpuTexelSplatParity::sRegistry;
gpu::GpuStatus GpuTexelSplatParity::sStatus;
bool GpuTexelSplatParity::sTried = false;

TEST_P(GpuTexelSplatParity, Quad)
{
    checkParity(quadScene());
}

TEST_P(GpuTexelSplatParity, SelfOccludingCube)
{
    checkParity(selfOccludingScene());
}

TEST_P(GpuTexelSplatParity, SeamedCube)
{
    checkParity(seamedScene());
}

TEST_P(GpuTexelSplatParity, TwoUdimTiles)
{
    checkParity(twoTileScene());
}

INSTANTIATE_TEST_CASE_P(Strokes, GpuTexelSplatParity, ::testing::ValuesIn(allCases()));
} // namespace

#endif // NATRON_HAVE_GPU
