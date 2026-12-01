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
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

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
