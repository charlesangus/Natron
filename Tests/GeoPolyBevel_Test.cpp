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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPolyBevel.h"

NATRON_NAMESPACE_USING

static_assert(GeoPolyBevel::kNodeSpec.outputKind == eDataKindGeometry, "GeoPolyBevel produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

const double kTolerance = 1e-5;

// An axis-aligned box centred on the origin with outward-facing quads; point i sits at the
// corner whose x, y and z signs are bits 0, 1 and 2 of i.
GeoDetail
box(double sx,
    double sy,
    double sz,
    bool withMass)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(8);
    for (int i = 0; i < 8; ++i) {
        builder.setPointPosition(first + i, (i & 1 ? 0.5 : -0.5) * sx, (i & 2 ? 0.5 : -0.5) * sy, (i & 4 ? 0.5 : -0.5) * sz);
    }
    if (withMass) {
        GeoAttribute& mass = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "mass", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
        for (int i = 0; i < 8; ++i) {
            mass.set<float>(static_cast<std::size_t>(first + i), static_cast<float>((i & 1 ? 0.5 : -0.5) * sx + 0.5));
        }
    }
    const std::vector<std::int32_t> counts(6, 4);
    const std::vector<GeoOffset> points = {
        0,
        2,
        3,
        1,
        4,
        5,
        7,
        6,
        0,
        1,
        5,
        4,
        2,
        6,
        7,
        3,
        0,
        4,
        6,
        2,
        1,
        3,
        7,
        5,
    };
    std::vector<GeoOffset> offsets;
    for (const GeoOffset p : points) {
        offsets.push_back(first + p);
    }
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, offsets);

    return builder.finish();
}

GeoDetail
cube()
{
    return box(1., 1., 1., false);
}

bool
bevel(const GeoDetail& input,
      const GeoPolyBevelParams& params,
      GeoDetail* output,
      std::string* error,
      std::string* info)
{
    GeoDetailBuilder builder(input);
    const bool ok = geoPolyBevel(builder, params, error, info);
    *output = builder.finish();

    return ok;
}

GeoDetail
bevelled(const GeoDetail& input,
         const GeoPolyBevelParams& params,
         std::string* info)
{
    GeoDetail output;
    std::string error;
    const bool ok = bevel(input, params, &output, &error, info);
    EXPECT_TRUE(ok) << error;

    return output;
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

std::vector<Vec3>
corners(const GeoDetail& detail,
        GeoOffset prim)
{
    std::vector<Vec3> out;
    const GeoVertexRange range = detail.primitiveVertices(prim);
    for (GeoOffset c = 0; c < range.count; ++c) {
        out.push_back(detail.pointPosition(detail.vertexPoint(range.start + c)));
    }

    return out;
}

// The polygon's area-weighted normal.
Vec3
areaVector(const std::vector<Vec3>& polygon)
{
    Vec3 n { 0., 0., 0. };
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const Vec3& p = polygon[i];
        const Vec3& q = polygon[(i + 1) % polygon.size()];
        n[0] += 0.5 * (p[1] * q[2] - p[2] * q[1]);
        n[1] += 0.5 * (p[2] * q[0] - p[0] * q[2]);
        n[2] += 0.5 * (p[0] * q[1] - p[1] * q[0]);
    }

    return n;
}

Vec3
centroid(const std::vector<Vec3>& polygon)
{
    Vec3 c { 0., 0., 0. };
    for (const Vec3& p : polygon) {
        for (int k = 0; k < 3; ++k) {
            c[static_cast<std::size_t>(k)] += p[static_cast<std::size_t>(k)] / static_cast<double>(polygon.size());
        }
    }

    return c;
}

int
groupSize(const GeoDetail& detail,
          const std::string& name)
{
    const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPrimitive, name);
    if (!group) {
        return -1;
    }
    int count = 0;
    for (const GeoOffset prim : livePrimitives(detail)) {
        count += group->contains(prim) ? 1 : 0;
    }

    return count;
}

// Counts the non-degenerate polygons that face the box's centre rather than away from it.
int
invertedFaces(const GeoDetail& detail)
{
    int inverted = 0;
    for (const GeoOffset prim : livePrimitives(detail)) {
        const std::vector<Vec3> polygon = corners(detail, prim);
        const Vec3 n = areaVector(polygon);
        const double area = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (area < 1e-6) {
            continue;
        }
        const Vec3 c = centroid(polygon);
        if (n[0] * c[0] + n[1] * c[1] + n[2] * c[2] <= 0.) {
            ++inverted;
        }
    }

    return inverted;
}
} // anonymous namespace

TEST(GeoPolyBevel, AllCubeEdgesOneDivision)
{
    GeoPolyBevelParams params;
    params.offset = 0.1;
    params.divisions = 1;
    std::string info;
    const GeoDetail out = bevelled(cube(), params, &info);

    EXPECT_EQ(livePrimitives(out).size(), 26u);
    EXPECT_EQ(groupSize(out, "edgeBevel"), 12);
    EXPECT_EQ(groupSize(out, "cornerBevel"), 8);
    EXPECT_TRUE(info.empty()) << info;
    int triangles = 0;
    for (const GeoOffset prim : livePrimitives(out)) {
        triangles += out.primitiveVertices(prim).count == 3 ? 1 : 0;
    }
    EXPECT_EQ(triangles, 8);

    Vec3 lo { 1e9, 1e9, 1e9 };
    Vec3 hi { -1e9, -1e9, -1e9 };
    for (const GeoOffset point : livePoints(out)) {
        const Vec3 p = out.pointPosition(point);
        for (std::size_t k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    for (std::size_t k = 0; k < 3; ++k) {
        EXPECT_NEAR(lo[k], -0.5, kTolerance);
        EXPECT_NEAR(hi[k], 0.5, kTolerance);
    }
    EXPECT_EQ(livePoints(out).size(), 24u);
    EXPECT_EQ(invertedFaces(out), 0);
}

TEST(GeoPolyBevel, RoundProfileFollowsTheArc)
{
    GeoPolyBevelParams params;
    params.offset = 0.1;
    params.divisions = 4;
    params.profileShape = eGeoPolyBevelProfileShapeRound;
    std::string info;
    const GeoDetail out = bevelled(cube(), params, &info);

    const GeoElementGroup* edges = out.findGroup(eGeoAttribClassPrimitive, "edgeBevel");
    ASSERT_TRUE(edges != nullptr);
    int strips = 0;
    for (const GeoOffset prim : livePrimitives(out)) {
        if (!edges->contains(prim)) {
            continue;
        }
        ++strips;
        for (const Vec3& p : corners(out, prim)) {
            double distance2 = 0.;
            for (std::size_t k = 0; k < 3; ++k) {
                const double inside = std::clamp(p[k], -0.4, 0.4);
                distance2 += (p[k] - inside) * (p[k] - inside);
            }
            EXPECT_NEAR(std::sqrt(distance2), 0.1, kTolerance) << p[0] << " " << p[1] << " " << p[2];
        }
    }
    EXPECT_EQ(strips, 12 * 4);
    EXPECT_EQ(invertedFaces(out), 0);
}

TEST(GeoPolyBevel, ClampOverlapKeepsFacesFromTurningOver)
{
    const GeoDetail input = box(2., 1., 0.4, false);
    GeoPolyBevelParams params;
    params.divisions = 1;

    params.offset = 5.;
    params.clampOverlap = true;
    std::string info;
    const GeoDetail clamped = bevelled(input, params, &info);
    EXPECT_FALSE(info.empty());
    EXPECT_EQ(invertedFaces(clamped), 0);

    params.offset = 0.3;
    params.clampOverlap = false;
    info.clear();
    const GeoDetail unclamped = bevelled(input, params, &info);
    EXPECT_TRUE(info.empty()) << info;
    EXPECT_GT(invertedFaces(unclamped), 0);
}

TEST(GeoPolyBevel, PointBevelCutsOneCorner)
{
    GeoPolyBevelParams params;
    params.group = "0";
    params.groupType = eGeoPolyBevelGroupTypePoints;
    params.offset = 0.25;
    std::string info;
    const GeoDetail out = bevelled(cube(), params, &info);

    const std::vector<GeoOffset> prims = livePrimitives(out);
    EXPECT_EQ(prims.size(), 7u);
    int triangles = 0;
    int pentagons = 0;
    for (const GeoOffset prim : prims) {
        const GeoOffset count = out.primitiveVertices(prim).count;
        triangles += count == 3 ? 1 : 0;
        pentagons += count == 5 ? 1 : 0;
    }
    EXPECT_EQ(triangles, 1);
    EXPECT_EQ(pentagons, 3);
    EXPECT_EQ(groupSize(out, "pointBevel"), 1);
    EXPECT_EQ(livePoints(out).size(), 10u);
    for (const GeoOffset point : livePoints(out)) {
        const Vec3 p = out.pointPosition(point);
        EXPECT_GT(p[0] + p[1] + p[2], -1.5 + 0.25 - kTolerance);
    }
    EXPECT_EQ(invertedFaces(out), 0);
}

TEST(GeoPolyBevel, NonManifoldEdgeIsAnError)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(8);
    const double positions[8][3] = {
        { 0., 0., 0. },
        { 1., 0., 0. },
        { 0., 1., 0. },
        { 1., 1., 0. },
        { 0., 0., 1. },
        { 1., 0., 1. },
        { 0., -1., 0. },
        { 1., -1., 0. },
    };
    for (int i = 0; i < 8; ++i) {
        builder.setPointPosition(first + i, positions[i][0], positions[i][1], positions[i][2]);
    }
    const std::vector<std::int32_t> counts(3, 4);
    const std::vector<GeoOffset> points = {
        first + 0,
        first + 1,
        first + 3,
        first + 2,
        first + 1,
        first + 0,
        first + 4,
        first + 5,
        first + 0,
        first + 1,
        first + 7,
        first + 6,
    };
    builder.appendPrimitives(eGeoPrimitivePolygon, counts, points);
    const GeoDetail input = builder.finish();

    GeoPolyBevelParams params;
    GeoDetail output;
    std::string error;
    std::string info;
    EXPECT_FALSE(bevel(input, params, &output, &error, &info));
    EXPECT_NE(error.find("GeoClean"), std::string::npos) << error;
}

TEST(GeoPolyBevel, PointAttributesAreInterpolated)
{
    GeoPolyBevelParams params;
    params.offset = 0.1;
    params.divisions = 3;
    std::string info;
    const GeoDetail out = bevelled(box(1., 1., 1., true), params, &info);

    const GeoAttribute* mass = out.findAttribute(eGeoAttribClassPoint, "mass");
    ASSERT_TRUE(mass != nullptr);
    const GeoElementGroup* edges = out.findGroup(eGeoAttribClassPrimitive, "edgeBevel");
    const GeoElementGroup* cornerPatches = out.findGroup(eGeoAttribClassPrimitive, "cornerBevel");
    ASSERT_TRUE(edges != nullptr);
    ASSERT_TRUE(cornerPatches != nullptr);
    int checked = 0;
    // Points on the cut faces are blends of a cube corner and its neighbours, along which mass
    // is linear in x; patch interiors are not, as their negative blend weights are dropped.
    for (const GeoOffset prim : livePrimitives(out)) {
        if (edges->contains(prim) || cornerPatches->contains(prim)) {
            continue;
        }
        const GeoVertexRange range = out.primitiveVertices(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            const GeoOffset point = out.vertexPoint(range.start + c);
            EXPECT_NEAR(mass->get<float>(static_cast<std::size_t>(point), 0), out.pointPosition(point)[0] + 0.5, kTolerance);
            ++checked;
        }
    }
    EXPECT_EQ(checked, 24);
}

TEST(GeoPolyBevel, ResultsAreDeterministic)
{
    GeoPolyBevelParams params;
    params.offset = 0.15;
    params.divisions = 3;
    std::string info;
    const GeoDetail a = bevelled(cube(), params, &info);
    const GeoDetail b = bevelled(cube(), params, &info);

    const std::vector<GeoOffset> primsA = livePrimitives(a);
    const std::vector<GeoOffset> primsB = livePrimitives(b);
    ASSERT_EQ(primsA.size(), primsB.size());
    for (std::size_t i = 0; i < primsA.size(); ++i) {
        const std::vector<Vec3> pa = corners(a, primsA[i]);
        const std::vector<Vec3> pb = corners(b, primsB[i]);
        ASSERT_EQ(pa.size(), pb.size());
        for (std::size_t c = 0; c < pa.size(); ++c) {
            EXPECT_EQ(pa[c], pb[c]);
        }
    }
}

TEST(GeoPolyBevel, ZeroOffsetLeavesTheInputAlone)
{
    GeoPolyBevelParams params;
    params.offset = 0.;
    std::string info;
    const GeoDetail out = bevelled(cube(), params, &info);
    EXPECT_EQ(livePrimitives(out).size(), 6u);
    EXPECT_EQ(livePoints(out).size(), 8u);
}

TEST(GeoPolyBevel, EdgeGroupsFollowTheBevel)
{
    GeoDetailBuilder builder(cube());
    GeoEdgeGroup& rim = builder.addEdgeGroup("rim");
    rim.add(0, 1);
    rim.add(1, 3);
    rim.add(6, 7);
    const GeoDetail input = builder.finish();

    GeoPolyBevelParams params;
    params.group = "p0-1";
    params.groupType = eGeoPolyBevelGroupTypeEdges;
    params.offset = 0.1;
    params.divisions = 1;
    std::string info;
    const GeoDetail out = bevelled(input, params, &info);

    const GeoEdgeGroup* group = out.findEdgeGroup("rim");
    ASSERT_TRUE(group != nullptr);
    const std::set<GeoEdge> live = geoAllEdges(out);
    bool shortened = false;
    int alongBevel = 0;
    for (const GeoEdge& e : group->edges()) {
        EXPECT_TRUE(live.count(e) != 0) << "member " << e.p0 << "-" << e.p1 << " is not an edge of the output";
        EXPECT_TRUE(e.p0 > 1) << "member " << e.p0 << "-" << e.p1 << " uses a bevelled point";
        if (e.p0 == 3 || e.p1 == 3) {
            shortened = true;
        } else if (e.p0 >= 8) {
            const Vec3 a = out.pointPosition(e.p0);
            const Vec3 b = out.pointPosition(e.p1);
            EXPECT_NEAR(std::abs(a[0] - b[0]), 1., kTolerance);
            ++alongBevel;
        }
    }
    EXPECT_TRUE(group->contains(6, 7));
    EXPECT_TRUE(shortened);
    EXPECT_EQ(alongBevel, 2);
}
