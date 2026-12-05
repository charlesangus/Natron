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
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoConvert.h"
#include "Engine/Nodes/Geometry/GeoCurve.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<std::array<double, 3>> Points;

GeoAttributeDesc
colourDesc()
{
    GeoAttributeDesc desc;
    desc.name = "Cd";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoColour;

    return desc;
}

// One Bezier curve through @p positions whose point Cd runs red from 0 at the first point to
// 1 at the last, so a point's Cd.x is its fraction along the control polygon.
void
addBezierWithColour(GeoDetailBuilder& b,
                    const Points& positions,
                    std::int32_t order,
                    bool closed)
{
    const GeoOffset first = b.appendPoints(GeoIndex(positions.size()));
    std::vector<GeoOffset> ids(positions.size());
    GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, colourDesc());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        ids[i] = first + GeoOffset(i);
        b.setPointPosition(ids[i], positions[i][0], positions[i][1], positions[i][2]);
        cd.set<float>(std::size_t(ids[i]), float(i) / float(positions.size() - 1), 0);
    }
    const std::int32_t count = std::int32_t(ids.size());
    (void)b.appendBezierCurves(order, closed, std::span<const std::int32_t>(&count, 1), ids);
}

GeoOffset
onlyPrimitive(const GeoDetail& detail)
{
    GeoOffset found = -1;
    int live = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        found = prim;
        ++live;
    });
    EXPECT_EQ(1, live);

    return found;
}

double
distance(const std::array<double, 3>& a,
         const std::array<double, 3>& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

std::array<double, 3>
vertexPosition(const GeoDetail& detail,
               GeoOffset prim,
               GeoOffset i)
{
    return detail.pointPosition(detail.vertexPoint(detail.primitiveVertices(prim).start + i));
}

const Points kTwoSpans = { { 0, 0, 0 }, { 1, 2, 0 }, { 2, 2, 0 }, { 3, 0, 0 }, { 4, -2, 1 }, { 5, -2, 1 }, { 6, 0, 1 } };
} // anonymous namespace

TEST(GeoConvert, BezierToPolylineHasLodSegmentsPerSpanOnTheCurve)
{
    GeoDetailBuilder b;
    addBezierWithColour(b, kTwoSpans, 4, false);
    const GeoDetail original = b.finish();
    const GeoBezierCurve curve(original, onlyPrimitive(original));

    GeoDetailBuilder edit(original);
    GeoConvertParams params;
    params.sampling.segmentsPerSpan = 10;
    std::string error;
    ASSERT_TRUE(GeoConvert::convert(edit, params, &error)) << error;
    const GeoDetail out = edit.finish();

    const GeoOffset prim = onlyPrimitive(out);
    EXPECT_EQ(eGeoPrimitivePolyline, out.primitiveType(prim));
    ASSERT_EQ(21, out.primitiveVertices(prim).count);
    for (GeoOffset i = 0; i < 21; ++i) {
        EXPECT_LT(distance(vertexPosition(out, prim, i), curve.position(double(i) / 10.)), 1e-5) << i;
    }
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPrimitive, kGeoBezierOrderAttr) == nullptr);
    EXPECT_EQ(21, out.pointCount());
}

TEST(GeoConvert, PointAttributeInterpolatesAlongTheSpan)
{
    GeoDetailBuilder b;
    addBezierWithColour(b, kTwoSpans, 4, false);
    GeoDetailBuilder edit(b.finish());
    GeoConvertParams params;
    params.sampling.segmentsPerSpan = 10;
    std::string error;
    ASSERT_TRUE(GeoConvert::convert(edit, params, &error)) << error;
    const GeoDetail out = edit.finish();

    const GeoOffset prim = onlyPrimitive(out);
    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_TRUE(cd != nullptr);
    const auto cdAt = [&](GeoOffset i) {
        return cd->get<float>(std::size_t(out.vertexPoint(out.primitiveVertices(prim).start + i)), 0);
    };
    // Span 0 runs from control 0 (Cd 0) to control 3 (Cd 3/6); span 1 on to control 6 (Cd 1).
    EXPECT_NEAR(0.f, cdAt(0), 1e-6);
    EXPECT_NEAR(0.25f, cdAt(5), 1e-6);
    EXPECT_NEAR(0.5f, cdAt(10), 1e-6);
    EXPECT_NEAR(0.75f, cdAt(15), 1e-6);
    EXPECT_NEAR(1.f, cdAt(20), 1e-6);
}

TEST(GeoConvert, SegmentLengthSplitsEachSpan)
{
    GeoDetailBuilder b;
    addBezierWithColour(b, { { 0, 0, 0 }, { 1, 0, 0 }, { 2, 0, 0 } }, 2, false);
    GeoDetailBuilder edit(b.finish());
    GeoConvertParams params;
    params.sampling.mode = eGeoCurveSamplingSegmentLength;
    params.sampling.segmentLength = 0.3;
    std::string error;
    ASSERT_TRUE(GeoConvert::convert(edit, params, &error)) << error;
    const GeoDetail out = edit.finish();

    const GeoOffset prim = onlyPrimitive(out);
    EXPECT_EQ(9, out.primitiveVertices(prim).count);
    EXPECT_NEAR(1.75, vertexPosition(out, prim, 7)[0], 1e-6);
}

TEST(GeoConvert, ClosedCurveReusesItsFirstPoint)
{
    GeoDetailBuilder b;
    addBezierWithColour(b, { { 0, 0, 0 }, { 1, 2, 0 }, { 2, 2, 0 }, { 3, 0, 0 }, { 2, -2, 0 }, { 1, -2, 0 } }, 4, true);
    GeoDetailBuilder edit(b.finish());
    GeoConvertParams params;
    params.sampling.segmentsPerSpan = 4;
    std::string error;
    ASSERT_TRUE(GeoConvert::convert(edit, params, &error)) << error;
    const GeoDetail out = edit.finish();

    const GeoOffset prim = onlyPrimitive(out);
    const GeoVertexRange range = out.primitiveVertices(prim);
    ASSERT_EQ(9, range.count);
    EXPECT_EQ(out.vertexPoint(range.start), out.vertexPoint(range.start + 8));
    EXPECT_EQ(8, out.pointCount());
}

TEST(GeoConvert, PolylineToBezierToPolylineRoundTrips)
{
    Points line;
    for (int i = 0; i < 6; ++i) {
        line.push_back({ double(i), std::sin(double(i) * 0.7), 0.1 * double(i) });
    }
    GeoDetailBuilder b;
    GeoCurveParams curveParams;
    curveParams.type = eGeoCurveTypePolyline;
    std::string error;
    ASSERT_TRUE(GeoCurve::build(b, curveParams, line, &error)) << error;
    GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, colourDesc());
    for (std::size_t i = 0; i < line.size(); ++i) {
        cd.set<float>(i, float(i), 0);
    }
    GeoDetailBuilder toBezier(b.finish());
    GeoConvertParams params;
    params.direction = eGeoConvertPolylineToBezier;
    ASSERT_TRUE(GeoConvert::convert(toBezier, params, &error)) << error;
    const GeoDetail bezier = toBezier.finish();

    const GeoOffset bezierPrim = onlyPrimitive(bezier);
    EXPECT_EQ(eGeoPrimitiveBezierCurve, bezier.primitiveType(bezierPrim));
    EXPECT_EQ(16, bezier.primitiveVertices(bezierPrim).count);
    EXPECT_EQ(4, GeoBezierCurve(bezier, bezierPrim).order());

    GeoDetailBuilder toPolyline(bezier);
    params.direction = eGeoConvertBezierToPolyline;
    params.sampling.segmentsPerSpan = 8;
    ASSERT_TRUE(GeoConvert::convert(toPolyline, params, &error)) << error;
    const GeoDetail out = toPolyline.finish();

    const GeoOffset prim = onlyPrimitive(out);
    ASSERT_EQ(5 * 8 + 1, out.primitiveVertices(prim).count);
    const GeoAttribute* outCd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_TRUE(outCd != nullptr);
    for (std::size_t i = 0; i < line.size(); ++i) {
        const GeoOffset v = GeoOffset(i * 8);
        EXPECT_LT(distance(vertexPosition(out, prim, v), line[i]), 1e-5) << i;
        EXPECT_NEAR(float(i), outCd->get<float>(std::size_t(out.vertexPoint(out.primitiveVertices(prim).start + v)), 0), 1e-5);
    }
}

TEST(GeoConvert, ClosedPolylineBecomesAClosedBezierWithoutDuplicatedEnd)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    const Points square = { { 0, 0, 0 }, { 2, 0, 0 }, { 2, 2, 0 }, { 0, 2, 0 } };
    for (std::size_t i = 0; i < square.size(); ++i) {
        b.setPointPosition(first + GeoOffset(i), square[i][0], square[i][1], square[i][2]);
    }
    const std::vector<GeoOffset> loop = { first, first + 1, first + 2, first + 3, first };
    b.appendPrimitive(eGeoPrimitivePolyline, loop);
    GeoDetailBuilder edit(b.finish());
    GeoConvertParams params;
    params.direction = eGeoConvertPolylineToBezier;
    std::string error;
    ASSERT_TRUE(GeoConvert::convert(edit, params, &error)) << error;
    const GeoDetail out = edit.finish();

    const GeoOffset prim = onlyPrimitive(out);
    ASSERT_EQ(eGeoPrimitiveBezierCurve, out.primitiveType(prim));
    const GeoBezierCurve curve(out, prim);
    EXPECT_TRUE(curve.closed());
    EXPECT_EQ(12, out.primitiveVertices(prim).count);
    EXPECT_EQ(4, curve.spanCount());
    // Tangents wrap: the handle before the first anchor comes from the last-to-second chord.
    // Positions are stored as float32, so the expected handles are rounded the same way.
    EXPECT_NEAR(double(float(-1. / 3.)), vertexPosition(out, prim, 11)[0], 1e-12);
    EXPECT_NEAR(double(float(2. - 1. / 3.)), vertexPosition(out, prim, 2)[0], 1e-12);
}

TEST(GeoConvert, EnsurePolylinesConvertsOnlyWhenThereAreCurves)
{
    GeoDetailBuilder b;
    addBezierWithColour(b, kTwoSpans, 4, false);
    GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());
    std::string info;
    EXPECT_TRUE(geoEnsurePolylines(&detail, &info));
    EXPECT_FALSE(info.empty());
    const GeoOffset prim = onlyPrimitive(*detail);
    EXPECT_EQ(eGeoPrimitivePolyline, detail->primitiveType(prim));
    EXPECT_EQ(2 * kGeoDefaultCurveLod + 1, detail->primitiveVertices(prim).count);

    const GeoDetailConstPtr before = detail;
    info.clear();
    EXPECT_FALSE(geoEnsurePolylines(&detail, &info));
    EXPECT_EQ(before, detail);
    EXPECT_TRUE(info.empty());
}

TEST(GeoCurve, BezierFromStringMakesOneValidPrimitive)
{
    Points points;
    std::string error;
    ASSERT_TRUE(GeoCurve::parseCoordinates("0,0,0 1,2,0  2,2,0\n3,0", &points, &error)) << error;
    ASSERT_EQ(4u, points.size());
    EXPECT_EQ(0., points[3][2]);

    GeoDetailBuilder b;
    GeoCurveParams params;
    params.type = eGeoCurveTypeBezier;
    params.order = 4;
    ASSERT_TRUE(GeoCurve::build(b, params, points, &error)) << error;
    const GeoDetail out = b.finish();
    const GeoOffset prim = onlyPrimitive(out);
    EXPECT_EQ(eGeoPrimitiveBezierCurve, out.primitiveType(prim));
    const GeoBezierCurve curve(out, prim);
    EXPECT_EQ(4, curve.order());
    EXPECT_EQ(1, curve.spanCount());
    EXPECT_FALSE(curve.closed());
}

TEST(GeoCurve, RejectsWrongPointCountsAndBadTerms)
{
    Points points;
    std::string error;
    EXPECT_FALSE(GeoCurve::parseCoordinates("0,0,0 1", &points, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(GeoCurve::parseCoordinates("0,0,0,0", &points, &error));
    ASSERT_TRUE(GeoCurve::parseCoordinates("0,0 1,0 2,0 3,0 4,0", &points, &error));

    GeoDetailBuilder b;
    GeoCurveParams params;
    params.type = eGeoCurveTypeBezier;
    error.clear();
    EXPECT_FALSE(GeoCurve::build(b, params, points, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(0, b.detail().primitiveCount());

    params.type = eGeoCurveTypePolygon;
    ASSERT_TRUE(GeoCurve::build(b, params, points, &error)) << error;
    EXPECT_EQ(eGeoPrimitivePolygon, b.detail().primitiveType(0));
}
