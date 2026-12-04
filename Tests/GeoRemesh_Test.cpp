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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPolyReduce.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoRemesh.h"

NATRON_NAMESPACE_USING

static_assert(GeoRemesh::kNodeSpec.outputKind == eDataKindGeometry, "GeoRemesh produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

constexpr double kPi = 3.14159265358979323846;

GeoDetail
remesh(const GeoDetail& input,
       const GeoRemeshParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    std::string info;
    const bool ok = geoRemesh(builder, nullptr, params, &error, &info);
    EXPECT_TRUE(ok) << error;

    return builder.finish();
}

std::vector<GeoOffset>
corners(const GeoDetail& detail,
        GeoOffset prim)
{
    std::vector<GeoOffset> out;
    const GeoVertexRange range = detail.primitiveVertices(prim);
    for (GeoOffset c = 0; c < range.count; ++c) {
        out.push_back(detail.vertexPoint(range.start + c));
    }

    return out;
}

double
length(const Vec3& a,
       const Vec3& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

double
angleAt(const Vec3& p,
        const Vec3& a,
        const Vec3& b)
{
    const Vec3 u { a[0] - p[0], a[1] - p[1], a[2] - p[2] };
    const Vec3 v { b[0] - p[0], b[1] - p[1], b[2] - p[2] };
    const double d = (u[0] * v[0] + u[1] * v[1] + u[2] * v[2]) / (length(a, p) * length(b, p));

    return std::acos(std::max(-1., std::min(1., d)));
}

// A 1 x 1 plane in XZ cut into `slivers` strips, each split into two triangles.
GeoDetail
stretchedPlane(int slivers)
{
    const int columns = slivers + 1;
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(2 * columns);
    for (int i = 0; i < columns; ++i) {
        const double x = static_cast<double>(i) / (columns - 1);
        builder.setPointPosition(first + i, x, 0., 0.);
        builder.setPointPosition(first + columns + i, x, 0., 1.);
    }
    for (int i = 0; i + 1 < columns; ++i) {
        const GeoOffset a = first + i;
        const GeoOffset b = first + i + 1;
        const GeoOffset c = first + columns + i + 1;
        const GeoOffset d = first + columns + i;
        const std::array<GeoOffset, 3> t0 { a, d, c };
        const std::array<GeoOffset, 3> t1 { a, c, b };
        builder.appendPrimitive(eGeoPrimitivePolygon, t0);
        builder.appendPrimitive(eGeoPrimitivePolygon, t1);
    }

    return builder.finish();
}

GeoDetail
shape(const GeoShapeParams& params)
{
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

// Solves the 3 x 3 system m x = r by Cramer's rule.
Vec3
solve3(const std::array<Vec3, 3>& m,
       const Vec3& r)
{
    auto det = [](const std::array<Vec3, 3>& a) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det(m);
    Vec3 x { 0., 0., 0. };
    for (std::size_t k = 0; k < 3; ++k) {
        std::array<Vec3, 3> mk = m;
        for (std::size_t row = 0; row < 3; ++row) {
            mk[row][k] = r[row];
        }
        x[k] = det(mk) / d;
    }

    return x;
}
// An n x n grid of unit quads in XZ from the origin; when label is set, a string vertex attribute
// "side" reads "a" on the quads left of x = n / 2 and "b" on the others.
GeoDetail
quadGrid(int n,
         bool label)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(static_cast<GeoIndex>((n + 1) * (n + 1)));
    auto at = [first, n](int i, int j) {
        return first + static_cast<GeoOffset>(j * (n + 1) + i);
    };
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            builder.setPointPosition(at(i, j), static_cast<double>(i), 0., static_cast<double>(j));
        }
    }
    std::vector<GeoOffset> prims;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const std::array<GeoOffset, 4> quad { at(i, j), at(i, j + 1), at(i + 1, j + 1), at(i + 1, j) };
            prims.push_back(builder.appendPrimitive(eGeoPrimitivePolygon, quad));
        }
    }
    if (label) {
        GeoAttribute& side = builder.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "side", eGeoStorageString, 1, eGeoTypeInfoNone, false });
        for (std::size_t k = 0; k < prims.size(); ++k) {
            const bool left = static_cast<int>(k) % n < n / 2;
            const GeoVertexRange range = builder.detail().primitiveVertices(prims[k]);
            for (GeoOffset c = 0; c < range.count; ++c) {
                side.setString(static_cast<std::size_t>(range.start + c), left ? "a" : "b");
            }
        }
    }

    return builder.finish();
}
} // namespace

TEST(GeoRemesh, StretchedPlaneGetsEvenWellShapedTriangles)
{
    const GeoDetail input = stretchedPlane(40);
    GeoRemeshParams params;
    params.sizeRelativeToMean = false;
    params.targetSize = 0.1;
    params.iterations = 10;
    const GeoDetail out = remesh(input, params);

    std::set<std::pair<GeoOffset, GeoOffset>> edges;
    double minAngle = kPi;
    std::size_t triangles = 0;
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const std::vector<GeoOffset> pts = corners(out, prim);
        ASSERT_EQ(pts.size(), 3u);
        ++triangles;
        for (std::size_t k = 0; k < 3; ++k) {
            const GeoOffset a = pts[k];
            const GeoOffset b = pts[(k + 1) % 3];
            edges.insert({ std::min(a, b), std::max(a, b) });
            minAngle = std::min(minAngle, angleAt(out.pointPosition(a), out.pointPosition(b), out.pointPosition(pts[(k + 2) % 3])));
        }
    });
    ASSERT_GT(triangles, 0u);
    double total = 0.;
    for (const std::pair<GeoOffset, GeoOffset>& e : edges) {
        total += length(out.pointPosition(e.first), out.pointPosition(e.second));
    }
    const double mean = total / static_cast<double>(edges.size());
    EXPECT_NEAR(mean, 0.1, 0.01);
    EXPECT_GT(minAngle * 180. / kPi, 30.);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const Vec3 p = out.pointPosition(point);
        EXPECT_NEAR(p[1], 0., 1e-9);
        EXPECT_GE(p[0], -1e-9);
        EXPECT_LE(p[0], 1. + 1e-9);
        EXPECT_GE(p[2], -1e-9);
        EXPECT_LE(p[2], 1. + 1e-9);
    });
}

TEST(GeoRemesh, ThinSliversRefineToTargetSizeWithoutRunaway)
{
    const GeoDetail input = stretchedPlane(400);
    GeoRemeshParams params;
    params.sizeRelativeToMean = false;
    params.targetSize = 0.1;
    params.iterations = 10;
    const GeoDetail out = remesh(input, params);

    std::set<std::pair<GeoOffset, GeoOffset>> edges;
    std::size_t triangles = 0;
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const std::vector<GeoOffset> pts = corners(out, prim);
        ASSERT_EQ(pts.size(), 3u);
        ++triangles;
        for (std::size_t k = 0; k < 3; ++k) {
            const GeoOffset a = pts[k];
            const GeoOffset b = pts[(k + 1) % 3];
            edges.insert({ std::min(a, b), std::max(a, b) });
        }
    });
    // An even mesh of 0.1 edges covers the unit plane with about 230 triangles.
    EXPECT_GT(triangles, 150u);
    EXPECT_LT(triangles, 400u);
    double total = 0.;
    for (const std::pair<GeoOffset, GeoOffset>& e : edges) {
        total += length(out.pointPosition(e.first), out.pointPosition(e.second));
    }
    EXPECT_NEAR(total / static_cast<double>(edges.size()), 0.1, 0.01);
}

TEST(GeoRemesh, CubeKeepsCornersAndStraightHardEdges)
{
    GeoShapeParams cube;
    cube.shape = eGeoShapeCube;
    const GeoDetail input = shape(cube);
    GeoRemeshParams params;
    params.targetSize = 0.5;
    params.outputHardEdges = true;
    const GeoDetail out = remesh(input, params);

    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 expected { (corner & 1) ? 0.5 : -0.5, (corner & 2) ? 0.5 : -0.5, (corner & 4) ? 0.5 : -0.5 };
        bool found = false;
        out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
            found = found || out.pointPosition(point) == expected;
        });
        EXPECT_TRUE(found) << "corner " << corner;
    }

    const GeoEdgeGroup* hard = out.findEdgeGroup("hardedges");
    ASSERT_TRUE(hard != nullptr);
    double total = 0.;
    for (const GeoEdge& e : hard->edges()) {
        const Vec3 a = out.pointPosition(e.p0);
        const Vec3 b = out.pointPosition(e.p1);
        int shared = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            if (std::abs(std::abs(a[k]) - 0.5) < 1e-9 && std::abs(a[k] - b[k]) < 1e-9) {
                ++shared;
            }
        }
        EXPECT_GE(shared, 2) << "hard edge leaves the cube's edges";
        total += length(a, b);
    }
    EXPECT_NEAR(total, 12., 1e-6);
}

TEST(GeoRemesh, ResamplesVertexUV)
{
    GeoShapeParams grid;
    grid.shape = eGeoShapeGrid;
    const GeoDetail input = shape(grid);
    const GeoAttribute* uvIn = input.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uvIn != nullptr);

    std::array<Vec3, 3> normal {};
    std::array<Vec3, 2> rhs {};
    input.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const GeoVertexRange range = input.primitiveVertices(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            const GeoOffset vertex = range.start + c;
            const Vec3 p = input.pointPosition(input.vertexPoint(vertex));
            const Vec3 basis { p[0], p[2], 1. };
            for (std::size_t r = 0; r < 3; ++r) {
                for (std::size_t s = 0; s < 3; ++s) {
                    normal[r][s] += basis[r] * basis[s];
                }
            }
            for (std::size_t k = 0; k < 2; ++k) {
                const double uv = uvIn->get<float>(static_cast<std::size_t>(vertex), static_cast<int>(k));
                for (std::size_t r = 0; r < 3; ++r) {
                    rhs[k][r] += basis[r] * uv;
                }
            }
        }
    });
    const std::array<Vec3, 2> fit { solve3(normal, rhs[0]), solve3(normal, rhs[1]) };

    GeoRemeshParams params;
    params.targetSize = 0.5;
    const GeoDetail out = remesh(input, params);
    const GeoAttribute* uvOut = out.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uvOut != nullptr);
    std::size_t checked = 0;
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const GeoVertexRange range = out.primitiveVertices(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            const GeoOffset vertex = range.start + c;
            const Vec3 p = out.pointPosition(out.vertexPoint(vertex));
            for (std::size_t k = 0; k < 2; ++k) {
                const double expected = fit[k][0] * p[0] + fit[k][1] * p[2] + fit[k][2];
                EXPECT_NEAR(uvOut->get<float>(static_cast<std::size_t>(vertex), static_cast<int>(k)), expected, 1e-3);
            }
            ++checked;
        }
    });
    EXPECT_GT(checked, 0u);
}

TEST(GeoRemesh, NonManifoldInputFails)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(5);
    builder.setPointPosition(first + 0, 0., 0., 0.);
    builder.setPointPosition(first + 1, 1., 0., 0.);
    builder.setPointPosition(first + 2, 0.5, 1., 0.);
    builder.setPointPosition(first + 3, 0.5, -1., 0.);
    builder.setPointPosition(first + 4, 0.5, 0., 1.);
    const std::array<GeoOffset, 3> t0 { first + 0, first + 1, first + 2 };
    const std::array<GeoOffset, 3> t1 { first + 1, first + 0, first + 3 };
    const std::array<GeoOffset, 3> t2 { first + 1, first + 0, first + 4 };
    builder.appendPrimitive(eGeoPrimitivePolygon, t0);
    builder.appendPrimitive(eGeoPrimitivePolygon, t1);
    builder.appendPrimitive(eGeoPrimitivePolygon, t2);
    GeoDetailBuilder target(builder.finish());

    std::string error;
    std::string info;
    EXPECT_FALSE(geoRemesh(target, nullptr, GeoRemeshParams(), &error, &info));
    EXPECT_NE(error.find("GeoClean"), std::string::npos) << error;
}

TEST(GeoRemesh, VertexAttributeSeamStaysAnEdge)
{
    const GeoDetail input = quadGrid(4, true);
    GeoRemeshParams params;
    params.targetSize = 0.45;
    const GeoDetail out = remesh(input, params);
    ASSERT_GT(out.primitiveCount(), input.primitiveCount());
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        double lo = 1e9;
        double hi = -1e9;
        for (GeoOffset point : corners(out, prim)) {
            const double x = out.pointPosition(point)[0];
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
        EXPECT_TRUE(hi <= 2. + 1e-4 || lo >= 2. - 1e-4) << "triangle " << prim << " spans x = 2: " << lo << " to " << hi;
    });
}

TEST(GeoRemesh, AnEdgeWithTwoUsesOutsideTheGroupFails)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(5);
    builder.setPointPosition(first + 0, 0., 0., 0.);
    builder.setPointPosition(first + 1, 1., 0., 0.);
    builder.setPointPosition(first + 2, 0.5, 1., 0.);
    builder.setPointPosition(first + 3, 0.5, -1., 0.);
    builder.setPointPosition(first + 4, 0.5, 0., 1.);
    const std::array<GeoOffset, 3> t0 { first + 0, first + 1, first + 2 };
    const std::array<GeoOffset, 3> t1 { first + 1, first + 0, first + 3 };
    const std::array<GeoOffset, 3> t2 { first + 1, first + 0, first + 4 };
    builder.appendPrimitive(eGeoPrimitivePolygon, t0);
    builder.appendPrimitive(eGeoPrimitivePolygon, t1);
    builder.appendPrimitive(eGeoPrimitivePolygon, t2);
    GeoDetailBuilder target(builder.finish());

    GeoRemeshParams params;
    params.group = "0";
    std::string error;
    std::string info;
    EXPECT_FALSE(geoRemesh(target, nullptr, params, &error, &info));
    EXPECT_NE(error.find("GeoClean"), std::string::npos) << error;
}

TEST(GeoRemesh, GroupedInteriorEdgesFollowTheNewEdges)
{
    GeoDetailBuilder builder(quadGrid(4, false));
    GeoEdgeGroup& line = builder.addEdgeGroup("line");
    for (int j = 0; j < 4; ++j) {
        line.add(static_cast<GeoOffset>(j * 5 + 2), static_cast<GeoOffset>((j + 1) * 5 + 2));
    }
    const GeoDetail input = builder.finish();
    GeoRemeshParams params;
    params.targetSize = 0.45;
    const GeoDetail out = remesh(input, params);

    const GeoEdgeGroup* group = out.findEdgeGroup("line");
    ASSERT_TRUE(group != nullptr);
    const std::set<GeoEdge> live = geoAllEdges(out);
    double total = 0.;
    for (const GeoEdge& e : group->edges()) {
        EXPECT_TRUE(live.count(e) != 0) << "member " << e.p0 << "-" << e.p1 << " is not an edge of the output";
        const Vec3 a = out.pointPosition(e.p0);
        const Vec3 b = out.pointPosition(e.p1);
        EXPECT_NEAR(a[0], 2., 1e-4);
        EXPECT_NEAR(b[0], 2., 1e-4);
        total += length(a, b);
    }
    EXPECT_GT(group->edges().size(), 4u);
    EXPECT_NEAR(total, 4., 1e-3);
}

TEST(GeoRemeshTiming, DISABLED_MillionFaceRemeshAndReduce)
{
    GeoShapeParams sphere;
    sphere.shape = eGeoShapeSphere;
    sphere.sphereRows = 1000;
    sphere.sphereColumns = 1000;
    const GeoDetail input = shape(sphere);
    std::cout << "input polygons: " << input.primitiveCount() << std::endl;

    {
        GeoDetailBuilder builder(input);
        GeoPolyReduceParams params;
        params.percentage = 10.;
        std::string error;
        std::string info;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = geoPolyReduce(builder, params, &error, &info);
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        EXPECT_TRUE(ok) << error;
        std::cout << "GeoPolyReduce to 10%: " << elapsed.count() << " s" << std::endl;
    }
    {
        GeoDetailBuilder builder(input);
        GeoRemeshParams params;
        params.iterations = 1;
        std::string error;
        std::string info;
        const auto start = std::chrono::steady_clock::now();
        const bool ok = geoRemesh(builder, nullptr, params, &error, &info);
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        EXPECT_TRUE(ok) << error;
        std::cout << "GeoRemesh, 1 iteration: " << elapsed.count() << " s (" << info << ")" << std::endl;
    }
}
