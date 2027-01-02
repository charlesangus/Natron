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
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribInterpolate.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribInterpolate::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribInterpolate produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

// cells x cells unit quads in the XZ plane at y = 0.
GeoDetail
quadGrid(int cells)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            b.setPointPosition(first + j * (cells + 1) + i, i, 0., j);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + cells + 1, p + cells + 2, p + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

// A triangle and a convex pentagon side by side.
GeoDetail
triangleAndPentagon()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(8);
    const Vec3 p[8] = { { 0., 0., 0. }, { 1., 0., 0. }, { 0., 0., 1. }, { 2., 0., 0. }, { 3., 0., 0. }, { 3.4, 0., 1. }, { 2.5, 0., 1.8 }, { 1.6, 0., 1. } };
    for (int i = 0; i < 8; ++i) {
        b.setPointPosition(first + i, p[i][0], p[i][1], p[i][2]);
    }
    const GeoOffset triangle[3] = { first, first + 1, first + 2 };
    b.appendPrimitive(eGeoPrimitivePolygon, triangle);
    const GeoOffset pentagon[5] = { first + 3, first + 4, first + 5, first + 6, first + 7 };
    b.appendPrimitive(eGeoPrimitivePolygon, pentagon);

    return b.finish();
}

GeoDetail
scatterWithPrimUVW(const GeoDetail& input,
                   int count)
{
    GeoScatterParams params;
    params.relaxPoints = false;
    params.forceTotalCount = true;
    params.totalCount = count;
    params.usePrimNumAttribute = true;
    params.usePrimUVWAttribute = true;
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(scatterGeometry(input, params, nullptr, out, &error)) << error;

    return out.finish();
}

template <typename F>
GeoDetail
deformed(const GeoDetail& input,
         F map)
{
    GeoDetailBuilder b(input);
    std::vector<GeoOffset> points;
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });
    for (GeoOffset p : points) {
        const Vec3 q = map(b.detail().pointPosition(p));
        b.setPointPosition(p, q[0], q[1], q[2]);
    }

    return b.finish();
}

Vec3
affine(const Vec3& p)
{
    return { 1.5 * p[0] - 0.3 * p[2] + 2., 0.4 * p[0] + 0.7 * p[1] + 0.2 * p[2] - 1., 0.25 * p[0] + 1.2 * p[2] + 0.5 };
}

double
distanceToTriangle(const Vec3& p,
                   const Vec3& a,
                   const Vec3& b,
                   const Vec3& c)
{
    auto sub = [](const Vec3& x, const Vec3& y) { return Vec3 { x[0] - y[0], x[1] - y[1], x[2] - y[2] }; };
    auto dot = [](const Vec3& x, const Vec3& y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
    const Vec3 ab = sub(b, a);
    const Vec3 ac = sub(c, a);
    const Vec3 n = { ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0] };
    const double area2 = std::sqrt(dot(n, n));
    const Vec3 ap = sub(p, a);
    const double height = std::abs(dot(ap, n)) / area2;
    const Vec3 q = { p[0] - n[0] * dot(ap, n) / (area2 * area2), p[1] - n[1] * dot(ap, n) / (area2 * area2), p[2] - n[2] * dot(ap, n) / (area2 * area2) };
    auto edgeSide = [&](const Vec3& u, const Vec3& v) {
        const Vec3 e = sub(v, u);
        const Vec3 w = sub(q, u);
        const Vec3 x = { e[1] * w[2] - e[2] * w[1], e[2] * w[0] - e[0] * w[2], e[0] * w[1] - e[1] * w[0] };
        return dot(x, n);
    };
    const double tolerance = -1e-6 * area2;
    if ((edgeSide(a, b) >= tolerance) && (edgeSide(b, c) >= tolerance) && (edgeSide(c, a) >= tolerance)) {
        return height;
    }

    return std::numeric_limits<double>::infinity();
}

double
distanceToSurface(const GeoDetail& surface,
                  const Vec3& p)
{
    double best = std::numeric_limits<double>::infinity();
    surface.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const GeoVertexRange range = surface.primitiveVertices(prim);
        const Vec3 a = surface.pointPosition(surface.vertexPoint(range.start));
        for (GeoOffset k = 1; k + 1 < range.count; ++k) {
            const Vec3 b = surface.pointPosition(surface.vertexPoint(range.start + k));
            const Vec3 c = surface.pointPosition(surface.vertexPoint(range.start + k + 1));
            best = std::min(best, distanceToTriangle(p, a, b, c));
        }
    });

    return best;
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// Three points on the X axis with a float "value" of 10, 20 and 30 and a primitive through each
// pair, the primitives holding "level" 1 and 3 and their vertices "tag" of 100 + vertex number.
GeoDetail
weightSource()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(first + i, i, 0., 0.);
    }
    const GeoOffset a[2] = { first, first + 1 };
    const GeoOffset c[2] = { first + 1, first + 2 };
    const GeoOffset p0 = b.appendPrimitive(eGeoPrimitivePolyline, a);
    const GeoOffset p1 = b.appendPrimitive(eGeoPrimitivePolyline, c);
    GeoAttribute& value = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "value", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    for (int i = 0; i < 3; ++i) {
        value.set<float>((std::size_t)(first + i), 10.f * (float)(i + 1));
    }
    GeoAttribute& level = b.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { "level", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    level.set<float>((std::size_t)p0, 1.f);
    level.set<float>((std::size_t)p1, 3.f);
    GeoAttribute& tag = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "tag", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    for (int v = 0; v < 4; ++v) {
        tag.set<float>((std::size_t)v, 100.f + (float)v);
    }
    b.addGroup(eGeoAttribClassPoint, "far").add(first + 2);

    return b.finish();
}

// One point carrying number and weight arrays.
GeoDetail
weightedPoint(const std::vector<std::int32_t>& numbers,
              const std::vector<float>& weights)
{
    GeoDetailBuilder b;
    const GeoOffset p = b.appendPoints(1);
    b.setPointPosition(p, 0., 5., 0.);
    GeoAttribute& n = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "nums", eGeoStorageInt32, 1, eGeoTypeInfoNone, true });
    n.setArray<std::int32_t>((std::size_t)p, numbers);
    GeoAttribute& w = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "weights", eGeoStorageFloat32, 1, eGeoTypeInfoNone, true });
    w.setArray<float>((std::size_t)p, weights);

    return b.finish();
}

GeoAttribInterpolateParams
arrayParams(GeoAttribInterpolateByEnum by)
{
    GeoAttribInterpolateParams params;
    params.interpolateBy = by;
    params.elementNumbersAttribute = "nums";
    params.weightsAttribute = "weights";

    return params;
}

GeoDetail
interpolate(GeoDetail destination,
            const GeoDetail& source,
            const GeoAttribInterpolateParams& params,
            std::string* warning = nullptr)
{
    GeoDetailBuilder b(std::move(destination));
    std::string error;
    std::string localWarning;
    EXPECT_TRUE(geoAttribInterpolate(b, source, params, &error, warning ? warning : &localWarning)) << error;

    return b.finish();
}

float
floatAt(const GeoDetail& d,
        GeoAttribClassEnum cls,
        const char* name,
        GeoOffset offset = 0)
{
    const GeoAttribute* a = d.findAttribute(cls, name);
    EXPECT_NE(nullptr, a) << name;

    return a ? a->get<float>((std::size_t)offset) : 0.f;
}
} // anonymous namespace

TEST(GeoAttribInterpolate, ScatteredPointsFollowAnAffineDeformationOfAQuadGrid)
{
    const GeoDetail grid = quadGrid(4);
    const GeoDetail points = scatterWithPrimUVW(grid, 300);
    const GeoDetail moved = deformed(grid, affine);
    const GeoDetail out = interpolate(points, moved, GeoAttribInterpolateParams());

    int checked = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_LE(distance(out.pointPosition(p), affine(points.pointPosition(p))), 1e-6);
        ++checked;
    });
    EXPECT_EQ(300, checked);
}

TEST(GeoAttribInterpolate, ScatteredPointsStayOnTrianglesAndPolygonsUnderABend)
{
    const GeoDetail source = triangleAndPentagon();
    const GeoDetail points = scatterWithPrimUVW(source, 200);
    const GeoDetail bent = deformed(source, [](const Vec3& p) { return Vec3 { p[0], 0.3 * p[0] * p[0] - 0.2 * p[2] * p[2], p[2] }; });
    const GeoDetail out = interpolate(points, bent, GeoAttribInterpolateParams());

    int checked = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_LE(distanceToSurface(bent, out.pointPosition(p)), 1e-6);
        ++checked;
    });
    EXPECT_EQ(200, checked);
}

TEST(GeoAttribInterpolate, UndeformedSourceLeavesScatteredPointsInPlace)
{
    const GeoDetail source = triangleAndPentagon();
    const GeoDetail points = scatterWithPrimUVW(source, 100);
    const GeoDetail out = interpolate(points, source, GeoAttribInterpolateParams());
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_LE(distance(out.pointPosition(p), points.pointPosition(p)), 1e-6);
    });
}

TEST(GeoAttribInterpolate, CurveUIsTheFractionOfTheParameterRange)
{
    const GeoDetail source = weightSource();
    GeoDetailBuilder b;
    const GeoOffset p = b.appendPoints(1);
    b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "sourceprim", eGeoStorageInt32, 1, eGeoTypeInfoNone, false }).set<std::int32_t>((std::size_t)p, 1);
    const float uvw[3] = { 0.25f, 0.f, 0.f };
    b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "sourceprimuv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false }).setTuple<float>((std::size_t)p, uvw);
    const GeoDetail out = interpolate(b.finish(), source, GeoAttribInterpolateParams());

    EXPECT_NEAR(1.25, out.pointPosition(p)[0], 1e-9);
    EXPECT_NEAR(22.5f, floatAt(out, eGeoAttribClassPoint, "value", p), 1e-5);
    EXPECT_NEAR(3.f, floatAt(out, eGeoAttribClassPoint, "level", p), 1e-6);
    EXPECT_NEAR(102.25f, floatAt(out, eGeoAttribClassPoint, "tag", p), 1e-4);
}

TEST(GeoAttribInterpolate, PointNumbersAndWeightsBlendPointAttributes)
{
    const GeoDetail out = interpolate(weightedPoint({ 0, 2 }, { 0.25f, 0.75f }), weightSource(), arrayParams(eGeoAttribInterpolateByPointWeights));

    EXPECT_NEAR(1.5, out.pointPosition(0)[0], 1e-6);
    EXPECT_NEAR(0., out.pointPosition(0)[1], 1e-9);
    EXPECT_NEAR(25.f, floatAt(out, eGeoAttribClassPoint, "value"), 1e-5);
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "level"));
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "tag"));
}

TEST(GeoAttribInterpolate, VertexNumbersAndWeightsReadTheVerticesTheirPointsAndPrimitives)
{
    const GeoDetail out = interpolate(weightedPoint({ 1, 2 }, { 0.5f, 0.5f }), weightSource(), arrayParams(eGeoAttribInterpolateByVertexWeights));

    // Vertices 1 and 2 are both on point 1, one on each primitive.
    EXPECT_NEAR(1., out.pointPosition(0)[0], 1e-6);
    EXPECT_NEAR(101.5f, floatAt(out, eGeoAttribClassPoint, "tag"), 1e-4);
    EXPECT_NEAR(20.f, floatAt(out, eGeoAttribClassPoint, "value"), 1e-5);
    EXPECT_NEAR(2.f, floatAt(out, eGeoAttribClassPoint, "level"), 1e-6);
}

TEST(GeoAttribInterpolate, PrimitiveNumbersAndWeightsBlendPrimitiveAttributesOnly)
{
    const GeoDetail out = interpolate(weightedPoint({ 0, 1 }, { 0.75f, 0.25f }), weightSource(), arrayParams(eGeoAttribInterpolateByPrimitiveWeights));

    EXPECT_NEAR(1.5f, floatAt(out, eGeoAttribClassPoint, "level"), 1e-6);
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "value"));
    EXPECT_NEAR(5., out.pointPosition(0)[1], 1e-9);
}

TEST(GeoAttribInterpolate, NormalizeWithThresholdAndBlendMixesWithTheExistingValue)
{
    GeoAttribInterpolateParams params = arrayParams(eGeoAttribInterpolateByPointWeights);
    params.normalizeWeights = true;
    const GeoDetail half = interpolate(weightedPoint({ 0, 2 }, { 0.25f, 0.25f }), weightSource(), params);
    // Normalized the target is (1, 0, 0); a total of 0.5 against a threshold of 1 moves halfway.
    EXPECT_NEAR(0.5, half.pointPosition(0)[0], 1e-6);
    EXPECT_NEAR(2.5, half.pointPosition(0)[1], 1e-6);

    params.blend = 0.5;
    const GeoDetail quarter = interpolate(weightedPoint({ 0, 2 }, { 1.f, 1.f }), weightSource(), params);
    EXPECT_NEAR(0.5, quarter.pointPosition(0)[0], 1e-6);
    EXPECT_NEAR(2.5, quarter.pointPosition(0)[1], 1e-6);
}

TEST(GeoAttribInterpolate, PreScaleMultipliesTheWeights)
{
    GeoAttribInterpolateParams params = arrayParams(eGeoAttribInterpolateByPointWeights);
    params.preScale = 2.;
    const GeoDetail out = interpolate(weightedPoint({ 1 }, { 0.5f }), weightSource(), params);
    EXPECT_NEAR(20.f, floatAt(out, eGeoAttribClassPoint, "value"), 1e-5);
}

TEST(GeoAttribInterpolate, ComputedPointWeightsGiveTheSameResultFedBack)
{
    const GeoDetail grid = quadGrid(3);
    const GeoDetail points = scatterWithPrimUVW(grid, 50);
    const GeoDetail moved = deformed(grid, affine);
    GeoAttribInterpolateParams params;
    params.computeWeights = eGeoAttribInterpolateComputePointNumbers;
    const GeoDetail direct = interpolate(points, moved, params);

    GeoAttribInterpolateParams back = params;
    back.interpolateBy = eGeoAttribInterpolateByPointWeights;
    back.elementNumbersAttribute = params.computedNumbersAttribute;
    back.weightsAttribute = params.computedWeightsAttribute;
    back.computeWeights = eGeoAttribInterpolateComputeNone;
    const GeoDetail again = interpolate(direct, moved, back);
    const GeoAttribute* numbers = direct.findAttribute(eGeoAttribClassPoint, params.computedNumbersAttribute);
    ASSERT_NE(nullptr, numbers);
    ASSERT_TRUE(numbers->isArray());
    direct.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_EQ(4u, numbers->arrayLength((std::size_t)p));
        // The computed weights are stored as float.
        EXPECT_LE(distance(direct.pointPosition(p), again.pointPosition(p)), 1e-5);
    });
}

TEST(GeoAttribInterpolate, OutOfRangeNumbersLeaveElementsUnchangedWithAWarning)
{
    std::string warning;
    const GeoDetail out = interpolate(weightedPoint({ 0, 7 }, { 0.5f, 0.5f }), weightSource(), arrayParams(eGeoAttribInterpolateByPointWeights), &warning);
    EXPECT_NEAR(5., out.pointPosition(0)[1], 1e-9);
    EXPECT_NE(std::string::npos, warning.find("1 elements")) << warning;
}

TEST(GeoAttribInterpolate, MissingWeightsAttributeLeavesElementsUnchangedWithAWarning)
{
    GeoAttribInterpolateParams params = arrayParams(eGeoAttribInterpolateByPointWeights);
    params.weightsAttribute = "absent";
    std::string warning;
    const GeoDetail out = interpolate(weightedPoint({ 0 }, { 1.f }), weightSource(), params, &warning);
    EXPECT_NEAR(5., out.pointPosition(0)[1], 1e-9);
    EXPECT_NE(std::string::npos, warning.find("absent")) << warning;
}

TEST(GeoAttribInterpolate, MismatchedArraysLeaveElementsUnchangedWithAWarning)
{
    std::string warning;
    const GeoDetail out = interpolate(weightedPoint({ 0, 1 }, { 1.f }), weightSource(), arrayParams(eGeoAttribInterpolateByPointWeights), &warning);
    EXPECT_NEAR(5., out.pointPosition(0)[1], 1e-9);
    EXPECT_NE(std::string::npos, warning.find("differ in length")) << warning;
}

TEST(GeoAttribInterpolate, ArrayNumbersInPrimitiveUVWModeAreAnError)
{
    GeoAttribInterpolateParams params;
    params.elementNumbersAttribute = "nums";
    params.weightsAttribute = "weights";
    GeoDetailBuilder b(weightedPoint({ 0 }, { 1.f }));
    std::string error;
    EXPECT_FALSE(geoAttribInterpolate(b, weightSource(), params, &error, nullptr));
    EXPECT_NE(std::string::npos, error.find("nums")) << error;
}

TEST(GeoAttribInterpolate, MatchGroupsTakesMembershipFromMostOfTheWeight)
{
    GeoAttribInterpolateParams params = arrayParams(eGeoAttribInterpolateByPointWeights);
    params.matchGroups = true;
    const GeoDetail in = interpolate(weightedPoint({ 0, 2 }, { 0.25f, 0.75f }), weightSource(), params);
    const GeoElementGroup* far = in.findGroup(eGeoAttribClassPoint, "far");
    ASSERT_NE(nullptr, far);
    EXPECT_TRUE(far->contains(0));

    const GeoDetail out = interpolate(weightedPoint({ 0, 2 }, { 0.75f, 0.25f }), weightSource(), params);
    far = out.findGroup(eGeoAttribClassPoint, "far");
    ASSERT_NE(nullptr, far);
    EXPECT_FALSE(far->contains(0));
}

TEST(GeoAttribInterpolate, DetailAttributesAreScaledByTheTotalWeight)
{
    GeoDetailBuilder source(weightSource());
    source.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { "scale", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false }).set<float>(0, 4.f);
    GeoAttribInterpolateParams params = arrayParams(eGeoAttribInterpolateByPointWeights);
    params.detailAttributes = "scale";
    const GeoDetail out = interpolate(weightedPoint({ 0, 1 }, { 0.25f, 0.5f }), source.finish(), params);
    EXPECT_NEAR(3.f, floatAt(out, eGeoAttribClassPoint, "scale"), 1e-6);
}
