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

#include "Global/Macros.h"

#include <array>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Geometry/GeoAttribPaintBrush.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

#include "GeoAttribPaintTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

using namespace GeoAttribPaintTest;

namespace {
// Point (i, j) of a 10 x 10 grid; with the camera below, it is seen at (u, v) = (i / 10, j / 10).
GeoIndex
at(int i,
   int j)
{
    return GeoIndex(j * 11 + i);
}

GeoDetail
grid10()
{
    return makeGrid(10, 10, 0.1, { 0., 0., 0. }, true);
}

GeoPaintSample
view(double u,
     double v)
{
    GeoPaintSample s;
    s.camera = orthoDownY({ 0.5, 1., -0.5 }, 1.);
    s.viewWidth = 100;
    s.viewHeight = 100;
    s.u = u;
    s.v = v;

    return s;
}

GeoPaintSample
hitAt(const GeoPaintMesh& mesh,
      double u,
      double v)
{
    GeoPaintSample s = view(u, v);
    EXPECT_TRUE(geoPaintRaycast(mesh, &s));

    return s;
}

GeoPaintStroke
hardStroke(GeoPaintShapeEnum shape,
           double radius)
{
    GeoPaintStroke stroke;
    stroke.shape = shape;
    stroke.radius = radius;
    stroke.opacity = 1.;
    stroke.softEdge = 0.;
    stroke.opacityPressure = 0.;
    stroke.radiusPressure = 0.;

    return stroke;
}

std::vector<float>
stencil(const GeoDetail& detail,
        const GeoPaintMesh& mesh,
        const GeoPaintStroke& stroke,
        const GeoPaintSample& sample,
        bool mirrored = false,
        const GeoElementMask& paintable = GeoElementMask())
{
    std::vector<float> weights;
    geoPaintStencil(detail, mesh, stroke, sample, paintable, mirrored, &weights);
    weights.resize((std::size_t)mesh.pointCount(), 0.f);

    return weights;
}

std::set<GeoIndex>
painted(const std::vector<float>& weights)
{
    std::set<GeoIndex> out;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        if (weights[i] > 0.f) {
            out.insert((GeoIndex)i);
        }
    }

    return out;
}

std::set<GeoIndex>
block(int i0,
      int i1,
      int j0,
      int j1)
{
    std::set<GeoIndex> out;
    for (int j = j0; j <= j1; ++j) {
        for (int i = i0; i <= i1; ++i) {
            out.insert(at(i, j));
        }
    }

    return out;
}

std::set<GeoIndex>
plus(int i,
     int j,
     GeoIndex base = 0)
{
    return { base + at(i, j), base + at(i - 1, j), base + at(i + 1, j), base + at(i, j - 1), base + at(i, j + 1) };
}
} // anonymous namespace

TEST(GeoAttribPaintBrushTest, VolumeTakesPointsWithinRadius)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);

    const std::vector<float> weights = stencil(detail, mesh, hardStroke(eGeoPaintShapeVolume, 0.15), hit);
    EXPECT_EQ(painted(weights), block(4, 6, 4, 6));
    for (GeoIndex p : block(4, 6, 4, 6)) {
        EXPECT_EQ(weights[(std::size_t)p], 1.f);
    }
}

TEST(GeoAttribPaintBrushTest, SurfaceFollowsEdgesOnly)
{
    // A second, unconnected grid 0.05 below the first.
    GeoDetailBuilder b;
    appendGrid(b, 10, 10, 0.1, { 0., 0., 0. }, true);
    appendGrid(b, 10, 10, 0.1, { 0., -0.05, 0. }, true);
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);
    ASSERT_NEAR(hit.hitPosition[1], 0., 1e-6);

    std::set<GeoIndex> both = plus(5, 5);
    for (GeoIndex p : plus(5, 5, 121)) {
        both.insert(p);
    }
    EXPECT_EQ(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeVolume, 0.13), hit)), both);
    EXPECT_EQ(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeSurface, 0.13), hit)), plus(5, 5));
}

TEST(GeoAttribPaintBrushTest, ScreenTakesPointsWithinSpraySize)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    GeoPaintStroke stroke = hardStroke(eGeoPaintShapeScreen, 0.01);
    stroke.spraySize = 15.;

    // Points are 10 pixels apart; no hit is needed.
    const GeoPaintSample sample = view(0.5, 0.5);
    EXPECT_EQ(painted(stencil(detail, mesh, stroke, sample)), block(4, 6, 4, 6));
}

TEST(GeoAttribPaintBrushTest, FillTakesEveryPoint)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const std::vector<float> weights = stencil(detail, mesh, hardStroke(eGeoPaintShapeFill, 0.01), view(0.5, 0.5));
    EXPECT_EQ(painted(weights).size(), 121u);
}

TEST(GeoAttribPaintBrushTest, NearestPointTakesTheNearestCorner)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.52, 0.53);
    const std::set<GeoIndex> expected = { at(5, 5) };
    EXPECT_EQ(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeNearestPoint, 0.01), hit)), expected);
}

TEST(GeoAttribPaintBrushTest, NothingPaintsWithoutHitExceptScreenAndFill)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample miss = view(0.5, 0.5);
    EXPECT_TRUE(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeVolume, 0.3), miss)).empty());
    EXPECT_TRUE(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeSurface, 0.3), miss)).empty());
    EXPECT_TRUE(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeNearestPoint, 0.3), miss)).empty());
}

TEST(GeoAttribPaintBrushTest, SoftEdge)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);

    // Soft edge 0: a hard 0 or 1.
    for (float w : stencil(detail, mesh, hardStroke(eGeoPaintShapeVolume, 0.3), hit)) {
        EXPECT_TRUE((w == 0.f) || (w == 1.f));
    }

    // Soft edge 1: a smoothstep from the hit to the radius.
    GeoPaintStroke soft = hardStroke(eGeoPaintShapeVolume, 0.3);
    soft.softEdge = 1.;
    const std::vector<float> weights = stencil(detail, mesh, soft, hit);
    int between = 0;
    for (GeoIndex p = 0; p < mesh.pointCount(); ++p) {
        const std::array<double, 3> pos = detail.pointPosition(mesh.pointOffsets[(std::size_t)p]);
        const double d = std::sqrt(std::pow(pos[0] - hit.hitPosition[0], 2) + std::pow(pos[1] - hit.hitPosition[1], 2) + std::pow(pos[2] - hit.hitPosition[2], 2));
        const double t = d / 0.3;
        const double expected = (t < 1.) ? 1. - t * t * (3. - 2. * t) : 0.;
        EXPECT_NEAR(weights[(std::size_t)p], expected, 1e-5);
        if ((weights[(std::size_t)p] > 0.05f) && (weights[(std::size_t)p] < 0.95f)) {
            ++between;
        }
    }
    EXPECT_GT(between, 4);
}

TEST(GeoAttribPaintBrushTest, PressureScalesRadiusAndOpacity)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);

    GeoPaintStroke full = hardStroke(eGeoPaintShapeVolume, 0.125);
    const std::vector<float> expected = stencil(detail, mesh, full, hit);
    EXPECT_EQ(painted(expected), plus(5, 5));

    GeoPaintStroke pressed = hardStroke(eGeoPaintShapeVolume, 0.25);
    pressed.radiusPressure = 1.;
    hit.pressure = 0.5;
    EXPECT_EQ(stencil(detail, mesh, pressed, hit), expected);

    pressed.opacityPressure = 1.;
    for (GeoIndex p : plus(5, 5)) {
        EXPECT_FLOAT_EQ(stencil(detail, mesh, pressed, hit)[(std::size_t)p], 0.5f);
    }
}

TEST(GeoAttribPaintBrushTest, ConnectedOnlyKeepsTheHitPiece)
{
    GeoDetailBuilder b;
    appendGrid(b, 10, 10, 0.1, { 0., 0., 0. }, true);
    appendGrid(b, 10, 10, 0.1, { 1.05, 0., 0. }, true);
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);

    GeoPaintStroke stroke = hardStroke(eGeoPaintShapeFill, 0.01);
    EXPECT_EQ(painted(stencil(detail, mesh, stroke, hit)).size(), 242u);
    stroke.connectedOnly = true;
    EXPECT_EQ(painted(stencil(detail, mesh, stroke, hit)), block(0, 10, 0, 10));

    // A Volume brush wide enough to reach the second grid stays on the first.
    GeoPaintStroke volume = hardStroke(eGeoPaintShapeVolume, 0.6);
    volume.connectedOnly = true;
    for (GeoIndex p : painted(stencil(detail, mesh, volume, hitAt(mesh, 0.951, 0.501)))) {
        EXPECT_LT(p, 121);
    }
}

TEST(GeoAttribPaintBrushTest, FrontFaceOnlyDropsTheBackLayer)
{
    // A layer 0.2 below the grid, facing down.
    GeoDetailBuilder b;
    appendGrid(b, 10, 10, 0.1, { 0., 0., 0. }, true);
    appendGrid(b, 10, 10, 0.1, { 0., -0.2, 0. }, true, true, true);
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);
    ASSERT_GT(hit.hitNormal[1], 0.5);

    GeoPaintStroke stroke = hardStroke(eGeoPaintShapeVolume, 0.45);
    const std::set<GeoIndex> all = painted(stencil(detail, mesh, stroke, hit));
    bool back = false;
    for (GeoIndex p : all) {
        back = back || (p >= 121);
    }
    EXPECT_TRUE(back);

    stroke.frontFaceOnly = true;
    const std::set<GeoIndex> front = painted(stencil(detail, mesh, stroke, hit));
    EXPECT_FALSE(front.empty());
    for (GeoIndex p : front) {
        EXPECT_LT(p, 121);
    }
    for (GeoIndex p : all) {
        if (p < 121) {
            EXPECT_EQ(front.count(p), 1u);
        }
    }

    // Surface ignores Front Face Only.
    GeoPaintStroke surface = hardStroke(eGeoPaintShapeSurface, 0.45);
    const std::set<GeoIndex> surfaceAll = painted(stencil(detail, mesh, surface, hit));
    surface.frontFaceOnly = true;
    EXPECT_EQ(painted(stencil(detail, mesh, surface, hit)), surfaceAll);
}

TEST(GeoAttribPaintBrushTest, VisibleOnlyDropsHiddenPoints)
{
    // A layer 0.2 below the grid, facing up but hidden by it.
    GeoDetailBuilder b;
    appendGrid(b, 10, 10, 0.1, { 0., 0., 0. }, true);
    appendGrid(b, 10, 10, 0.1, { 0., -0.2, 0. }, true);
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.501, 0.501);

    GeoPaintStroke stroke = hardStroke(eGeoPaintShapeVolume, 0.45);
    stroke.frontFaceOnly = true;
    const std::set<GeoIndex> all = painted(stencil(detail, mesh, stroke, hit));
    bool back = false;
    for (GeoIndex p : all) {
        back = back || (p >= 121);
    }
    EXPECT_TRUE(back);

    stroke.visibleOnly = true;
    const std::set<GeoIndex> seen = painted(stencil(detail, mesh, stroke, hit));
    EXPECT_FALSE(seen.empty());
    for (GeoIndex p : all) {
        EXPECT_EQ(seen.count(p), (p < 121) ? 1u : 0u) << "point " << p;
    }
}

TEST(GeoAttribPaintBrushTest, MirrorReflectsTheStencil)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    const GeoPaintSample hit = hitAt(mesh, 0.22, 0.31);

    const GeoPaintShapeEnum shapes[] = { eGeoPaintShapeVolume, eGeoPaintShapeSurface, eGeoPaintShapeScreen };
    for (GeoPaintShapeEnum shape : shapes) {
        GeoPaintStroke stroke = hardStroke(shape, 0.14);
        stroke.spraySize = 14.;
        stroke.mirror = true;
        stroke.mirrorOrigin = { 0.5, 0., 0. };
        stroke.mirrorDirection = { 1., 0., 0. };
        const std::vector<float> direct = stencil(detail, mesh, stroke, hit);
        const std::vector<float> mirrored = stencil(detail, mesh, stroke, hit, true);
        ASSERT_FALSE(painted(direct).empty());
        for (int j = 0; j <= 10; ++j) {
            for (int i = 0; i <= 10; ++i) {
                EXPECT_EQ(mirrored[(std::size_t)at(10 - i, j)], direct[(std::size_t)at(i, j)]) << "shape " << shape << " point " << i << ", " << j;
            }
        }
    }
}

TEST(GeoAttribPaintBrushTest, MirroredSampleFlipsTheView)
{
    GeoPaintStroke stroke;
    stroke.mirrorOrigin = { 0.5, 0., 0. };
    stroke.mirrorDirection = { 2., 0., 0. };
    GeoPaintSample s = view(0.2, 0.7);
    s.hasHit = true;
    s.hitPosition = { 0.2, 0., -0.7 };
    s.hitNormal = { 0.6, 0.8, 0. };
    s.primitive = 3;
    const GeoPaintSample m = geoPaintMirrorSample(stroke, s);
    EXPECT_NEAR(m.u, 0.8, 1e-12);
    EXPECT_EQ(m.v, 0.7);
    EXPECT_NEAR(m.hitPosition[0], 0.8, 1e-12);
    EXPECT_NEAR(m.hitPosition[2], -0.7, 1e-12);
    EXPECT_NEAR(m.hitNormal[0], -0.6, 1e-12);
    EXPECT_NEAR(m.hitNormal[1], 0.8, 1e-12);
    EXPECT_EQ(m.primitive, -1);
    EXPECT_TRUE(m.hasHit);
}

TEST(GeoAttribPaintBrushTest, GroupMaskExcludesPoints)
{
    const GeoDetail detail = grid10();
    const GeoPaintMesh mesh = buildMesh(detail);
    GeoElementMask paintable(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    std::set<GeoIndex> expected;
    for (GeoIndex p = 0; p < mesh.pointCount(); ++p) {
        if ((p % 11) < 5) {
            paintable[(std::size_t)mesh.pointOffsets[(std::size_t)p]] = 1;
            expected.insert(p);
        }
    }
    EXPECT_EQ(painted(stencil(detail, mesh, hardStroke(eGeoPaintShapeFill, 0.01), view(0.5, 0.5), false, paintable)), expected);
}

TEST(GeoAttribPaintBrushTest, FallbackPicksTheNearestProjectedPoint)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    b.setPointPosition(first, 0.5, 0., -0.5);
    b.setPointPosition(first + 1, 0.6, 0., -0.5);
    b.setPointPosition(first + 2, 0.5, -0.3, -0.5);
    const GeoDetail cloud = b.finish();
    const GeoPaintMesh mesh = buildMesh(cloud);

    // Points 0 and 2 project to the same pixel; the lower number wins.
    GeoPaintSample s = view(0.53, 0.5);
    ASSERT_TRUE(geoPaintHitFallback(cloud, mesh, s.camera, s.u, s.v, 5., &s));
    EXPECT_EQ(s.point, 0);
    EXPECT_EQ(s.primitive, -1);
    EXPECT_TRUE(s.hasHit);

    s = view(0.58, 0.5);
    ASSERT_TRUE(geoPaintHitFallback(cloud, mesh, s.camera, s.u, s.v, 5., &s));
    EXPECT_EQ(s.point, 1);

    s = view(0.2, 0.2);
    EXPECT_FALSE(geoPaintHitFallback(cloud, mesh, s.camera, s.u, s.v, 5., &s));
    EXPECT_FALSE(s.hasHit);

    // On a point hit, Surface acts as Volume and Nearest Point takes the point.
    s = view(0.53, 0.5);
    ASSERT_TRUE(geoPaintHitFallback(cloud, mesh, s.camera, s.u, s.v, 5., &s));
    const std::set<GeoIndex> close = { 0, 1 };
    EXPECT_EQ(painted(stencil(cloud, mesh, hardStroke(eGeoPaintShapeSurface, 0.15), s)), close);
    const std::set<GeoIndex> nearest = { 0 };
    EXPECT_EQ(painted(stencil(cloud, mesh, hardStroke(eGeoPaintShapeNearestPoint, 0.15), s)), nearest);
}

TEST(GeoAttribPaintBrushTest, FallbackOffersOnlyPointsNoPolygonUses)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0.2, 0., -0.5);
    b.setPointPosition(first + 1, 0.3, 0., -0.5);
    b.setPointPosition(first + 2, 0.25, 0., -0.6);
    b.setPointPosition(first + 3, 0.7, 0., -0.5);
    const GeoOffset corners[3] = { first, first + 1, first + 2 };
    b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(corners, 3));
    const GeoDetail detail = b.finish();
    const GeoPaintMesh mesh = buildMesh(detail);
    ASSERT_EQ(1u, mesh.loosePoints.size());
    EXPECT_EQ(3, mesh.loosePoints[0]);

    // Three pixels off the triangle's corner, beside the triangle: no hit.
    GeoPaintSample s = view(0.17, 0.5);
    EXPECT_FALSE(geoPaintHitFallback(detail, mesh, s.camera, s.u, s.v, 5., &s));

    s = view(0.72, 0.5);
    ASSERT_TRUE(geoPaintHitFallback(detail, mesh, s.camera, s.u, s.v, 5., &s));
    EXPECT_EQ(3, s.point);
}
