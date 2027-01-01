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
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(GeoScatter::kNodeSpec.outputKind == eDataKindGeometry, "GeoScatter produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

// A unit grid of quads in the XY plane from (0, 0) to (1, 1), with vertex N = +Z and vertex uv.
GeoDetail
xyGrid(int cells)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            b.setPointPosition(first + j * (cells + 1) + i, (double)i / cells, (double)j / cells, 0.);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + 1, p + cells + 2, p + cells + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttributeDesc nDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false };
    GeoAttributeDesc uvDesc { "uv", eGeoStorageFloat32, 3, eGeoTypeInfoNone, false };
    GeoAttribute& n = b.addAttribute(eGeoAttribClassVertex, nDesc);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, uvDesc);
    for (std::size_t v = 0; v < corners.size(); ++v) {
        const std::array<double, 3> p = b.detail().pointPosition(corners[v]);
        const float up[3] = { 0.f, 0.f, 1.f };
        const float st[3] = { (float)p[0], (float)p[1], 0.f };
        n.setTuple<float>(v, std::span<const float>(up, 3));
        uv.setTuple<float>(v, std::span<const float>(st, 3));
    }

    return b.finish();
}

// A grid of unit quads in the XZ plane at y = 0, x from x0 to x0 + cellsX, z from z0 to z0 + cellsZ,
// without the quad at index hole. raise lifts the point at the far corner.
GeoDetail
xzGrid(int cellsX,
       int cellsZ,
       double x0,
       double z0,
       int hole = -1,
       double raise = 0.)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cellsX + 1) * (cellsZ + 1)));
    for (int j = 0; j <= cellsZ; ++j) {
        for (int i = 0; i <= cellsX; ++i) {
            const double y = ((i == cellsX) && (j == cellsZ)) ? raise : 0.;
            b.setPointPosition(first + j * (cellsX + 1) + i, x0 + i, y, z0 + j);
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cellsZ; ++j) {
        for (int i = 0; i < cellsX; ++i) {
            if (j * cellsX + i == hole) {
                continue;
            }
            const GeoOffset p = first + j * (cellsX + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + cellsX + 1, p + cellsX + 2, p + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

GeoScatterParams
unrelaxed()
{
    GeoScatterParams params;
    params.relaxPoints = false;

    return params;
}

GeoDetail
scatter(const GeoDetail& input,
        const GeoScatterParams& params,
        const GeoImageSampler* texture = nullptr,
        std::string* warning = nullptr)
{
    GeoDetailBuilder out;
    std::string error;
    EXPECT_TRUE(scatterGeometry(input, params, texture, out, &error, warning)) << error;

    return out.finish();
}

std::vector<Vec3>
positions(const GeoDetail& d)
{
    std::vector<Vec3> out;
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(d.pointPosition(offset));
    });

    return out;
}

std::vector<std::int32_t>
sourcePrims(const GeoDetail& d,
            const char* name = "sourceprim")
{
    std::vector<std::int32_t> out;
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);
    EXPECT_NE(nullptr, a) << name;
    if (!a) {
        return out;
    }
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(a->get<std::int32_t>((std::size_t)offset));
    });

    return out;
}

std::map<std::int64_t, Vec3>
byID(const GeoDetail& d)
{
    std::map<std::int64_t, Vec3> out;
    const GeoAttribute* id = d.findAttribute(eGeoAttribClassPoint, "id");
    EXPECT_NE(nullptr, id);
    if (!id) {
        return out;
    }
    EXPECT_EQ(eGeoStorageInt64, id->storage());
    d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out[id->get<std::int64_t>((std::size_t)offset)] = d.pointPosition(offset);
    });

    return out;
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

double
smallestSpacing(const std::vector<Vec3>& points)
{
    double smallest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < points.size(); ++i) {
        for (std::size_t j = i + 1; j < points.size(); ++j) {
            smallest = std::min(smallest, distance(points[i], points[j]));
        }
    }

    return smallest;
}

GeoImageSampler
leftBlackRightWhite()
{
    GeoImageSampler image;
    image.width = 64;
    image.height = 1;
    image.channels = 1;
    image.values.assign(64, 0.f);
    std::fill(image.values.begin() + 32, image.values.end(), 1.f);

    return image;
}

GeoDetail
withPrimitiveAttribute(const GeoDetail& input,
                       const char* name,
                       GeoStorageEnum storage,
                       double (*value)(GeoIndex))
{
    GeoDetailBuilder b { GeoDetail(input) };
    GeoAttributeDesc desc { name, storage, 1, eGeoTypeInfoNone, false };
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPrimitive, desc);
    b.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        if (storage == eGeoStorageInt32) {
            a.set<std::int32_t>((std::size_t)offset, (std::int32_t)value(index));
        } else {
            a.set<float>((std::size_t)offset, (float)value(index));
        }
    });

    return b.finish();
}
} // anonymous namespace

TEST(GeoScatter, ExactCountOnTheGrid)
{
    GeoScatterParams params;
    params.totalCount = 1000;
    const GeoDetail points = scatter(xyGrid(4), params);

    EXPECT_EQ(1000, points.pointCount());
    EXPECT_EQ(0, points.primitiveCount());
    EXPECT_EQ(0, points.vertexCount());
    for (const Vec3& p : positions(points)) {
        EXPECT_GE(p[0], -1e-6);
        EXPECT_LE(p[0], 1. + 1e-6);
        EXPECT_GE(p[1], -1e-6);
        EXPECT_LE(p[1], 1. + 1e-6);
        EXPECT_NEAR(0., p[2], 1e-6);
    }
    EXPECT_EQ(nullptr, points.findAttribute(eGeoAttribClassPoint, "pscale"));
    EXPECT_EQ(nullptr, points.findAttribute(eGeoAttribClassPoint, "N"));
}

TEST(GeoScatter, SameSeedSamePoints)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.totalCount = 1000;
    params.globalSeed = 7;
    const std::vector<Vec3> a = positions(scatter(grid, params));
    const std::vector<Vec3> b = positions(scatter(grid, params));
    EXPECT_EQ(a, b);

    params.globalSeed = 8;
    const std::vector<Vec3> c = positions(scatter(grid, params));
    ASSERT_EQ(a.size(), c.size());
    EXPECT_NE(a, c);
}

TEST(GeoScatter, DensityTimesArea)
{
    GeoScatterParams params = unrelaxed();
    params.forceTotalCount = false;
    params.densityScale = 250.;

    // Four quads expecting 62.5 points each round up or down.
    EXPECT_NEAR(250., (double)scatter(xyGrid(2), params).pointCount(), 2.);
}

TEST(GeoScatter, InterpolatesVertexAttributesAndRecordsThePrimitive)
{
    GeoScatterParams params;
    params.totalCount = 1000;
    params.vertexAttributes = "N uv";
    params.usePrimNumAttribute = true;
    params.relaxIterations = 5;
    const GeoDetail points = scatter(xyGrid(4), params);

    const GeoAttribute* n = points.findAttribute(eGeoAttribClassPoint, "N");
    const GeoAttribute* uv = points.findAttribute(eGeoAttribClassPoint, "uv");
    const GeoAttribute* sourcePrim = points.findAttribute(eGeoAttribClassPoint, "sourceprim");
    ASSERT_NE(nullptr, n);
    ASSERT_NE(nullptr, uv);
    ASSERT_NE(nullptr, sourcePrim);
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_NEAR(1., n->get<float>((std::size_t)offset, 2), 1e-6);
        const Vec3 p = points.pointPosition(offset);
        EXPECT_NEAR(p[0], uv->get<float>((std::size_t)offset, 0), 1e-5);
        EXPECT_NEAR(p[1], uv->get<float>((std::size_t)offset, 1), 1e-5);
        const std::int32_t prim = sourcePrim->get<std::int32_t>((std::size_t)offset);
        ASSERT_GE(prim, 0);
        ASSERT_LT(prim, 16);
        EXPECT_GE(p[0], (prim % 4) * 0.25 - 1e-6);
        EXPECT_LE(p[0], (prim % 4 + 1) * 0.25 + 1e-6);
        EXPECT_GE(p[1], (prim / 4) * 0.25 - 1e-6);
        EXPECT_LE(p[1], (prim / 4 + 1) * 0.25 + 1e-6);
    });
}

TEST(GeoScatter, GroupPatternSelectsPrimitives)
{
    const GeoDetail grid = xyGrid(4);
    GeoScatterParams params;
    params.totalCount = 200;
    params.usePrimNumAttribute = true;

    params.group = "0-3";
    const GeoDetail first = scatter(grid, params);
    EXPECT_EQ(200, first.pointCount());
    for (std::int32_t prim : sourcePrims(first)) {
        EXPECT_LT(prim, 4);
    }

    params.group = "!0-3";
    for (std::int32_t prim : sourcePrims(scatter(grid, params))) {
        EXPECT_GE(prim, 4);
    }

    params.group = "* ^0-11";
    for (std::int32_t prim : sourcePrims(scatter(grid, params))) {
        EXPECT_GE(prim, 12);
    }
}

TEST(GeoScatter, UnknownGroupSelectsNothing)
{
    GeoScatterParams params;
    params.group = "nothing";

    EXPECT_EQ(0, scatter(xyGrid(2), params).pointCount());
}

TEST(GeoScatter, CopiesNoStringAttributesByDefault)
{
    GeoDetailBuilder builder(xyGrid(2));
    GeoAttributeDesc desc;
    desc.storage = eGeoStorageString;
    desc.name = "path";
    GeoAttribute& path = builder.addAttribute(eGeoAttribClassPrimitive, desc);
    builder.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset p) {
        path.setString(std::size_t(p), "/World/a");
    });
    GeoScatterParams params;
    params.totalCount = 20;
    const GeoDetail points = scatter(builder.finish(), params);

    EXPECT_EQ(20, points.pointCount());
    EXPECT_EQ(nullptr, points.findAttribute(eGeoAttribClassPoint, "path"));
}

TEST(GeoScatter, ZeroDensityLeavesPrimitivesEmpty)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(4), "density", eGeoStorageFloat32, [](GeoIndex i) {
        return i < 8 ? 0. : 1.;
    });
    for (bool force : { true, false }) {
        SCOPED_TRACE(force ? "force total count" : "density scale");
        GeoScatterParams params = unrelaxed();
        params.forceTotalCount = force;
        params.totalCount = 800;
        params.densityScale = 800.;
        params.useDensityAttribute = true;
        params.usePrimNumAttribute = true;
        const GeoDetail points = scatter(grid, params);
        if (force) {
            EXPECT_EQ(800, points.pointCount());
        } else {
            EXPECT_NEAR(400., (double)points.pointCount(), 8.);
        }
        for (std::int32_t prim : sourcePrims(points)) {
            EXPECT_GE(prim, 8);
        }
    }
}

TEST(GeoScatter, MissingDensityAttributeIsAnError)
{
    GeoScatterParams params;
    params.useDensityAttribute = true;
    params.densityAttribute = "nothing";
    GeoDetailBuilder out;
    std::string error;
    EXPECT_FALSE(scatterGeometry(xyGrid(2), params, nullptr, out, &error));
    EXPECT_NE(std::string::npos, error.find("nothing")) << error;
}

TEST(GeoScatter, ForceTotalCountIsExactWhateverTheDensity)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(4), "density", eGeoStorageFloat32, [](GeoIndex i) {
        return 0.1 + (double)i;
    });
    for (int total : { 1, 7, 1234 }) {
        GeoScatterParams params = unrelaxed();
        params.totalCount = total;
        params.useDensityAttribute = true;
        EXPECT_EQ(total, scatter(grid, params).pointCount());
    }
}

TEST(GeoScatter, OverridePrimAreaGivesEveryPrimitiveTheSameShare)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(8);
    const std::array<Vec3, 8> corners = { { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 1., 0. }, { 0., 1., 0. }, { 2., 0., 0. }, { 6., 0., 0. }, { 6., 4., 0. }, { 2., 4., 0. } } };
    for (std::size_t i = 0; i < corners.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, corners[i][0], corners[i][1], corners[i][2]);
    }
    const std::vector<std::int32_t> counts = { 4, 4 };
    const std::vector<GeoOffset> vertices = { first, first + 1, first + 2, first + 3, first + 4, first + 5, first + 6, first + 7 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, vertices);
    GeoScatterParams params = unrelaxed();
    params.forceTotalCount = false;
    params.densityScale = 10.;
    params.overridePrimArea = true;
    params.primArea = "5";
    params.usePrimNumAttribute = true;
    const std::vector<std::int32_t> prims = sourcePrims(scatter(b.finish(), params));

    EXPECT_NEAR(50., (double)std::count(prims.begin(), prims.end(), 0), 1.);
    EXPECT_NEAR(50., (double)std::count(prims.begin(), prims.end(), 1), 1.);
}

TEST(GeoScatter, APrimitiveSeedChangesOnlyThatPrimitive)
{
    auto seeded = [](bool changeOne) {
        GeoDetailBuilder b { xyGrid(4) };
        GeoAttributeDesc desc { "primseed", eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
        GeoAttribute& a = b.addAttribute(eGeoAttribClassPrimitive, desc);
        b.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
            a.set<std::int32_t>((std::size_t)offset, (changeOne && (index == 5)) ? 999 : (std::int32_t)(10 * index));
        });

        return b.finish();
    };
    for (int run = 0; run < 4; ++run) {
        const bool force = (run & 1) != 0;
        const bool relax = (run & 2) != 0;
        SCOPED_TRACE(std::string(force ? "force total count" : "density scale") + (relax ? ", relaxed" : ""));
        GeoScatterParams params = unrelaxed();
        params.relaxPoints = relax;
        params.forceTotalCount = force;
        params.totalCount = 1600;
        params.densityScale = 1600.;
        params.usePrimitiveSeedAttribute = true;
        params.usePrimNumAttribute = true;
        auto perPrim = [&](const GeoDetail& input) {
            const GeoDetail points = scatter(input, params);
            const std::vector<std::int32_t> prims = sourcePrims(points);
            const std::vector<Vec3> p = positions(points);
            std::map<std::int32_t, std::vector<Vec3>> out;
            for (std::size_t i = 0; i < p.size(); ++i) {
                out[prims[i]].push_back(p[i]);
            }
            for (auto& entry : out) {
                std::sort(entry.second.begin(), entry.second.end());
            }

            return out;
        };
        const std::map<std::int32_t, std::vector<Vec3>> before = perPrim(seeded(false));
        const std::map<std::int32_t, std::vector<Vec3>> after = perPrim(seeded(true));
        for (std::int32_t prim = 0; prim < 16; ++prim) {
            const auto a = before.find(prim);
            const auto b = after.find(prim);
            ASSERT_TRUE(a != before.end());
            ASSERT_TRUE(b != after.end());
            if (prim == 5) {
                EXPECT_NE(a->second, b->second);
            } else {
                EXPECT_EQ(a->second, b->second) << "primitive " << prim;
            }
        }
    }
}

TEST(GeoScatter, RandomizePointOrderOnlyRenumbers)
{
    GeoScatterParams params = unrelaxed();
    params.totalCount = 300;
    params.usePrimNumAttribute = true;
    const GeoDetail shuffled = scatter(xyGrid(4), params);
    params.randomizePointOrder = false;
    const GeoDetail ordered = scatter(xyGrid(4), params);

    std::vector<Vec3> a = positions(shuffled);
    std::vector<Vec3> b = positions(ordered);
    EXPECT_NE(a, b);
    const std::vector<std::int32_t> prims = sourcePrims(ordered);
    EXPECT_TRUE(std::is_sorted(prims.begin(), prims.end()));
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    EXPECT_EQ(a, b);
}

TEST(GeoScatter, MaxPointLimitStopsWithAWarning)
{
    for (bool force : { true, false }) {
        SCOPED_TRACE(force ? "force total count" : "density scale");
        GeoScatterParams params;
        params.forceTotalCount = force;
        params.totalCount = 500;
        params.densityScale = 500.;
        params.maxPointLimit = 100;
        std::string warning;
        const GeoDetail points = scatter(xyGrid(4), params, nullptr, &warning);
        EXPECT_EQ(100, points.pointCount());
        EXPECT_NE(std::string::npos, warning.find("100")) << warning;

        params.useMaxPointLimit = false;
        warning = "stale";
        EXPECT_LT(400, scatter(xyGrid(4), params, nullptr, &warning).pointCount());
        EXPECT_TRUE(warning.empty()) << warning;
    }
}

TEST(GeoScatter, CountPerPrimitiveIsExactOnEveryPrimitive)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(3), "n", eGeoStorageInt32, [](GeoIndex i) {
        return (double)(3 * i + 1);
    });
    for (bool relax : { false, true }) {
        SCOPED_TRACE(relax ? "relaxed" : "unrelaxed");
        GeoScatterParams params;
        params.generate = eGeoScatterGenerateCountPerPrimitive;
        params.countPerPrimAttribute = "n";
        params.relaxPoints = relax;
        params.usePrimNumAttribute = true;
        const GeoDetail points = scatter(grid, params);
        const std::vector<std::int32_t> prims = sourcePrims(points);
        const std::vector<Vec3> p = positions(points);
        for (std::int32_t prim = 0; prim < 9; ++prim) {
            EXPECT_EQ(3 * prim + 1, std::count(prims.begin(), prims.end(), prim)) << "primitive " << prim;
        }
        // The grid's corners are float, so a point relaxed onto a primitive's edge can sit a float
        // rounding outside the exact thirds.
        const double edge = 1e-6;
        for (std::size_t i = 0; i < p.size(); ++i) {
            const std::int32_t prim = prims[i];
            EXPECT_GE(p[i][0], (prim % 3) / 3. - edge);
            EXPECT_LE(p[i][0], (prim % 3 + 1) / 3. + edge);
            EXPECT_GE(p[i][1], (prim / 3) / 3. - edge);
            EXPECT_LE(p[i][1], (prim / 3 + 1) / 3. + edge);
        }
    }

    GeoScatterParams constant;
    constant.generate = eGeoScatterGenerateCountPerPrimitive;
    constant.countPerPrimAttribute = "7";
    EXPECT_EQ(63, scatter(grid, constant).pointCount());
}

TEST(GeoScatter, CurvesGetPointsByLength)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 10., 0., 0.);
    b.setPointPosition(first + 2, 10., 5., 0.);
    const std::vector<std::int32_t> counts = { 3 };
    const std::vector<GeoOffset> vertices = { first, first + 1, first + 2 };
    b.appendPrimitives(eGeoPrimitivePolyline, counts, vertices);
    const GeoDetail curve = b.finish();

    for (bool relax : { false, true }) {
        SCOPED_TRACE(relax ? "relaxed" : "unrelaxed");
        GeoScatterParams params;
        params.forceTotalCount = false;
        params.densityScale = 4.;
        params.relaxPoints = relax;
        params.usePrimUVWAttribute = true;
        const GeoDetail points = scatter(curve, params);
        EXPECT_NEAR(60., (double)points.pointCount(), 1.);
        const GeoAttribute* uvw = points.findAttribute(eGeoAttribClassPoint, "sourceprimuv");
        ASSERT_NE(nullptr, uvw);
        points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
            const Vec3 p = points.pointPosition(offset);
            EXPECT_NEAR(0., p[2], 1e-9);
            const bool onFirst = (std::abs(p[1]) < 1e-9) && (p[0] >= -1e-9) && (p[0] <= 10. + 1e-9);
            const bool onSecond = (std::abs(p[0] - 10.) < 1e-9) && (p[1] >= -1e-9) && (p[1] <= 5. + 1e-9);
            EXPECT_TRUE(onFirst || onSecond) << p[0] << " " << p[1];
            const double u = uvw->get<float>((std::size_t)offset, 0);
            EXPECT_GE(u, 0.);
            EXPECT_LE(u, 1.);
        });
    }
}

TEST(GeoScatter, ADensityTextureEmptiesItsBlackHalf)
{
    const GeoImageSampler texture = leftBlackRightWhite();
    for (GeoScatterGenerateEnum mode : { eGeoScatterGenerateByDensity, eGeoScatterGenerateInTextureSpace }) {
        SCOPED_TRACE((int)mode);
        GeoScatterParams params = unrelaxed();
        params.generate = mode;
        params.totalCount = 1000;
        if (mode == eGeoScatterGenerateInTextureSpace) {
            params.densityScale = 2000.;
        }
        const GeoDetail points = scatter(xyGrid(4), params, &texture);
        if (mode == eGeoScatterGenerateInTextureSpace) {
            EXPECT_GT(points.pointCount(), 500);
        } else {
            EXPECT_EQ(1000, points.pointCount());
        }
        for (const Vec3& p : positions(points)) {
            EXPECT_GT(p[0], 0.5 - 1. / 64.);
        }
    }
}

TEST(GeoScatter, TextureSpaceHonoursTheDensityAttribute)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(4), "density", eGeoStorageFloat32, [](GeoIndex i) {
        return i < 8 ? 0. : 1.;
    });
    GeoScatterParams params = unrelaxed();
    params.generate = eGeoScatterGenerateInTextureSpace;
    params.densityScale = 1000.;
    params.usePrimNumAttribute = true;
    const GeoDetail plain = scatter(grid, params);
    params.useDensityAttribute = true;
    const GeoDetail scaled = scatter(grid, params);

    EXPECT_GT(plain.pointCount(), 0);
    EXPECT_GT(scaled.pointCount(), 0);
    EXPECT_NEAR(0.5 * (double)plain.pointCount(), (double)scaled.pointCount(), 0.1 * (double)plain.pointCount());
    for (std::int32_t prim : sourcePrims(scaled)) {
        EXPECT_GE(prim, 8);
    }
}

TEST(GeoScatter, TextureSpaceIgnoresForceTotalCount)
{
    GeoScatterParams params = unrelaxed();
    params.generate = eGeoScatterGenerateInTextureSpace;
    params.densityScale = 100.;
    params.forceTotalCount = true;
    params.totalCount = 7;

    EXPECT_NEAR(100., (double)scatter(xyGrid(4), params).pointCount(), 1.);
}

namespace {
// One 2 x 1 quad whose uv runs from 0 to 2 in u covers the unit square twice.
GeoDetail
twiceTiledQuad()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 2., 0., 0.);
    b.setPointPosition(first + 2, 2., 1., 0.);
    b.setPointPosition(first + 3, 0., 1., 0.);
    const std::vector<std::int32_t> counts = { 4 };
    const std::vector<GeoOffset> vertices = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitives(eGeoPrimitivePolygon, counts, vertices);
    GeoAttributeDesc uvDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoNone, false };
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, uvDesc);
    for (GeoOffset p = 0; p < 4; ++p) {
        const Vec3 position = b.detail().pointPosition(first + p);
        const float st[2] = { (float)position[0], (float)position[1] };
        uv.setTuple<float>((std::size_t)(first + p), std::span<const float>(st, 2));
    }

    return b.finish();
}
} // anonymous namespace

TEST(GeoScatter, TextureSpaceRepeatsOnTiledUVs)
{
    GeoScatterParams params;
    params.generate = eGeoScatterGenerateInTextureSpace;
    params.densityScale = 300.;
    const std::vector<Vec3> points = positions(scatter(twiceTiledQuad(), params));

    ASSERT_EQ(600u, points.size());
    std::vector<Vec3> left;
    std::vector<Vec3> right;
    for (const Vec3& p : points) {
        (p[0] < 1. ? left : right).push_back(p[0] < 1. ? Vec3 { p[0] + 1., p[1], p[2] } : p);
    }
    ASSERT_EQ(left.size(), right.size());
    std::sort(left.begin(), left.end());
    std::sort(right.begin(), right.end());
    for (std::size_t i = 0; i < left.size(); ++i) {
        EXPECT_NEAR(left[i][0], right[i][0], 1e-6);
        EXPECT_NEAR(left[i][1], right[i][1], 1e-6);
    }
}

TEST(GeoScatter, TextureSpaceLimitCountsThePointsOnTheSurface)
{
    GeoScatterParams params;
    params.generate = eGeoScatterGenerateInTextureSpace;
    params.densityScale = 300.;
    params.maxPointLimit = 100;
    std::string warning;
    const GeoDetail points = scatter(twiceTiledQuad(), params, nullptr, &warning);

    EXPECT_EQ(100, points.pointCount());
    EXPECT_NE(std::string::npos, warning.find("600")) << warning;
}

TEST(GeoScatter, CountPerPrimitiveIgnoresTheDensityAttribute)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(3), "density", eGeoStorageFloat32, [](GeoIndex i) {
        return i < 4 ? 0. : 1. + (double)i;
    });
    GeoScatterParams params;
    params.generate = eGeoScatterGenerateCountPerPrimitive;
    params.countPerPrimAttribute = "7";
    params.useDensityAttribute = true;
    params.usePrimNumAttribute = true;
    params.useOutputRadiusAttribute = true;
    const GeoDetail points = scatter(grid, params);
    const std::vector<std::int32_t> prims = sourcePrims(points);
    for (std::int32_t prim = 0; prim < 9; ++prim) {
        EXPECT_EQ(7, std::count(prims.begin(), prims.end(), prim)) << "primitive " << prim;
    }
    const GeoAttribute* radius = points.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_NE(nullptr, radius);
    // Seven points on a ninth of the unit square.
    const double expected = 0.537 / std::sqrt(63.);
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_NEAR(expected, radius->get<float>((std::size_t)offset), 1e-5);
    });
}

TEST(GeoScatter, SameNamedGroupsTakeTheFirstClass)
{
    GeoDetailBuilder b { xyGrid(2) };
    GeoElementGroup& byPoint = b.addGroup(eGeoAttribClassPoint, "g");
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const Vec3 position = b.detail().pointPosition(p);
        if ((position[0] == 1.) && (position[1] == 1.)) {
            byPoint.add(p);
        }
    });
    GeoElementGroup& byPrimitive = b.addGroup(eGeoAttribClassPrimitive, "g");
    b.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset p) {
        byPrimitive.add(p);
    });
    GeoScatterParams params;
    params.totalCount = 400;
    params.pointAttributes = "g";
    params.primitiveAttributes = "g";
    const GeoDetail points = scatter(b.finish(), params);
    const GeoElementGroup* g = points.findGroup(eGeoAttribClassPoint, "g");
    ASSERT_NE(nullptr, g);
    int members = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        members += g->contains(offset) ? 1 : 0;
    });
    EXPECT_GT(members, 0);
    EXPECT_LT(members, 100);
}

TEST(GeoScatter, AnAbortedScatterFails)
{
    const std::function<bool()> aborted = []() {
        return true;
    };
    for (GeoScatterGenerateEnum mode : { eGeoScatterGenerateByDensity, eGeoScatterGenerateCountPerPrimitive, eGeoScatterGenerateInTextureSpace,
                                         eGeoScatterGenerateOnProjectionPlane }) {
        SCOPED_TRACE((int)mode);
        GeoScatterParams params;
        params.generate = mode;
        params.planeScale = { 1., 1., 1. };
        GeoDetailBuilder out;
        std::string error;
        EXPECT_FALSE(scatterGeometry(xyGrid(2), params, nullptr, out, &error, nullptr, aborted));
        EXPECT_NE(std::string::npos, error.find("aborted")) << error;
    }
}

TEST(GeoScatter, ScaleRadiiByZeroLeavesPointsUnrelaxed)
{
    GeoScatterParams params;
    params.totalCount = 500;
    params.scaleRadiiBy = 0.;
    const std::vector<Vec3> zero = positions(scatter(xyGrid(4), params));
    params.relaxPoints = false;
    EXPECT_EQ(positions(scatter(xyGrid(4), params)), zero);
}

TEST(GeoScatter, RelaxSpreadsPointsAndKeepsDenserRegionsDenser)
{
    const GeoDetail grid = withPrimitiveAttribute(xyGrid(4), "density", eGeoStorageFloat32, [](GeoIndex i) {
        return (i % 4) < 2 ? 1. : 4.;
    });
    GeoScatterParams params = unrelaxed();
    params.totalCount = 1000;
    params.useDensityAttribute = true;
    const std::vector<Vec3> loose = positions(scatter(grid, params));
    params.relaxPoints = true;
    params.relaxIterations = 20;
    const std::vector<Vec3> relaxed = positions(scatter(grid, params));

    ASSERT_EQ(1000u, relaxed.size());
    EXPECT_GT(smallestSpacing(relaxed), 2. * smallestSpacing(loose));
    const long long dense = std::count_if(relaxed.begin(), relaxed.end(), [](const Vec3& p) {
        return p[0] > 0.5;
    });
    EXPECT_GT(dense, 3 * (1000 - dense));
}

TEST(GeoScatter, PrimNumAndPrimUVWRebuildThePosition)
{
    // A trapezoid, so the bilinear (u, v) is not an affine function of the position, a triangle and a pentagon.
    const std::array<Vec3, 12> corners = { {
        { 0., 0., 0. },
        { 2., 0., 0. },
        { 1.5, 1., 0. },
        { 0.5, 1., 0. },
        { 3., 0., 1. },
        { 4., 0., 1. },
        { 3., 2., 1. },
        { 5., 0., 0. },
        { 7., 0., 0. },
        { 7.5, 1., 0. },
        { 6., 2., 0. },
        { 4.5, 1., 0. },
    } };
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)corners.size());
    for (std::size_t i = 0; i < corners.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, corners[i][0], corners[i][1], corners[i][2]);
    }
    const std::vector<std::int32_t> counts = { 4, 3, 5 };
    std::vector<GeoOffset> vertices;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        vertices.push_back(first + (GeoOffset)i);
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, vertices);
    const GeoDetail input = b.finish();

    GeoScatterParams params;
    params.totalCount = 600;
    params.usePrimNumAttribute = true;
    params.usePrimUVWAttribute = true;
    const GeoDetail points = scatter(input, params);
    const GeoAttribute* uvw = points.findAttribute(eGeoAttribClassPoint, "sourceprimuv");
    ASSERT_NE(nullptr, uvw);
    const std::vector<std::int32_t> prims = sourcePrims(points);
    std::array<int, 3> seen { 0, 0, 0 };
    std::size_t i = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const double u = uvw->get<float>((std::size_t)offset, 0);
        const double v = uvw->get<float>((std::size_t)offset, 1);
        const double w = uvw->get<float>((std::size_t)offset, 2);
        const Vec3 p = points.pointPosition(offset);
        const std::int32_t prim = prims[i++];
        ASSERT_GE(prim, 0);
        ASSERT_LT(prim, 3);
        ++seen[(std::size_t)prim];
        Vec3 expected;
        for (int c = 0; c < 3; ++c) {
            if (prim == 0) {
                EXPECT_EQ(0., w);
                expected[c] = (1. - u) * (1. - v) * corners[0][c] + u * (1. - v) * corners[1][c] + u * v * corners[2][c] + (1. - u) * v * corners[3][c];
            } else if (prim == 1) {
                EXPECT_EQ(0., w);
                expected[c] = (1. - u - v) * corners[4][c] + u * corners[5][c] + v * corners[6][c];
            } else {
                const std::size_t fan = (std::size_t)w;
                ASSERT_LT(fan, 3u);
                expected[c] = (1. - u - v) * corners[7][c] + u * corners[8 + fan][c] + v * corners[9 + fan][c];
            }
        }
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[c], p[c], 1e-6) << "point " << offset << " axis " << c;
        }
    });
    EXPECT_GT(seen[0], 0);
    EXPECT_GT(seen[1], 0);
    EXPECT_GT(seen[2], 0);
}

TEST(GeoScatter, DensityRadiusAndIDOutputs)
{
    GeoScatterParams params;
    params.totalCount = 400;
    params.useOutputDensityAttribute = true;
    params.useOutputRadiusAttribute = true;
    params.useOutputIDAttribute = true;
    const GeoDetail points = scatter(xyGrid(2), params);
    const GeoAttribute* density = points.findAttribute(eGeoAttribClassPoint, "density");
    const GeoAttribute* radius = points.findAttribute(eGeoAttribClassPoint, "pscale");
    const GeoAttribute* id = points.findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(nullptr, density);
    ASSERT_NE(nullptr, radius);
    ASSERT_NE(nullptr, id);
    std::int32_t expectedID = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        EXPECT_NEAR(400., density->get<float>((std::size_t)offset), 1e-3);
        EXPECT_NEAR(0.537 / 20., radius->get<float>((std::size_t)offset), 1e-6);
        EXPECT_EQ(expectedID++, id->get<std::int32_t>((std::size_t)offset));
    });
}

TEST(GeoScatter, AttributePatternsTransferEveryClass)
{
    GeoDetailBuilder b { xyGrid(2) };
    GeoAttributeDesc cdDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false };
    GeoAttributeDesc xDesc { "x", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttributeDesc primDesc { "primval", eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
    GeoAttributeDesc detailDesc { "dval", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, cdDesc);
    GeoAttribute& x = b.addAttribute(eGeoAttribClassPoint, xDesc);
    GeoAttribute& primval = b.addAttribute(eGeoAttribClassPrimitive, primDesc);
    GeoAttribute& dval = b.addAttribute(eGeoAttribClassDetail, detailDesc);
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const float red[3] = { 1.f, 0.f, 0.f };
        cd.setTuple<float>((std::size_t)p, std::span<const float>(red, 3));
        x.set<float>((std::size_t)p, (float)b.detail().pointPosition(p)[0]);
    });
    b.detail().primitiveMap().forEachLive([&](GeoIndex index, GeoOffset p) {
        primval.set<std::int32_t>((std::size_t)p, 100 + (std::int32_t)index);
    });
    dval.set<float>(0, 2.5f);
    GeoElementGroup& left = b.addGroup(eGeoAttribClassPrimitive, "left");
    left.add(b.detail().primitiveMap().offsetFromIndex(0));
    left.add(b.detail().primitiveMap().offsetFromIndex(2));
    const GeoDetail input = b.finish();

    GeoScatterParams params;
    params.totalCount = 200;
    params.usePrimNumAttribute = true;
    params.pointAttributes = "*";
    params.vertexAttributes = "*";
    params.primitiveAttributes = "*";
    params.detailAttributes = "*";
    params.detailAsDetail = "*";
    const GeoDetail all = scatter(input, params);
    for (const char* name : { "Cd", "x", "N", "uv", "primval", "dval" }) {
        EXPECT_NE(nullptr, all.findAttribute(eGeoAttribClassPoint, name)) << name;
    }
    ASSERT_NE(nullptr, all.findAttribute(eGeoAttribClassDetail, "dval"));
    const GeoAttribute* outX = all.findAttribute(eGeoAttribClassPoint, "x");
    const GeoAttribute* outPrim = all.findAttribute(eGeoAttribClassPoint, "primval");
    const GeoAttribute* outDetail = all.findAttribute(eGeoAttribClassPoint, "dval");
    const GeoElementGroup* outLeft = all.findGroup(eGeoAttribClassPoint, "left");
    ASSERT_NE(nullptr, outX);
    ASSERT_NE(nullptr, outPrim);
    ASSERT_NE(nullptr, outDetail);
    ASSERT_NE(nullptr, outLeft);
    const std::vector<std::int32_t> prims = sourcePrims(all);
    std::size_t i = 0;
    all.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const std::int32_t prim = prims[i++];
        EXPECT_NEAR(all.pointPosition(offset)[0], outX->get<float>((std::size_t)offset), 1e-5);
        EXPECT_EQ(100 + prim, outPrim->get<std::int32_t>((std::size_t)offset));
        EXPECT_FLOAT_EQ(2.5f, outDetail->get<float>((std::size_t)offset));
        EXPECT_EQ((prim == 0) || (prim == 2), outLeft->contains(offset)) << "primitive " << prim;
    });

    params.pointAttributes = "* ^Cd";
    params.vertexAttributes = "";
    params.primitiveAttributes = "";
    params.detailAttributes = "";
    params.detailAsDetail = "";
    const GeoDetail some = scatter(input, params);
    EXPECT_EQ(nullptr, some.findAttribute(eGeoAttribClassPoint, "Cd"));
    EXPECT_NE(nullptr, some.findAttribute(eGeoAttribClassPoint, "x"));
    EXPECT_EQ(nullptr, some.findAttribute(eGeoAttribClassPoint, "N"));
    EXPECT_EQ(nullptr, some.findAttribute(eGeoAttribClassPoint, "primval"));
    EXPECT_EQ(nullptr, some.findGroup(eGeoAttribClassPoint, "left"));
    EXPECT_EQ(nullptr, some.findAttribute(eGeoAttribClassDetail, "dval"));
}

namespace {
constexpr double kVoxel = 0.1;

// A float volume of nx * ny * nz active voxels from index (0, 0, 0), each holding value(i, j, k).
GeoVDBGridBaseConstPtr
fogBlock(int nx,
         int ny,
         int nz,
         const std::function<float(int, int, int)>& value)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(kVoxel));
    openvdb::FloatGrid::Accessor access = grid->getAccessor();
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                access.setValueOn(openvdb::Coord(i, j, k), value(i, j, k));
            }
        }
    }

    return grid;
}

GeoDetail
volumeDetail(const GeoVDBGridBaseConstPtr& grid,
             const char* name = "density")
{
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, name);

    return b.finish();
}

GeoScatterParams
byVolumeDensity(double densityScale)
{
    GeoScatterParams params = unrelaxed();
    params.forceTotalCount = false;
    params.densityScale = densityScale;

    return params;
}

bool
insideBlock(const Vec3& p,
            int nx,
            int ny,
            int nz)
{
    const int n[3] = { nx, ny, nz };
    for (int a = 0; a < 3; ++a) {
        if ((p[(std::size_t)a] < -0.5 * kVoxel - 1e-9) || (p[(std::size_t)a] > (n[a] - 0.5) * kVoxel + 1e-9)) {
            return false;
        }
    }

    return true;
}

constexpr int kSphereSize = 21;
constexpr double kSphereRadius = 8.;

float
sphereField(int i,
            int j,
            int k)
{
    const double c = 0.5 * (kSphereSize - 1);
    const double r = std::sqrt((i - c) * (i - c) + (j - c) * (j - c) + (k - c) * (k - c));

    return (float)std::max(0., 1. - r / kSphereRadius);
}

GeoDetail
fogSphere()
{
    return volumeDetail(fogBlock(kSphereSize, kSphereSize, kSphereSize, sphereField));
}

double
sphereFieldAt(const Vec3& p)
{
    double index[3];
    int base[3];
    double frac[3];
    for (int a = 0; a < 3; ++a) {
        index[a] = p[(std::size_t)a] / kVoxel;
        base[a] = (int)std::floor(index[a]);
        frac[a] = index[a] - base[a];
    }
    double value = 0.;
    for (int corner = 0; corner < 8; ++corner) {
        const int di = corner & 1;
        const int dj = (corner >> 1) & 1;
        const int dk = (corner >> 2) & 1;
        const int i = base[0] + di;
        const int j = base[1] + dj;
        const int k = base[2] + dk;
        if ((i < 0) || (j < 0) || (k < 0) || (i >= kSphereSize) || (j >= kSphereSize) || (k >= kSphereSize)) {
            continue;
        }
        value += sphereField(i, j, k) * (di ? frac[0] : 1. - frac[0]) * (dj ? frac[1] : 1. - frac[1]) * (dk ? frac[2] : 1. - frac[2]);
    }

    return value;
}
} // anonymous namespace

TEST(GeoScatterVolume, CountIsDensityTimesFieldTimesVolume)
{
    const GeoDetail input = volumeDetail(fogBlock(10, 10, 10, [](int, int, int) { return 0.5f; }));
    const std::vector<Vec3> points = positions(scatter(input, byVolumeDensity(2000.)));
    EXPECT_NEAR(1000., (double)points.size(), 1.);
    for (const Vec3& p : points) {
        EXPECT_TRUE(insideBlock(p, 10, 10, 10)) << p[0] << " " << p[1] << " " << p[2];
    }
}

TEST(GeoScatterVolume, FogSphereCountFollowsTheFalloff)
{
    double sum = 0.;
    for (int i = 0; i < kSphereSize; ++i) {
        for (int j = 0; j < kSphereSize; ++j) {
            for (int k = 0; k < kSphereSize; ++k) {
                sum += sphereField(i, j, k);
            }
        }
    }
    const double density = 4000.;
    const double expected = density * sum * kVoxel * kVoxel * kVoxel;
    const std::vector<Vec3> points = positions(scatter(fogSphere(), byVolumeDensity(density)));
    EXPECT_NEAR(expected, (double)points.size(), 3. * std::sqrt(expected));
    const double centre = 0.5 * (kSphereSize - 1) * kVoxel;
    for (const Vec3& p : points) {
        const double r = std::sqrt((p[0] - centre) * (p[0] - centre) + (p[1] - centre) * (p[1] - centre) + (p[2] - centre) * (p[2] - centre));
        EXPECT_LT(r, (kSphereRadius + 1.75) * kVoxel);
        EXPECT_GT(sphereFieldAt(p), 0.);
    }
}

TEST(GeoScatterVolume, ForceTotalCountIsExactInAVolume)
{
    GeoScatterParams params = unrelaxed();
    params.totalCount = 321;
    const GeoDetail input = volumeDetail(fogBlock(8, 8, 8, [](int i, int, int) { return (float)(i + 1); }));
    EXPECT_EQ(321u, positions(scatter(input, params)).size());
}

TEST(GeoScatterVolume, ZeroVoxelsGetNoPoints)
{
    const GeoDetail input = volumeDetail(fogBlock(20, 10, 10, [](int i, int, int) { return (i < 10) ? 0.f : 1.f; }));
    const std::vector<Vec3> points = positions(scatter(input, byVolumeDensity(2000.)));
    EXPECT_GT(points.size(), 500u);
    for (const Vec3& p : points) {
        EXPECT_GE(p[0], 9.5 * kVoxel - 1e-9);
    }
}

TEST(GeoScatterVolume, EmptyAndNegativeVolumesMakeNoPointsAndNoError)
{
    const GeoDetail empty = volumeDetail(fogBlock(0, 0, 0, [](int, int, int) { return 1.f; }));
    const GeoDetail negative = volumeDetail(fogBlock(6, 6, 6, [](int, int, int) { return -1.f; }));
    for (bool force : { false, true }) {
        GeoScatterParams params = byVolumeDensity(1000.);
        params.forceTotalCount = force;
        EXPECT_TRUE(positions(scatter(empty, params)).empty()) << force;
        EXPECT_TRUE(positions(scatter(negative, params)).empty()) << force;
    }
}

TEST(GeoScatterVolume, OtherValueTypesAreSkippedWithAWarning)
{
    geoInitializeOpenVDB();
    openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    grid->tree().setValueOn(openvdb::Coord(0, 0, 0), openvdb::Vec3s(1.f));
    std::string warning;
    const GeoDetail points = scatter(volumeDetail(grid, "vel"), byVolumeDensity(1000.), nullptr, &warning);
    EXPECT_TRUE(positions(points).empty());
    EXPECT_NE(std::string::npos, warning.find("volume")) << warning;
}

TEST(GeoScatterVolume, TheDensityAttributeScalesAVolume)
{
    const GeoDetail input = volumeDetail(fogBlock(10, 10, 10, [](int, int, int) { return 1.f; }));
    GeoScatterParams params = byVolumeDensity(500.);
    params.useDensityAttribute = true;
    params.densityAttribute = "scale";
    const GeoDetail scaled = withPrimitiveAttribute(input, "scale", eGeoStorageFloat32, [](GeoIndex) { return 2.; });
    EXPECT_NEAR(1000., (double)positions(scatter(scaled, params)).size(), 1.);
}

TEST(GeoScatterVolume, UseAreaFor2DVolumesCountsALayerByArea)
{
    const GeoDetail input = volumeDetail(fogBlock(10, 10, 1, [](int, int, int) { return 1.f; }));
    GeoScatterParams params = byVolumeDensity(100.);
    EXPECT_NEAR(10., (double)positions(scatter(input, params)).size(), 1.);
    params.useAreaFor2DVolumes = true;
    params.relaxPoints = true;
    const std::vector<Vec3> points = positions(scatter(input, params));
    EXPECT_NEAR(100., (double)points.size(), 1.);
    for (const Vec3& p : points) {
        EXPECT_NEAR(0., p[2], 1e-9);
    }
}

TEST(GeoScatterVolume, DensityRadiusUVWAndFieldOutputs)
{
    const GeoDetail input = volumeDetail(fogBlock(10, 4, 4, [](int i, int, int) { return (float)(1 + i); }));
    GeoScatterParams params = byVolumeDensity(100.);
    params.useOutputDensityAttribute = true;
    params.outputDensityAttribute = "rho";
    params.useOutputRadiusAttribute = true;
    params.usePrimUVWAttribute = true;
    params.usePrimNumAttribute = true;
    params.pointAttributes = "density";
    const GeoDetail points = scatter(input, params);
    const GeoAttribute* rho = points.findAttribute(eGeoAttribClassPoint, "rho");
    const GeoAttribute* radius = points.findAttribute(eGeoAttribClassPoint, "pscale");
    const GeoAttribute* uvw = points.findAttribute(eGeoAttribClassPoint, "sourceprimuv");
    const GeoAttribute* field = points.findAttribute(eGeoAttribClassPoint, "density");
    ASSERT_NE(nullptr, rho);
    ASSERT_NE(nullptr, radius);
    ASSERT_NE(nullptr, uvw);
    ASSERT_NE(nullptr, field);
    for (std::int32_t prim : sourcePrims(points)) {
        EXPECT_EQ(0, prim);
    }
    std::size_t checked = 0;
    points.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const std::size_t o = (std::size_t)offset;
        const Vec3 p = points.pointPosition(offset);
        for (int a = 0; a < 3; ++a) {
            EXPECT_NEAR(p[(std::size_t)a], kVoxel * uvw->get<float>(o, a), 1e-5);
        }
        const double x = uvw->get<float>(o, 0);
        const double y = uvw->get<float>(o, 1);
        const double z = uvw->get<float>(o, 2);
        // Inside the outer half voxels the trilinear field is exactly the linear ramp.
        if ((x < 0.) || (x > 9.) || (y < 0.) || (y > 3.) || (z < 0.) || (z > 3.)) {
            return;
        }
        ++checked;
        EXPECT_NEAR(1. + x, field->get<float>(o), 1e-4);
        EXPECT_NEAR(100. * (1. + x), rho->get<float>(o), 1e-2);
        EXPECT_NEAR(0.561 / std::cbrt(100. * (1. + x)), radius->get<float>(o), 1e-5);
    });
    EXPECT_GT(checked, 0u);
}

TEST(GeoScatterVolume, RelaxedPointsStayInTheVolumeAndSpreadOut)
{
    const GeoDetail input = volumeDetail(fogBlock(10, 10, 10, [](int, int, int) { return 1.f; }));
    GeoScatterParams params = byVolumeDensity(500.);
    const std::vector<Vec3> loose = positions(scatter(input, params));
    params.relaxPoints = true;
    params.relaxIterations = 20;
    const std::vector<Vec3> relaxed = positions(scatter(input, params));
    ASSERT_EQ(loose.size(), relaxed.size());
    for (const Vec3& p : relaxed) {
        EXPECT_TRUE(insideBlock(p, 10, 10, 10)) << p[0] << " " << p[1] << " " << p[2];
    }
    EXPECT_GT(smallestSpacing(relaxed), smallestSpacing(loose));
}

TEST(GeoScatterVolume, RelaxedPointsKeepAPositiveField)
{
    GeoScatterParams params = byVolumeDensity(3000.);
    params.relaxPoints = true;
    params.relaxIterations = 20;
    const std::vector<Vec3> points = positions(scatter(fogSphere(), params));
    EXPECT_GT(points.size(), 100u);
    for (const Vec3& p : points) {
        EXPECT_GT(sphereFieldAt(p), 0.) << p[0] << " " << p[1] << " " << p[2];
    }
}

TEST(GeoScatterVolume, VoxelsScatteredIndependentlyKeepDistantPoints)
{
    auto make = [](float left) {
        return volumeDetail(fogBlock(20, 6, 6, [left](int i, int, int) { return (i < 5) ? left : 1.f; }));
    };
    GeoScatterParams params = byVolumeDensity(3000.);
    params.scatterOnVoxelsIndependently = true;
    params.forceTotalCount = true;
    params.totalCount = 7;
    auto far = [](const std::vector<Vec3>& points) {
        std::set<Vec3> out;
        for (const Vec3& p : points) {
            if (p[0] > 6. * kVoxel) {
                out.insert(p);
            }
        }

        return out;
    };
    const std::vector<Vec3> before = positions(scatter(make(1.f), params));
    const std::vector<Vec3> after = positions(scatter(make(3.f), params));
    EXPECT_GT(before.size(), 7u);
    EXPECT_GT(after.size(), before.size());
    const std::set<Vec3> farBefore = far(before);
    EXPECT_FALSE(farBefore.empty());
    EXPECT_TRUE(farBefore == far(after));

    params.useMaxPointLimit = true;
    params.maxPointLimit = 50;
    std::string warning;
    EXPECT_EQ(50u, positions(scatter(make(1.f), params, nullptr, &warning)).size());
    EXPECT_FALSE(warning.empty());
}

TEST(GeoScatterVolume, MixedInputsScatterInOnePass)
{
    GeoDetailBuilder b { xyGrid(2) };
    geoAppendVDB(b, fogBlock(10, 10, 10, [](int, int, int) { return 1.f; }), "density");
    const GeoDetail input = b.finish();
    GeoScatterParams params = unrelaxed();
    params.totalCount = 500;
    params.usePrimNumAttribute = true;
    const GeoDetail points = scatter(input, params);
    std::set<std::int32_t> prims;
    for (std::int32_t prim : sourcePrims(points)) {
        prims.insert(prim);
    }
    EXPECT_EQ(500u, positions(points).size());
    EXPECT_TRUE(prims.count(4));
    EXPECT_TRUE(prims.count(0));
}

namespace {
GeoScatterParams
onPlane()
{
    GeoScatterParams params;
    params.generate = eGeoScatterGenerateOnProjectionPlane;
    params.densityScale = 50.;
    params.planeScale = { 1., 1., 1. };
    params.useOutputIDAttribute = true;

    return params;
}
} // anonymous namespace

TEST(GeoScatterProjection, RaisingACornerMovesNoPointElsewhere)
{
    const GeoScatterParams params = onPlane();
    const std::map<std::int64_t, Vec3> flat = byID(scatter(xzGrid(4, 4, -2., -2.), params));
    const std::map<std::int64_t, Vec3> raised = byID(scatter(xzGrid(4, 4, -2., -2., -1, 1.), params));

    ASSERT_FALSE(flat.empty());
    EXPECT_EQ(flat.size(), raised.size());
    int moved = 0;
    for (const auto& [id, p] : flat) {
        const auto found = raised.find(id);
        ASSERT_TRUE(found != raised.end()) << id;
        EXPECT_EQ(p[0], found->second[0]);
        EXPECT_EQ(p[2], found->second[2]);
        if ((p[0] < 1.) || (p[2] < 1.)) {
            EXPECT_NEAR(p[1], found->second[1], 1e-9);
        } else if (std::abs(p[1] - found->second[1]) > 1e-9) {
            ++moved;
        }
    }
    EXPECT_GT(moved, 0);
}

TEST(GeoScatterProjection, EnlargingTheSurfaceKeepsEveryPoint)
{
    const GeoScatterParams params = onPlane();
    const std::map<std::int64_t, Vec3> small = byID(scatter(xzGrid(4, 4, -2., -2.), params));
    const std::map<std::int64_t, Vec3> large = byID(scatter(xzGrid(6, 6, -3., -3.), params));

    ASSERT_FALSE(small.empty());
    EXPECT_GT(large.size(), small.size());
    for (const auto& [id, p] : small) {
        const auto found = large.find(id);
        ASSERT_TRUE(found != large.end()) << id;
        EXPECT_EQ(p[0], found->second[0]);
        EXPECT_EQ(p[2], found->second[2]);
        EXPECT_NEAR(p[1], found->second[1], 1e-9);
    }
}

TEST(GeoScatterProjection, AHoleRemovesOnlyThePointsOverIt)
{
    const GeoScatterParams params = onPlane();
    const std::map<std::int64_t, Vec3> whole = byID(scatter(xzGrid(4, 4, -2., -2.), params));
    // Quad 5 is x in [-1, 0], z in [-1, 0].
    const std::map<std::int64_t, Vec3> holed = byID(scatter(xzGrid(4, 4, -2., -2., 5), params));

    int removed = 0;
    for (const auto& [id, p] : whole) {
        const bool overHole = (p[0] > -1.) && (p[0] < 0.) && (p[2] > -1.) && (p[2] < 0.);
        const auto found = holed.find(id);
        if (overHole) {
            EXPECT_TRUE(found == holed.end()) << id;
            ++removed;
        } else {
            ASSERT_TRUE(found != holed.end()) << id;
            EXPECT_EQ(p, found->second);
        }
    }
    EXPECT_GT(removed, 0);
    EXPECT_EQ(whole.size(), holed.size() + (std::size_t)removed);
}

TEST(GeoScatterProjection, CountIsDensityTimesArea)
{
    GeoScatterParams params = onPlane();
    params.planeScale = { 1.7, 1., 1.3 };
    const GeoDetail points = scatter(xzGrid(4, 4, -2.2, -1.9), params);
    const double expected = 50. * 16.;

    EXPECT_NEAR(expected, (double)points.pointCount(), 3. * std::sqrt(expected));
}

TEST(GeoScatterProjection, TileEdgesAreNoTighterThanTileInsides)
{
    GeoScatterParams params = onPlane();
    params.relaxIterations = 20;
    const std::map<std::int64_t, Vec3> points = byID(scatter(xzGrid(4, 4, -2., -2.), params));
    double within = std::numeric_limits<double>::infinity();
    double across = std::numeric_limits<double>::infinity();
    for (auto a = points.begin(); a != points.end(); ++a) {
        for (auto b = std::next(a); b != points.end(); ++b) {
            const bool sameTile = (a->first >> 22) == (b->first >> 22);
            const double d = distance(a->second, b->second);
            (sameTile ? within : across) = std::min(sameTile ? within : across, d);
        }
    }
    ASSERT_TRUE(std::isfinite(within));
    ASSERT_TRUE(std::isfinite(across));
    EXPECT_GT(across, 0.5 * within);
}

TEST(GeoScatterProjection, ARotatedPlaneScattersAWall)
{
    GeoScatterParams params = onPlane();
    params.densityScale = 400.;
    params.planeRotate = { 90., 0., 0. };
    const GeoDetail points = scatter(xyGrid(2), params);
    const double expected = 400.;

    EXPECT_NEAR(expected, (double)points.pointCount(), 3. * std::sqrt(expected));
    for (const Vec3& p : positions(points)) {
        EXPECT_NEAR(0., p[2], 1e-9);
        EXPECT_GE(p[0], -1e-9);
        EXPECT_LE(p[0], 1. + 1e-9);
    }
}

TEST(GeoScatterProjection, AZeroPlaneScaleIsAnError)
{
    GeoScatterParams params = onPlane();
    params.planeScale = { 1., 0., 1. };
    GeoDetailBuilder out;
    std::string error;
    EXPECT_FALSE(scatterGeometry(xzGrid(2, 2, 0., 0.), params, nullptr, out, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoScatterProjection, TheLimitKeepsTheFirstPointsInOrder)
{
    auto ids = [](const GeoDetail& d) {
        std::vector<std::int64_t> out;
        const GeoAttribute* id = d.findAttribute(eGeoAttribClassPoint, "id");
        EXPECT_NE(nullptr, id);
        if (id) {
            d.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
                out.push_back(id->get<std::int64_t>((std::size_t)offset));
            });
        }

        return out;
    };
    for (bool randomize : { true, false }) {
        SCOPED_TRACE(randomize ? "randomized" : "in order");
        GeoScatterParams params = onPlane();
        params.randomizePointOrder = randomize;
        params.useMaxPointLimit = false;
        const std::vector<std::int64_t> all = ids(scatter(xzGrid(4, 4, -2., -2.), params));
        ASSERT_GT(all.size(), 100u);
        params.useMaxPointLimit = true;
        params.maxPointLimit = 100;
        std::string warning;
        const std::vector<std::int64_t> kept = ids(scatter(xzGrid(4, 4, -2., -2.), params, nullptr, &warning));
        EXPECT_EQ(std::vector<std::int64_t>(all.begin(), all.begin() + 100), kept);
        EXPECT_NE(std::string::npos, warning.find(std::to_string(all.size()))) << warning;
    }
}

TEST(GeoScatterProjection, TheRelaxRadiusCapIgnoresTheSurface)
{
    // At this radius half the small grid's bounding box diagonal would cap it, the large one's not.
    GeoScatterParams params = onPlane();
    params.planeScale = { 2., 1., 2. };
    params.scaleRadiiBy = 12.;
    params.useOutputRadiusAttribute = true;
    const GeoDetail smallPoints = scatter(xzGrid(1, 1, -0.5, -0.5), params);
    const std::map<std::int64_t, Vec3> small = byID(smallPoints);
    const std::map<std::int64_t, Vec3> large = byID(scatter(xzGrid(4, 4, -2., -2.), params));

    ASSERT_FALSE(small.empty());
    const GeoAttribute* radius = smallPoints.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_NE(nullptr, radius);
    EXPECT_GT(radius->get<float>(0), 0.75f);
    for (const auto& [id, p] : small) {
        const auto found = large.find(id);
        ASSERT_TRUE(found != large.end()) << id;
        EXPECT_EQ(p[0], found->second[0]);
        EXPECT_EQ(p[2], found->second[2]);
    }
}

TEST(GeoScatterProjection, TooManyPointsOrTilesForTheIDIsAnError)
{
    GeoScatterParams dense = onPlane();
    dense.densityScale = 1e7;
    GeoScatterParams tiny = onPlane();
    tiny.planeScale = { 1e-6, 1., 1e-6 };
    tiny.densityScale = 2e12;
    for (const GeoScatterParams& params : { dense, tiny }) {
        GeoDetailBuilder out;
        std::string error;
        EXPECT_FALSE(scatterGeometry(xzGrid(2, 2, 0., 0.), params, nullptr, out, &error));
        EXPECT_NE(std::string::npos, error.find("projection plane")) << error;
    }
}

class GeoScatterNodeTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _grid = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_grid != NULL);
        _nodes.push_back(_grid);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_grid->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeGrid);
    }

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        _grid.reset();
        BaseTest::TearDown();
    }

    NodePtr createScatter()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOSCATTER));
        EXPECT_TRUE(node != NULL);
        if (!node) {
            return node;
        }
        _nodes.push_back(node);
        connectNodes(_grid, node, 0, true);

        return node;
    }

    template <typename K>
    static std::shared_ptr<K> knob(const NodePtr& node,
                                   const char* name)
    {
        return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    NodePtr _grid;
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoScatterNodeTest, KnobsMatchTheParameterDefaults)
{
    NodePtr node = createScatter();
    ASSERT_TRUE(node != NULL);
    const GeoScatterParams d;

    const std::pair<const char*, bool> toggles[] = {
        { kGeoScatterParamScatterOnVoxelsIndependently, d.scatterOnVoxelsIndependently },
        { kGeoScatterParamForceTotalCount, d.forceTotalCount },
        { kGeoScatterParamUseDensityAttribute, d.useDensityAttribute },
        { kGeoScatterParamOverridePrimArea, d.overridePrimArea },
        { kGeoScatterParamUseAreaFor2DVolumes, d.useAreaFor2DVolumes },
        { kGeoScatterParamUseMaxPointLimit, d.useMaxPointLimit },
        { kGeoScatterParamUsePrimitiveSeedAttribute, d.usePrimitiveSeedAttribute },
        { kGeoScatterParamRandomizePointOrder, d.randomizePointOrder },
        { kGeoScatterParamShowProjectionPlane, false },
        { kGeoScatterParamRelaxPoints, d.relaxPoints },
        { kGeoScatterParamUseGeometricNormals, d.useGeometricNormals },
        { kGeoScatterParamUseMaxRelaxRadius, d.useMaxRelaxRadius },
        { kGeoScatterParamUsePrimNumAttribute, d.usePrimNumAttribute },
        { kGeoScatterParamUsePrimUVWAttribute, d.usePrimUVWAttribute },
        { kGeoScatterParamUseOutputDensityAttribute, d.useOutputDensityAttribute },
        { kGeoScatterParamUseOutputRadiusAttribute, d.useOutputRadiusAttribute },
        { kGeoScatterParamUseOutputIDAttribute, d.useOutputIDAttribute },
        { kGeoScatterParamOutputRadiusAndDensityInTextureSpace, d.outputRadiusAndDensityInTextureSpace },
    };
    for (const auto& [name, value] : toggles) {
        KnobBoolPtr k = knob<KnobBool>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, int> integers[] = {
        { kGeoScatterParamTotalCount, d.totalCount },
        { kGeoScatterParamMaxPointLimit, d.maxPointLimit },
        { kGeoScatterParamGlobalSeed, d.globalSeed },
        { kGeoScatterParamRelaxIterations, d.relaxIterations },
    };
    for (const auto& [name, value] : integers) {
        KnobIntPtr k = knob<KnobInt>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, double> numbers[] = {
        { kGeoScatterParamDensityScale, d.densityScale },
        { kGeoScatterParamScaleRadiiBy, d.scaleRadiiBy },
        { kGeoScatterParamMaxRelaxRadius, d.maxRelaxRadius },
    };
    for (const auto& [name, value] : numbers) {
        KnobDoublePtr k = knob<KnobDouble>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    const std::pair<const char*, std::array<double, 3>> vectors[] = {
        { kGeoScatterParamPlaneTranslate, d.planeTranslate },
        { kGeoScatterParamPlaneRotate, d.planeRotate },
        { kGeoScatterParamPlaneScale, d.planeScale },
    };
    for (const auto& [name, value] : vectors) {
        KnobDoublePtr k = knob<KnobDouble>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        ASSERT_EQ(3, k->getDimension()) << name;
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(value[(std::size_t)i], k->getValue(i)) << name << " " << i;
        }
    }
    const std::pair<const char*, std::string> strings[] = {
        { kGeoScatterParamGroup, d.group },
        { kGeoScatterParamDensityAttribute, d.densityAttribute },
        { kGeoScatterParamPrimArea, d.primArea },
        { kGeoScatterParamUVAttribute, d.uvAttribute },
        { kGeoScatterParamCountPerPrimAttribute, d.countPerPrimAttribute },
        { kGeoScatterParamPrimitiveSeedAttribute, d.primitiveSeedAttribute },
        { kGeoScatterParamPrimNumAttribute, d.primNumAttribute },
        { kGeoScatterParamPrimUVWAttribute, d.primUVWAttribute },
        { kGeoScatterParamOutputDensityAttribute, d.outputDensityAttribute },
        { kGeoScatterParamOutputRadiusAttribute, d.outputRadiusAttribute },
        { kGeoScatterParamOutputIDAttribute, d.outputIDAttribute },
        { kGeoScatterParamPointAttributes, d.pointAttributes },
        { kGeoScatterParamVertexAttributes, d.vertexAttributes },
        { kGeoScatterParamPrimitiveAttributes, d.primitiveAttributes },
        { kGeoScatterParamDetailAttributes, d.detailAttributes },
        { kGeoScatterParamDetailAsDetail, d.detailAsDetail },
    };
    for (const auto& [name, value] : strings) {
        KnobStringPtr k = knob<KnobString>(node, name);
        ASSERT_TRUE(k != NULL) << name;
        EXPECT_EQ(value, k->getValue()) << name;
    }
    KnobChoicePtr generate = knob<KnobChoice>(node, kGeoScatterParamGenerate);
    ASSERT_TRUE(generate != NULL);
    EXPECT_EQ((int)d.generate, generate->getValue());
    EXPECT_EQ(4, generate->getNumEntries());
    KnobChoicePtr channel = knob<KnobChoice>(node, kGeoScatterParamDensityTextureChannel);
    ASSERT_TRUE(channel != NULL);
    EXPECT_EQ((int)eGeoScatterTextureChannelLuminance, channel->getValue());
    EXPECT_EQ(5, channel->getNumEntries());
}

TEST_F(GeoScatterNodeTest, TheNodeScattersWhatTheFunctionDoes)
{
    NodePtr node = createScatter();
    ASSERT_TRUE(node != NULL);
    knob<KnobInt>(node, kGeoScatterParamTotalCount)->setValue(300);
    knob<KnobBool>(node, kGeoScatterParamUseOutputIDAttribute)->setValue(true);

    GeoDetailConstPtr first;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &first, &error)) << error;
    ASSERT_TRUE(first != NULL);
    EXPECT_EQ(300, first->pointCount());
    EXPECT_NE(nullptr, first->findAttribute(eGeoAttribClassPoint, "id"));

    knob<KnobInt>(node, kGeoScatterParamGlobalSeed)->setValue(5);
    GeoDetailConstPtr reseeded;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &reseeded, &error)) << error;
    ASSERT_TRUE(reseeded != NULL);
    EXPECT_EQ(300, reseeded->pointCount());
    EXPECT_NE(positions(*first), positions(*reseeded));
}

TEST_F(GeoScatterNodeTest, TheProjectionPlaneHandleShowsOnlyWhenAsked)
{
    NodePtr node = createScatter();
    ASSERT_TRUE(node != NULL);
    const GeoScatter* effect = dynamic_cast<const GeoScatter*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    std::vector<GeoNodeHandle> handles;
    EXPECT_FALSE(effect->getGeoNodeHandles(1., &handles));

    knob<KnobChoice>(node, kGeoScatterParamGenerate)->setValue((int)eGeoScatterGenerateOnProjectionPlane);
    EXPECT_FALSE(effect->getGeoNodeHandles(1., &handles));
    knob<KnobBool>(node, kGeoScatterParamShowProjectionPlane)->setValue(true);
    KnobDoublePtr translate = knob<KnobDouble>(node, kGeoScatterParamPlaneTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValue(2., ViewSpec::all(), 0);
    handles.clear();
    ASSERT_TRUE(effect->getGeoNodeHandles(1., &handles));
    ASSERT_EQ(1u, handles.size());
    EXPECT_NEAR(2., handles.front().origin[0], 1e-9);
    ASSERT_EQ(2u, handles.front().outline.size());
    // The tile is Plane Scale wide, 10 by default.
    const std::vector<GeoNodeHandle::Vec3>& square = handles.front().outline.front();
    ASSERT_EQ(5u, square.size());
    EXPECT_NEAR(-3., square[0][0], 1e-9);
    EXPECT_NEAR(7., square[1][0], 1e-9);
}

namespace {

// One polygon per corner list, in the XY plane, each corner its own point.
GeoDetail
xyPolygons(const std::vector<std::vector<std::array<double, 2>>>& polygons)
{
    GeoDetailBuilder b;
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> vertices;
    for (const std::vector<std::array<double, 2>>& polygon : polygons) {
        const GeoOffset first = b.appendPoints((GeoIndex)polygon.size());
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            b.setPointPosition(first + (GeoOffset)i, polygon[i][0], polygon[i][1], 0.);
            vertices.push_back(first + (GeoOffset)i);
        }
        counts.push_back((std::int32_t)polygon.size());
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, vertices);

    return b.finish();
}

// An L of area 3 starting at a corner that does not see the whole of it, so a fan from the first
// corner reaches outside it.
const std::vector<std::array<double, 2>> kLShape { { 2., 0. }, { 2., 1. }, { 1., 1. }, { 1., 2. }, { 0., 2. }, { 0., 0. } };

// A 4 by 4 square with a 2 by 2 hole bridged in from its first corner, area 12.
const std::vector<std::array<double, 2>> kBridgedSquare { { 0., 0. }, { 1., 1. }, { 1., 3. }, { 3., 3. }, { 3., 1. }, { 1., 1. }, { 0., 0. }, { 4., 0. }, { 4., 4. }, { 0., 4. } };

// Scatters Total Count points over input without relaxing them; each point's source primitive and
// position, in point order.
std::vector<std::pair<std::int32_t, Vec3>>
scatterOnPolygons(const GeoDetail& input,
                  int totalCount)
{
    GeoScatterParams params;
    params.totalCount = totalCount;
    params.relaxPoints = false;
    params.usePrimNumAttribute = true;
    const GeoDetail points = scatter(input, params);
    const std::vector<std::int32_t> prims = sourcePrims(points);
    const std::vector<Vec3> at = positions(points);
    std::vector<std::pair<std::int32_t, Vec3>> out;
    for (std::size_t i = 0; i < std::min(prims.size(), at.size()); ++i) {
        out.emplace_back(prims[i], at[i]);
    }

    return out;
}

} // namespace

TEST(GeoScatterConcave, LShapedPolygonKeepsEveryPointInsideInProportionToArea)
{
    // A unit square beside the L takes a quarter of the points: the L's area is 3.
    const GeoDetail input = xyPolygons({ kLShape, { { 5., 0. }, { 6., 0. }, { 6., 1. }, { 5., 1. } } });
    const GeoSurfaceSampler sampler(input, nullptr);
    EXPECT_NEAR(4., sampler.total(), 1e-9);

    const int total = 4000;
    const std::vector<std::pair<std::int32_t, Vec3>> points = scatterOnPolygons(input, total);
    ASSERT_EQ((std::size_t)total, points.size());
    int onL = 0;
    const double tol = 1e-9;
    for (const std::pair<std::int32_t, Vec3>& point : points) {
        const Vec3& p = point.second;
        EXPECT_NEAR(0., p[2], tol);
        if (point.first == 0) {
            ++onL;
            EXPECT_TRUE((p[0] >= -tol) && (p[0] <= 2. + tol) && (p[1] >= -tol) && (p[1] <= 2. + tol)) << p[0] << ", " << p[1];
            EXPECT_FALSE((p[0] > 1. + tol) && (p[1] > 1. + tol)) << "outside the L at " << p[0] << ", " << p[1];
        } else {
            EXPECT_EQ(1, point.first);
            EXPECT_TRUE((p[0] >= 5. - tol) && (p[0] <= 6. + tol) && (p[1] >= -tol) && (p[1] <= 1. + tol)) << p[0] << ", " << p[1];
        }
    }
    EXPECT_NEAR(0.75 * total, (double)onL, 0.05 * total);

    // The same input scatters the same points.
    EXPECT_EQ(points, scatterOnPolygons(input, total));
}

TEST(GeoScatterConcave, BridgedHolePolygonLeavesTheHoleEmpty)
{
    // A 2 by 2 square beside the bridged square takes a quarter of the points: its area is 12.
    const GeoDetail input = xyPolygons({ kBridgedSquare, { { 6., 0. }, { 8., 0. }, { 8., 2. }, { 6., 2. } } });
    const GeoSurfaceSampler sampler(input, nullptr);
    EXPECT_NEAR(16., sampler.total(), 1e-9);

    const int total = 4000;
    const std::vector<std::pair<std::int32_t, Vec3>> points = scatterOnPolygons(input, total);
    ASSERT_EQ((std::size_t)total, points.size());
    int onSquare = 0;
    const double tol = 1e-9;
    for (const std::pair<std::int32_t, Vec3>& point : points) {
        const Vec3& p = point.second;
        EXPECT_NEAR(0., p[2], tol);
        if (point.first == 0) {
            ++onSquare;
            EXPECT_TRUE((p[0] >= -tol) && (p[0] <= 4. + tol) && (p[1] >= -tol) && (p[1] <= 4. + tol)) << p[0] << ", " << p[1];
            EXPECT_FALSE((p[0] > 1. + tol) && (p[0] < 3. - tol) && (p[1] > 1. + tol) && (p[1] < 3. - tol)) << "in the hole at " << p[0] << ", " << p[1];
        } else {
            EXPECT_EQ(1, point.first);
            EXPECT_TRUE((p[0] >= 6. - tol) && (p[0] <= 8. + tol) && (p[1] >= -tol) && (p[1] <= 2. + tol)) << p[0] << ", " << p[1];
        }
    }
    EXPECT_NEAR(0.75 * total, (double)onSquare, 0.05 * total);
}

TEST(GeoPolygonTriangles, ConvexPolygonsStayAFanAndConcaveOnesCoverTheirArea)
{
    const std::vector<GeoSampleVec3> pentagon { { 0., 0., 0. }, { 2., 0., 0. }, { 3., 1., 0. }, { 1., 2., 0. }, { -1., 1., 0. } };
    const std::vector<std::array<std::size_t, 3>> fan = geoPolygonTriangles(pentagon);
    ASSERT_EQ(3u, fan.size());
    for (std::size_t k = 0; k < fan.size(); ++k) {
        EXPECT_EQ(0u, fan[k][0]);
        EXPECT_EQ(k + 1, fan[k][1]);
        EXPECT_EQ(k + 2, fan[k][2]);
    }

    const auto signedArea = [](const std::vector<GeoSampleVec3>& c, const std::array<std::size_t, 3>& t) {
        return 0.5 * ((c[t[1]][0] - c[t[0]][0]) * (c[t[2]][1] - c[t[0]][1]) - (c[t[1]][1] - c[t[0]][1]) * (c[t[2]][0] - c[t[0]][0]));
    };
    for (const std::pair<const std::vector<std::array<double, 2>>*, double>& shape :
         { std::make_pair(&kLShape, 3.), std::make_pair(&kBridgedSquare, 12.) }) {
        std::vector<GeoSampleVec3> corners;
        for (const std::array<double, 2>& c : *shape.first) {
            corners.push_back({ c[0], c[1], 0. });
        }
        double area = 0.;
        for (const std::array<std::size_t, 3>& t : geoPolygonTriangles(corners)) {
            const double a = signedArea(corners, t);
            EXPECT_GE(a, -1e-12);
            area += a;
        }
        EXPECT_NEAR(shape.second, area, 1e-9);
    }
}
