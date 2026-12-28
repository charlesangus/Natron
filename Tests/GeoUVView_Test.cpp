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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoUVView.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {
// A 2x2 grid of quads on z = 0, point x + 3y at (x, y); the vertex uv is u = 0.5 + x / 2, v = y / 2,
// so the left column of quads lies in tile 1001 and the right one in 1002.
GeoDetail
grid(bool withUV,
     bool onPoints = false)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(9);
    for (int i = 0; i < 9; ++i) {
        b.setPointPosition(first + i, i % 3, i / 3, 0.);
    }
    const std::vector<std::int32_t> counts(4, 4);
    std::vector<GeoOffset> corners;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const int p = x + 3 * y;
            for (int c : { p, p + 1, p + 4, p + 3 }) {
                corners.push_back(c);
            }
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    if (withUV) {
        GeoAttribute& uv = b.addAttribute(onPoints ? eGeoAttribClassPoint : eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
        auto write = [&](std::size_t element,
                         GeoOffset point) {
            const std::array<double, 3> p = b.detail().pointPosition(point);
            const float st[3] = { (float)(0.5 + p[0] / 2.), (float)(p[1] / 2.), 0.f };
            uv.setTuple<float>(element, std::span<const float>(st, 3));
        };
        if (onPoints) {
            for (GeoOffset i = 0; i < 9; ++i) {
                write((std::size_t)i, i);
            }
        } else {
            for (std::size_t i = 0; i < corners.size(); ++i) {
                write(i, corners[i]);
            }
        }
    }

    return b.finish();
}
} // anonymous namespace

TEST(GeoUVView, GridVertexUVsGiveSharedEdgesOnceAndTwoTiles)
{
    const GeoUVViewData data = geoExtractUVView(grid(true));
    EXPECT_EQ(12u, data.segmentCount());
    EXPECT_EQ(8u, data.triangleCount());
    EXPECT_EQ(data.segmentCount() * 4, data.segments.size());
    EXPECT_EQ(data.triangleCount() * 6, data.triangles.size());
    const std::vector<std::int32_t> tiles = geoUDIMTileNumbers(data.udimSpans);
    ASSERT_EQ(2u, tiles.size());
    EXPECT_EQ(1001, tiles[0]);
    EXPECT_EQ(1002, tiles[1]);
    for (std::int32_t face : data.triangleFace) {
        EXPECT_TRUE(face >= 0 && face < 4);
    }
}

TEST(GeoUVView, PointUVsAreUsedWhenThereIsNoVertexOne)
{
    const GeoUVViewData data = geoExtractUVView(grid(true, true));
    EXPECT_EQ(12u, data.segmentCount());
    EXPECT_EQ(2u, geoUDIMTileNumbers(data.udimSpans).size());
}

TEST(GeoUVView, EmptyWithoutTheAttribute)
{
    EXPECT_TRUE(geoExtractUVView(grid(false)).empty());
    EXPECT_TRUE(geoExtractUVView(grid(true), "missing").empty());
    EXPECT_EQ(0u, geoExtractUVView(grid(false)).segmentCount());
    EXPECT_TRUE(geoExtractUVView(grid(false)).udimSpans.empty());
}

TEST(GeoUVView, ListsFloatVertexAndPointAttributes)
{
    const std::vector<std::string> names = geoUVAttributeNames(grid(true));
    EXPECT_EQ(1u, std::count(names.begin(), names.end(), std::string("uv")));
    EXPECT_TRUE(geoUVAttributeNames(grid(false)).empty());
}

namespace {
// Two quads sharing an edge; st has five rows, indexed per corner, the shared edge reusing rows.
struct UsdLikeMesh {
    std::vector<std::int32_t> counts { 4, 4 };
    std::vector<std::int32_t> indices { 0, 1, 4, 3, 1, 2, 5, 4 };
    std::vector<float> st { 0.f, 0.f, 1.f, 0.f, 2.f, 0.f, 0.f, 1.f, 1.f, 1.f, 2.f, 1.f };
    std::vector<std::int32_t> stIndices { 0, 1, 4, 3, 1, 2, 5, 4 };

    GeoUVMeshInput input(GeoUVInterpolationEnum interpolation,
                         bool useIndices) const
    {
        GeoUVMeshInput in;
        in.faceVertexCounts = counts;
        in.faceVertexIndices = indices;
        in.values = st;
        in.interpolation = interpolation;
        if (useIndices) {
            in.indices = stIndices;
        }

        return in;
    }
};
} // anonymous namespace

TEST(GeoUVView, IndexedFaceVaryingStAcrossTwoTiles)
{
    UsdLikeMesh mesh;
    const GeoUVViewData data = geoExtractUVView(mesh.input(eGeoUVInterpolationFaceVarying, true));
    EXPECT_EQ(7u, data.segmentCount());
    EXPECT_EQ(4u, data.triangleCount());
    const std::vector<std::int32_t> tiles = geoUDIMTileNumbers(data.udimSpans);
    ASSERT_EQ(2u, tiles.size());
    EXPECT_EQ(1001, tiles[0]);
    EXPECT_EQ(1002, tiles[1]);
}

TEST(GeoUVView, PointInterpolationReadsByPointIndex)
{
    UsdLikeMesh mesh;
    const GeoUVViewData data = geoExtractUVView(mesh.input(eGeoUVInterpolationPoint, false));
    EXPECT_EQ(7u, data.segmentCount());
    EXPECT_EQ(2u, geoUDIMTileNumbers(data.udimSpans).size());
}

TEST(GeoUVView, IndexedPointInterpolationReadsThroughTheIndices)
{
    UsdLikeMesh mesh;
    // The rows of st in reverse, each point indexing its row back.
    std::vector<float> reversed;
    for (int row = 5; row >= 0; --row) {
        reversed.push_back(mesh.st[std::size_t(row) * 2]);
        reversed.push_back(mesh.st[std::size_t(row) * 2 + 1]);
    }
    const std::vector<std::int32_t> pointRows { 5, 4, 3, 2, 1, 0 };
    GeoUVMeshInput in = mesh.input(eGeoUVInterpolationPoint, false);
    in.values = reversed;
    in.indices = pointRows;
    const GeoUVViewData data = geoExtractUVView(in);
    ASSERT_EQ(7u, data.segmentCount());
    EXPECT_EQ(0.f, data.segments[0]);
    EXPECT_EQ(0.f, data.segments[1]);
    EXPECT_EQ(1.f, data.segments[2]);
    EXPECT_EQ(0.f, data.segments[3]);
    EXPECT_EQ(2u, geoUDIMTileNumbers(data.udimSpans).size());
}

TEST(GeoUVView, TallFaceIsOneSpanPerColumn)
{
    const std::int32_t counts[1] = { 3 };
    const std::int32_t indices[3] = { 0, 1, 2 };
    const float uv[6] = { 0.5f, 0.f, 1.5f, 0.f, 0.5f, 1e6f };
    GeoUVMeshInput in;
    in.faceVertexCounts = counts;
    in.faceVertexIndices = indices;
    in.values = uv;
    const GeoUVViewData data = geoExtractUVView(in);
    ASSERT_EQ(2u, data.udimSpans.size());
    EXPECT_EQ(0, data.udimSpans[0].uTile);
    EXPECT_EQ(1, data.udimSpans[1].uTile);
    for (const GeoUDIMSpan& span : data.udimSpans) {
        EXPECT_EQ(0, span.vFirst);
        EXPECT_EQ(999999, span.vLast);
    }
}

TEST(GeoUVView, MergeUDIMSpansJoinsOverlappingAndAbuttingRuns)
{
    const std::vector<GeoUDIMSpan> merged = geoMergeUDIMSpans({ { 1, 4, 6 }, { 0, 0, 2 }, { 1, 0, 3 }, { 0, 5, 5 }, { 0, 1, 1 } });
    ASSERT_EQ(3u, merged.size());
    EXPECT_TRUE(merged[0] == (GeoUDIMSpan { 0, 0, 2 }));
    EXPECT_TRUE(merged[1] == (GeoUDIMSpan { 0, 5, 5 }));
    EXPECT_TRUE(merged[2] == (GeoUDIMSpan { 1, 0, 6 }));
}

TEST(GeoUVView, OutOfRangeIndicesDropTheFaceAndNoValuesGivesEmpty)
{
    UsdLikeMesh mesh;
    mesh.stIndices[2] = 99;
    const GeoUVViewData data = geoExtractUVView(mesh.input(eGeoUVInterpolationFaceVarying, true));
    EXPECT_EQ(2u, data.triangleCount());
    EXPECT_EQ(1, data.triangleFace[0]);

    GeoUVMeshInput none;
    none.faceVertexCounts = mesh.counts;
    none.faceVertexIndices = mesh.indices;
    EXPECT_TRUE(geoExtractUVView(none).empty());
}

TEST(GeoUVView, UdimTileNumbering)
{
    EXPECT_EQ(1001, geoUDIMTileNumber(0, 0));
    EXPECT_EQ(1012, geoUDIMTileNumber(1, 1));
    EXPECT_EQ(0, geoUDIMTileNumber(10, 0));
    EXPECT_EQ(0, geoUDIMTileNumber(0, -1));
}

namespace {
GeoUVViewData
stretchQuad(float uScale,
            bool degenerate3D = false)
{
    const std::int32_t counts[1] = { 4 };
    const std::int32_t indices[4] = { 0, 1, 2, 3 };
    const float uv[8] = { 0.f, 0.f, uScale, 0.f, uScale, 1.f, 0.f, 1.f };
    const float pos[12] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 0.f, 0.f, 1.f, 0.f };
    const float flat[12] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
    GeoUVMeshInput in;
    in.faceVertexCounts = counts;
    in.faceVertexIndices = indices;
    in.values = uv;
    in.positions = degenerate3D ? std::span<const float>(flat) : std::span<const float>(pos);
    return geoExtractUVView(in);
}
} // anonymous namespace

TEST(GeoUVView, IsometricUVHasNoStretch)
{
    const GeoUVViewData data = stretchQuad(1.f);
    ASSERT_EQ(2u, data.triangleAreaRatio.size());
    ASSERT_EQ(2u, data.triangleAngleDistortion.size());
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_NEAR(1.f, data.triangleAreaRatio[i], 1e-4f);
        EXPECT_NEAR(0.f, data.triangleAngleDistortion[i], 1e-2f);
    }
}

TEST(GeoUVView, NonUniformUVScaleDistortsAnglesAndAreaAgainstTheMean)
{
    // Two unit quads in 3D; the second is laid out twice as wide in uv as the first.
    const std::int32_t counts[2] = { 4, 4 };
    const std::int32_t indices[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const float uv[16] = { 0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.f, 1.f, 2.f, 0.f, 4.f, 0.f, 4.f, 1.f, 2.f, 1.f };
    const float pos[24] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 0.f, 0.f, 1.f, 0.f,
                            5.f, 0.f, 0.f, 6.f, 0.f, 0.f, 6.f, 1.f, 0.f, 5.f, 1.f, 0.f };
    GeoUVMeshInput in;
    in.faceVertexCounts = counts;
    in.faceVertexIndices = indices;
    in.values = uv;
    in.positions = pos;
    const GeoUVViewData data = geoExtractUVView(in);
    ASSERT_EQ(4u, data.triangleAreaRatio.size());
    ASSERT_EQ(4u, data.triangleAngleDistortion.size());
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_NEAR(1.f / 1.5f, data.triangleAreaRatio[i], 1e-4f);
        EXPECT_NEAR(0.f, data.triangleAngleDistortion[i], 1e-2f);
    }
    for (std::size_t i = 2; i < 4; ++i) {
        EXPECT_NEAR(2.f / 1.5f, data.triangleAreaRatio[i], 1e-4f);
        EXPECT_GT(data.triangleAngleDistortion[i], 1.f);
    }
}

TEST(GeoUVView, AreaRatioIsRelativeToTheMeshAverage)
{
    // Two unit-area 3D triangles; the second has twice the uv area of the first.
    const std::int32_t counts[2] = { 3, 3 };
    const std::int32_t indices[6] = { 0, 1, 2, 3, 4, 5 };
    const float uv[12] = { 0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 2.f, 0.f, 4.f, 0.f, 2.f, 1.f };
    const float pos[18] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 5.f, 0.f, 0.f, 6.f, 0.f, 0.f, 5.f, 1.f, 0.f };
    GeoUVMeshInput in;
    in.faceVertexCounts = counts;
    in.faceVertexIndices = indices;
    in.values = uv;
    in.positions = pos;
    const GeoUVViewData data = geoExtractUVView(in);
    ASSERT_EQ(2u, data.triangleAreaRatio.size());
    EXPECT_NEAR(1.f / 1.5f, data.triangleAreaRatio[0], 1e-4f);
    EXPECT_NEAR(2.f / 1.5f, data.triangleAreaRatio[1], 1e-4f);
}

TEST(GeoUVView, DegenerateTrianglesGetFiniteValues)
{
    const GeoUVViewData data = stretchQuad(1.f, true);
    ASSERT_EQ(2u, data.triangleAreaRatio.size());
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_TRUE(std::isfinite(data.triangleAreaRatio[i]));
        EXPECT_TRUE(std::isfinite(data.triangleAngleDistortion[i]));
        EXPECT_EQ(kStretchDegenerateAreaRatio, data.triangleAreaRatio[i]);
        EXPECT_EQ(kStretchDegenerateAngleDegrees, data.triangleAngleDistortion[i]);
    }
}

TEST(GeoUVView, TriangleCollapsedInUVAloneIsFullyCompressed)
{
    const GeoUVViewData data = stretchQuad(0.f);
    ASSERT_EQ(2u, data.triangleAreaRatio.size());
    for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(0.f, data.triangleAreaRatio[i]);
        EXPECT_EQ(kStretchDegenerateAngleDegrees, data.triangleAngleDistortion[i]);
    }
}

TEST(GeoUVView, NoPositionsLeavesStretchEmpty)
{
    UsdLikeMesh mesh;
    const GeoUVViewData data = geoExtractUVView(mesh.input(eGeoUVInterpolationFaceVarying, true));
    EXPECT_TRUE(data.triangleAreaRatio.empty());
    EXPECT_TRUE(data.triangleAngleDistortion.empty());
}

TEST(GeoUVView, DetailPathReadsPositions)
{
    const GeoUVViewData data = geoExtractUVView(grid(true));
    ASSERT_EQ(data.triangleCount(), data.triangleAreaRatio.size());
    for (std::size_t i = 0; i < data.triangleCount(); ++i) {
        EXPECT_NEAR(1.f, data.triangleAreaRatio[i], 1e-3f);
        EXPECT_NEAR(0.f, data.triangleAngleDistortion[i], 1e-2f);
    }
}

TEST(GeoUVView, StretchRamps)
{
    const GeoStretchColor white = geoStretchAreaColor(1.f);
    EXPECT_NEAR(1.f, white.r, 1e-5f);
    EXPECT_NEAR(1.f, white.b, 1e-5f);
    const GeoStretchColor red = geoStretchAreaColor(2.f);
    EXPECT_NEAR(1.f, red.r, 1e-5f);
    EXPECT_NEAR(0.f, red.g, 1e-5f);
    const GeoStretchColor blue = geoStretchAreaColor(0.5f);
    EXPECT_NEAR(0.f, blue.r, 1e-5f);
    EXPECT_NEAR(1.f, blue.b, 1e-5f);
    EXPECT_NEAR(1.f, geoStretchAngleColor(0.f).g, 1e-5f);
    EXPECT_NEAR(0.f, geoStretchAngleColor(90.f).g, 1e-5f);
}

namespace {
// Two quads sharing the 3D edge between points 1 and 4, laid out apart in uv: the first covers
// [0, 1]^2 and the second [2, 3] x [0, 1], so the shared edge is a seam and there are two islands.
// Vertices 0..3 are the first quad's, 4..7 the second's.
GeoDetail
seamedQuads()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(first + i, i % 3, i / 3, 0.);
    }
    const std::vector<std::int32_t> counts(2, 4);
    const std::vector<GeoOffset> corners = { 0, 1, 4, 3, 1, 2, 5, 4 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
    const float st[8][3] = {
        { 0.f, 0.f, 0.f },
        { 1.f, 0.f, 0.f },
        { 1.f, 1.f, 0.f },
        { 0.f, 1.f, 0.f },
        { 2.f, 0.f, 0.f },
        { 3.f, 0.f, 0.f },
        { 3.f, 1.f, 0.f },
        { 2.f, 1.f, 0.f },
    };
    for (std::size_t i = 0; i < 8; ++i) {
        uv.setTuple<float>(i, std::span<const float>(st[i], 3));
    }

    return b.finish();
}

// Two unit quads meeting at one point, (1, 1), with their uvs agreeing there: two islands that
// touch at a corner.
GeoDetail
cornerTouchingQuads()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(7);
    const double xy[7][2] = { { 0., 0. }, { 1., 0. }, { 1., 1. }, { 0., 1. }, { 2., 1. }, { 2., 2. }, { 1., 2. } };
    for (int i = 0; i < 7; ++i) {
        b.setPointPosition(first + i, xy[i][0], xy[i][1], 0.);
    }
    const std::vector<std::int32_t> counts(2, 4);
    const std::vector<GeoOffset> corners = { 0, 1, 2, 3, 2, 4, 5, 6 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false });
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const float st[3] = { (float)(xy[corners[i]][0] / 2.), (float)(xy[corners[i]][1] / 2.), 0.f };
        uv.setTuple<float>(i, std::span<const float>(st, 3));
    }

    return b.finish();
}

using Indices = std::vector<GeoIndex>;
} // anonymous namespace

TEST(GeoUVPicker, CoincidentCornersFollowAContinuousLayout)
{
    const GeoDetail detail = grid(true);
    const GeoUVPicker picker(detail);
    const Indices face = { 0, 1, 2, 3 };
    EXPECT_EQ(Indices({ 0, 1, 2, 3, 4, 7, 8, 9, 12 }), picker.withCoincidentCorners(face));
}

TEST(GeoUVPicker, CoincidentCornersStopAtASeam)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    const Indices face = { 0, 1, 2, 3 };
    EXPECT_EQ(face, picker.withCoincidentCorners(face));
}

TEST(GeoUVPicker, CoincidentCornersKeepToTheIslandOnceRead)
{
    const GeoDetail detail = cornerTouchingQuads();
    GeoUVPicker picker(detail, "uv", GeoUVIslandOptions(), false);
    EXPECT_FALSE(picker.islandsRead());
    const Indices face = { 0, 1, 2, 3 };
    EXPECT_EQ(Indices({ 0, 1, 2, 3, 4 }), picker.withCoincidentCorners(face));
    picker.readIslands(detail);
    EXPECT_TRUE(picker.islandsRead());
    EXPECT_EQ(face, picker.withCoincidentCorners(face));
    const Indices a = picker.pickIsland(0.25, 0.25).elements;
    const Indices b = picker.pickIsland(0.75, 0.75).elements;
    EXPECT_EQ(1u, a.size());
    EXPECT_EQ(1u, b.size());
    EXPECT_NE(a, b);
}

TEST(GeoUVPicker, PicksThePointAndTheVertexNearestInsideTheRadius)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    EXPECT_EQ(Indices({ 1 }), picker.pickPoint(1.02, 0.01, 0.1).elements);
    EXPECT_EQ(Indices({ 1 }), picker.pickPoint(2.01, 0.02, 0.1).elements);
    EXPECT_TRUE(picker.pickPoint(1.5, 0.5, 0.1).empty());
    EXPECT_EQ(Indices({ 1 }), picker.pickVertex(1.02, 0.01, 0.1).elements);
    EXPECT_EQ(Indices({ 4 }), picker.pickVertex(2.01, 0.02, 0.1).elements);
    EXPECT_TRUE(picker.pickVertex(1.5, 0.5, 0.1).empty());
}

TEST(GeoUVPicker, PickingAPointOnASeamSelectsItsCornersOnBothSides)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    const GeoUVSelection clicked = picker.pickPoint(1.02, 0.01, 0.1);
    EXPECT_EQ(Indices({ 1 }), clicked.elements);
    EXPECT_EQ(Indices({ 1, 4 }), clicked.vertices);
    EXPECT_EQ(Indices({ 1, 4 }), picker.pickPoint(2.01, 0.02, 0.1).vertices);
    EXPECT_EQ(Indices({ 1 }), picker.pickVertex(1.02, 0.01, 0.1).elements);
    // Only the first side of the seam is inside the box, yet the point takes both.
    const GeoUVSelection boxed = picker.selectBox(eGeoUVComponentPoints, 0.9, -0.1, 1.1, 0.1);
    EXPECT_EQ(Indices({ 1 }), boxed.elements);
    EXPECT_EQ(Indices({ 1, 4 }), boxed.vertices);
}

TEST(GeoUVPicker, ContinuousUVPicksEveryVertexAtTheSpot)
{
    const GeoDetail detail = grid(true);
    const GeoUVPicker picker(detail);
    EXPECT_EQ(4u, picker.pickVertex(1.0, 0.5, 0.05).elements.size());
    EXPECT_EQ(Indices({ 4 }), picker.pickPoint(1.0, 0.5, 0.05).elements);
}

TEST(GeoUVPicker, EdgePickKeepsToTheSideOfTheSeamUnderTheCursor)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    const GeoUVSelection first = picker.pickEdge(1.01, 0.5, 0.05);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(1, 4) }), first.edges);
    EXPECT_EQ(Indices({ 1, 2 }), first.vertices);
    const GeoUVSelection second = picker.pickEdge(1.99, 0.5, 0.05);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(1, 4) }), second.edges);
    EXPECT_EQ(Indices({ 4, 7 }), second.vertices);
    EXPECT_TRUE(picker.pickEdge(0.5, 0.5, 0.05).empty());
}

TEST(GeoUVPicker, InteriorEdgeOfAContinuousLayoutPicksBothFaces)
{
    const GeoDetail detail = grid(true);
    const GeoUVPicker picker(detail);
    const GeoUVSelection pick = picker.pickEdge(1.0, 0.25, 0.05);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(1, 4) }), pick.edges);
    EXPECT_EQ(4u, pick.vertices.size());
}

TEST(GeoUVPicker, PicksTheFaceAndItsIsland)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    EXPECT_EQ(Indices({ 0 }), picker.pickFace(0.5, 0.5).elements);
    EXPECT_EQ(Indices({ 1 }), picker.pickFace(2.5, 0.5).elements);
    EXPECT_TRUE(picker.pickFace(1.5, 0.5).empty());
    EXPECT_EQ(Indices({ 0 }), picker.pickIsland(0.5, 0.5).elements);
    EXPECT_EQ(Indices({ 1 }), picker.pickIsland(2.5, 0.5).elements);
    EXPECT_TRUE(picker.pickIsland(1.5, 0.5).empty());
}

TEST(GeoUVPicker, BoxSelectsEachComponentType)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    const double lo = -0.1, hi = 1.1;
    EXPECT_EQ(Indices({ 0, 1, 3, 4 }), picker.selectBox(eGeoUVComponentPoints, lo, lo, hi, hi).elements);
    EXPECT_EQ(Indices({ 0, 1, 2, 3 }), picker.selectBox(eGeoUVComponentVertices, hi, hi, lo, lo).elements);
    const GeoUVSelection edges = picker.selectBox(eGeoUVComponentEdges, lo, lo, hi, hi);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(0, 1), GeoEdge(0, 3), GeoEdge(1, 4), GeoEdge(3, 4) }), edges.edges);
    EXPECT_EQ(Indices({ 0, 1, 2, 3 }), edges.vertices);
    EXPECT_EQ(Indices({ 0 }), picker.selectBox(eGeoUVComponentFaces, lo, lo, hi, hi).elements);
    EXPECT_EQ(Indices({ 0 }), picker.selectBox(eGeoUVComponentIslands, lo, lo, hi, hi).elements);

    const GeoUVSelection bottom = picker.selectBox(eGeoUVComponentEdges, lo, lo, hi, 0.5);
    EXPECT_EQ(std::vector<GeoEdge>({ GeoEdge(0, 1) }), bottom.edges);
    EXPECT_EQ(Indices({ 0, 1 }), bottom.vertices);

    EXPECT_EQ(Indices({ 0, 1 }), picker.selectBox(eGeoUVComponentFaces, lo, lo, 3.1, hi).elements);
    EXPECT_EQ(Indices({ 0, 1 }), picker.selectBox(eGeoUVComponentIslands, lo, lo, 3.1, hi).elements);
    EXPECT_EQ(Indices({ 0, 1, 2, 3, 4, 5 }), picker.selectBox(eGeoUVComponentPoints, lo, lo, 3.1, hi).elements);
    EXPECT_TRUE(picker.selectBox(eGeoUVComponentFaces, 1.2, 0.2, 1.8, 0.8).empty());
}

TEST(GeoUVPicker, VerticesShowAsTheirPointsAndPointsTakeEveryVertex)
{
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    // Vertex 4 is the second quad's corner on point 1, across the seam from vertex 1.
    EXPECT_EQ(Indices({ 1 }), picker.pointsOfVertices(Indices({ 4 })));
    EXPECT_EQ(Indices({ 1, 4 }), picker.pointsOfVertices(Indices({ 1, 2, 4, 7 })));
    EXPECT_EQ(Indices({ 1, 4 }), picker.verticesOfPoints(picker.pointsOfVertices(Indices({ 4 }))));
    EXPECT_TRUE(picker.pointsOfVertices(Indices({ 8, -1 })).empty());
}

TEST(GeoUVPicker, EdgeSidesMapToTheirPointEdgeAndBack)
{
    using Sides = std::vector<std::pair<GeoIndex, GeoIndex>>;
    const GeoDetail detail = seamedQuads();
    const GeoUVPicker picker(detail);
    const std::vector<GeoEdge> seam = { GeoEdge(4, 1) };
    EXPECT_EQ(Sides({ { 1, 2 }, { 4, 7 } }), picker.sidesOfEdges(seam));
    EXPECT_EQ(seam, picker.edgesOfSides(Sides({ { 4, 7 } })));
    EXPECT_EQ(seam, picker.edgesOfSides(picker.sidesOfEdges(seam)));
    EXPECT_EQ(Sides({ { 0, 1 } }), picker.sidesOfEdges(std::vector<GeoEdge>({ GeoEdge(0, 1) })));
    EXPECT_TRUE(picker.sidesOfEdges(std::vector<GeoEdge>({ GeoEdge(0, 2) })).empty());
    EXPECT_TRUE(picker.edgesOfSides(Sides({ { 1, 9 } })).empty());
}

TEST(GeoUVPicker, IslandsMapToTheirFacesOnceRead)
{
    const GeoDetail detail = seamedQuads();
    GeoUVPicker picker(detail, "uv", GeoUVIslandOptions(), false);
    EXPECT_TRUE(picker.primitivesOfIslands(Indices({ 0 })).empty());
    EXPECT_TRUE(picker.islandsOfPrimitives(Indices({ 0 })).empty());
    picker.readIslands(detail);
    const Indices first = picker.pickIsland(0.5, 0.5).elements;
    const Indices second = picker.pickIsland(2.5, 0.5).elements;
    ASSERT_EQ(1u, first.size());
    ASSERT_EQ(1u, second.size());
    EXPECT_EQ(Indices({ 0 }), picker.primitivesOfIslands(first));
    EXPECT_EQ(Indices({ 1 }), picker.primitivesOfIslands(second));
    EXPECT_EQ(second, picker.islandsOfPrimitives(Indices({ 1 })));
    EXPECT_EQ(Indices({ 0, 1 }), picker.primitivesOfIslands(picker.islandsOfPrimitives(Indices({ 0, 1 }))));
}

namespace {
// seamedQuads() with its vertex uv swapped for an int2 one geoIsUVAttribute() refuses, which still
// splits the quads at their shared edge, and a point uv = (x / 2, y / 2) joining them in one island.
GeoDetail
refusedVertexUVOverPointUV()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(first + i, i % 3, i / 3, 0.);
    }
    const std::vector<std::int32_t> counts(2, 4);
    const std::vector<GeoOffset> corners = { 0, 1, 4, 3, 1, 2, 5, 4 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& refused = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageInt32, 2, eGeoTypeInfoNone, false });
    const std::int32_t st[8][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 }, { 5, 0 }, { 6, 0 }, { 6, 1 }, { 5, 1 } };
    for (std::size_t i = 0; i < 8; ++i) {
        refused.setTuple<std::int32_t>(i, std::span<const std::int32_t>(st[i], 2));
    }
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false });
    for (GeoOffset i = 0; i < 6; ++i) {
        const float p[2] = { (float)((i % 3) / 2.), (float)((i / 3) / 2.) };
        uv.setTuple<float>((std::size_t)i, std::span<const float>(p, 2));
    }

    return b.finish();
}
} // anonymous namespace

TEST(GeoUVPicker, IslandsReadTheAttributeThePickerResolved)
{
    const GeoDetail detail = refusedVertexUVOverPointUV();
    bool onPoints = false;
    ASSERT_TRUE(geoFindUVAttribute(detail, "uv", &onPoints) != nullptr);
    EXPECT_TRUE(onPoints);
    EXPECT_EQ(7u, geoExtractUVView(detail).segmentCount());
    const GeoUVPicker picker(detail);
    EXPECT_TRUE(picker.onPoints());
    EXPECT_EQ(Indices({ 0 }), picker.pickIsland(0.25, 0.25).elements);
    EXPECT_EQ(Indices({ 0 }), picker.pickIsland(0.75, 0.25).elements);
    EXPECT_EQ(Indices({ 0 }), picker.selectBox(eGeoUVComponentIslands, -0.1, -0.1, 1.1, 0.6).elements);
}

TEST(GeoUVPicker, EmptyWithoutTheAttribute)
{
    const GeoDetail detail = grid(false);
    const GeoUVPicker picker(detail);
    EXPECT_TRUE(picker.pickFace(0.5, 0.5).empty());
    EXPECT_TRUE(picker.selectBox(eGeoUVComponentPoints, -1, -1, 5, 5).empty());
}
