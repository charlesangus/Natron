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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoRay.h"

NATRON_NAMESPACE_USING

static_assert(GeoRay::kNodeSpec.outputKind == eDataKindGeometry, "GeoRay produces geometry");

namespace {
// The sphere's tessellation puts hits inside the true surface by at most about this.
constexpr double kTolerance = 0.01;

GeoDetail
unitSphere()
{
    GeoShapeParams params;
    params.shape = eGeoShapeSphere;
    params.sphereRadius = 1.;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);

    return builder.finish();
}

GeoDetail
gridAbove(double y)
{
    GeoShapeParams params;
    params.shape = eGeoShapeGrid;
    params.gridSize = { 1., 1. };
    params.gridRows = 10;
    params.gridColumns = 10;
    GeoDetailBuilder builder;
    buildGeoShape(params, builder);
    std::vector<GeoOffset> points;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        points.push_back(p);
    });
    for (GeoOffset p : points) {
        const std::array<double, 3> q = builder.detail().pointPosition(p);
        builder.setPointPosition(p, q[0], y, q[2]);
    }

    return builder.finish();
}

double
radiusOf(const GeoDetail& detail,
         GeoOffset point)
{
    const std::array<double, 3> p = detail.pointPosition(point);

    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

GeoDetail
cast(const GeoDetail& collision,
     const GeoRayParams& params,
     double y = 3.)
{
    GeoDetailBuilder builder(gridAbove(y));
    std::string error;
    EXPECT_TRUE(geoRay(builder, collision, params, &error)) << error;

    return builder.finish();
}

int
hitPrimitive(const GeoDetail& detail,
             GeoOffset point)
{
    return detail.findAttribute(eGeoAttribClassPoint, "hitprim")->get<std::int32_t>((std::size_t)point);
}
} // anonymous namespace

TEST(GeoRay, ProjectedGridLandsOnTheSphere)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.putHitPrimitive = true;
    params.putHitDistance = true;
    const GeoDetail out = cast(sphere, params);

    int count = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_NEAR(1., radiusOf(out, p), kTolerance);
        EXPECT_GE(hitPrimitive(out, p), 0);
        const double dist = out.findAttribute(eGeoAttribClassPoint, "dist")->get<float>((std::size_t)p);
        EXPECT_NEAR(3. - out.pointPosition(p)[1], dist, 1e-4);
        ++count;
    });
    EXPECT_EQ(121, count);
}

TEST(GeoRay, MinimumDistanceLandsOnTheSphere)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.method = eGeoRayMethodMinimumDistance;
    params.putHitPrimitive = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_NEAR(1., radiusOf(out, p), kTolerance);
        EXPECT_GE(hitPrimitive(out, p), 0);
    });
}

TEST(GeoRay, ARayAwayFromTheSphereMissesAndLeavesThePointsAlone)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.direction = { 0., 1., 0. };
    params.putHitPrimitive = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_EQ(-1, hitPrimitive(out, p));
        EXPECT_DOUBLE_EQ(3., out.pointPosition(p)[1]);
    });
}

TEST(GeoRay, ReverseRaysTurnsAMissIntoAHit)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.direction = { 0., 1., 0. };
    params.reverseRays = true;
    params.putHitPrimitive = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_GE(hitPrimitive(out, p), 0);
    });
}

TEST(GeoRay, MaxDistanceShorterThanTheGapMisses)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.useMaxDistance = true;
    params.maxDistance = 1.;
    params.putHitPrimitive = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_EQ(-1, hitPrimitive(out, p));
    });
}

TEST(GeoRay, FarthestSurfaceHitsTheFarSideOfTheSphere)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.intersectFarthestSurface = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_LT(out.pointPosition(p)[1], -0.6);
        EXPECT_NEAR(1., radiusOf(out, p), kTolerance);
    });
}

TEST(GeoRay, WithoutTransformPointsOnlyTheAttributesAreWritten)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.transformPoints = false;
    params.putHitPrimitive = true;
    const GeoDetail out = cast(sphere, params);

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        EXPECT_DOUBLE_EQ(3., out.pointPosition(p)[1]);
        EXPECT_GE(hitPrimitive(out, p), 0);
    });
}

TEST(GeoRay, IntersectionNormalPointsAlongTheSurfaceNormal)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.pointIntersectionNormal = true;
    const GeoDetail out = cast(sphere, params);

    const GeoAttribute* n = out.findAttribute(eGeoAttribClassPoint, "N");
    ASSERT_NE(nullptr, n);
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        const std::array<double, 3> q = out.pointPosition(p);
        const double r = radiusOf(out, p);
        const double dot = (n->get<float>((std::size_t)p, 0) * q[0] + n->get<float>((std::size_t)p, 1) * q[1] + n->get<float>((std::size_t)p, 2) * q[2]) / r;
        EXPECT_GT(std::abs(dot), 0.98);
    });
}

TEST(GeoRay, ImportedVertexAttributeIsInterpolatedAtTheHit)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.importAttributes = "uv";
    const GeoDetail out = cast(sphere, params);

    const GeoAttribute* uv = out.findAttribute(eGeoAttribClassPoint, "uv");
    ASSERT_NE(nullptr, uv);
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        for (int c = 0; c < 2; ++c) {
            const float v = uv->get<float>((std::size_t)p, c);
            EXPECT_GE(v, -1e-5f);
            EXPECT_LE(v, 1.f + 1e-5f);
        }
    });
}

TEST(GeoRay, NormalDirectionWithoutNIsAnErrorNamingN)
{
    const GeoDetail sphere = unitSphere();
    GeoRayParams params;
    params.directionFrom = eGeoRayDirectionFromNormal;
    GeoDetailBuilder builder(gridAbove(3.));
    std::string error;
    EXPECT_FALSE(geoRay(builder, sphere, params, &error));
    EXPECT_NE(std::string::npos, error.find("\"N\"")) << error;
}
