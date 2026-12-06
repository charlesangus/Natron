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
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/Geo/GeoFileFormat.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kQuarterCircleK = 0.5523;
constexpr double kPi = 3.14159265358979323846;

std::vector<GeoOffset>
addPoints(GeoDetailBuilder& b,
          const std::vector<GeoBezierPoint>& positions)
{
    const GeoOffset first = b.appendPoints(GeoIndex(positions.size()));
    std::vector<GeoOffset> points(positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        points[i] = first + GeoOffset(i);
        b.setPointPosition(points[i], positions[i][0], positions[i][1], positions[i][2]);
    }

    return points;
}

GeoDetail
makeQuarterCircle()
{
    GeoDetailBuilder b;
    const std::vector<GeoOffset> points = addPoints(b, { { 1., 0., 0. }, { 1., kQuarterCircleK, 0. }, { kQuarterCircleK, 1., 0. }, { 0., 1., 0. } });
    const std::int32_t count = 4;
    b.appendBezierCurves(4, false, std::span<const std::int32_t>(&count, 1), points);

    return b.finish();
}

double
norm(const GeoBezierPoint& p)
{
    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

GeoDetail
makeCurve(std::int32_t order,
          bool closed,
          std::int32_t count)
{
    GeoDetailBuilder b;
    std::vector<GeoBezierPoint> positions;
    for (std::int32_t i = 0; i < count; ++i) {
        positions.push_back({ double(i), double(i % 3), 0. });
    }
    const std::vector<GeoOffset> points = addPoints(b, positions);
    b.appendBezierCurves(order, closed, std::span<const std::int32_t>(&count, 1), points);

    return b.finish();
}

} // namespace

TEST(GeoBezier, QuarterCirclePositionIsNearUnitCircle)
{
    const GeoDetail d = makeQuarterCircle();
    const GeoBezierCurve curve(d, 0);
    ASSERT_EQ(1, curve.spanCount());
    for (int i = 0; i <= 20; ++i) {
        EXPECT_NEAR(1., norm(curve.position(double(i) / 20.)), 3e-4);
    }
    const GeoBezierPoint start = curve.position(0.);
    const GeoBezierPoint end = curve.position(1.);
    EXPECT_NEAR(1., start[0], 1e-12);
    EXPECT_NEAR(0., start[1], 1e-12);
    EXPECT_NEAR(0., end[0], 1e-12);
    EXPECT_NEAR(1., end[1], 1e-12);
}

TEST(GeoBezier, QuarterCircleTangentAndLength)
{
    const GeoDetail d = makeQuarterCircle();
    const GeoBezierCurve curve(d, 0);
    const GeoBezierPoint t0 = curve.tangent(0.);
    EXPECT_NEAR(0., t0[0], 1e-12);
    // Point positions are stored as float32, so the control point carries the rounded constant.
    EXPECT_NEAR(3. * static_cast<double>(static_cast<float>(kQuarterCircleK)), t0[1], 1e-12);
    EXPECT_NEAR(kPi / 2., curve.length(), 5e-4);
    EXPECT_NEAR(curve.length(), curve.spanLength(0), 1e-12);
    EXPECT_NEAR(curve.length() / 2., curve.lengthTo(0.5), 1e-4);
}

TEST(GeoBezier, StraightLineLengthIsExact)
{
    GeoDetailBuilder b;
    const std::vector<GeoOffset> points = addPoints(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. }, { 4., 0., 0. }, { 5., 0., 0. }, { 6., 0., 0. } });
    const std::int32_t count = 7;
    b.appendBezierCurves(4, false, std::span<const std::int32_t>(&count, 1), points);
    const GeoDetail d = b.finish();
    const GeoBezierCurve curve(d, 0);
    ASSERT_EQ(2, curve.spanCount());
    EXPECT_NEAR(6., curve.length(), 1e-10);
    EXPECT_NEAR(3., curve.lengthTo(1.), 1e-10);
    EXPECT_NEAR(4.5, curve.position(1.5)[0], 1e-12);
}

TEST(GeoBezier, ClosedCurveWrapsToFirstControlPoint)
{
    const GeoDetail d = makeCurve(4, true, 6);
    const GeoBezierCurve curve(d, 0);
    ASSERT_EQ(2, curve.spanCount());
    const GeoBezierPoint end = curve.position(2.);
    const GeoBezierPoint start = curve.position(0.);
    EXPECT_NEAR(start[0], end[0], 1e-12);
    EXPECT_NEAR(start[1], end[1], 1e-12);
}

TEST(GeoBezier, InvalidVertexCountsAreRejected)
{
    EXPECT_TRUE(geoBezierVertexCountValid(4, false, 4));
    EXPECT_TRUE(geoBezierVertexCountValid(4, false, 7));
    EXPECT_FALSE(geoBezierVertexCountValid(4, false, 5));
    EXPECT_FALSE(geoBezierVertexCountValid(4, false, 3));
    EXPECT_TRUE(geoBezierVertexCountValid(4, true, 3));
    EXPECT_TRUE(geoBezierVertexCountValid(4, true, 6));
    EXPECT_FALSE(geoBezierVertexCountValid(4, true, 4));
    EXPECT_FALSE(geoBezierVertexCountValid(1, false, 4));
    EXPECT_FALSE(geoBezierVertexCountValid(12, false, 12));

    EXPECT_THROW(makeCurve(4, false, 5), std::invalid_argument);
    EXPECT_THROW(makeCurve(4, true, 4), std::invalid_argument);
    EXPECT_THROW(makeCurve(12, false, 12), std::invalid_argument);
    EXPECT_NO_THROW(makeCurve(2, false, 5));
    EXPECT_NO_THROW(makeCurve(11, false, 11));
}

TEST(GeoBezier, PlainAppendWithBadCountFailsAtFinish)
{
    GeoDetailBuilder b;
    const std::vector<GeoOffset> points = addPoints(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. }, { 4., 0., 0. } });
    b.appendPrimitive(eGeoPrimitiveBezierCurve, points);
    EXPECT_THROW(b.finish(), std::invalid_argument);
}

TEST(GeoBezier, MissingOrWronglyTypedIntrinsicsFailAtFinish)
{
    for (const char* name : { kGeoBezierOrderAttr, kGeoBezierClosedAttr }) {
        GeoDetailBuilder b;
        const std::vector<GeoOffset> points = addPoints(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } });
        b.appendPrimitive(eGeoPrimitiveBezierCurve, points);
        ASSERT_TRUE(b.removeAttribute(eGeoAttribClassPrimitive, name));
        EXPECT_THROW(b.finish(), std::invalid_argument);
    }
    {
        GeoDetailBuilder b;
        const std::vector<GeoOffset> points = addPoints(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } });
        b.appendPrimitive(eGeoPrimitiveBezierCurve, points);
        GeoAttributeDesc order;
        order.name = kGeoBezierOrderAttr;
        order.storage = eGeoStorageFloat32;
        b.addAttribute(eGeoAttribClassPrimitive, order);
        GeoAttributeDesc closed;
        closed.name = kGeoBezierClosedAttr;
        closed.storage = eGeoStorageInt32;
        b.addAttribute(eGeoAttribClassPrimitive, closed);
        EXPECT_THROW(b.finish(), std::invalid_argument);
    }
}

TEST(GeoBezier, ContentHashChangesWithOrderAndClosedFlag)
{
    const GeoDetail cubic = makeCurve(4, false, 7);
    const GeoDetail quartic = makeCurve(7, false, 7);
    const GeoDetail closedCubic = makeCurve(4, true, 6);
    const GeoDetail sameCubic = makeCurve(4, false, 7);
    EXPECT_EQ(cubic.contentHash(), sameCubic.contentHash());
    EXPECT_NE(cubic.contentHash(), quartic.contentHash());
    EXPECT_NE(closedCubic.contentHash(), makeCurve(4, false, 7).contentHash());

    GeoDetailBuilder b;
    const std::vector<GeoOffset> points = addPoints(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } });
    b.appendPrimitive(eGeoPrimitivePolyline, points);
    const GeoDetail polyline = b.finish();
    GeoDetailBuilder c;
    const std::vector<GeoOffset> cpoints = addPoints(c, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } });
    c.appendPrimitive(eGeoPrimitiveBezierCurve, cpoints);
    EXPECT_NE(polyline.contentHash(), c.finish().contentHash());
}

TEST(GeoBezier, DeletingAControlPointDeletesTheCurve)
{
    GeoDetail d = makeCurve(4, false, 7);
    GeoDetailBuilder b(std::move(d));
    const GeoOffset victim = 3;
    b.deletePoints(std::span<const GeoOffset>(&victim, 1));
    const GeoDetail out = b.finish();
    EXPECT_EQ(0, out.primitiveMap().size());
}

TEST(GeoBezier, RoundTripsThroughGeoFileFormat)
{
    GeoDetailBuilder b;
    const std::vector<GeoOffset> open = addPoints(b, { { 0., 0., 0. }, { 1., 2., 0. }, { 2., 2., 1. }, { 3., 0., 0. }, { 4., -2., 0. }, { 5., -2., 1. }, { 6., 0., 0. } });
    const std::vector<GeoOffset> closed = addPoints(b, { { 0., 0., 5. }, { 1., 0., 5. }, { 1., 1., 5. }, { 0., 1., 5. }, { 0., 2., 5. }, { 1., 2., 5. } });
    const std::int32_t openCount = 7;
    const std::int32_t closedCount = 6;
    b.appendBezierCurves(4, false, std::span<const std::int32_t>(&openCount, 1), open);
    b.appendBezierCurves(4, true, std::span<const std::int32_t>(&closedCount, 1), closed);
    const std::vector<GeoOffset> quadratic(open.begin(), open.begin() + 5);
    const std::int32_t quadraticCount = 5;
    b.appendBezierCurves(3, false, std::span<const std::int32_t>(&quadraticCount, 1), quadratic);
    const GeoDetail original = b.finish();

    const std::vector<unsigned char> bytes = geoFileEncode(original);
    const GeoDetail back = geoFileDecode(bytes, "memory");

    EXPECT_EQ(original.contentHash(), back.contentHash());
    ASSERT_EQ(3, back.primitiveMap().size());
    const std::int32_t orders[3] = { 4, 4, 3 };
    const bool closeds[3] = { false, true, false };
    for (GeoOffset p = 0; p < 3; ++p) {
        EXPECT_EQ(eGeoPrimitiveBezierCurve, back.primitiveType(p));
        const GeoBezierCurve a(original, p);
        const GeoBezierCurve c(back, p);
        EXPECT_EQ(orders[p], c.order());
        EXPECT_EQ(closeds[p], c.closed());
        EXPECT_EQ(a.spanCount(), c.spanCount());
        EXPECT_NEAR(a.length(), c.length(), 1e-12);
    }
}
