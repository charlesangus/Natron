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
    ASSERT_EQ(2u, data.udimTiles.size());
    EXPECT_EQ(1001, data.udimTiles[0]);
    EXPECT_EQ(1002, data.udimTiles[1]);
    for (std::int32_t face : data.triangleFace) {
        EXPECT_TRUE(face >= 0 && face < 4);
    }
}

TEST(GeoUVView, PointUVsAreUsedWhenThereIsNoVertexOne)
{
    const GeoUVViewData data = geoExtractUVView(grid(true, true));
    EXPECT_EQ(12u, data.segmentCount());
    EXPECT_EQ(2u, data.udimTiles.size());
}

TEST(GeoUVView, EmptyWithoutTheAttribute)
{
    EXPECT_TRUE(geoExtractUVView(grid(false)).empty());
    EXPECT_TRUE(geoExtractUVView(grid(true), "missing").empty());
    EXPECT_EQ(0u, geoExtractUVView(grid(false)).segmentCount());
    EXPECT_TRUE(geoExtractUVView(grid(false)).udimTiles.empty());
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
    ASSERT_EQ(2u, data.udimTiles.size());
    EXPECT_EQ(1001, data.udimTiles[0]);
    EXPECT_EQ(1002, data.udimTiles[1]);
}

TEST(GeoUVView, PointInterpolationReadsByPointIndex)
{
    UsdLikeMesh mesh;
    const GeoUVViewData data = geoExtractUVView(mesh.input(eGeoUVInterpolationPoint, false));
    EXPECT_EQ(7u, data.segmentCount());
    EXPECT_EQ(2u, data.udimTiles.size());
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
