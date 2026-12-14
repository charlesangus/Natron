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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>

#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/Nodes/Scene/TexelSplatDevice.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/RotoStrokeDabs.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/GpuContext.h"
#include "Gpu/GpuTestDevice.h"
#include "GpuPaintContext.h"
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

using TexelSplat::PaintView;

PaintView
paintView(const SceneRaster::ExplicitCamera& explicitCamera)
{
    PaintView view;
    std::string error;
    EXPECT_TRUE(view.init(explicitCamera, &error)) << error;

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

// Where a Clone or through Reveal takes its colour from, relative to the stroke.
enum SourceEnum {
    eSourceNone,
    // Clear of the stroke's own path.
    eSourceBeside,
    // Overlapping the stroke's own path.
    eSourceOverlapping,
    // Partly off the view, where the CPU still casts into the scene.
    eSourceOffView,
    // Half the path on along it: on the surface for the first dabs, past its end for the last, so
    // that texels both halves of the stroke reach are laid again where their source misses.
    eSourceAlongPath,
};

// What a through sampler reads.
enum ThroughEnum {
    eThroughNone,
    // An image placed on the paint.
    eThroughScreen,
    // An image projected from a camera: Reveal reads it at the texel's world point.
    eThroughCamera,
};

struct Case {
    RotoStrokeType type = eRotoStrokeTypeSolid;
    bool surface = false;
    bool buildUp = false;
    double opacity = 1.;
    bool allChannels = true;
    SourceEnum source = eSourceNone;
    bool fromBase = false;
    ThroughEnum through = eThroughNone;
};

void
PrintTo(const Case& c,
        std::ostream* os)
{
    switch (c.type) {
    case eRotoStrokeTypeEraser:
        *os << "Eraser";
        break;
    case eRotoStrokeTypeDodge:
        *os << "Dodge";
        break;
    case eRotoStrokeTypeBurn:
        *os << "Burn";
        break;
    case eRotoStrokeTypeReveal:
        *os << "Reveal";
        break;
    case eRotoStrokeTypeClone:
        *os << "Clone";
        break;
    case eRotoStrokeTypeBlur:
        *os << "Blur";
        break;
    case eRotoStrokeTypeSharpen:
        *os << "Sharpen";
        break;
    case eRotoStrokeTypeSmear:
        *os << "Smear";
        break;
    default:
        break;
    }
    const char* const sources[] = { "", "Beside", "Overlapping", "OffView", "AlongPath" };
    const char* const throughs[] = { "", "ThroughScreen", "ThroughCamera" };
    *os << sources[c.source] << (c.fromBase ? "FromBase" : "") << throughs[c.through];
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

// Every Solid case, then each brush the GPU also lays over four cases that between them take every
// footprint, Build Up, opacity and channel choice.
std::vector<Case>
parityCases()
{
    std::vector<Case> cases = allCases();
    const RotoStrokeType types[] = { eRotoStrokeTypeEraser, eRotoStrokeTypeDodge, eRotoStrokeTypeBurn, eRotoStrokeTypeReveal, eRotoStrokeTypeBlur, eRotoStrokeTypeSharpen, eRotoStrokeTypeSmear };
    for (RotoStrokeType type : types) {
        for (int k = 0; k < 4; ++k) {
            Case c;
            c.type = type;
            c.surface = (k & 1) != 0;
            c.buildUp = (k == 1) || (k == 2);
            c.opacity = (k < 2) ? 1. : 0.6;
            c.allChannels = (k % 2) == 0;
            cases.push_back(c);
        }
    }
    // The brushes that read another place: Clone from the paint on both footprints, from the base,
    // through an image, onto its own path and from off the view; Reveal through an image on the
    // paint and through one projected onto the world.
    const auto sampling = [&cases](RotoStrokeType type, SourceEnum source, bool fromBase, ThroughEnum through, bool surface) {
        Case c;
        c.type = type;
        c.source = source;
        c.fromBase = fromBase;
        c.through = through;
        c.surface = surface;
        c.buildUp = surface;
        c.opacity = surface ? 0.6 : 1.;
        cases.push_back(c);
    };
    sampling(eRotoStrokeTypeClone, eSourceBeside, false, eThroughNone, false);
    sampling(eRotoStrokeTypeClone, eSourceBeside, false, eThroughNone, true);
    sampling(eRotoStrokeTypeClone, eSourceBeside, true, eThroughNone, false);
    sampling(eRotoStrokeTypeClone, eSourceBeside, false, eThroughScreen, false);
    sampling(eRotoStrokeTypeClone, eSourceOverlapping, false, eThroughNone, false);
    sampling(eRotoStrokeTypeClone, eSourceOffView, false, eThroughNone, false);
    sampling(eRotoStrokeTypeClone, eSourceAlongPath, false, eThroughNone, false);
    sampling(eRotoStrokeTypeClone, eSourceAlongPath, false, eThroughNone, true);
    sampling(eRotoStrokeTypeReveal, eSourceBeside, false, eThroughScreen, false);
    sampling(eRotoStrokeTypeReveal, eSourceNone, false, eThroughCamera, true);

    return cases;
}

// A plate whose every texel differs from its neighbours, its alpha below 1 in places so that it
// shows the paint under it.
std::shared_ptr<PaintThrough::Plate>
throughPlate(double aspect)
{
    std::shared_ptr<PaintThrough::Plate> plate = std::make_shared<PaintThrough::Plate>();
    plate->width = 96;
    plate->height = std::max(1, (int)std::lround(96. / aspect));
    plate->aspect = double(plate->width) / plate->height;
    plate->rgba.resize((std::size_t)plate->width * plate->height * 4);
    for (int y = 0; y < plate->height; ++y) {
        for (int x = 0; x < plate->width; ++x) {
            float* texel = plate->rgba.data() + ((std::size_t)y * plate->width + x) * 4;
            texel[0] = float(x) / plate->width;
            texel[1] = float(y) / plate->height;
            texel[2] = float((x * 7 + y * 13) % 17) / 16.f;
            texel[3] = 0.4f + 0.6f * float((x + y) % 5) / 4.f;
        }
    }

    return plate;
}

// The case's through sampler: a plate on the paint view, or one projected by a camera that sees
// what view sees.
std::shared_ptr<const TexelSplat::ThroughSampler>
throughSampler(const Case& c,
               const PaintMeshIndex& index,
               const PaintView& view)
{
    const double aspect = view.width / view.height;
    if (c.through == eThroughScreen) {
        return std::make_shared<PaintThrough::ScreenSampler>(throughPlate(aspect), aspect);
    }
    if (c.through != eThroughCamera) {
        return nullptr;
    }
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::GfCamera camera;
    camera.SetFromViewAndProjectionMatrix(view.frustum.ComputeViewMatrix(), view.frustum.ComputeProjectionMatrix());
    PXR_NS::UsdGeomCamera::Define(stage, PXR_NS::SdfPath("/Projector")).SetFromCamera(camera, PXR_NS::UsdTimeCode(1.));
    PaintThrough::Projector projector;
    std::string error;
    EXPECT_TRUE(projector.resolve(stage, "/Projector", PXR_NS::UsdTimeCode(1.), aspect, PaintThrough::eFitModeFill, &error)) << error;

    return std::make_shared<PaintThrough::CameraSampler>(throughPlate(aspect), projector, &index, view.frustum, view.width, view.height);
}

Paint::Mode
deviceMode(const Case& c)
{
    switch (c.type) {
    case eRotoStrokeTypeEraser:
        return Paint::Mode::eraser;
    case eRotoStrokeTypeDodge:
        return Paint::Mode::dodge;
    case eRotoStrokeTypeBurn:
        return Paint::Mode::burn;
    case eRotoStrokeTypeReveal:
        if (c.through == eThroughNone) {
            return Paint::Mode::reveal;
        }
        return (c.through == eThroughScreen) ? Paint::Mode::throughPaint : Paint::Mode::throughWorld;
    case eRotoStrokeTypeClone:
        if (c.through != eThroughNone) {
            return Paint::Mode::throughPaint;
        }
        return c.fromBase ? Paint::Mode::cloneBase : Paint::Mode::clone;
    case eRotoStrokeTypeBlur:
        return Paint::Mode::blur;
    case eRotoStrokeTypeSharpen:
        return Paint::Mode::sharpen;
    case eRotoStrokeTypeSmear:
        return Paint::Mode::smear;
    default:
        return Paint::Mode::solid;
    }
}

TexelSplat::Stroke
makeStroke(const Scene& scene,
           const PaintView& view,
           const Case& c)
{
    TexelSplat::Stroke stroke;

    stroke.type = c.type;
    RotoStrokeDabs::StrokePoints line;
    for (const GfVec3d& p : scene.path) {
        Point point;
        EXPECT_TRUE(view.project(p, &point.x, &point.y));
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
    const double size = stroke.brush.brushSizePixel;
    const Point& first = line.front().first;
    const Point& last = line.back().first;
    const double shifts[][2] = { { 0., 0. },
                                 { 0.4 * size, 1.2 * size },
                                 { 0.3 * size, 0.2 * size },
                                 { 0.6 * view.width, 0.5 * size },
                                 { 0.5 * (last.x - first.x), 0.5 * (last.y - first.y) } };
    stroke.sourceTransform[2] = shifts[c.source][0];
    stroke.sourceTransform[5] = shifts[c.source][1];
    stroke.cloneFromBase = c.fromBase;
    stroke.throughScreen = c.through != eThroughCamera;

    return stroke;
}

// The scene's path in paint space, four points to a segment, then its mirror across y = 0 as a
// second sub-stroke and, with three lines, its mirror across x = 0 as a third.
std::vector<RotoStrokeDabs::StrokePoints>
denseLines(const Scene& scene,
           const PaintView& view,
           int count = 2)
{
    std::vector<RotoStrokeDabs::StrokePoints> lines;

    for (int mirror = 0; mirror < count; ++mirror) {
        std::vector<Point> projected;
        for (const GfVec3d& p : scene.path) {
            const GfVec3d mirrored((mirror == 2) ? -p[0] : p[0], (mirror == 1) ? -p[1] : p[1], p[2]);
            Point point;
            EXPECT_TRUE(view.project(mirrored, &point.x, &point.y));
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
        lines.push_back(line);
    }

    return lines;
}

// The stroke's dabs as TexelSplat walks them, on the Surface footprint each with the surface point
// under its centre.
std::vector<Paint::Dab>
deviceDabs(const TexelSplat::Stroke& stroke,
           const PaintMeshIndex& index,
           const PaintView& view,
           bool surface)
{
    std::vector<RotoStrokeDabs::Dab> walked;

    RotoStrokeDabs::walk(stroke.points, 0., stroke.brush, stroke.buildUp, stroke.opacity, [&walked](const RotoStrokeDabs::Dab& dab) {
        walked.push_back(dab);
    });

    return TexelSplatDevice::dabs(walked, index, view, surface);
}

// The stroke's smears as TexelSplat lays them: a dab at each smear's to, shifted to read at its from.
std::vector<Paint::Dab>
smearDeviceDabs(const TexelSplat::Stroke& stroke,
                const PaintMeshIndex& index,
                const PaintView& view,
                bool surface)
{
    const std::vector<RotoStrokeDabs::Smear> smears = RotoStrokeDabs::smears(stroke.points, stroke.brush);
    std::vector<Paint::Dab> dabs = TexelSplatDevice::dabs(RotoStrokeDabs::smearDabs(smears, stroke.brush, stroke.opacity), index, view, surface);
    for (std::size_t i = 0; i < dabs.size(); ++i) {
        dabs[i].shift = { smears[i].from.x - smears[i].to.x, smears[i].from.y - smears[i].to.y };
    }

    return dabs;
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

// What Eraser restores and Reveal reveals: a ramp unlike the prior paint, its alpha under 1 so that
// Reveal differs from Eraser.
TexelPages::BaseFill
rampBase()
{
    return [](int, int, const RectI& texels, float* rgba, std::string*) {
        for (int y = texels.y1; y < texels.y2; ++y) {
            for (int x = texels.x1; x < texels.x2; ++x) {
                const float u = (float)x / (float)kTileSize;
                const float v = (float)y / (float)kTileSize;
                float* texel = rgba + 4 * ((std::size_t)(x - texels.x1) + (std::size_t)(y - texels.y1) * (std::size_t)texels.width());
                texel[0] = 0.1f + 0.4f * u;
                texel[1] = 0.45f - 0.2f * v;
                texel[2] = 0.3f;
                texel[3] = 0.55f + 0.4f * v;
            }
        }

        return true;
    };
}

// rampBase() held at half precision, as a base read from a half file is: what a resident tile's
// halves expand to on the device.
TexelPages::BaseFill
halfRampBase()
{
    return [](int tile, int plane, const RectI& texels, float* rgba, std::string* error) {
        if (!rampBase()(tile, plane, texels, rgba, error)) {
            return false;
        }
        const std::size_t count = (std::size_t)texels.width() * (std::size_t)texels.height() * 4;
        for (std::size_t i = 0; i < count; ++i) {
            rgba[i] = float(PXR_NS::GfHalf(rgba[i]));
        }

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
            if (!pages->write(TexelSplatDevice::pageKey(key), page, error)) {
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
        if (!pages.read(TexelSplatDevice::pageKey(key), &page, error)) {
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

// The device derives a dab's alpha, and so the mask, in float from float positions where the CPU
// derives it in double; the two masks differ by some float epsilons. Every brush moves a channel
// from below toward a target by the mask, so the channels differ by up to that many epsilons times
// the larger of the two. Half floats resolve far finer than that near 0, where Burn and Dodge's
// targets well past 1 and the touched weight Eraser drives toward 0 cancel; there a channel may
// differ by more than a half step and still match to float resolution.
const double kMaskEpsilons = 64.;

double
maskTolerance(RotoStrokeType type,
              float below,
              bool colour)
{
    double target = 1.;
    if (colour && (type == eRotoStrokeTypeBurn)) {
        target = (below > 0.f) ? 1. - (1. - below) / below : below;
    } else if (colour && (type == eRotoStrokeTypeDodge)) {
        target = (below < 1.f) ? below / (1. - below) : below;
    }
    const double magnitude = std::max({ 1., std::abs((double)below), std::abs(target) });

    return kMaskEpsilons * std::numeric_limits<float>::epsilon() * magnitude;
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
    int floatResolution = 0;
    int floatResolutionSteps = 0;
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
        TexelSplat::Stroke stroke = makeStroke(scene, view, c);
        stroke.through = throughSampler(c, index, view);
        // Smear walks its dabs from a stroke's third point on, as RotoPaint's does, so a path of
        // three points would smear once.
        if (c.type == eRotoStrokeTypeSmear) {
            stroke.points = RotoStrokeDabs::Strokes(1, denseLines(scene, view).front());
        }

        TexelPages cpuPages(kTileSize, greyBase());
        TexelPages gpuPages(kTileSize, greyBase());
        TexelPages basePages(kTileSize, rampBase());
        ASSERT_TRUE(layPrior(&cpuPages, scene.tiles, &error)) << error;
        ASSERT_TRUE(layPrior(&gpuPages, scene.tiles, &error)) << error;

        TexelSplat::Coverage coverage(index, kTileSize);
        TexelSplat::Context context;
        context.index = &index;
        context.coverage = &coverage;
        context.camera = scene.camera;
        context.footprint = c.surface ? TexelSplat::eFootprintSurface : TexelSplat::eFootprintView;
        context.pages = &cpuPages;
        context.base = &basePages;
        context.depthBias = kDepthBias;
        context.threads = 4;
        context.gpu = false;
        ASSERT_TRUE(TexelSplat::paint(context, stroke, &error)) << error;

        ASSERT_NO_FATAL_FAILURE(layOnDevice(index, view, stroke, c, scene.tiles, &gpuPages, &basePages));

        Tally tally;
        for (int tile : scene.tiles) {
            ASSERT_NO_FATAL_FAILURE(compareTile(index, view, c.type, tile, cpuPages, gpuPages, &tally));
        }
        // A clone leaves the texels whose source the view misses as they were, though the camera
        // sees them all the same: its visibility differences scale with the texels its mask
        // reaches, which the stroke laid as a Solid one paints.
        int reached = tally.painted;
        if (c.type == eRotoStrokeTypeClone) {
            TexelSplat::Stroke solid = stroke;
            solid.type = eRotoStrokeTypeSolid;
            solid.through.reset();
            TexelPages solidPages(kTileSize, greyBase());
            ASSERT_TRUE(layPrior(&solidPages, scene.tiles, &error)) << error;
            context.pages = &solidPages;
            ASSERT_TRUE(TexelSplat::paint(context, solid, &error)) << error;
            reached = 0;
            for (int tile : scene.tiles) {
                int painted = 0;
                ASSERT_NO_FATAL_FAILURE(countPainted(index, tile, solidPages, &painted));
                reached += painted;
            }
        }

        std::cout << "[ parity   ] " << scene.name << "/" << caseName(c) << ": painted " << tally.painted << " of " << tally.covered
                  << " covered; max " << tally.maxSteps << " half steps, max |delta| " << tally.maxAbs << " over " << tally.compared
                  << " texels, " << tally.floatResolution << " more within float resolution of the blend (max "
                  << tally.floatResolutionSteps << " half steps); visibility differs on " << tally.visibilityDiffs << " (" << tally.visibilityOnEdge << " on an occlusion edge, "
                  << tally.visibilityBesideEdge << " beside one, of " << reached << " the mask reaches); gutter texels following them "
                  << tally.gutterFollowers
                  << "; coverage differs on " << tally.coverageDiffs << ", texels following it " << tally.coverageFollowers << std::endl;

        // A source off the view or along the path may land past the scene's edge, where the stroke
        // paints nothing.
        if ((c.source != eSourceOffView) && (c.source != eSourceAlongPath)) {
            EXPECT_GT(tally.painted, 500) << "the stroke should paint a fair part of the scene";
        }
        EXPECT_LE(tally.maxSteps, 1);
        EXPECT_EQ(0, tally.failures);
        EXPECT_LE(tally.visibilityDiffs, (int)(0.005 * reached)) << "of " << reached << " texels the mask reaches";
        EXPECT_LE(tally.coverageDiffs, (int)(0.005 * tally.covered)) << "of " << tally.covered << " covered texels";

        if ((c.type == eRotoStrokeTypeEraser) && (c.opacity >= 1.)) {
            int restored = 0;
            for (int tile : scene.tiles) {
                int count = 0;
                ASSERT_NO_FATAL_FAILURE(countRestored(index, tile, stroke, basePages, cpuPages, gpuPages, &count));
                restored += count;
            }
            EXPECT_GT(restored, 200) << "a full-strength Eraser should restore the base, painted or not, under its brush";
        }
    }

    // The texels a target owns that both backends hold at the base's value on the stroke's channels,
    // all but untouched, where the prior paint differed from the base.
    void countRestored(const PaintMeshIndex& index,
                       int tile,
                       const TexelSplat::Stroke& stroke,
                       TexelPages& basePages,
                       TexelPages& cpuPages,
                       TexelPages& gpuPages,
                       int* restored)
    {
        std::string error;
        std::vector<Texel> prior;
        std::vector<Texel> base;
        std::vector<Texel> cpu;
        std::vector<Texel> gpu;
        {
            TexelPages priorPages(kTileSize, greyBase());
            ASSERT_TRUE(layPrior(&priorPages, std::vector<int>(1, tile), &error)) << error;
            ASSERT_TRUE(readTile(priorPages, tile, &prior, &error)) << error;
        }
        ASSERT_TRUE(readTile(basePages, tile, &base, &error)) << error;
        ASSERT_TRUE(readTile(cpuPages, tile, &cpu, &error)) << error;
        ASSERT_TRUE(readTile(gpuPages, tile, &gpu, &error)) << error;
        std::vector<int> owner((std::size_t)kTileSize * kTileSize, -1);
        coverage(index, tile, owner.data());
        *restored = 0;
        for (std::size_t i = 0; i < owner.size(); ++i) {
            if (owner[i] < 0) {
                continue;
            }
            bool atBase = (cpu[i][4] < 1e-3f) && (gpu[i][4] < 1e-3f);
            bool wasPainted = false;
            for (int k = 0; (k < 4) && atBase; ++k) {
                if (!stroke.channels[k]) {
                    continue;
                }
                atBase = (halfSteps(cpu[i][k], base[i][k]) <= 1) && (halfSteps(gpu[i][k], base[i][k]) <= 1);
                wasPainted = wasPainted || (halfSteps(prior[i][k], base[i][k]) > 1);
            }
            *restored += (atBase && wasPainted) ? 1 : 0;
        }
    }

    // The base pages of the eraser, reveal and cloneBase modes expanded from resident tiles lay the
    // stroke bit for bit as the same pages read on the host.
    void checkBaseFromResident(const Scene& scene)
    {
        if (!_available) {
            return;
        }
        const Case c = GetParam();
        const Paint::Mode mode = deviceMode(c);
        if ((mode != Paint::Mode::eraser) && (mode != Paint::Mode::reveal) && (mode != Paint::Mode::cloneBase)) {
            return;
        }
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
        const PaintView view = paintView(scene.camera);
        const TexelSplat::Stroke stroke = makeStroke(scene, view, c);

        TexelPages hostPages(kTileSize, greyBase());
        TexelPages residentPages(kTileSize, greyBase());
        TexelPages basePages(kTileSize, halfRampBase());
        ASSERT_TRUE(layPrior(&hostPages, scene.tiles, &error)) << error;
        ASSERT_TRUE(layPrior(&residentPages, scene.tiles, &error)) << error;

        const Paint::Counters before = _paint->counters();
        ASSERT_NO_FATAL_FAILURE(layOnDevice(index, view, stroke, c, scene.tiles, &hostPages, &basePages));
        const Paint::Counters host = _paint->counters();
        EXPECT_EQ(0u, host.basePagesFromResident - before.basePagesFromResident);
        EXPECT_LT(0u, host.pagesRead - before.pagesRead);
        ASSERT_NO_FATAL_FAILURE(layOnDevice(index, view, stroke, c, scene.tiles, &residentPages, &basePages, true));
        const Paint::Counters resident = _paint->counters();
        EXPECT_LT(0u, resident.basePagesFromResident - host.basePagesFromResident);

        int differing = 0;
        for (int tile : scene.tiles) {
            std::vector<Texel> fromHost;
            std::vector<Texel> fromResident;
            ASSERT_TRUE(readTile(hostPages, tile, &fromHost, &error)) << error;
            ASSERT_TRUE(readTile(residentPages, tile, &fromResident, &error)) << error;
            for (std::size_t i = 0; i < fromHost.size(); ++i) {
                differing += (fromHost[i] != fromResident[i]) ? 1 : 0;
            }
        }
        EXPECT_EQ(0, differing) << scene.name << "/" << caseName(c);
    }

    // As TexelSplat::paint() lays the stroke, in two calls, with the pages read from and written back
    // to pages. With baseFromResident, base's tiles are first uploaded as resident tiles and the
    // brush's base pages are expanded from them.
    void layOnDevice(const PaintMeshIndex& index,
                     const PaintView& view,
                     const TexelSplat::Stroke& stroke,
                     const Case& c,
                     const std::vector<int>& tiles,
                     TexelPages* pages,
                     TexelPages* base,
                     bool baseFromResident = false)
    {
        std::vector<TexelSplatDevice::Mesh> targets;
        std::vector<TexelSplatDevice::Mesh> occluders;
        for (const Mesh& mesh : index.targets()) {
            targets.emplace_back(mesh);
        }
        for (const Mesh& mesh : index.occluders()) {
            occluders.emplace_back(mesh);
        }
        std::vector<Paint::Mesh> targetViews;
        std::vector<Paint::Mesh> occluderViews;
        for (const TexelSplatDevice::Mesh& mesh : targets) {
            targetViews.push_back(mesh.view());
        }
        for (const TexelSplatDevice::Mesh& mesh : occluders) {
            occluderViews.push_back(mesh.view());
        }
        gpu::GpuStatus s = _paint->setMeshes(targetViews, occluderViews);
        ASSERT_TRUE(s.ok()) << s.message;
        s = _paint->setCamera(TexelSplatDevice::camera(view, kDepthMapSize));
        ASSERT_TRUE(s.ok()) << s.message;
        _paint->setTileSize(kTileSize);

        Paint::Brush brush;
        brush.mode = deviceMode(c);
        std::copy_n(stroke.sourceTransform, 9, brush.sourceTransform.begin());
        if (stroke.through) {
            TexelSplat::ThroughImage image;
            ASSERT_TRUE(stroke.through->deviceImage(&image));
            brush.image = TexelSplatDevice::image(image);
        }
        brush.surfaceFootprint = c.surface;
        brush.buildUp = stroke.buildUp;
        brush.color = { (float)stroke.color[0], (float)stroke.color[1], (float)stroke.color[2] };
        brush.channels = { stroke.channels[0], stroke.channels[1], stroke.channels[2], stroke.channels[3] };
        brush.depthBias = kDepthBias;
        brush.gutter = true;
        brush.effectStrength = stroke.effectStrength;

        std::vector<Paint::PageKey> keys;
        for (int tile : tiles) {
            const std::vector<Paint::PageKey> tileKeys = tilePages(tile);
            keys.insert(keys.end(), tileKeys.begin(), tileKeys.end());
        }
        const auto reader = [](TexelPages* from) -> Paint::ReadPages {
            return [from](std::span<const Paint::PageKey> keys, float* data, std::string* error) {
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    TexelPages::PageData page;
                    if (!from->read(TexelSplatDevice::pageKey(keys[i]), &page, error)) {
                        return false;
                    }
                    TexelSplatDevice::toFloats(page, data + i * (std::size_t)Paint::kPageFloats);
                }

                return true;
            };
        };
        const Paint::ReadPages readPages = reader(pages);
        brush.readBase = reader(base);
        // Any identity the test names serves, so long as the upload and the brush agree on it.
        const auto residentIdentity = [](int tile) { return uint64_t(7000 + tile); };
        if (baseFromResident) {
            for (int tile : tiles) {
                std::vector<float> rgba((std::size_t)kTileSize * kTileSize * 4);
                std::string error;
                for (const Paint::PageKey& key : tilePages(tile)) {
                    TexelPages::PageData page;
                    ASSERT_TRUE(base->read(TexelSplatDevice::pageKey(key), &page, &error)) << error;
                    for (int local = 0; local < Paint::kPageTexels; ++local) {
                        const int x = key.px * Paint::kPageSize + local % Paint::kPageSize;
                        const int y = key.py * Paint::kPageSize + local / Paint::kPageSize;
                        std::copy_n(page.rgba.begin() + 4 * local, 4, rgba.begin() + 4 * ((std::size_t)x + (std::size_t)y * kTileSize));
                    }
                }
                std::vector<uint16_t> halves(rgba.size());
                for (std::size_t i = 0; i < rgba.size(); ++i) {
                    halves[i] = PXR_NS::GfHalf(rgba[i]).bits();
                }
                const gpu::GpuStatus uploaded = _paint->uploadResident(tile, 0, residentIdentity(tile), kTileSize, 0, kTileSize, halves);
                ASSERT_TRUE(uploaded.ok()) << uploaded.message;
                ASSERT_TRUE(_paint->residentReady(tile, 0, residentIdentity(tile)));
            }
            brush.baseResident = [residentIdentity](const Paint::PageKey& key, uint64_t* identity) {
                *identity = residentIdentity(key.tile);

                return key.plane == 0;
            };
        }

        const std::vector<Paint::Dab> dabs = (c.type == eRotoStrokeTypeSmear) ? smearDeviceDabs(stroke, index, view, c.surface) : deviceDabs(stroke, index, view, c.surface);
        ASSERT_GT(dabs.size(), 2u);
        const std::size_t half = dabs.size() / 2;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(dabs.data(), half), keys, readPages);
        ASSERT_TRUE(s.ok()) << s.message;
        s = _paint->layDabs(brush, std::span<const Paint::Dab>(dabs.data() + half, dabs.size() - half), keys, readPages);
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
            TexelPages::PageData page;
            TexelSplatDevice::fromFloats(data.data() + i * (std::size_t)Paint::kPageFloats, &page);
            std::string error;
            ASSERT_TRUE(pages->write(TexelSplatDevice::pageKey(uploaded[i]), page, &error)) << error;
        }
        _paint->dropPages();
        if (baseFromResident) {
            _paint->dropResidents();
        }
    }

    // Every texel of the tile: equal within a half step or within maskTolerance(), or explained by a
    // visibility difference beside an occlusion edge, a coverage difference on an island's edge, or
    // the gutter grown from either.
    void compareTile(const PaintMeshIndex& index,
                     const PaintView& view,
                     RotoStrokeType type,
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
                bool withinFloat = true;
                for (int k = 0; k < 5; ++k) {
                    const double apart = std::abs((double)cpu[i][k] - (double)gpu[i][k]);
                    withinFloat = withinFloat && ((halfSteps(cpu[i][k], gpu[i][k]) <= 1) || (apart <= maskTolerance(type, prior[i][k], k < 4)));
                }
                if (withinFloat) {
                    ++tally->floatResolution;
                    tally->floatResolutionSteps = std::max(tally->floatResolutionSteps, steps);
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

    // The texels of the tile a target owns that pages holds changed from the prior paint.
    void countPainted(const PaintMeshIndex& index,
                      int tile,
                      TexelPages& pages,
                      int* painted)
    {
        std::string error;
        std::vector<Texel> prior;
        std::vector<Texel> laid;
        {
            TexelPages priorPages(kTileSize, greyBase());
            ASSERT_TRUE(layPrior(&priorPages, std::vector<int>(1, tile), &error)) << error;
            ASSERT_TRUE(readTile(priorPages, tile, &prior, &error)) << error;
        }
        ASSERT_TRUE(readTile(pages, tile, &laid, &error)) << error;
        std::vector<int> owner((std::size_t)kTileSize * kTileSize, -1);
        coverage(index, tile, owner.data());
        *painted = 0;
        for (std::size_t i = 0; i < owner.size(); ++i) {
            *painted += ((owner[i] >= 0) && (laid[i] != prior[i])) ? 1 : 0;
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

TEST_P(GpuTexelSplatParity, BaseFromResidentMatchesHostReadQuad)
{
    checkBaseFromResident(quadScene());
}

TEST_P(GpuTexelSplatParity, BaseFromResidentMatchesHostReadTwoUdimTiles)
{
    checkBaseFromResident(twoTileScene());
}

INSTANTIATE_TEST_CASE_P(Strokes, GpuTexelSplatParity, ::testing::ValuesIn(parityCases()));

// The stroke as it grows: each line a few points at a time, the second once the first is whole.
std::vector<RotoStrokeDabs::Strokes>
growth(const std::vector<RotoStrokeDabs::StrokePoints>& lines)
{
    std::vector<RotoStrokeDabs::Strokes> stages;
    RotoStrokeDabs::Strokes done;

    for (const RotoStrokeDabs::StrokePoints& line : lines) {
        for (std::size_t n = 2;; n = std::min(n + 3, line.size())) {
            RotoStrokeDabs::Strokes stage = done;
            stage.push_back(RotoStrokeDabs::StrokePoints(line.begin(), std::next(line.begin(), (std::ptrdiff_t)n)));
            stages.push_back(stage);
            if (n == line.size()) {
                break;
            }
        }
        done.push_back(line);
    }

    return stages;
}

// The stroke as the pen lays it: each line's press point alone, then two points and three more at a
// time, the next line once the one before is whole.
std::vector<RotoStrokeDabs::Strokes>
pressedGrowth(const std::vector<RotoStrokeDabs::StrokePoints>& lines)
{
    std::vector<RotoStrokeDabs::Strokes> stages;
    RotoStrokeDabs::Strokes done;

    for (const RotoStrokeDabs::StrokePoints& line : lines) {
        for (std::size_t n = 1;; n = std::min((n == 1) ? 2 : n + 3, line.size())) {
            RotoStrokeDabs::Strokes stage = done;
            stage.push_back(RotoStrokeDabs::StrokePoints(line.begin(), std::next(line.begin(), (std::ptrdiff_t)n)));
            stages.push_back(stage);
            if (n == line.size()) {
                break;
            }
        }
        done.push_back(line);
    }

    return stages;
}

// TexelSplat::LiveStroke on the application's GPU context, forced onto the CPU device when the
// context refuses it.
class GpuLiveStrokeParity : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        _context.reset(new GpuPaintContext());
        if (!_context->active()) {
            GPUTEST_SKIP_TEST() << "no GPU context that can draw float and visibility attachments";
        }
        _runtime = appPTR->getGpuContext()->runtime();
    }

    void TearDown() override
    {
        if (_runtime) {
            _runtime->device().injectFault(gpu::GpuFaultPlan::Kind::Off, 0);
        }
        Paint::setBudgetForTests(0);
        Paint::setTwoPassProbesForTests(false);
        _context.reset();
        _check.expectClean("the test");
    }

    // Lays the case's stroke over the quad stage by stage with one LiveStroke, on the GPU when onGpu
    // is set. Before stage failAt the device fails at its next operation, before stage budgetAt the
    // paint atlases' budget drops to a byte, and stage cancelAt is first painted under cancels; -1
    // leaves each out. With pressed, the stroke is three sub-strokes, each first painted as its lone
    // press point.
    void layLive(const Case& c,
                 bool onGpu,
                 int failAt,
                 TexelPages* pages,
                 TexelSplat::LiveStroke* live,
                 int budgetAt = -1,
                 int cancelAt = -1,
                 bool pressed = false)
    {
        const Scene scene = quadScene();
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
        const PaintView view = paintView(scene.camera);
        TexelSplat::Stroke stroke = makeStroke(scene, view, c);
        const std::vector<RotoStrokeDabs::Strokes> stages = pressed ? pressedGrowth(denseLines(scene, view, 3)) : growth(denseLines(scene, view));
        ASSERT_GT(stages.size(), 4u);
        ASSERT_TRUE(layPrior(pages, scene.tiles, &error)) << error;

        TexelSplat::Coverage coverage(index, kTileSize);
        TexelSplat::Context context;
        context.index = &index;
        context.coverage = &coverage;
        context.camera = scene.camera;
        context.footprint = c.surface ? TexelSplat::eFootprintSurface : TexelSplat::eFootprintView;
        context.pages = pages;
        context.depthBias = kDepthBias;
        context.threads = 4;
        context.gpu = onGpu;
        for (std::size_t i = 0; i < stages.size(); ++i) {
            if ((int)i == failAt) {
                _runtime->device().injectFault(gpu::GpuFaultPlan::Kind::OutOfMemory, 1);
            }
            if ((int)i == budgetAt) {
                Paint::setBudgetForTests(1);
            }
            stroke.points = stages[i];
            if ((int)i == cancelAt) {
                ASSERT_NO_FATAL_FAILURE(paintUnderCancels(context, stroke, *pages, live));
            }
            ASSERT_TRUE(live->paint(context, stroke, &error)) << "stage " << i << ": " << error;
        }
        _runtime->device().injectFault(gpu::GpuFaultPlan::Kind::Off, 0);
        Paint::setBudgetForTests(0);
    }

    // Paints the stroke cancelled at its n-th cancel check, for n doubling from 1, until a paint gets
    // through, so that cancels land before, inside and after the device's submits. Each cancelled
    // paint must leave the pages as they were and the stroke on the GPU.
    void paintUnderCancels(TexelSplat::Context context,
                           const TexelSplat::Stroke& stroke,
                           TexelPages& pages,
                           TexelSplat::LiveStroke* live)
    {
        std::vector<Texel> before;
        ASSERT_NO_FATAL_FAILURE(readQuad(pages, &before));
        int cancels = 0;
        for (long n = 1; n <= (1L << 24); n *= 2) {
            std::atomic<long> checks { 0 };
            context.cancelled = [&checks, n]() { return ++checks >= n; };
            std::string error;
            if (live->paint(context, stroke, &error)) {
                EXPECT_GT(cancels, 0) << "no paint was cancelled";

                return;
            }
            ++cancels;
            SCOPED_TRACE("cancelled at check " + std::to_string(n));
            EXPECT_EQ(std::string(), error);
            EXPECT_EQ(TexelSplat::eBackendGpu, live->backend());
            EXPECT_EQ(std::string(), live->fallbackReason());
            std::vector<Texel> after;
            ASSERT_NO_FATAL_FAILURE(readQuad(pages, &after));
            int changed = 0;
            for (std::size_t i = 0; i < before.size(); ++i) {
                if ((before[i] != after[i]) && (changed++ < 8)) {
                    ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " changed under a cancelled paint";
                }
            }
            ASSERT_EQ(0, changed);
        }
        ADD_FAILURE() << "every paint was cancelled";
    }

    enum ChangeEnum {
        eChangeNone,
        eChangeCamera,
        eChangeMesh,
    };

    // Lays the case's stroke over the quad twice, each time with a LiveStroke of its own and, on the
    // GPU, one DeviceCache; between the two, change moves the camera or rebuilds the index with a
    // smaller quad. second gets the second stroke's device stats, first the first's.
    void layTwice(const Case& c,
                  bool onGpu,
                  ChangeEnum change,
                  TexelPages* pages,
                  TexelSplat::DeviceStats* first,
                  TexelSplat::DeviceStats* second)
    {
        Scene scene = quadScene();
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
        ASSERT_TRUE(layPrior(pages, scene.tiles, &error)) << error;
        const std::shared_ptr<TexelSplat::DeviceCache> cache = std::make_shared<TexelSplat::DeviceCache>();

        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1) {
                if (change == eChangeCamera) {
                    scene.camera = orthoCamera(4., 2.);
                } else if (change == eChangeMesh) {
                    Mesh mesh;
                    mesh.path = SdfPath("/Quad");
                    const GfVec3f p[4] = { GfVec3f(-0.9f, -0.9f, 0), GfVec3f(0.9f, -0.9f, 0), GfVec3f(0.9f, 0.9f, 0), GfVec3f(-0.9f, 0.9f, 0) };
                    addFace(&mesh, p, UvRect { 0.f, 0.f, 1.f, 1.f });
                    scene.targets.assign(1, mesh);
                    ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
                }
            }
            const PaintView view = paintView(scene.camera);
            const TexelSplat::Stroke stroke = makeStroke(scene, view, c);
            TexelSplat::Coverage coverage(index, kTileSize);
            TexelSplat::Context context;
            context.index = &index;
            context.coverage = &coverage;
            context.camera = scene.camera;
            context.footprint = c.surface ? TexelSplat::eFootprintSurface : TexelSplat::eFootprintView;
            context.pages = pages;
            context.depthBias = kDepthBias;
            context.threads = 4;
            context.gpu = onGpu;
            if (onGpu) {
                context.device = cache;
            }
            TexelSplat::LiveStroke live;
            ASSERT_TRUE(live.paint(context, stroke, &error)) << "stroke " << pass << ": " << error;
            EXPECT_EQ(onGpu ? TexelSplat::eBackendGpu : TexelSplat::eBackendCpu, live.backend());
            *((pass == 0) ? first : second) = live.deviceStats();
        }
    }

    // Texels of the quad that differ by more than a half step, the first few reported.
    int differing(const std::vector<Texel>& cpu,
                  const std::vector<Texel>& gpu)
    {
        int count = 0;
        for (std::size_t i = 0; i < cpu.size(); ++i) {
            int steps = 0;
            for (int k = 0; k < 5; ++k) {
                steps = std::max(steps, halfSteps(cpu[i][k], gpu[i][k]));
            }
            if ((steps > 1) && (count++ < 8)) {
                ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs by " << steps << " half steps";
            }
        }

        return count;
    }

    void readQuad(TexelPages& pages,
                  std::vector<Texel>* texels)
    {
        std::string error;
        ASSERT_TRUE(readTile(pages, quadScene().tiles.front(), texels, &error)) << error;
    }

    gpu::GpuRuntime* _runtime = nullptr;
    gputest::ValidationCheck _check;

private:
    std::unique_ptr<GpuPaintContext> _context;
};

std::vector<Case>
liveCases()
{
    std::vector<Case> cases;
    for (const Case& c : allCases()) {
        if ((c.opacity < 1.) && !c.allChannels) {
            cases.push_back(c);
        }
    }

    return cases;
}

// Every sub-stroke a LiveStroke lays on the GPU as the stroke grows, over the quad where nothing
// hides a texel, ends within a half step of the CPU's LiveStroke.
GPU_TEST_F(GpuLiveStrokeParity, AGrowingStrokeMatchesTheCpu)
{
    for (const Case& c : liveCases()) {
        SCOPED_TRACE(caseName(c));
        TexelPages cpuPages(kTileSize, greyBase());
        TexelPages gpuPages(kTileSize, greyBase());
        TexelSplat::LiveStroke cpuLive;
        TexelSplat::LiveStroke gpuLive;
        ASSERT_NO_FATAL_FAILURE(layLive(c, false, -1, &cpuPages, &cpuLive));
        ASSERT_NO_FATAL_FAILURE(layLive(c, true, -1, &gpuPages, &gpuLive));
        EXPECT_EQ(TexelSplat::eBackendCpu, cpuLive.backend());
        EXPECT_EQ(TexelSplat::eBackendGpu, gpuLive.backend());
        EXPECT_EQ(std::string(), gpuLive.fallbackReason());
        EXPECT_GT(gpuLive.deviceNs(), 0u);

        std::vector<Texel> prior;
        std::vector<Texel> cpu;
        std::vector<Texel> gpu;
        {
            TexelPages priorPages(kTileSize, greyBase());
            std::string error;
            ASSERT_TRUE(layPrior(&priorPages, quadScene().tiles, &error)) << error;
            ASSERT_NO_FATAL_FAILURE(readQuad(priorPages, &prior));
        }
        ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));
        ASSERT_NO_FATAL_FAILURE(readQuad(gpuPages, &gpu));
        int painted = 0;
        int differing = 0;
        for (std::size_t i = 0; i < cpu.size(); ++i) {
            if (cpu[i] != prior[i]) {
                ++painted;
            }
            int steps = 0;
            for (int k = 0; k < 5; ++k) {
                steps = std::max(steps, halfSteps(cpu[i][k], gpu[i][k]));
            }
            if ((steps > 1) && (differing++ < 8)) {
                ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs by " << steps << " half steps";
            }
        }
        EXPECT_GT(painted, 500) << "the stroke should paint a fair part of the quad";
        EXPECT_EQ(0, differing);
    }
}

// A stroke of three sub-strokes, each painted first as its lone press point, lays every press dab
// at once on either device without a restart and ends within a half step of the CPU's.
GPU_TEST_F(GpuLiveStrokeParity, PressDabsOfThreeSubStrokesMatchTheCpu)
{
    for (const Case& c : liveCases()) {
        SCOPED_TRACE(caseName(c));
        TexelPages cpuPages(kTileSize, greyBase());
        TexelPages gpuPages(kTileSize, greyBase());
        TexelSplat::LiveStroke cpuLive;
        TexelSplat::LiveStroke gpuLive;
        ASSERT_NO_FATAL_FAILURE(layLive(c, false, -1, &cpuPages, &cpuLive, -1, -1, true));
        ASSERT_NO_FATAL_FAILURE(layLive(c, true, -1, &gpuPages, &gpuLive, -1, -1, true));
        EXPECT_EQ(TexelSplat::eBackendCpu, cpuLive.backend());
        EXPECT_EQ(TexelSplat::eBackendGpu, gpuLive.backend());
        EXPECT_EQ(0, cpuLive.restarts());
        EXPECT_EQ(0, gpuLive.restarts());

        std::vector<Texel> cpu;
        std::vector<Texel> gpu;
        ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));
        ASSERT_NO_FATAL_FAILURE(readQuad(gpuPages, &gpu));
        EXPECT_EQ(0, differing(cpu, gpu));
    }
}

// A device failure before the stroke's first write, or after the GPU laid part of it, leaves the
// pages exactly as a stroke laid on the CPU alone does.
GPU_TEST_F(GpuLiveStrokeParity, ADeviceFailureEndsAsTheCpuAlone)
{
    for (const Case& c : liveCases()) {
        SCOPED_TRACE(caseName(c));
        TexelPages cpuPages(kTileSize, greyBase());
        TexelSplat::LiveStroke cpuLive;
        ASSERT_NO_FATAL_FAILURE(layLive(c, false, -1, &cpuPages, &cpuLive));
        std::vector<Texel> cpu;
        ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));

        for (int failAt : { 0, 3 }) {
            SCOPED_TRACE(failAt ? "failing mid-stroke" : "failing at the first paint");
            TexelPages pages(kTileSize, greyBase());
            TexelSplat::LiveStroke live;
            ASSERT_NO_FATAL_FAILURE(layLive(c, true, failAt, &pages, &live));
            EXPECT_EQ(TexelSplat::eBackendCpu, live.backend());
            EXPECT_EQ(std::string(TexelSplat::kFallbackOutOfMemory), live.fallbackReason());
            std::vector<Texel> after;
            ASSERT_NO_FATAL_FAILURE(readQuad(pages, &after));
            int differing = 0;
            for (std::size_t i = 0; i < cpu.size(); ++i) {
                if ((cpu[i] != after[i]) && (differing++ < 8)) {
                    ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs from the CPU's";
                }
            }
            EXPECT_EQ(0, differing);
        }
    }
}

// A stroke whose page atlases would pass the device's memory budget, from its first paint or after
// the GPU laid part of it, falls back as out of device memory and ends as the CPU alone leaves it.
GPU_TEST_F(GpuLiveStrokeParity, ABudgetPastTheDeviceEndsAsTheCpuAlone)
{
    const Case c = liveCases().front();
    TexelPages cpuPages(kTileSize, greyBase());
    TexelSplat::LiveStroke cpuLive;
    ASSERT_NO_FATAL_FAILURE(layLive(c, false, -1, &cpuPages, &cpuLive));
    std::vector<Texel> cpu;
    ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));

    for (int budgetAt : { 0, 3 }) {
        SCOPED_TRACE(budgetAt ? "passing the budget mid-stroke" : "passing the budget at the first paint");
        TexelPages pages(kTileSize, greyBase());
        TexelSplat::LiveStroke live;
        ASSERT_NO_FATAL_FAILURE(layLive(c, true, -1, &pages, &live, budgetAt));
        EXPECT_EQ(TexelSplat::eBackendCpu, live.backend());
        EXPECT_EQ(std::string(TexelSplat::kFallbackOutOfMemory), live.fallbackReason());
        std::vector<Texel> after;
        ASSERT_NO_FATAL_FAILURE(readQuad(pages, &after));
        int differing = 0;
        for (std::size_t i = 0; i < cpu.size(); ++i) {
            if ((cpu[i] != after[i]) && (differing++ < 8)) {
                ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs from the CPU's";
            }
        }
        EXPECT_EQ(0, differing);
    }
}

// A paint cancelled anywhere in its device work, its submits included, returns without an error and
// leaves the pages as the paint before it did; the stroke then ends as it does uncancelled.
GPU_TEST_F(GpuLiveStrokeParity, ACancelDuringAPaintLeavesThePagesAsBefore)
{
    const Case c = liveCases().front();
    TexelPages cpuPages(kTileSize, greyBase());
    TexelSplat::LiveStroke cpuLive;
    ASSERT_NO_FATAL_FAILURE(layLive(c, false, -1, &cpuPages, &cpuLive));
    TexelPages gpuPages(kTileSize, greyBase());
    TexelSplat::LiveStroke gpuLive;
    ASSERT_NO_FATAL_FAILURE(layLive(c, true, -1, &gpuPages, &gpuLive, -1, 3));
    EXPECT_EQ(TexelSplat::eBackendGpu, gpuLive.backend());

    std::vector<Texel> cpu;
    std::vector<Texel> gpu;
    ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));
    ASSERT_NO_FATAL_FAILURE(readQuad(gpuPages, &gpu));
    EXPECT_EQ(0, differing(cpu, gpu));
}

// Two strokes laid one after the other with one DeviceCache match the CPU's whether the camera
// or the meshes change between them or nothing does, and a second stroke that changes nothing
// reuses the meshes, depth map and surface map the first left on the device.
GPU_TEST_F(GpuLiveStrokeParity, TwoStrokesOnOneDeviceCacheMatchTheCpu)
{
    const char* const names[] = { "no change", "a camera change", "a mesh change" };
    for (const Case& c : liveCases()) {
        for (int change = eChangeNone; change <= eChangeMesh; ++change) {
            SCOPED_TRACE(caseName(c) + " with " + names[change]);
            TexelSplat::DeviceStats unused;
            TexelPages cpuPages(kTileSize, greyBase());
            ASSERT_NO_FATAL_FAILURE(layTwice(c, false, (ChangeEnum)change, &cpuPages, &unused, &unused));
            TexelSplat::DeviceStats first;
            TexelSplat::DeviceStats second;
            TexelPages gpuPages(kTileSize, greyBase());
            ASSERT_NO_FATAL_FAILURE(layTwice(c, true, (ChangeEnum)change, &gpuPages, &first, &second));

            std::vector<Texel> cpu;
            std::vector<Texel> gpu;
            ASSERT_NO_FATAL_FAILURE(readQuad(cpuPages, &cpu));
            ASSERT_NO_FATAL_FAILURE(readQuad(gpuPages, &gpu));
            EXPECT_EQ(0, differing(cpu, gpu));

            EXPECT_EQ(1u, first.meshUploads);
            EXPECT_GT(second.submits, 0u);
            EXPECT_GT(second.pagesReadBack, 0u);
            if (change == eChangeNone) {
                EXPECT_EQ(0u, second.meshUploads);
                EXPECT_EQ(0u, second.depthMaps);
                EXPECT_EQ(0u, second.surfaceChunks);
            } else if (change == eChangeCamera) {
                EXPECT_EQ(0u, second.meshUploads);
                EXPECT_EQ(first.depthMaps, second.depthMaps);
            } else {
                EXPECT_EQ(1u, second.meshUploads);
                EXPECT_EQ(first.surfaceChunks > 0, second.surfaceChunks > 0);
            }
        }
    }
}

// A Clone stroke whose source was read ahead copies every painted source page from what was read
// rather than reading it on the host, and lays exactly what the same stroke lays reading them all.
// The pages a stroke paints, with the gutter's ring of pages around them, are never read as sources,
// so a short stroke in one corner of the quad clones from the opposite corner, two pages clear of it.
GPU_TEST_F(GpuLiveStrokeParity, APrefetchedCloneReadsNoSourcePageOnTheHost)
{
    for (int surface = 0; surface < 2; ++surface) {
        Case c;
        c.type = eRotoStrokeTypeClone;
        c.surface = surface != 0;
        c.opacity = 0.5;
        c.source = eSourceBeside;
        SCOPED_TRACE(caseName(c));
        Scene scene = quadScene();
        scene.path = { GfVec3d(-0.85, -0.8, 0.), GfVec3d(-0.7, -0.8, 0.) };
        scene.diameter = 0.2;
        PaintMeshIndex index;
        std::string error;
        ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
        const PaintView view = paintView(scene.camera);
        TexelSplat::Stroke stroke = makeStroke(scene, view, c);
        const GfVec3d sourceOffset(1.4, 1.4, 0.);
        Point from;
        Point to;
        ASSERT_TRUE(view.project(scene.path.front(), &from.x, &from.y));
        ASSERT_TRUE(view.project(scene.path.front() + sourceOffset, &to.x, &to.y));
        stroke.sourceTransform[2] = to.x - from.x;
        stroke.sourceTransform[5] = to.y - from.y;
        TexelSplat::Coverage coverage(index, kTileSize);

        std::vector<Texel> laid[2];
        TexelSplat::DeviceStats stats[2];
        for (int prefetched = 0; prefetched < 2; ++prefetched) {
            TexelPages pages(kTileSize, greyBase());
            ASSERT_TRUE(layPrior(&pages, scene.tiles, &error)) << error;
            TexelSplat::Context context;
            context.index = &index;
            context.coverage = &coverage;
            context.camera = scene.camera;
            context.footprint = c.surface ? TexelSplat::eFootprintSurface : TexelSplat::eFootprintView;
            context.pages = &pages;
            context.depthBias = kDepthBias;
            context.threads = 4;
            context.gpu = true;
            context.prefetchSources = prefetched != 0;
            TexelSplat::LiveStroke live;
            if (prefetched) {
                live.prefetch(context, stroke);
                ASSERT_TRUE(live.awaitPrefetchForTests(60000)) << "the prefetch did not finish";
            }
            ASSERT_TRUE(live.paint(context, stroke, &error)) << error;
            EXPECT_EQ(TexelSplat::eBackendGpu, live.backend());
            stats[prefetched] = live.deviceStats();
            ASSERT_NO_FATAL_FAILURE(readQuad(pages, &laid[prefetched]));
        }

        EXPECT_GT(stats[0].sourcePagesRead, 0u) << "the stroke should read painted source pages";
        EXPECT_EQ(0u, stats[0].sourcePrefetchHits);
        EXPECT_EQ(0u, stats[1].sourcePagesRead);
        EXPECT_EQ(stats[0].sourcePagesRead, stats[1].sourcePrefetchHits);
        EXPECT_GE(stats[1].sourcePagesPrefetched, stats[1].sourcePrefetchHits);
        ASSERT_EQ(laid[0].size(), laid[1].size());
        int differing = 0;
        for (std::size_t i = 0; i < laid[0].size(); ++i) {
            if ((laid[0][i] != laid[1][i]) && (differing++ < 8)) {
                ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs with the prefetch";
            }
        }
        EXPECT_EQ(0, differing);
    }
}

// A growing Clone, Blur or Sharpen stroke laid in its probe's submit wherever the source pages it
// reads are already on the device lays exactly what it lays with every batch in a submit after its
// probe's. As the stroke grows its sources reach pages the device does not hold yet, whose batches
// are laid again after their pages are uploaded, and the rest are laid in the probe's submit.
GPU_TEST_F(GpuLiveStrokeParity, LayingInTheProbesSubmitMatchesTwoSubmits)
{
    std::uint64_t probedLays = 0;
    std::uint64_t probedLayMisses = 0;
    for (const Case& c : parityCases()) {
        const bool cloning = (c.type == eRotoStrokeTypeClone) && (c.through == eThroughNone);
        if (!cloning && (c.type != eRotoStrokeTypeBlur) && (c.type != eRotoStrokeTypeSharpen)) {
            continue;
        }
        SCOPED_TRACE(caseName(c));
        std::vector<Texel> laid[2];
        for (int twoPass = 0; twoPass < 2; ++twoPass) {
            Paint::setTwoPassProbesForTests(twoPass != 0);
            TexelPages pages(kTileSize, greyBase());
            TexelSplat::LiveStroke live;
            ASSERT_NO_FATAL_FAILURE(layLive(c, true, -1, &pages, &live));
            Paint::setTwoPassProbesForTests(false);
            EXPECT_EQ(TexelSplat::eBackendGpu, live.backend());
            EXPECT_EQ(std::string(), live.fallbackReason());
            if (twoPass) {
                EXPECT_EQ(0u, live.deviceStats().probedLays);
            } else {
                EXPECT_GE(live.deviceStats().probedLays, live.deviceStats().probedLayMisses);
                probedLays += live.deviceStats().probedLays;
                probedLayMisses += live.deviceStats().probedLayMisses;
            }
            ASSERT_NO_FATAL_FAILURE(readQuad(pages, &laid[twoPass]));
        }
        ASSERT_EQ(laid[0].size(), laid[1].size());
        int differing = 0;
        for (std::size_t i = 0; i < laid[0].size(); ++i) {
            if ((laid[0][i] != laid[1][i]) && (differing++ < 8)) {
                ADD_FAILURE() << "texel " << i % kTileSize << ", " << i / kTileSize << " differs from the two submits'";
            }
        }
        EXPECT_EQ(0, differing);
    }
    EXPECT_GT(probedLayMisses, 0u) << "no batch's source reached a page the device did not hold";
    EXPECT_GT(probedLays, probedLayMisses) << "no batch was laid in its probe's submit";
}

// A smear of at least 100 dabs laid on the GPU in one paint(), after a first dab that uploaded the
// mesh and pages: the device time each further dab costs.
GPU_TEST_F(GpuLiveStrokeParity, ASmearsDeviceTimePerDabIsReported)
{
    Case c;
    c.type = eRotoStrokeTypeSmear;
    const Scene scene = quadScene();
    PaintMeshIndex index;
    std::string error;
    ASSERT_TRUE(index.build(scene.targets, scene.occluders, 1, &error)) << error;
    const PaintView view = paintView(scene.camera);
    TexelSplat::Stroke stroke = makeStroke(scene, view, c);
    stroke.brush.brushSizePixel *= 0.5;
    stroke.brush.brushSpacing = 0.05;

    const std::size_t wanted = 101;
    RotoStrokeDabs::StrokePoints line;
    for (std::size_t i = 0; (i + 1 < scene.path.size()) && (RotoStrokeDabs::smears(RotoStrokeDabs::Strokes(1, line), stroke.brush).size() < wanted); ++i) {
        Point a;
        Point b;
        ASSERT_TRUE(view.project(scene.path[i], &a.x, &a.y));
        ASSERT_TRUE(view.project(scene.path[i + 1], &b.x, &b.y));
        for (int k = 0; (k < 64) && (RotoStrokeDabs::smears(RotoStrokeDabs::Strokes(1, line), stroke.brush).size() < wanted); ++k) {
            Point point;
            point.x = a.x + (k / 64.) * (b.x - a.x);
            point.y = a.y + (k / 64.) * (b.y - a.y);
            line.push_back(std::make_pair(point, 1.));
        }
    }
    ASSERT_GE(RotoStrokeDabs::smears(RotoStrokeDabs::Strokes(1, line), stroke.brush).size(), wanted);

    TexelPages pages(kTileSize, greyBase());
    ASSERT_TRUE(layPrior(&pages, scene.tiles, &error)) << error;
    TexelSplat::Coverage coverage(index, kTileSize);
    TexelSplat::Context context;
    context.index = &index;
    context.coverage = &coverage;
    context.camera = scene.camera;
    context.footprint = TexelSplat::eFootprintView;
    context.pages = &pages;
    context.depthBias = kDepthBias;
    context.threads = 4;
    context.gpu = true;
    TexelSplat::LiveStroke live;
    stroke.points = RotoStrokeDabs::Strokes(1, RotoStrokeDabs::StrokePoints(line.begin(), std::next(line.begin(), 2)));
    ASSERT_TRUE(live.paint(context, stroke, &error)) << error;
    const TexelSplat::DeviceStats first = live.deviceStats();
    const std::size_t firstDabs = live.dabCount();
    stroke.points = RotoStrokeDabs::Strokes(1, line);
    ASSERT_TRUE(live.paint(context, stroke, &error)) << error;
    EXPECT_EQ(TexelSplat::eBackendGpu, live.backend());
    EXPECT_EQ(std::string(), live.fallbackReason());

    const TexelSplat::DeviceStats& whole = live.deviceStats();
    const std::size_t dabs = live.dabCount() - firstDabs;
    ASSERT_GE(dabs, wanted - 1);
    std::cout << "[ smear    ] " << dabs << " dabs in one paint(): " << (double)(whole.submitWaitNs - first.submitWaitNs) / (double)dabs / 1000.
              << " us of device time and " << (double)(whole.hostNs - first.hostNs) / (double)dabs / 1000. << " us of host time per dab, over "
              << (whole.submits - first.submits) << " submits" << std::endl;
}
} // namespace

#endif // NATRON_HAVE_GPU
