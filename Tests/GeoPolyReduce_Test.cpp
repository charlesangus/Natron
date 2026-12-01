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
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPolyReduce.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"

NATRON_NAMESPACE_USING

static_assert(GeoPolyReduce::kNodeSpec.outputKind == eDataKindGeometry, "GeoPolyReduce produces geometry");

namespace {
GeoDetail
sphere(int rows,
       int columns)
{
    GeoShapeParams params;
    params.shape = eGeoShapeSphere;
    params.sphereRadius = 1.;
    params.sphereRows = rows;
    params.sphereColumns = columns;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
openCylinder(int rows,
             int columns)
{
    GeoShapeParams params;
    params.shape = eGeoShapeCylinder;
    params.cylinderRadius = 1.;
    params.cylinderHeight = 2.;
    params.cylinderRows = rows;
    params.cylinderColumns = columns;
    params.cylinderTopCap = false;
    params.cylinderBottomCap = false;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
reduce(const GeoDetail& input,
       const GeoPolyReduceParams& params,
       std::string* info)
{
    GeoDetailBuilder builder(input);
    std::string error;
    const bool ok = geoPolyReduce(builder, params, &error, info);
    EXPECT_TRUE(ok) << error;

    return builder.finish();
}

GeoDetail
reduceWith(const GeoDetail& input,
           const GeoDetail* rest,
           const GeoDetail* view,
           const GeoPolyReduceParams& params)
{
    GeoDetailBuilder builder(input);
    std::string error;
    std::string info;
    const bool ok = geoPolyReduce(builder, rest, view, params, &error, &info);
    EXPECT_TRUE(ok) << error;

    return builder.finish();
}

GeoDetail
grid(int rows,
     int columns)
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { 2., 2. };
    params.gridRows = rows;
    params.gridColumns = columns;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
singlePoint(double x,
            double y,
            double z)
{
    GeoDetailBuilder builder;
    const GeoOffset point = builder.appendPoints(1);
    builder.setPointPosition(point, x, y, z);

    return builder.finish();
}

std::vector<GeoOffset>
livePrimitives(const GeoDetail& detail)
{
    std::vector<GeoOffset> out;
    detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        out.push_back(prim);
    });

    return out;
}

std::vector<GeoOffset>
livePoints(const GeoDetail& detail)
{
    std::vector<GeoOffset> out;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        out.push_back(point);
    });

    return out;
}

// The uv component that runs around the cylinder: the one whose values differ by about 1
// between the two vertices of a seam point.
int
wrappingComponent(const GeoDetail& detail)
{
    const GeoAttribute* uv = detail.findAttribute(eGeoAttribClassVertex, "uv");
    if (!uv) {
        return -1;
    }
    std::map<GeoOffset, std::vector<std::array<float, 2>>> perPoint;
    for (GeoOffset prim : livePrimitives(detail)) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset v = range.start + i;
            perPoint[detail.vertexPoint(v)].push_back({ uv->get<float>(static_cast<std::size_t>(v), 0), uv->get<float>(static_cast<std::size_t>(v), 1) });
        }
    }
    for (const auto& entry : perPoint) {
        for (const std::array<float, 2>& a : entry.second) {
            for (const std::array<float, 2>& b : entry.second) {
                for (int c = 0; c < 2; ++c) {
                    if (std::abs(a[static_cast<std::size_t>(c)] - b[static_cast<std::size_t>(c)]) > 0.99f) {
                        return c;
                    }
                }
            }
        }
    }

    return -1;
}

// Points whose vertices carry both ends of the wrapping uv range.
int
seamPointCount(const GeoDetail& detail,
               int component)
{
    const GeoAttribute* uv = detail.findAttribute(eGeoAttribClassVertex, "uv");
    if (!uv) {
        return 0;
    }
    std::map<GeoOffset, std::pair<float, float>> range;
    for (GeoOffset prim : livePrimitives(detail)) {
        const GeoVertexRange vertices = detail.primitiveVertices(prim);
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            const GeoOffset v = vertices.start + i;
            const float u = uv->get<float>(static_cast<std::size_t>(v), component);
            auto found = range.find(detail.vertexPoint(v));
            if (found == range.end()) {
                range[detail.vertexPoint(v)] = { u, u };
            } else {
                found->second.first = std::min(found->second.first, u);
                found->second.second = std::max(found->second.second, u);
            }
        }
    }
    int count = 0;
    for (const auto& entry : range) {
        if (entry.second.first < 0.01f && entry.second.second > 0.99f) {
            ++count;
        }
    }

    return count;
}
} // namespace

TEST(GeoPolyReduce, SphereKeepsItsRadiusAtTenPercent)
{
    const GeoDetail input = sphere(100, 200);
    const GeoIndex inputPolygons = input.primitiveCount();
    ASSERT_GE(inputPolygons, 19000);

    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 10.;
    std::string info;
    const GeoDetail output = reduce(input, params, &info);

    const GeoIndex outputPolygons = output.primitiveCount();
    EXPECT_LE(outputPolygons, inputPolygons / 10 + 1);
    EXPECT_GE(outputPolygons, inputPolygons / 20);
    EXPECT_TRUE(info.empty()) << info;

    double worst = 0.;
    for (GeoOffset point : livePoints(output)) {
        const std::array<double, 3> p = output.pointPosition(point);
        worst = std::max(worst, std::abs(std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) - 1.));
    }
    EXPECT_LT(worst, 0.01);
    for (GeoOffset prim : livePrimitives(output)) {
        EXPECT_EQ(output.primitiveVertices(prim).count, 3);
    }
}

TEST(GeoPolyReduce, CylinderUVSeamSurvives)
{
    const GeoDetail input = openCylinder(12, 48);
    const int component = wrappingComponent(input);
    ASSERT_GE(component, 0);
    const int inputSeamPoints = seamPointCount(input, component);
    ASSERT_GT(inputSeamPoints, 2);

    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 20.;
    std::string info;
    const GeoDetail output = reduce(input, params, &info);
    EXPECT_LT(output.primitiveCount(), input.primitiveCount());

    EXPECT_GE(seamPointCount(output, component), 2);
    const GeoAttribute* uv = output.findAttribute(eGeoAttribClassVertex, "uv");
    ASSERT_TRUE(uv != nullptr);
    for (GeoOffset prim : livePrimitives(output)) {
        const GeoVertexRange range = output.primitiveVertices(prim);
        float lo = 2.f;
        float hi = -1.f;
        for (GeoOffset i = 0; i < range.count; ++i) {
            const float u = uv->get<float>(static_cast<std::size_t>(range.start + i), component);
            lo = std::min(lo, u);
            hi = std::max(hi, u);
        }
        EXPECT_LT(hi - lo, 0.5f) << "polygon " << prim << " spans the seam";
    }
}

TEST(GeoPolyReduce, LockedPointsKeepTheirPositions)
{
    GeoDetailBuilder builder(sphere(30, 60));
    std::map<GeoOffset, std::array<double, 3>> locked;
    GeoElementGroup& group = builder.addGroup(eGeoAttribClassPoint, "lock");
    for (GeoOffset point : livePoints(builder.detail())) {
        const std::array<double, 3> p = builder.detail().pointPosition(point);
        if (p[1] > 0.3) {
            group.set(point, true);
            locked[point] = p;
        }
    }
    const GeoDetail input = builder.finish();
    ASSERT_FALSE(locked.empty());

    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 30.;
    params.lockPoints = "lock";
    std::string info;
    const GeoDetail output = reduce(input, params, &info);
    EXPECT_LT(output.primitiveCount(), input.primitiveCount());

    for (const auto& entry : locked) {
        ASSERT_TRUE(output.pointMap().isLive(entry.first)) << "locked point " << entry.first << " was removed";
        const std::array<double, 3> p = output.pointPosition(entry.first);
        EXPECT_EQ(p[0], entry.second[0]);
        EXPECT_EQ(p[1], entry.second[1]);
        EXPECT_EQ(p[2], entry.second[2]);
    }
}

TEST(GeoPolyReduce, TargetZeroStopsAtLowestLegalCountWithInfo)
{
    const GeoDetail input = sphere(10, 20);
    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPolygonCount;
    params.finalCount = 0;
    std::string info;
    const GeoDetail output = reduce(input, params, &info);

    EXPECT_GT(output.primitiveCount(), 0);
    EXPECT_LT(output.primitiveCount(), input.primitiveCount());
    EXPECT_FALSE(info.empty());
    EXPECT_NE(info.find("Stopped at"), std::string::npos) << info;
}

TEST(GeoPolyReduce, IdenticalAcrossRuns)
{
    const GeoDetail input = sphere(40, 80);
    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 15.;
    params.keepQuads = true;
    params.useN = true;
    std::string infoA;
    std::string infoB;
    const GeoDetail a = reduce(input, params, &infoA);
    const GeoDetail b = reduce(input, params, &infoB);

    EXPECT_EQ(infoA, infoB);
    const std::vector<GeoOffset> primsA = livePrimitives(a);
    const std::vector<GeoOffset> primsB = livePrimitives(b);
    ASSERT_EQ(primsA.size(), primsB.size());
    for (std::size_t i = 0; i < primsA.size(); ++i) {
        const GeoVertexRange ra = a.primitiveVertices(primsA[i]);
        const GeoVertexRange rb = b.primitiveVertices(primsB[i]);
        ASSERT_EQ(ra.count, rb.count);
        for (GeoOffset k = 0; k < ra.count; ++k) {
            EXPECT_EQ(a.vertexPoint(ra.start + k), b.vertexPoint(rb.start + k));
        }
    }
    const std::vector<GeoOffset> pointsA = livePoints(a);
    const std::vector<GeoOffset> pointsB = livePoints(b);
    ASSERT_EQ(pointsA, pointsB);
    for (GeoOffset point : pointsA) {
        EXPECT_EQ(a.pointPosition(point), b.pointPosition(point));
    }
}

namespace {
void
expectSameResult(const GeoDetail& a,
                 const GeoDetail& b,
                 bool comparePositions)
{
    const std::vector<GeoOffset> primsA = livePrimitives(a);
    const std::vector<GeoOffset> primsB = livePrimitives(b);
    ASSERT_EQ(primsA.size(), primsB.size());
    for (std::size_t i = 0; i < primsA.size(); ++i) {
        const GeoVertexRange ra = a.primitiveVertices(primsA[i]);
        const GeoVertexRange rb = b.primitiveVertices(primsB[i]);
        ASSERT_EQ(ra.count, rb.count);
        for (GeoOffset k = 0; k < ra.count; ++k) {
            EXPECT_EQ(a.vertexPoint(ra.start + k), b.vertexPoint(rb.start + k));
        }
    }
    const std::vector<GeoOffset> pointsA = livePoints(a);
    ASSERT_EQ(pointsA, livePoints(b));
    if (comparePositions) {
        for (GeoOffset point : pointsA) {
            EXPECT_EQ(a.pointPosition(point), b.pointPosition(point));
        }
    }
}
} // namespace

TEST(GeoPolyReduce, NoRestOrViewMatchesDefaults)
{
    const GeoDetail input = sphere(30, 60);
    GeoPolyReduceParams params;
    params.percentage = 20.;
    std::string info;
    const GeoDetail plain = reduce(input, params, &info);

    expectSameResult(plain, reduceWith(input, nullptr, nullptr, params), true);

    // A view with both weights at zero changes nothing.
    const GeoDetail eye = singlePoint(5., 0., 0.);
    GeoPolyReduceParams unweighted = params;
    unweighted.silhouetteWeight = 0.;
    unweighted.frontFacingWeight = 0.;
    expectSameResult(plain, reduceWith(input, nullptr, &eye, unweighted), true);

    // The input as its own rest makes the same collapses; only where merged points land differs.
    expectSameResult(plain, reduceWith(input, &input, nullptr, params), false);
}

TEST(GeoPolyReduce, RestShapeDrivesTheReduction)
{
    const GeoDetail flat = grid(40, 40);
    double lo[2] = { 1e30, 1e30 };
    double hi[2] = { -1e30, -1e30 };
    for (GeoOffset point : livePoints(flat)) {
        const std::array<double, 3> p = flat.pointPosition(point);
        lo[0] = std::min(lo[0], p[0]);
        hi[0] = std::max(hi[0], p[0]);
        lo[1] = std::min(lo[1], p[2]);
        hi[1] = std::max(hi[1], p[2]);
    }
    const double cx = lo[0] + 0.75 * (hi[0] - lo[0]);
    const double cz = lo[1] + 0.75 * (hi[1] - lo[1]);
    auto inBump = [cx, cz](const std::array<double, 3>& p) {
        const double dx = p[0] - cx;
        const double dz = p[2] - cz;

        return dx * dx + dz * dz < 0.5 * 0.5;
    };
    GeoDetailBuilder restBuilder(flat);
    for (GeoOffset point : livePoints(flat)) {
        const std::array<double, 3> p = flat.pointPosition(point);
        const double dx = p[0] - cx;
        const double dz = p[2] - cz;
        restBuilder.setPointPosition(point, p[0], 0.4 * std::exp(-(dx * dx + dz * dz) / 0.0625), p[2]);
    }
    const GeoDetail rest = restBuilder.finish();

    GeoPolyReduceParams params;
    params.percentage = 10.;
    const GeoDetail plain = reduceWith(flat, nullptr, nullptr, params);
    const GeoDetail guided = reduceWith(flat, &rest, nullptr, params);
    EXPECT_LT(guided.primitiveCount(), flat.primitiveCount());

    auto bumpPoints = [&inBump](const GeoDetail& detail) {
        int count = 0;
        for (GeoOffset point : livePoints(detail)) {
            count += inBump(detail.pointPosition(point)) ? 1 : 0;
        }

        return count;
    };
    const int plainCount = bumpPoints(plain);
    const int guidedCount = bumpPoints(guided);
    EXPECT_GT(2 * guidedCount, 3 * plainCount) << "with rest " << guidedCount << ", without " << plainCount;

    // Positions still come from the flat input.
    for (GeoOffset point : livePoints(guided)) {
        EXPECT_EQ(guided.pointPosition(point)[1], 0.);
    }
}

TEST(GeoPolyReduce, RestWithAnotherPointCountFails)
{
    const GeoDetail input = grid(10, 10);
    const GeoDetail rest = grid(12, 12);
    GeoDetailBuilder builder(input);
    std::string error;
    std::string info;
    EXPECT_FALSE(geoPolyReduce(builder, &rest, nullptr, GeoPolyReduceParams(), &error, &info));
    EXPECT_NE(error.find("Rest"), std::string::npos) << error;
}

TEST(GeoPolyReduce, SilhouetteWeightKeepsTheOutline)
{
    const GeoDetail input = sphere(40, 80);
    const std::array<double, 3> eye { 5., 0., 0. };
    const GeoDetail view = singlePoint(eye[0], eye[1], eye[2]);
    auto outlinePoints = [&eye](const GeoDetail& detail) {
        int count = 0;
        for (GeoOffset point : livePoints(detail)) {
            const std::array<double, 3> p = detail.pointPosition(point);
            const std::array<double, 3> d { eye[0] - p[0], eye[1] - p[1], eye[2] - p[2] };
            const double lp = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            const double ld = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (lp > 0. && std::abs(p[0] * d[0] + p[1] * d[1] + p[2] * d[2]) < 0.12 * lp * ld) {
                ++count;
            }
        }

        return count;
    };

    GeoPolyReduceParams params;
    params.percentage = 10.;
    params.frontFacingWeight = 0.;
    params.silhouetteWeight = 0.;
    const int without = outlinePoints(reduceWith(input, nullptr, &view, params));
    params.silhouetteWeight = 100.;
    const int with = outlinePoints(reduceWith(input, nullptr, &view, params));
    EXPECT_GT(2 * with, 3 * without) << "with weight " << with << ", without " << without;
}

TEST(GeoPolyReduce, FrontFacingWeightKeepsTheVisibleSide)
{
    const GeoDetail input = sphere(30, 60);
    const GeoDetail view = singlePoint(5., 0., 0.);
    auto facingPoints = [](const GeoDetail& detail) {
        int count = 0;
        for (GeoOffset point : livePoints(detail)) {
            count += detail.pointPosition(point)[0] > 0.2 ? 1 : 0;
        }

        return count;
    };

    GeoPolyReduceParams params;
    params.percentage = 10.;
    params.silhouetteWeight = 0.;
    params.frontFacingWeight = 0.;
    const int without = facingPoints(reduceWith(input, nullptr, &view, params));
    params.frontFacingWeight = 100.;
    const int with = facingPoints(reduceWith(input, nullptr, &view, params));
    EXPECT_GT(2 * with, 3 * without) << "with weight " << with << ", without " << without;
}

namespace {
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

TEST(GeoPolyReduce, StringVertexSeamSurvives)
{
    const GeoDetail input = quadGrid(8, true);
    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 20.;
    std::string info;
    const GeoDetail output = reduce(input, params, &info);
    ASSERT_LT(output.primitiveCount(), input.primitiveCount());

    const GeoAttribute* side = output.findAttribute(eGeoAttribClassVertex, "side");
    ASSERT_TRUE(side != nullptr);
    for (GeoOffset prim : livePrimitives(output)) {
        const GeoVertexRange range = output.primitiveVertices(prim);
        double lo = 1e9;
        double hi = -1e9;
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset vertex = range.start + i;
            const double x = output.pointPosition(output.vertexPoint(vertex))[0];
            lo = std::min(lo, x);
            hi = std::max(hi, x);
            EXPECT_EQ(std::string(side->getString(static_cast<std::size_t>(vertex))), std::string(side->getString(static_cast<std::size_t>(range.start))))
                << "polygon " << prim << " mixes both sides";
        }
        EXPECT_TRUE(hi <= 4. + 1e-4 || lo >= 4. - 1e-4) << "polygon " << prim << " spans x = 4: " << lo << " to " << hi;
    }
}

TEST(GeoPolyReduce, EdgeGroupsKeepOnlyLiveEdges)
{
    GeoDetailBuilder builder(quadGrid(8, false));
    GeoEdgeGroup& line = builder.addEdgeGroup("line");
    for (int j = 0; j < 8; ++j) {
        line.add(static_cast<GeoOffset>(j * 9 + 4), static_cast<GeoOffset>((j + 1) * 9 + 4));
    }
    const GeoDetail input = builder.finish();
    GeoPolyReduceParams params;
    params.target = eGeoPolyReduceTargetPercentPolygons;
    params.percentage = 20.;
    std::string info;
    const GeoDetail output = reduce(input, params, &info);
    ASSERT_LT(livePoints(output).size(), livePoints(input).size());

    const GeoEdgeGroup* group = output.findEdgeGroup("line");
    ASSERT_TRUE(group != nullptr);
    EXPECT_FALSE(group->edges().empty());
    const std::set<GeoEdge> live = geoAllEdges(output);
    for (const GeoEdge& e : group->edges()) {
        EXPECT_TRUE(live.count(e) != 0) << "member " << e.p0 << "-" << e.p1 << " is not an edge of the output";
    }
}
