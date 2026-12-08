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

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribTransfer.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribTransfer::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribTransfer produces geometry");

namespace {
constexpr float kUntouched = 9.f;

// A grid in the XZ plane at height y, size x size, with rows x rows polygons.
GeoDetail
gridDetail(double y,
           double size,
           int rows)
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { size, size };
    params.gridRows = rows;
    params.gridColumns = rows;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    std::vector<GeoOffset> points;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });
    for (GeoOffset p : points) {
        const std::array<double, 3> q = builder.detail().pointPosition(p);
        builder.setPointPosition(p, q[0], q[1] + y, q[2]);
    }

    return builder.finish();
}

void
setColour(GeoDetailBuilder& builder,
          GeoOffset point,
          float r,
          float g,
          float b)
{
    GeoAttribute* cd = builder.attributeForWriting(eGeoAttribClassPoint, "Cd");
    const float c[3] = { r, g, b };
    cd->setTuple<float>((std::size_t)point, std::span<const float>(c, 3));
}

GeoDetail
sourcePlane()
{
    GeoDetailBuilder builder(gridDetail(0., 1., 10));
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false });
    std::vector<GeoOffset> points;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });
    for (GeoOffset p : points) {
        const std::array<double, 3> q = builder.detail().pointPosition(p);
        setColour(builder, p, (float)(q[0] + 0.5), 0.25f, (float)(q[2] + 0.5));
    }

    return builder.finish();
}

GeoDetail
destinationGrid(double y,
                double size,
                int rows)
{
    GeoDetailBuilder builder(gridDetail(y, size, rows));
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false });
    std::vector<GeoOffset> points;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });
    for (GeoOffset p : points) {
        setColour(builder, p, kUntouched, kUntouched, kUntouched);
    }

    return builder.finish();
}

std::array<float, 3>
colourOf(const GeoDetail& detail,
         GeoOffset point)
{
    std::array<float, 3> c {};
    detail.findAttribute(eGeoAttribClassPoint, "Cd")->getTuple<float>((std::size_t)point, std::span<float>(c.data(), 3));

    return c;
}

// The nearest source point's distance and colour, by brute force.
std::pair<double, std::array<float, 3>>
bruteForceNearest(const GeoDetail& source,
                  const std::array<double, 3>& q)
{
    double best = std::numeric_limits<double>::infinity();
    std::array<float, 3> colour {};
    source.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const std::array<double, 3> s = source.pointPosition(p);
        const double d = std::sqrt((s[0] - q[0]) * (s[0] - q[0]) + (s[1] - q[1]) * (s[1] - q[1]) + (s[2] - q[2]) * (s[2] - q[2]));
        if (d < best) {
            best = d;
            colour = colourOf(source, p);
        }
    });

    return { best, colour };
}
} // anonymous namespace

TEST(GeoAttribTransfer, ColourIsTransferredFromTheNearestSourcePointWithinTheThreshold)
{
    const GeoDetail source = sourcePlane();
    GeoDetailBuilder builder(destinationGrid(0.5, 1., 4));
    GeoAttribTransferParams params;
    params.useDistanceThreshold = true;
    params.distanceThreshold = 0.6;
    std::string error;
    ASSERT_TRUE(geoAttribTransfer(builder, source, params, &error, nullptr)) << error;
    const GeoDetail out = builder.finish();

    int checked = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const auto [distance, expected] = bruteForceNearest(source, out.pointPosition(p));
        EXPECT_LE(distance, 0.6);
        EXPECT_EQ(expected, colourOf(out, p));
        ++checked;
    });
    EXPECT_EQ(25, checked);
}

TEST(GeoAttribTransfer, ElementsBeyondTheThresholdAreUntouched)
{
    const GeoDetail source = sourcePlane();
    GeoDetailBuilder builder(destinationGrid(0., 3., 12));
    GeoAttribTransferParams params;
    params.useDistanceThreshold = true;
    params.distanceThreshold = 0.2;
    std::string error;
    ASSERT_TRUE(geoAttribTransfer(builder, source, params, &error, nullptr)) << error;
    const GeoDetail out = builder.finish();

    int transferred = 0;
    int untouched = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const auto [distance, expected] = bruteForceNearest(source, out.pointPosition(p));
        if (distance <= 0.2) {
            EXPECT_EQ(expected, colourOf(out, p));
            ++transferred;
        } else {
            EXPECT_EQ((std::array<float, 3> { kUntouched, kUntouched, kUntouched }), colourOf(out, p));
            ++untouched;
        }
    });
    EXPECT_GT(transferred, 0);
    EXPECT_GT(untouched, 0);
}

TEST(GeoAttribTransfer, AttributeTheDestinationLacksIsCreatedLikeTheSources)
{
    const GeoDetail source = sourcePlane();
    GeoDetailBuilder builder(gridDetail(0.1, 1., 4));
    GeoAttribTransferParams params;
    std::string error;
    ASSERT_TRUE(geoAttribTransfer(builder, source, params, &error, nullptr)) << error;
    const GeoDetail out = builder.finish();

    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(nullptr, cd);
    EXPECT_EQ(3, cd->tupleSize());
    EXPECT_EQ(eGeoTypeInfoColour, cd->typeInfo());
}

TEST(GeoAttribTransfer, PrimitiveAttributeComesFromTheClosestSourcePrimitive)
{
    GeoDetailBuilder sourceBuilder(gridDetail(0., 1., 3));
    sourceBuilder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    GeoAttribute* id = sourceBuilder.attributeForWriting(eGeoAttribClassPrimitive, "id");
    sourceBuilder.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset p) {
        id->set<std::int32_t>((std::size_t)p, (std::int32_t)(100 + index));
    });
    const GeoDetail source = sourceBuilder.finish();

    GeoDetailBuilder builder(gridDetail(0.1, 1., 3));
    GeoAttribTransferParams params;
    params.pointAttributes.clear();
    params.primitiveAttributes = "id";
    std::string error;
    ASSERT_TRUE(geoAttribTransfer(builder, source, params, &error, nullptr)) << error;
    const GeoDetail out = builder.finish();

    const GeoAttribute* result = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(nullptr, result);
    out.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset p) {
        EXPECT_EQ((std::int32_t)(100 + index), result->get<std::int32_t>((std::size_t)p));
    });
}

TEST(GeoAttribTransfer, TextAgainstNumbersIsAnErrorNamingTheAttribute)
{
    const GeoDetail source = sourcePlane();
    GeoDetailBuilder builder(gridDetail(0.1, 1., 4));
    builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    GeoAttribTransferParams params;
    std::string error;
    EXPECT_FALSE(geoAttribTransfer(builder, source, params, &error, nullptr));
    EXPECT_NE(std::string::npos, error.find("\"Cd\"")) << error;
}

TEST(GeoAttribTransfer, PolygonlessSourceSkipsIsolatedPointsAndReportsInfo)
{
    GeoDetailBuilder sourceBuilder;
    const GeoOffset first = sourceBuilder.appendPoints(3);
    sourceBuilder.setPointPosition(first, 0., 0., 0.);
    sourceBuilder.setPointPosition(first + 1, 5., 0., 0.);
    sourceBuilder.setPointPosition(first + 2, 6., 0., 0.);
    const GeoOffset line[] = { first + 1, first + 2 };
    sourceBuilder.appendPrimitive(eGeoPrimitivePolyline, line);
    sourceBuilder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    GeoAttribute* sourceId = sourceBuilder.attributeForWriting(eGeoAttribClassPrimitive, "id");
    sourceBuilder.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset p) {
        sourceId->set<std::int32_t>((std::size_t)p, 7);
    });
    const GeoDetail source = sourceBuilder.finish();

    GeoDetailBuilder builder(gridDetail(0.1, 1., 1));
    GeoAttribTransferParams params;
    params.pointAttributes.clear();
    params.primitiveAttributes = "id";
    std::string error;
    std::string info;
    ASSERT_TRUE(geoAttribTransfer(builder, source, params, &error, &info)) << error;
    EXPECT_FALSE(info.empty());
    const GeoDetail out = builder.finish();
    const GeoAttribute* id = out.findAttribute(eGeoAttribClassPrimitive, "id");
    ASSERT_NE(nullptr, id);
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_EQ(7, id->get<std::int32_t>((std::size_t)p));
    });
}
