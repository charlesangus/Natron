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
