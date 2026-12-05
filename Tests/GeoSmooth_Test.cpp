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
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPeak.h"
#include "Engine/Nodes/Geometry/GeoSmooth.h"

NATRON_NAMESPACE_USING

static_assert(GeoSmooth::kNodeSpec.outputKind == eDataKindGeometry, "GeoSmooth produces geometry");
static_assert(GeoPeak::kNodeSpec.outputKind == eDataKindGeometry, "GeoPeak produces geometry");

namespace {
typedef std::array<double, 3> Vec3;
typedef std::vector<GeoOffset> Poly;

void
addPoints(GeoDetailBuilder& builder,
          const std::vector<Vec3>& points)
{
    const GeoOffset first = builder.appendPoints(GeoIndex(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        builder.setPointPosition(first + GeoOffset(i), points[i][0], points[i][1], points[i][2]);
    }
}

GeoDetail
makeDetail(const std::vector<Vec3>& points,
           const std::vector<Poly>& polygons)
{
    GeoDetailBuilder builder;
    addPoints(builder, points);
    for (const Poly& poly : polygons) {
        builder.appendPrimitive(eGeoPrimitivePolygon, poly);
    }

    return builder.finish();
}

// A 3x3 grid of points, index = y * 3 + x, as four quads.
GeoDetail
makeGrid(const Vec3& centre)
{
    std::vector<Vec3> points;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) {
            points.push_back({ double(x), double(y), 0. });
        }
    }
    points[4] = centre;

    return makeDetail(points, { { 0, 1, 4, 3 }, { 1, 2, 5, 4 }, { 3, 4, 7, 6 }, { 4, 5, 8, 7 } });
}

// A latitude-longitude sphere with a pole point at each end; every point is at radius 1 plus noise.
GeoDetail
makeNoisySphere(double noise)
{
    const int rings = 12;
    const int segments = 24;
    std::mt19937 random(7);
    std::uniform_real_distribution<double> jitter(-noise, noise);
    std::vector<Vec3> points;
    const auto add = [&](double x, double y, double z) {
        const double radius = 1. + jitter(random);
        points.push_back({ x * radius, y * radius, z * radius });
    };
    add(0., 0., 1.);
    for (int r = 1; r < rings; ++r) {
        const double theta = std::numbers::pi * double(r) / double(rings);
        for (int s = 0; s < segments; ++s) {
            const double phi = 2. * std::numbers::pi * double(s) / double(segments);
            add(std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta));
        }
    }
    add(0., 0., -1.);
    const GeoOffset south = GeoOffset(points.size()) - 1;
    const auto ring = [&](int r, int s) {
        return GeoOffset(1 + (r - 1) * segments + (s % segments));
    };
    std::vector<Poly> polygons;
    for (int s = 0; s < segments; ++s) {
        polygons.push_back({ 0, ring(1, s), ring(1, s + 1) });
        polygons.push_back({ south, ring(rings - 1, s + 1), ring(rings - 1, s) });
        for (int r = 1; r < rings - 1; ++r) {
            polygons.push_back({ ring(r, s), ring(r + 1, s), ring(r + 1, s + 1), ring(r, s + 1) });
        }
    }

    return makeDetail(points, polygons);
}

double
radiusOf(const GeoDetail& d,
         GeoOffset point)
{
    const Vec3 p = d.pointPosition(point);

    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

void
radiusStats(const GeoDetail& d,
            double* mean,
            double* variance)
{
    double sum = 0.;
    double sumSquares = 0.;
    double count = 0.;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const double r = radiusOf(d, point);
        sum += r;
        sumSquares += r * r;
        count += 1.;
    });
    *mean = sum / count;
    *variance = sumSquares / count - *mean * *mean;
}

GeoDetail
smoothed(const GeoDetail& input,
         const GeoSmoothParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoSmooth::smooth(builder, params, &error)) << error;

    return builder.finish();
}

GeoDetail
peaked(const GeoDetail& input,
       const GeoPeakParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoPeak::peak(builder, params, &error)) << error;

    return builder.finish();
}

GeoAttributeDesc
floatDesc(const std::string& name,
          int tuple,
          GeoTypeInfoEnum typeInfo = eGeoTypeInfoNone)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = tuple;
    desc.typeInfo = typeInfo;

    return desc;
}
} // namespace

TEST(GeoSmoothTest, TaubinReducesTheRadiusVarianceOfANoisySphereWithoutShrinkingIt)
{
    const GeoDetail input = makeNoisySphere(0.05);
    double meanBefore = 0.;
    double varianceBefore = 0.;
    radiusStats(input, &meanBefore, &varianceBefore);

    GeoSmoothParams p;
    p.method = eGeoSmoothMethodTaubin;
    p.strength = 0.5;
    p.mu = -0.53;
    p.iterations = 10;
    const GeoDetail out = smoothed(input, p);

    double meanAfter = 0.;
    double varianceAfter = 0.;
    radiusStats(out, &meanAfter, &varianceAfter);
    EXPECT_LT(varianceAfter, 0.5 * varianceBefore);
    EXPECT_GT(meanAfter, 0.99 * meanBefore);
}

TEST(GeoSmoothTest, LaplacianShrinksMoreThanTaubin)
{
    const GeoDetail input = makeNoisySphere(0.05);
    GeoSmoothParams p;
    p.iterations = 10;
    p.method = eGeoSmoothMethodLaplacian;
    double laplacianMean = 0.;
    double laplacianVariance = 0.;
    radiusStats(smoothed(input, p), &laplacianMean, &laplacianVariance);
    p.method = eGeoSmoothMethodTaubin;
    double taubinMean = 0.;
    double taubinVariance = 0.;
    radiusStats(smoothed(input, p), &taubinMean, &taubinVariance);
    EXPECT_LT(laplacianMean, taubinMean);
}

TEST(GeoSmoothTest, PointsOutsideTheGroupDoNotMove)
{
    const GeoDetail input = makeNoisySphere(0.05);
    GeoSmoothParams p;
    p.group = "0-9";
    p.iterations = 5;
    const GeoDetail out = smoothed(input, p);

    bool anyMoved = false;
    input.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const Vec3 before = input.pointPosition(point);
        const Vec3 after = out.pointPosition(point);
        if (point < 10) {
            anyMoved = anyMoved || std::abs(before[0] - after[0]) + std::abs(before[1] - after[1]) + std::abs(before[2] - after[2]) > 1e-6;
        } else {
            EXPECT_EQ(before, after) << "point " << point;
        }
    });
    EXPECT_TRUE(anyMoved);
}

TEST(GeoSmoothTest, LaplacianWithFullStrengthPutsAnInteriorPointAtTheNeighbourAverage)
{
    GeoSmoothParams p;
    p.method = eGeoSmoothMethodLaplacian;
    p.strength = 1.;
    p.iterations = 1;
    const GeoDetail out = smoothed(makeGrid({ 1.3, 0.9, 0.5 }), p);
    const Vec3 centre = out.pointPosition(4);
    EXPECT_NEAR(1., centre[0], 1e-6);
    EXPECT_NEAR(1., centre[1], 1e-6);
    EXPECT_NEAR(0., centre[2], 1e-6);
    const Vec3 corner = out.pointPosition(0);
    EXPECT_NEAR(0.5, corner[0], 1e-6);
    EXPECT_NEAR(0.5, corner[1], 1e-6);
}

TEST(GeoSmoothTest, LockBoundaryKeepsTheOpenEdgePointsFixed)
{
    GeoSmoothParams p;
    p.method = eGeoSmoothMethodLaplacian;
    p.strength = 1.;
    p.iterations = 3;
    p.lockBoundary = true;
    const GeoDetail input = makeGrid({ 1.3, 0.9, 0.5 });
    const GeoDetail out = smoothed(input, p);
    for (GeoOffset point = 0; point < 9; ++point) {
        if (point != 4) {
            EXPECT_EQ(input.pointPosition(point), out.pointPosition(point)) << "point " << point;
        }
    }
    EXPECT_NEAR(1., out.pointPosition(4)[0], 1e-6);
}

TEST(GeoSmoothTest, LockBoundaryLeavesTheSeamOfALoopingPolylineFree)
{
    GeoDetailBuilder builder;
    addPoints(builder, { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 1., 0. }, { 0., 1., 0. } });
    builder.appendPrimitive(eGeoPrimitivePolyline, std::vector<GeoOffset> { 0, 1, 2, 3, 0 });
    GeoSmoothParams p;
    p.method = eGeoSmoothMethodLaplacian;
    p.strength = 1.;
    p.iterations = 1;
    p.lockBoundary = true;
    const GeoDetail out = smoothed(builder.finish(), p);
    const Vec3 seam = out.pointPosition(0);
    EXPECT_NEAR(0.5, seam[0], 1e-6);
    EXPECT_NEAR(0.5, seam[1], 1e-6);
}

TEST(GeoSmoothTest, SmoothsAnotherFloatAttribute)
{
    GeoDetailBuilder builder(makeGrid({ 1., 1., 0. }));
    GeoAttribute& h = builder.addAttribute(eGeoAttribClassPoint, floatDesc("h", 1));
    h.set<float>(4, 1.f, 0);
    GeoSmoothParams p;
    p.attribute = "h";
    p.method = eGeoSmoothMethodLaplacian;
    p.strength = 1.;
    p.iterations = 1;
    p.lockBoundary = true;
    const GeoDetail out = smoothed(builder.finish(), p);
    EXPECT_NEAR(0., out.findAttribute(eGeoAttribClassPoint, "h")->get<float>(4, 0), 1e-6);
    EXPECT_EQ(Vec3({ 1., 1., 0. }), out.pointPosition(4));
}

TEST(GeoSmoothTest, MissingAttributeFails)
{
    GeoDetailBuilder builder(makeGrid({ 1., 1., 0. }));
    GeoSmoothParams p;
    p.attribute = "nope";
    std::string error;
    EXPECT_FALSE(GeoSmooth::smooth(builder, p, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoPeakTest, MovesAUnitSphereToRadiusTwoAlongItsNormals)
{
    GeoDetailBuilder builder;
    std::vector<Vec3> points;
    const int count = 200;
    for (int i = 0; i < count; ++i) {
        const double z = 1. - 2. * (double(i) + 0.5) / double(count);
        const double r = std::sqrt(1. - z * z);
        const double phi = double(i) * 2.399963229728653;
        points.push_back({ r * std::cos(phi), r * std::sin(phi), z });
    }
    addPoints(builder, points);
    GeoAttribute& normals = builder.addAttribute(eGeoAttribClassPoint, floatDesc("N", 3, eGeoTypeInfoNormal));
    for (std::size_t i = 0; i < points.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            normals.set<float>(i, float(points[i][std::size_t(c)]), c);
        }
    }
    GeoPeakParams p;
    p.distance = 1.;
    p.updateNormals = false;
    const GeoDetail out = peaked(builder.finish(), p);
    out.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        EXPECT_NEAR(2., radiusOf(out, point), 1e-5);
    });
}

TEST(GeoPeakTest, ComputedNormalsMoveThePointsAndAreNotAddedToTheOutput)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 1, 2 } });
    GeoPeakParams p;
    p.distance = 0.5;
    const GeoDetail out = peaked(input, p);
    for (GeoOffset point = 0; point < 3; ++point) {
        EXPECT_NEAR(input.pointPosition(point)[0], out.pointPosition(point)[0], 1e-6);
        EXPECT_NEAR(0.5, out.pointPosition(point)[2], 1e-6);
    }
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "N"));
}

TEST(GeoPeakTest, GroupLimitsTheMovedPoints)
{
    const GeoDetail input = makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 1, 2 } });
    GeoPeakParams p;
    p.distance = 1.;
    p.group = "0";
    const GeoDetail out = peaked(input, p);
    EXPECT_NEAR(1., out.pointPosition(0)[2], 1e-6);
    EXPECT_NEAR(0., out.pointPosition(1)[2], 1e-6);
    EXPECT_NEAR(0., out.pointPosition(2)[2], 1e-6);
}

TEST(GeoPeakTest, UpdateNormalsRecomputesAnExistingPointN)
{
    GeoDetailBuilder builder(makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 1, 2 } }));
    GeoAttribute& normals = builder.addAttribute(eGeoAttribClassPoint, floatDesc("N", 3, eGeoTypeInfoNormal));
    for (std::size_t i = 0; i < 3; ++i) {
        normals.set<float>(i, -5.f, 2);
    }
    GeoPeakParams p;
    p.distance = 1.;
    p.updateNormals = true;
    const GeoDetail out = peaked(builder.finish(), p);
    EXPECT_NEAR(-1., out.pointPosition(0)[2], 1e-6);
    const GeoAttribute* n = out.findAttribute(eGeoAttribClassPoint, "N");
    ASSERT_NE(nullptr, n);
    EXPECT_NEAR(1., n->get<float>(0, 2), 1e-6);

    GeoPeakParams keep = p;
    keep.updateNormals = false;
    GeoDetailBuilder again(makeDetail({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 1, 2 } }));
    GeoAttribute& stale = again.addAttribute(eGeoAttribClassPoint, floatDesc("N", 3, eGeoTypeInfoNormal));
    for (std::size_t i = 0; i < 3; ++i) {
        stale.set<float>(i, -5.f, 2);
    }
    const GeoDetail untouched = peaked(again.finish(), keep);
    EXPECT_NEAR(-5., untouched.findAttribute(eGeoAttribClassPoint, "N")->get<float>(0, 2), 1e-6);
}
