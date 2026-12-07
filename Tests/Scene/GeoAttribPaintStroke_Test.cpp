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
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

#include "GeoAttribPaintTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

using namespace GeoAttribPaintTest;

namespace {
SceneRaster::ExplicitCamera
oddCamera()
{
    SceneRaster::ExplicitCamera camera;
    const double m[16] = { 0.8, 0.6, 0., 0., -0.6, 0.8, 0., 0., 0., 0., 1., 0., 1. / 3., -2.5e-7, 12.125, 1. };
    for (int i = 0; i < 16; ++i) {
        camera.cameraToWorld[i] = m[i];
    }
    camera.viewHeight = 0.7142857142857143;
    camera.aspect = 16. / 9.;
    camera.orthographic = false;
    camera.nearClip = 0.0125;
    camera.farClip = 98765.4321;

    return camera;
}

std::vector<GeoPaintStroke>
threeStrokes()
{
    std::vector<GeoPaintStroke> strokes(3);

    // A mirrored colour stroke of two hits.
    GeoPaintStroke& colour = strokes[0];
    colour.operation = eGeoPaintStrokePaint;
    colour.attribute = "Cd";
    colour.attribType = eGeoPaintAttribColor;
    colour.value = { 1., 0.25, 1. / 7. };
    colour.mode = eGeoPaintModeAdd;
    colour.shape = eGeoPaintShapeVolume;
    colour.radius = 0.3141592653589793;
    colour.spraySize = 37.5;
    colour.opacity = 0.9;
    colour.softEdge = 0.123;
    colour.connectedOnly = true;
    colour.frontFaceOnly = true;
    colour.visibleOnly = false;
    colour.visibilityBias = 0.002;
    colour.opacityPressure = 0.5;
    colour.radiusPressure = 0.75;
    colour.group = "@P.x>0";
    colour.mirror = true;
    colour.mirrorOrigin = { 0.5, -1e-300, 3. };
    colour.mirrorDirection = { 0., 1., -0. };
    for (int k = 0; k < 2; ++k) {
        GeoPaintSample s;
        s.camera = oddCamera();
        s.viewWidth = 1920;
        s.viewHeight = 1080;
        s.u = 0.1 + k / 3.;
        s.v = 0.9 - k / 7.;
        s.pressure = 0.33 + k * 0.01;
        s.hasHit = true;
        s.hitPosition = { 1. / 3. + k, -2. / 3., 1e-12 };
        s.hitNormal = { 0., 0.6, 0.8 };
        s.primitive = 12 + k;
        s.primitiveVertexCount = 4;
        s.primitiveTriangle = k;
        s.barycentrics = { 0.2, 0.3000000000000001, 0.5 };
        s.point = -1;
        s.hasUv = true;
        s.uv = { 0.75, 1001.25 };
        colour.samples.push_back(s);
    }

    // A Screen stroke whose samples hit nothing.
    GeoPaintStroke& screen = strokes[1];
    screen.operation = eGeoPaintStrokeSmooth;
    screen.attribute = "mask";
    screen.attribType = eGeoPaintAttribFloat;
    screen.value = { 0.5, 0., 0. };
    screen.shape = eGeoPaintShapeScreen;
    for (int k = 0; k < 3; ++k) {
        GeoPaintSample s;
        s.camera = orthoDownZ({ 0., 0., 5. }, 2.);
        s.viewWidth = 640;
        s.viewHeight = 480;
        s.u = 0.25 * k;
        s.v = 0.5;
        s.pressure = 1.;
        screen.samples.push_back(s);
    }

    // An integer erase stroke with a hit on a point.
    GeoPaintStroke& integer = strokes[2];
    integer.operation = eGeoPaintStrokeErase;
    integer.attribute = "id";
    integer.attribType = eGeoPaintAttribInteger;
    integer.intValue = -7;
    integer.mode = eGeoPaintModeMultiply;
    integer.shape = eGeoPaintShapeNearestPoint;
    integer.group = "0-4";
    GeoPaintSample s;
    s.camera = orthoDownY({ 0., 1., 0. }, 1.);
    s.viewWidth = 100;
    s.viewHeight = 100;
    s.hasHit = true;
    s.hitPosition = { 0.5, 0., -0.25 };
    s.hitNormal = { 0., 1., 0. };
    s.point = 5;
    integer.samples.push_back(s);

    return strokes;
}

// A grid of nx x ny quads in the XZ plane split into two triangles each, with the uv of appendGrid.
GeoDetail
makeTriangleGrid(int nx,
                 int ny,
                 double cell)
{
    GeoDetailBuilder b;
    appendGrid(b, nx, ny, cell, { 0., 0., 0. }, true, true);
    GeoDetail quads = b.finish();
    GeoDetailBuilder t;
    const GeoOffset first = t.appendPoints(quads.pointCount());
    GeoAttributeDesc desc;
    desc.name = "uv";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    GeoAttribute& uv = t.addAttribute(eGeoAttribClassPoint, desc);
    const GeoAttribute* source = quads.findAttribute(eGeoAttribClassPoint, "uv");
    for (GeoIndex i = 0; i < quads.pointCount(); ++i) {
        const std::array<double, 3> p = quads.pointPosition(GeoOffset(i));
        t.setPointPosition(first + i, p[0], p[1], p[2]);
        float value[3];
        source->getTuple<float>(std::size_t(i), std::span<float>(value, 3));
        uv.setTuple<float>(std::size_t(first + i), std::span<const float>(value, 3));
    }
    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            const GeoOffset p00 = first + GeoOffset(j * (nx + 1) + i);
            const GeoOffset a[3] = { p00, p00 + 1, p00 + 1 + GeoOffset(nx + 1) };
            const GeoOffset c[3] = { p00, p00 + 1 + GeoOffset(nx + 1), p00 + GeoOffset(nx + 1) };
            t.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(a, 3));
            t.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(c, 3));
        }
    }

    return t.finish();
}

// A sample through orthoDownY({0.5, 1, -0.5}, 1), which sees point (i, j) of a 4 x 4 grid with
// cells of 0.25 at (u, v) = (i / 4, j / 4).
GeoPaintSample
viewSample(double u,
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
} // anonymous namespace

TEST(GeoAttribPaintStrokeTest, RoundTripIsBitExact)
{
    const std::vector<GeoPaintStroke> strokes = threeStrokes();
    const std::string encoded = encodeStrokes(strokes);
    ASSERT_FALSE(encoded.empty());

    std::vector<GeoPaintStroke> decoded;
    std::string error;
    ASSERT_TRUE(decodeStrokes(encoded, &decoded, &error)) << error;
    ASSERT_EQ(decoded.size(), 3u);
    EXPECT_TRUE(decoded[0] == strokes[0]);
    EXPECT_TRUE(decoded[1] == strokes[1]);
    EXPECT_TRUE(decoded[2] == strokes[2]);
    EXPECT_EQ(decoded[0].samples[1].barycentrics[1], 0.3000000000000001);
    EXPECT_EQ(decoded[0].mirrorOrigin[1], -1e-300);
    EXPECT_EQ(decoded[2].samples[0].point, 5);
    EXPECT_EQ(decoded[2].samples[0].primitive, -1);
    EXPECT_EQ(encodeStrokes(decoded), encoded);
}

TEST(GeoAttribPaintStrokeTest, NoStrokesEncodeEmpty)
{
    EXPECT_EQ(encodeStrokes(std::vector<GeoPaintStroke>()), std::string());
    std::vector<GeoPaintStroke> decoded = threeStrokes();
    std::string error;
    EXPECT_TRUE(decodeStrokes(std::string(), &decoded, &error));
    EXPECT_TRUE(decoded.empty());
    EXPECT_EQ(strokesHash(std::string()), 0u);
}

TEST(GeoAttribPaintStrokeTest, CorruptTextFails)
{
    std::vector<GeoPaintStroke> decoded;
    std::string error;

    EXPECT_FALSE(decodeStrokes("not base64 at all!", &decoded, &error));
    EXPECT_FALSE(error.empty());

    // Valid base64 of bytes that are no .ngeo file.
    error.clear();
    EXPECT_FALSE(decodeStrokes("aGVsbG8gd29ybGQ=", &decoded, &error));
    EXPECT_FALSE(error.empty());

    // A truncated file.
    const std::string encoded = encodeStrokes(threeStrokes());
    const std::string truncated = encoded.substr(0, (encoded.size() / 8) * 4);
    error.clear();
    EXPECT_FALSE(decodeStrokes(truncated, &decoded, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(decoded.empty());

    // A valid file that holds no strokes.
    const std::string grid = geoPaintEncodeDetail(makeGrid(1, 1));
    error.clear();
    EXPECT_FALSE(decodeStrokes(grid, &decoded, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoAttribPaintStrokeTest, HashFollowsSamples)
{
    std::vector<GeoPaintStroke> strokes = threeStrokes();
    const U64 before = strokesHash(encodeStrokes(strokes));
    EXPECT_NE(before, 0u);
    EXPECT_EQ(strokesHash(encodeStrokes(strokes)), before);
    strokes[1].samples[2].pressure = 0.5;
    EXPECT_NE(strokesHash(encodeStrokes(strokes)), before);
}

TEST(GeoAttribPaintStrokeTest, RaycastFillsHit)
{
    const GeoDetail grid = makeGrid(4, 4, 0.25, { 0., 0., 0. }, true);
    const GeoPaintMesh mesh = buildMesh(grid);
    GeoPaintSample s = viewSample(0.3, 0.6);

    ASSERT_TRUE(geoPaintRaycast(mesh, &s));
    EXPECT_TRUE(s.hasHit);
    EXPECT_NEAR(s.hitPosition[0], 0.3, 1e-5);
    EXPECT_NEAR(s.hitPosition[1], 0., 1e-5);
    EXPECT_NEAR(s.hitPosition[2], -0.6, 1e-5);
    EXPECT_NEAR(s.hitNormal[1], 1., 1e-6);
    // Quad (1, 2) of the grid.
    EXPECT_EQ(s.primitive, 2 * 4 + 1);
    EXPECT_EQ(s.primitiveVertexCount, 4);
    EXPECT_EQ(s.point, -1);
    ASSERT_TRUE(s.hasUv);
    EXPECT_NEAR(s.uv[0], 0.3, 1e-5);
    EXPECT_NEAR(s.uv[1], 0.6, 1e-5);

    // The camera below the grid, looking away from it.
    GeoPaintSample miss = viewSample(0.5, 0.5);
    miss.camera.cameraToWorld[13] = -1.;
    EXPECT_FALSE(geoPaintRaycast(mesh, &miss));
    EXPECT_FALSE(miss.hasHit);
}

TEST(GeoAttribPaintStrokeTest, PlaceSampleByEachMethod)
{
    const GeoDetail grid = makeGrid(4, 4, 0.25, { 0., 0., 0. }, true);
    const GeoPaintMesh mesh = buildMesh(grid);
    GeoPaintSample recorded = viewSample(0.3, 0.6);
    ASSERT_TRUE(geoPaintRaycast(mesh, &recorded));

    // The grid moved up by 0.1.
    const GeoDetail moved = makeGrid(4, 4, 0.25, { 0., 0.1, 0. }, true);
    const GeoPaintMesh movedMesh = buildMesh(moved);
    GeoPaintSample placed;

    ASSERT_TRUE(geoPaintPlaceSample(moved, movedMesh, eGeoPaintRecacheOriginalValues, recorded, &placed));
    EXPECT_TRUE(placed == recorded);

    ASSERT_TRUE(geoPaintPlaceSample(moved, movedMesh, eGeoPaintRecacheReSendRays, recorded, &placed));
    EXPECT_NEAR(placed.hitPosition[0], 0.3, 1e-5);
    EXPECT_NEAR(placed.hitPosition[1], 0.1, 1e-5);
    EXPECT_NEAR(placed.hitPosition[2], -0.6, 1e-5);

    ASSERT_TRUE(geoPaintPlaceSample(moved, movedMesh, eGeoPaintRecachePrimitiveUV, recorded, &placed));
    EXPECT_EQ(placed.primitive, recorded.primitive);
    EXPECT_EQ(placed.primitiveTriangle, recorded.primitiveTriangle);
    EXPECT_NEAR(placed.hitPosition[0], recorded.hitPosition[0], 1e-5);
    EXPECT_NEAR(placed.hitPosition[1], recorded.hitPosition[1] + 0.1, 1e-5);
    EXPECT_NEAR(placed.hitPosition[2], recorded.hitPosition[2], 1e-5);

    ASSERT_TRUE(geoPaintPlaceSample(moved, movedMesh, eGeoPaintRecacheTextureUV, recorded, &placed));
    EXPECT_NEAR(placed.hitPosition[0], 0.3, 1e-5);
    EXPECT_NEAR(placed.hitPosition[1], 0.1, 1e-5);
    EXPECT_NEAR(placed.hitPosition[2], -0.6, 1e-5);
}

TEST(GeoAttribPaintStrokeTest, RetopologizedInputSkipsPrimitiveUvButFindsTextureUv)
{
    const GeoDetail grid = makeGrid(4, 4, 0.25, { 0., 0., 0. }, true);
    const GeoPaintMesh mesh = buildMesh(grid);
    GeoPaintSample recorded = viewSample(0.3, 0.6);
    ASSERT_TRUE(geoPaintRaycast(mesh, &recorded));

    const GeoDetail triangles = makeTriangleGrid(4, 4, 0.25);
    const GeoPaintMesh triangleMesh = buildMesh(triangles);
    GeoPaintSample placed;

    EXPECT_FALSE(geoPaintPlaceSample(triangles, triangleMesh, eGeoPaintRecachePrimitiveUV, recorded, &placed));

    ASSERT_TRUE(geoPaintPlaceSample(triangles, triangleMesh, eGeoPaintRecacheTextureUV, recorded, &placed));
    EXPECT_NEAR(placed.hitPosition[0], 0.3, 1e-5);
    EXPECT_NEAR(placed.hitPosition[2], -0.6, 1e-5);
    EXPECT_EQ(placed.primitiveVertexCount, 3);

    GeoPaintSample outside = recorded;
    outside.uv = { 1.5, 0.5 };
    EXPECT_FALSE(geoPaintPlaceSample(triangles, triangleMesh, eGeoPaintRecacheTextureUV, outside, &placed));

    GeoPaintSample noUv = recorded;
    noUv.hasUv = false;
    EXPECT_FALSE(geoPaintPlaceSample(triangles, triangleMesh, eGeoPaintRecacheTextureUV, noUv, &placed));
}

TEST(GeoAttribPaintStrokeTest, SamplesWithoutHitAlwaysPlace)
{
    const GeoDetail grid = makeGrid(4, 4, 0.25, { 0., 0., 0. }, true);
    const GeoPaintMesh mesh = buildMesh(grid);
    const GeoPaintSample recorded = viewSample(0.4, 0.4);
    ASSERT_FALSE(recorded.hasHit);
    const GeoPaintRecacheEnum methods[] = { eGeoPaintRecacheOriginalValues, eGeoPaintRecacheReSendRays, eGeoPaintRecachePrimitiveUV,
                                            eGeoPaintRecacheTextureUV };
    for (GeoPaintRecacheEnum method : methods) {
        GeoPaintSample placed;
        EXPECT_TRUE(geoPaintPlaceSample(grid, mesh, method, recorded, &placed));
        EXPECT_TRUE(placed == recorded);
    }
}

TEST(GeoAttribPaintStrokeTest, PointHitsPlaceOnPoints)
{
    // Five points along x, seen from above.
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(5);
    for (int i = 0; i < 5; ++i) {
        b.setPointPosition(first + i, 0.25 * i, 0., 0.);
    }
    const GeoDetail cloud = b.finish();
    const GeoPaintMesh mesh = buildMesh(cloud);

    // (0.52, 0.5) is 2 pixels from point 2, seen at (0.5, 0.5).
    GeoPaintSample recorded = viewSample(0.52, 0.5);
    recorded.camera = orthoDownY({ 0.5, 1., 0. }, 1.);
    recorded.hasHit = true;
    GeoPaintSample placed;
    ASSERT_TRUE(geoPaintPlaceSample(cloud, mesh, eGeoPaintRecacheReSendRays, recorded, &placed, 5.));
    EXPECT_EQ(placed.point, 2);
    EXPECT_EQ(placed.primitive, -1);
    EXPECT_NEAR(placed.hitPosition[0], 0.5, 1e-12);

    GeoPaintSample far;
    EXPECT_FALSE(geoPaintPlaceSample(cloud, mesh, eGeoPaintRecacheReSendRays, recorded, &far, 1.));

    // Primitive UV keeps a point hit while the point exists.
    const GeoPaintSample pointHit = placed;
    ASSERT_TRUE(geoPaintPlaceSample(cloud, mesh, eGeoPaintRecachePrimitiveUV, pointHit, &placed));
    EXPECT_EQ(placed.point, 2);
    GeoPaintSample gone = pointHit;
    gone.point = 7;
    EXPECT_FALSE(geoPaintPlaceSample(cloud, mesh, eGeoPaintRecachePrimitiveUV, gone, &placed));
}
