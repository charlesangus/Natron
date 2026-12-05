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
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoCarve.h"
#include "Engine/Nodes/Geometry/GeoResample.h"

NATRON_NAMESPACE_USING

static_assert(GeoResample::kNodeSpec.outputKind == eDataKindGeometry, "GeoResample produces geometry");
static_assert(GeoCarve::kNodeSpec.outputKind == eDataKindGeometry, "GeoCarve produces geometry");

namespace {
typedef std::array<double, 3> Vec;

struct Polyline {
    std::vector<GeoOffset> points;
    std::vector<Vec> positions;
};

GeoDetail
makeCurve(GeoPrimitiveTypeEnum type,
          const std::vector<Vec>& points)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    std::vector<GeoOffset> ids;
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
        ids.push_back(first + GeoOffset(i));
    }
    builder.appendPrimitive(type, ids);

    return builder.finish();
}

GeoDetail
makeBezier(const std::vector<Vec>& controls)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(controls.size()));
    std::vector<GeoOffset> ids;
    for (std::size_t i = 0; i < controls.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), controls[i][0], controls[i][1], controls[i][2]);
        ids.push_back(first + GeoOffset(i));
    }
    const std::vector<std::int32_t> counts(1, static_cast<std::int32_t>(controls.size()));
    builder.appendBezierCurves(4, false, counts, ids);

    return builder.finish();
}

const std::vector<Vec> kLine = { { 0, 0, 0 }, { 10, 0, 0 } };
const std::vector<Vec> kSquare = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
const std::vector<Vec> kControls = { { 0, 0, 0 }, { 1, 2, 0 }, { 3, 2, 0 }, { 4, 0, 0 } };

GeoDetail
resampled(const GeoDetail& input,
          const GeoResampleParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoResample::resample(builder, params, &error)) << error;

    return builder.finish();
}

GeoDetail
carved(const GeoDetail& input,
       const GeoCarveParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoCarve::carve(builder, params, &error)) << error;

    return builder.finish();
}

std::vector<Polyline>
polylinesOf(const GeoDetail& d)
{
    std::vector<Polyline> result;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (d.primitiveType(prim) != eGeoPrimitivePolyline) {
            return;
        }
        Polyline line;
        const GeoVertexRange range = d.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            line.points.push_back(d.vertexPoint(v));
            line.positions.push_back(d.pointPosition(d.vertexPoint(v)));
        }
        result.push_back(line);
    });

    return result;
}

double
distance(const Vec& a,
         const Vec& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

double
pathLength(const Polyline& line)
{
    double total = 0.;
    for (std::size_t i = 1; i < line.positions.size(); ++i) {
        total += distance(line.positions[i - 1], line.positions[i]);
    }

    return total;
}

/** The parameter of the point on the curve nearest @p q. */
double
nearestParameter(const GeoBezierCurve& curve,
                 const Vec& q)
{
    const int samples = 4000;
    const double spans = double(curve.spanCount());
    double best = 0.;
    double bestDistance = std::numeric_limits<double>::max();
    for (int i = 0; i <= samples; ++i) {
        const double u = spans * double(i) / double(samples);
        const double d = distance(curve.position(u), q);
        if (d < bestDistance) {
            bestDistance = d;
            best = u;
        }
    }
    double lo = std::max(0., best - spans / samples);
    double hi = std::min(spans, best + spans / samples);
    for (int i = 0; i < 80; ++i) {
        const double a = lo + (hi - lo) / 3.;
        const double b = hi - (hi - lo) / 3.;
        if (distance(curve.position(a), q) < distance(curve.position(b), q)) {
            hi = b;
        } else {
            lo = a;
        }
    }

    return 0.5 * (lo + hi);
}

GeoResampleParams
countParams(int segments)
{
    GeoResampleParams p;
    p.useMaximumSegmentLength = false;
    p.useMaximumSegments = true;
    p.maximumSegments = segments;

    return p;
}

GeoCarveParams
openParams()
{
    GeoCarveParams p;
    p.useFirstU = false;
    p.useSecondU = false;

    return p;
}
} // namespace

TEST(GeoResampleTest, ALineAtLengthOneGivesElevenEvenlySpacedPoints)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 1.;
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(11), lines[0].positions.size());
    for (std::size_t i = 0; i < 11; ++i) {
        EXPECT_NEAR(double(i), lines[0].positions[i][0], 1e-5);
        EXPECT_NEAR(0., lines[0].positions[i][1], 1e-5);
    }
}

TEST(GeoResampleTest, AnUnevenLengthSplitsIntoEqualSegments)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 3.;
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(5), lines[0].positions.size());
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_NEAR(2.5 * double(i), lines[0].positions[i][0], 1e-5);
    }
}

TEST(GeoResampleTest, KeepRemainderLeavesTheShortSegmentLast)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 3.;
    p.lastSegment = eGeoResampleLastSegmentRemainder;
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(5), lines[0].positions.size());
    const double expected[5] = { 0., 3., 6., 9., 10. };
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_NEAR(expected[i], lines[0].positions[i][0], 1e-5);
    }
}

TEST(GeoResampleTest, CountModeGivesExactlyThatManySegments)
{
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), countParams(7)));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(8), lines[0].positions.size());
    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_NEAR(10. * double(i) / 7., lines[0].positions[i][0], 1e-5);
    }
}

TEST(GeoResampleTest, TheSmallerOfLengthAndCountWinsWhenBothAreEnabled)
{
    GeoResampleParams p = countParams(4);
    p.useMaximumSegmentLength = true;
    p.maximumSegmentLength = 1.;
    EXPECT_EQ(std::size_t(5), polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p))[0].positions.size());

    p.maximumSegments = 50;
    EXPECT_EQ(std::size_t(11), polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p))[0].positions.size());
}

TEST(GeoResampleTest, NeitherLimitEnabledLeavesTheCurveAlone)
{
    GeoResampleParams p;
    p.useMaximumSegmentLength = false;
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    EXPECT_EQ(std::size_t(2), lines[0].positions.size());
}

TEST(GeoResampleTest, AClosedPolygonComesOutAsALoopOfEvenSegments)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 0.5;
    const GeoDetail out = resampled(makeCurve(eGeoPrimitivePolygon, kSquare), p);
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(9), lines[0].points.size());
    EXPECT_EQ(lines[0].points.front(), lines[0].points.back());
    EXPECT_NEAR(4., pathLength(lines[0]), 1e-5);
    for (std::size_t i = 1; i < lines[0].positions.size(); ++i) {
        EXPECT_NEAR(0.5, distance(lines[0].positions[i - 1], lines[0].positions[i]), 1e-5);
    }
}

TEST(GeoResampleTest, AnOpenPolygonKeepsItsMissingEdge)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 0.5;
    p.treatPolygonsAsClosed = false;
    const std::vector<Polyline> lines = polylinesOf(resampled(makeCurve(eGeoPrimitivePolygon, kSquare), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    EXPECT_EQ(std::size_t(7), lines[0].points.size());
    EXPECT_NEAR(3., pathLength(lines[0]), 1e-5);
}

TEST(GeoResampleTest, APolylineThatReturnsToItsFirstPointStaysWelded)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(GeoIndex(kSquare.size()));
    std::vector<GeoOffset> ids;
    for (std::size_t i = 0; i < kSquare.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), kSquare[i][0], kSquare[i][1], kSquare[i][2]);
        ids.push_back(first + GeoOffset(i));
    }
    ids.push_back(first);
    builder.appendPrimitive(eGeoPrimitivePolyline, ids);

    GeoResampleParams p;
    p.maximumSegmentLength = 0.5;
    const GeoDetail out = resampled(builder.finish(), p);
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(9), lines[0].points.size());
    EXPECT_EQ(lines[0].points.front(), lines[0].points.back());
    EXPECT_EQ(GeoIndex(8), out.pointCount());
    EXPECT_NEAR(4., pathLength(lines[0]), 1e-5);
}

TEST(GeoResampleTest, TombstonedInputResamplesInPrimitiveOrder)
{
    GeoDetailBuilder builder;
    for (int c = 0; c < 6; ++c) {
        const GeoOffset first = builder.appendPoints(2);
        builder.setPointPosition(first, 0., double(c), 0.);
        builder.setPointPosition(first + 1, 4., double(c), 0.);
        builder.appendPrimitive(eGeoPrimitivePolyline, std::vector<GeoOffset> { first, first + 1 });
    }
    const std::vector<GeoOffset> dropped = { 0, 2, 3 };
    builder.deletePrimitives(dropped, true);

    GeoResampleParams p;
    p.maximumSegmentLength = 1.;
    const std::vector<Polyline> lines = polylinesOf(resampled(builder.finish(), p));
    ASSERT_EQ(std::size_t(3), lines.size());
    const double expected[3] = { 1., 4., 5. };
    for (std::size_t i = 0; i < 3; ++i) {
        ASSERT_EQ(std::size_t(5), lines[i].positions.size());
        EXPECT_NEAR(expected[i], lines[i].positions[0][1], 1e-6);
    }
}

TEST(GeoResampleTest, CurveUAndTangentUAreWrittenAsPointAttributes)
{
    GeoResampleParams p;
    p.maximumSegmentLength = 1.;
    p.outputCurveU = true;
    p.outputTangentU = true;
    const GeoDetail out = resampled(makeCurve(eGeoPrimitivePolyline, { { 0, 0, 0 }, { 0, 10, 0 } }), p);
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    const GeoAttribute* curveU = out.findAttribute(eGeoAttribClassPoint, "curveu");
    const GeoAttribute* tangentU = out.findAttribute(eGeoAttribClassPoint, "tangentu");
    ASSERT_NE(nullptr, curveU);
    ASSERT_NE(nullptr, tangentU);
    ASSERT_EQ(std::size_t(11), lines[0].points.size());
    for (std::size_t i = 0; i < 11; ++i) {
        const std::size_t point = std::size_t(lines[0].points[i]);
        EXPECT_NEAR(double(i) / 10., curveU->get<float>(point, 0), 1e-6);
        EXPECT_NEAR(0., tangentU->get<float>(point, 0), 1e-6);
        EXPECT_NEAR(1., tangentU->get<float>(point, 1), 1e-6);
        EXPECT_NEAR(0., tangentU->get<float>(point, 2), 1e-6);
    }
}

TEST(GeoResampleTest, OutputAttributesAreOffByDefault)
{
    const GeoDetail out = resampled(makeCurve(eGeoPrimitivePolyline, kLine), GeoResampleParams());
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "curveu"));
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "tangentu"));
}

TEST(GeoResampleTest, PointAttributesAreInterpolatedAndPrimitiveGroupsCopied)
{
    GeoDetailBuilder builder(makeCurve(eGeoPrimitivePolyline, kLine));
    GeoAttributeDesc desc;
    desc.name = "w";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 1;
    GeoAttribute& w = builder.addAttribute(eGeoAttribClassPoint, desc);
    w.set<float>(0, 0.f, 0);
    w.set<float>(1, 20.f, 0);
    builder.addGroup(eGeoAttribClassPrimitive, "g").set(0, true);
    GeoResampleParams p;
    p.maximumSegmentLength = 2.5;
    std::string error;
    ASSERT_TRUE(GeoResample::resample(builder, p, &error)) << error;
    const GeoDetail out = builder.finish();

    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    const GeoAttribute* result = out.findAttribute(eGeoAttribClassPoint, "w");
    ASSERT_NE(nullptr, result);
    for (std::size_t i = 0; i < lines[0].points.size(); ++i) {
        EXPECT_NEAR(2. * lines[0].positions[i][0], result->get<float>(std::size_t(lines[0].points[i]), 0), 1e-4);
    }
    const GeoElementGroup* group = out.findGroup(eGeoAttribClassPrimitive, "g");
    ASSERT_NE(nullptr, group);
    std::size_t members = 0;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        members += group->contains(prim) ? 1 : 0;
    });
    EXPECT_EQ(std::size_t(1), members);
}

TEST(GeoResampleTest, ABezierResamplesToPointsOnTheCurveEvenlyInArcLength)
{
    const GeoDetail source = makeBezier(kControls);
    const GeoBezierCurve curve(source, 0);
    const GeoDetail out = resampled(source, countParams(16));
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(17), lines[0].positions.size());
    for (std::size_t i = 0; i < lines[0].positions.size(); ++i) {
        const double u = nearestParameter(curve, lines[0].positions[i]);
        EXPECT_LT(distance(curve.position(u), lines[0].positions[i]), 1e-4);
        EXPECT_NEAR(double(i) / 16., curve.lengthTo(u) / curve.length(), 1e-4);
    }
}

TEST(GeoResampleTest, CurveURunsFromZeroToOneAlongABezier)
{
    GeoResampleParams p = countParams(8);
    p.outputCurveU = true;
    const GeoDetail out = resampled(makeBezier(kControls), p);
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    const GeoAttribute* curveU = out.findAttribute(eGeoAttribClassPoint, "curveu");
    ASSERT_NE(nullptr, curveU);
    EXPECT_NEAR(0., curveU->get<float>(std::size_t(lines[0].points.front()), 0), 1e-6);
    EXPECT_NEAR(1., curveU->get<float>(std::size_t(lines[0].points.back()), 0), 1e-6);
    float previous = -1.f;
    for (const GeoOffset point : lines[0].points) {
        const float u = curveU->get<float>(std::size_t(point), 0);
        EXPECT_GT(u, previous);
        previous = u;
    }
}

TEST(GeoResampleTest, ANonPositiveLengthIsAnError)
{
    GeoDetailBuilder builder(makeCurve(eGeoPrimitivePolyline, kLine));
    GeoResampleParams p;
    p.maximumSegmentLength = 0.;
    std::string error;
    EXPECT_FALSE(GeoResample::resample(builder, p, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoCarveTest, ExtractKeepsTheMiddleHalfOfALine)
{
    GeoCarveParams p;
    p.firstU = 0.25;
    p.secondU = 0.75;
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(2), lines[0].positions.size());
    EXPECT_NEAR(2.5, lines[0].positions[0][0], 1e-5);
    EXPECT_NEAR(7.5, lines[0].positions[1][0], 1e-5);
}

TEST(GeoCarveTest, CutKeepsBothEnds)
{
    GeoCarveParams p;
    p.firstU = 0.25;
    p.secondU = 0.75;
    p.operation = eGeoCarveOperationCut;
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(2), lines.size());
    std::vector<double> lengths = { pathLength(lines[0]), pathLength(lines[1]) };
    EXPECT_NEAR(2.5, lengths[0], 1e-5);
    EXPECT_NEAR(2.5, lengths[1], 1e-5);
}

TEST(GeoCarveTest, ADisabledBoundRunsToTheCurveEnd)
{
    GeoCarveParams p;
    p.useSecondU = false;
    p.firstU = 0.4;
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    EXPECT_NEAR(4., lines[0].positions.front()[0], 1e-5);
    EXPECT_NEAR(10., lines[0].positions.back()[0], 1e-5);
}

TEST(GeoCarveTest, TheWholeCurveWithNoBreakPointsPassesThrough)
{
    const GeoDetail out = carved(makeCurve(eGeoPrimitivePolyline, kLine), GeoCarveParams());
    const std::vector<Polyline> lines = polylinesOf(out);
    ASSERT_EQ(std::size_t(1), lines.size());
    EXPECT_EQ(std::size_t(2), lines[0].positions.size());
    EXPECT_EQ(GeoIndex(2), out.pointCount());
}

TEST(GeoCarveTest, ParametricUCountsSegmentsAndKeepsInteriorVertices)
{
    GeoCarveParams p;
    p.domain = eGeoCarveDomainParametric;
    p.firstU = 0.5;
    p.secondU = 1.5;
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 } }), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(3), lines[0].positions.size());
    EXPECT_NEAR(0.5, lines[0].positions[0][0], 1e-5);
    EXPECT_NEAR(1., lines[0].positions[1][0], 1e-5);
    EXPECT_NEAR(0., lines[0].positions[1][1], 1e-5);
    EXPECT_NEAR(0.5, lines[0].positions[2][1], 1e-5);
}

TEST(GeoCarveTest, BreakPointsSplitACurveIntoPieces)
{
    GeoCarveParams p = openParams();
    p.breakPoints = "0.25 0.5, 0.75";
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(4), lines.size());
    for (const Polyline& line : lines) {
        EXPECT_NEAR(2.5, pathLength(line), 1e-5);
    }
}

TEST(GeoCarveTest, BreakPointsSplitOnlyWhatIsKept)
{
    GeoCarveParams p;
    p.firstU = 0.2;
    p.secondU = 0.8;
    p.breakPoints = "0.1 0.5 0.9";
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolyline, kLine), p));
    ASSERT_EQ(std::size_t(2), lines.size());
}

TEST(GeoCarveTest, ALoopWithBreakPointsOpensAtTheFirstOne)
{
    GeoCarveParams p = openParams();
    p.breakPoints = "0.25 0.5";
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolygon, kSquare), p));
    ASSERT_EQ(std::size_t(2), lines.size());
    EXPECT_NEAR(4., pathLength(lines[0]) + pathLength(lines[1]), 1e-5);
}

TEST(GeoCarveTest, AClosedCurveWrapsThroughItsStart)
{
    GeoCarveParams p;
    p.firstU = 0.875;
    p.secondU = 0.125;
    const std::vector<Polyline> lines = polylinesOf(carved(makeCurve(eGeoPrimitivePolygon, kSquare), p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_EQ(std::size_t(3), lines[0].positions.size());
    EXPECT_NEAR(0., lines[0].positions[0][0], 1e-5);
    EXPECT_NEAR(0.5, lines[0].positions[0][1], 1e-5);
    EXPECT_NEAR(0., lines[0].positions[1][0], 1e-5);
    EXPECT_NEAR(0., lines[0].positions[1][1], 1e-5);
    EXPECT_NEAR(0.5, lines[0].positions[2][0], 1e-5);
    EXPECT_NEAR(1., pathLength(lines[0]), 1e-5);
}

TEST(GeoCarveTest, ABezierIsCutAtTheExactUOnTheCurve)
{
    const GeoDetail source = makeBezier(kControls);
    const GeoBezierCurve curve(source, 0);
    GeoCarveParams p;
    p.firstU = 0.25;
    p.secondU = 0.75;
    const std::vector<Polyline> lines = polylinesOf(carved(source, p));
    ASSERT_EQ(std::size_t(1), lines.size());
    ASSERT_GE(lines[0].positions.size(), std::size_t(2));
    for (const Vec& position : lines[0].positions) {
        EXPECT_LT(distance(curve.position(nearestParameter(curve, position)), position), 1e-4);
    }
    EXPECT_NEAR(0.25, curve.lengthTo(nearestParameter(curve, lines[0].positions.front())) / curve.length(), 1e-4);
    EXPECT_NEAR(0.75, curve.lengthTo(nearestParameter(curve, lines[0].positions.back())) / curve.length(), 1e-4);
}

TEST(GeoCarveTest, AMalformedBreakPointIsAnError)
{
    GeoDetailBuilder builder(makeCurve(eGeoPrimitivePolyline, kLine));
    GeoCarveParams p;
    p.breakPoints = "0.5 half";
    std::string error;
    EXPECT_FALSE(GeoCarve::carve(builder, p, &error));
    EXPECT_FALSE(error.empty());
}
