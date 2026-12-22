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
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"

NATRON_NAMESPACE_USING

static_assert(GeoTransform::kNodeSpec.outputKind == eDataKindGeometry, "GeoTransform produces geometry");

namespace {
GeoDetail
shape(GeoShapeEnum which)
{
    GeoShapeParams p;
    p.shape = which;
    p.sphereRows = 8;
    p.sphereColumns = 8;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

GeoDetail
transformed(const GeoDetail& input,
            const GeoTransformParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoTransform::apply(builder, params, &error)) << error;

    return builder.finish();
}

std::array<double, 3>
vertexN(const GeoDetail& d,
        GeoOffset v)
{
    const GeoAttribute* n = d.findAttribute(eGeoAttribClassVertex, "N");
    if (!n) {
        ADD_FAILURE() << "no vertex N";

        return { 0., 0., 0. };
    }

    return { n->get<float>(std::size_t(v), 0), n->get<float>(std::size_t(v), 1), n->get<float>(std::size_t(v), 2) };
}
} // namespace

TEST(GeoTransformTest, PointsMoveAndUntypedPagesStayShared)
{
    const GeoDetail input = shape(eGeoShapeCube);
    GeoTransformParams params;
    params.translate = { 1., 2., 3. };
    const GeoDetail out = transformed(input, params);

    ASSERT_EQ(input.pointCount(), out.pointCount());
    input.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::array<double, 3> a = input.pointPosition(p);
        const std::array<double, 3> b = out.pointPosition(p);
        EXPECT_NEAR(a[0] + 1., b[0], 1e-6);
        EXPECT_NEAR(a[1] + 2., b[1], 1e-6);
        EXPECT_NEAR(a[2] + 3., b[2], 1e-6);
    });

    const GeoAttribute* uvIn = input.findAttribute(eGeoAttribClassVertex, "uv");
    const GeoAttribute* uvOut = out.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_NE(nullptr, uvIn);
    ASSERT_NE(nullptr, uvOut);
    ASSERT_EQ(uvIn->pageCount(), uvOut->pageCount());
    for (std::size_t i = 0; i < uvIn->pageCount(); ++i) {
        EXPECT_EQ(uvIn->values().page(i).get(), uvOut->values().page(i).get()) << "page " << i;
    }
    input.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        EXPECT_EQ(vertexN(input, v), vertexN(out, v)) << "translation leaves normals alone";
    });
}

TEST(GeoTransformTest, NormalsStayUnitAndPerpendicularUnderNonUniformScale)
{
    const GeoDetail input = shape(eGeoShapeSphere);
    GeoTransformParams params;
    params.scale = { 2., 1., 0.5 };
    const GeoDetail out = transformed(input, params);

    input.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const std::array<double, 3> n = vertexN(input, v);
        std::array<double, 3> expected = { n[0] / 2., n[1], n[2] / 0.5 };
        const double len = std::sqrt(expected[0] * expected[0] + expected[1] * expected[1] + expected[2] * expected[2]);
        ASSERT_GT(len, 0.);
        const std::array<double, 3> got = vertexN(out, v);
        EXPECT_NEAR(1., std::sqrt(got[0] * got[0] + got[1] * got[1] + got[2] * got[2]), 1e-5);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[c] / len, got[c], 1e-5);
        }
    });
}

TEST(GeoTransformTest, PrimitiveGroupMovesOnlyItsPoints)
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    p.gridRows = 2;
    p.gridColumns = 2;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    const GeoDetail input = builder.finish();

    GeoTransformParams params;
    params.group = "0";
    params.translate = { 0., 1., 0. };
    const GeoDetail out = transformed(input, params);

    const GeoVertexRange moved = input.primitiveVertices(0);
    std::vector<char> inPrim(std::size_t(input.pointMap().offsetSize()), 0);
    for (GeoOffset v = moved.start; v < moved.start + moved.count; ++v) {
        inPrim[std::size_t(input.vertexPoint(v))] = 1;
    }
    input.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset pt) {
        EXPECT_NEAR(input.pointPosition(pt)[1] + (inPrim[std::size_t(pt)] ? 1. : 0.), out.pointPosition(pt)[1], 1e-9);
    });
}

TEST(GeoTransformTest, PackedTransformIsMultipliedAndBoundsMove)
{
    const GeoDetailConstPtr inner = std::make_shared<const GeoDetail>(shape(eGeoShapeCube));
    GeoMatrix4 place = geoMatrixIdentity();
    place[3] = 5.;
    GeoDetailBuilder builder;
    const GeoOffset pivot = builder.appendPoints(1);
    builder.setPointPosition(pivot, 5., 0., 0.);
    const GeoOffset prim = geoAppendPackedGeometry(builder, pivot, inner, place);
    const GeoDetail input = builder.finish();

    GeoTransformParams params;
    params.translate = { 1., 2., 3. };
    params.rotate = { 0., 90., 0. };
    params.uniformScale = 2.;
    const std::optional<GeoMatrix4> m = GeoTransform::matrix(params);
    ASSERT_TRUE(m.has_value());
    const GeoDetail out = transformed(input, params);

    const GeoMatrix4 expected = geoMatrixMultiply(*m, place);
    const GeoMatrix4 got = geoPackedTransform(out, prim);
    for (int i = 0; i < 16; ++i) {
        EXPECT_NEAR(expected[i], got[i], 1e-9) << "element " << i;
    }
    const GeoBounds before = geoPackedWorldBounds(input, prim);
    const GeoBounds after = geoPackedWorldBounds(out, prim);
    const GeoBounds moved = geoTransformBounds(*m, before);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(moved.min[c], after.min[c], 1e-9);
        EXPECT_NEAR(moved.max[c], after.max[c], 1e-9);
    }
    const std::array<double, 3> pivotOut = out.pointPosition(pivot);
    const std::array<double, 3> pivotExpected = geoTransformPoint(*m, { 5., 0., 0. });
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(pivotExpected[c], pivotOut[c], 1e-6);
    }
}

TEST(GeoTransformTest, AnEdgeGroupMovesExactlyTheEdgesPoints)
{
    const GeoDetail input = shape(eGeoShapeCube);
    for (std::optional<GeoSelectionClassEnum> type : { std::optional<GeoSelectionClassEnum>(eGeoSelectionClassEdges), std::optional<GeoSelectionClassEnum>() }) {
        GeoTransformParams params;
        params.group = "p0-1 p2-3";
        params.groupType = type;
        params.translate = { 5., 0., 0. };
        const GeoDetail out = transformed(input, params);
        const GeoOffset selected[] = { input.pointMap().offsetFromIndex(0), input.pointMap().offsetFromIndex(1), input.pointMap().offsetFromIndex(2), input.pointMap().offsetFromIndex(3) };
        input.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
            const bool moved = std::find(std::begin(selected), std::end(selected), p) != std::end(selected);
            EXPECT_NEAR(input.pointPosition(p)[0] + (moved ? 5. : 0.), out.pointPosition(p)[0], 1e-6) << "point " << p;
        });
    }
}

TEST(GeoTransformTest, GuessWithAnEmptyGroupTransformsEverything)
{
    const GeoDetail input = shape(eGeoShapeCube);
    GeoTransformParams params;
    params.groupType = std::nullopt;
    params.translate = { 0., 1., 0. };
    const GeoDetail out = transformed(input, params);
    input.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        EXPECT_NEAR(input.pointPosition(p)[1] + 1., out.pointPosition(p)[1], 1e-6);
    });
}

TEST(GeoTransformTest, GuessWithMixedClassesFailsNamingTheTerms)
{
    GeoDetailBuilder source { shape(eGeoShapeCube) };
    source.addGroup(eGeoAttribClassPrimitive, "top").add(source.detail().primitiveMap().offsetFromIndex(0));
    const GeoDetail input = source.finish();
    GeoTransformParams params;
    params.group = "p0-1 top";
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_FALSE(GeoTransform::apply(builder, params, &error));
    EXPECT_NE(std::string::npos, error.find("p0-1"));
    EXPECT_NE(std::string::npos, error.find("top"));
}

namespace {
constexpr GeoIndex kHeavyPointCount = 200000;

// Every seventh point is deleted so the transform also meets offsets that are no longer live.
GeoDetail
heavyCloud()
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(kHeavyPointCount);
    GeoAttribute& n = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
    GeoAttribute& v = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "v", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false });
    GeoElementGroup& group = builder.addGroup(eGeoAttribClassPoint, "every3");
    std::vector<GeoOffset> dead;
    for (GeoIndex i = 0; i < kHeavyPointCount; ++i) {
        const GeoOffset p = first + GeoOffset(i);
        const double t = double(i);
        builder.setPointPosition(p, 50. * std::sin(t * 1e-3), 20. * std::cos(t * 1.3e-3), t * 1e-4);
        const float nv[3] = { float(std::sin(t * 0.01)), float(0.5 + std::cos(t * 0.02)), 0.75f };
        const float vv[3] = { float(i % 13) - 6.f, 1.f, float(i % 7) * 0.5f };
        for (int c = 0; c < 3; ++c) {
            n.set<float>(std::size_t(p), nv[c], c);
            v.set<float>(std::size_t(p), vv[c], c);
        }
        if (i % 3 == 0) {
            group.add(p);
        }
        if (i % 7 == 3) {
            dead.push_back(p);
        }
    }
    builder.deletePoints(dead);

    return builder.finish();
}

GeoTransformParams
heavyParams()
{
    GeoTransformParams params;
    params.translate = { 1.5, -2., 0.25 };
    params.rotate = { 30., 45., -60. };
    params.scale = { 2., 0.5, 1.5 };
    params.pivot = { 0.3, 0.1, -0.2 };

    return params;
}

struct PointValues {
    std::vector<float> p;
    std::vector<float> n;
    std::vector<float> v;
};

// Every storage offset, live or not, so a test can tell which ones a transform touched.
PointValues
pointValues(const GeoDetail& d)
{
    PointValues out;
    const GeoAttribute* p = d.findAttribute(eGeoAttribClassPoint, GeoDetail::kPositionName);
    const GeoAttribute* n = d.findAttribute(eGeoAttribClassPoint, "N");
    const GeoAttribute* v = d.findAttribute(eGeoAttribClassPoint, "v");
    if (!p || !n || !v) {
        ADD_FAILURE() << "missing P, N or v";

        return out;
    }
    for (std::size_t o = 0; o < p->size(); ++o) {
        for (int c = 0; c < 3; ++c) {
            out.p.push_back(p->get<float>(o, c));
            out.n.push_back(n->get<float>(o, c));
            out.v.push_back(v->get<float>(o, c));
        }
    }

    return out;
}

std::array<double, 3>
linearTimes(const GeoMatrix4& m,
            const std::array<double, 3>& x,
            bool transposed)
{
    std::array<double, 3> out {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r] += (transposed ? m[c * 4 + r] : m[r * 4 + c]) * x[c];
        }
    }

    return out;
}

std::array<double, 3>
withLength(std::array<double, 3> x,
           double length)
{
    const double current = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    for (double& c : x) {
        c *= length / current;
    }

    return x;
}

double
length(const std::array<double, 3>& x)
{
    return std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
}

// Positions by the matrix, vectors by its linear part and normals by its inverse transpose, both
// keeping their length; elements outside @p moved and dead offsets keep their input values.
void
expectReferenceTransform(const GeoDetail& input,
                         const PointValues& before,
                         const PointValues& after,
                         const GeoMatrix4& m,
                         const std::vector<char>& moved)
{
    const std::optional<GeoMatrix4> inverse = geoMatrixInverse(m);
    ASSERT_TRUE(inverse.has_value());
    ASSERT_EQ(before.p.size(), after.p.size());
    std::size_t bad = 0;
    std::size_t firstBad = 0;
    const auto expectNear = [&](double expected, float got, std::size_t o) {
        if (!(std::abs(expected - double(got)) <= 1e-4 * std::max(1., std::abs(expected)))) {
            firstBad = bad++ ? firstBad : o;
        }
    };
    std::size_t movedCount = 0;
    for (std::size_t o = 0; o < before.p.size() / 3; ++o) {
        const std::size_t i = o * 3;
        if (!input.pointMap().isLive(GeoOffset(o)) || !moved[o]) {
            for (int c = 0; c < 3; ++c) {
                if (before.p[i + c] != after.p[i + c] || before.n[i + c] != after.n[i + c] || before.v[i + c] != after.v[i + c]) {
                    firstBad = bad++ ? firstBad : o;
                }
            }
            continue;
        }
        ++movedCount;
        const std::array<double, 3> p = geoTransformPoint(m, { before.p[i], before.p[i + 1], before.p[i + 2] });
        const std::array<double, 3> nIn = { before.n[i], before.n[i + 1], before.n[i + 2] };
        const std::array<double, 3> vIn = { before.v[i], before.v[i + 1], before.v[i + 2] };
        const std::array<double, 3> n = withLength(linearTimes(*inverse, nIn, true), length(nIn));
        const std::array<double, 3> v = withLength(linearTimes(m, vIn, false), length(vIn));
        for (int c = 0; c < 3; ++c) {
            expectNear(p[c], after.p[i + c], o);
            expectNear(n[c], after.n[i + c], o);
            expectNear(v[c], after.v[i + c], o);
        }
    }
    EXPECT_GT(movedCount, std::size_t(0));
    EXPECT_EQ(std::size_t(0), bad) << "first mismatch at point offset " << firstBad;
}
} // namespace

TEST(GeoTransformTest, HeavyDetailMatchesAReferenceTransformAndLeavesTheInputAlone)
{
    const GeoDetail input = heavyCloud();
    const PointValues before = pointValues(input);
    const GeoTransformParams params = heavyParams();
    const std::optional<GeoMatrix4> m = GeoTransform::matrix(params);
    ASSERT_TRUE(m.has_value());

    const GeoDetail everything = transformed(input, params);
    const std::vector<char> all(std::size_t(input.pointMap().offsetSize()), 1);
    expectReferenceTransform(input, before, pointValues(everything), *m, all);

    GeoTransformParams grouped = params;
    grouped.group = "every3";
    grouped.groupType = eGeoSelectionClassPoints;
    const GeoDetail some = transformed(input, grouped);
    std::vector<char> inGroup(all.size(), 0);
    for (std::size_t i = 0; i < inGroup.size(); ++i) {
        inGroup[i] = i % 3 == 0;
    }
    expectReferenceTransform(input, before, pointValues(some), *m, inGroup);

    // A pattern that selects every element goes through the selection masks and must agree bit
    // for bit with the blank group.
    GeoTransformParams star = params;
    star.group = "*";
    star.groupType = eGeoSelectionClassPoints;
    const PointValues viaMasks = pointValues(transformed(input, star));
    const PointValues direct = pointValues(everything);
    EXPECT_TRUE(viaMasks.p == direct.p);
    EXPECT_TRUE(viaMasks.n == direct.n);
    EXPECT_TRUE(viaMasks.v == direct.v);

    const PointValues inputAfter = pointValues(input);
    EXPECT_TRUE(before.p == inputAfter.p) << "the input detail's pages are shared and must not be written";
    EXPECT_TRUE(before.n == inputAfter.n);
    EXPECT_TRUE(before.v == inputAfter.v);
}

TEST(GeoTransformTest, AnAbortStopsTheTransformAndReportsIt)
{
    const GeoDetail input = heavyCloud();
    const PointValues before = pointValues(input);
    const GeoTransformParams params = heavyParams();

    for (int abortAfter : { 0, 3 }) {
        int asked = 0;
        RenderCancellation cancel([&asked, abortAfter]() {
            return ++asked > abortAfter;
        });
        GeoDetailBuilder builder(input);
        std::string error;
        EXPECT_FALSE(GeoTransform::apply(builder, params, &error, &cancel)) << "abort after " << abortAfter;
        EXPECT_EQ(std::string("aborted"), error);
    }

    int asked = 0;
    RenderCancellation never([&asked]() {
        ++asked;

        return false;
    });
    GeoDetailBuilder builder(input);
    std::string error;
    EXPECT_TRUE(GeoTransform::apply(builder, params, &error, &never)) << error;
    EXPECT_GT(asked, 0);
    const PointValues withCancel = pointValues(builder.finish());
    const PointValues without = pointValues(transformed(input, params));
    EXPECT_TRUE(withCancel.p == without.p);
    EXPECT_TRUE(withCancel.n == without.n);
    EXPECT_TRUE(withCancel.v == without.v);

    const PointValues inputAfter = pointValues(input);
    EXPECT_TRUE(before.p == inputAfter.p);
}
