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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoBend.h"
#include "Engine/Nodes/Geometry/GeoMountain.h"

NATRON_NAMESPACE_USING

static_assert(GeoBend::kNodeSpec.outputKind == eDataKindGeometry, "GeoBend produces geometry");
static_assert(GeoMountain::kNodeSpec.outputKind == eDataKindGeometry, "GeoMountain produces geometry");

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTolerance = 1e-5;

typedef std::array<double, 3> V3;

GeoDetail
pointsDetail(const std::vector<V3>& points,
             const std::vector<V3>* normals = nullptr)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, points[i][0], points[i][1], points[i][2]);
    }
    if (normals) {
        GeoAttribute& n = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
        for (std::size_t i = 0; i < normals->size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                n.set<float>((std::size_t)(first + (GeoOffset)i), (float)(*normals)[i][(std::size_t)c], c);
            }
        }
    }

    return b.finish();
}

std::vector<V3>
positionsOf(const GeoDetail& detail)
{
    std::vector<V3> out;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        out.push_back(detail.pointPosition(p));
    });

    return out;
}

std::vector<V3>
normalsOf(const GeoDetail& detail)
{
    std::vector<V3> out;
    const GeoAttribute* n = detail.findAttribute(eGeoAttribClassPoint, "N");
    if (!n) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        out.push_back({ (double)n->get<float>((std::size_t)p, 0), (double)n->get<float>((std::size_t)p, 1), (double)n->get<float>((std::size_t)p, 2) });
    });

    return out;
}

GeoDetail
bent(const GeoDetail& source,
     const GeoBendParams& params,
     bool* ok = nullptr,
     std::string* error = nullptr)
{
    GeoDetailBuilder b(source);
    const bool result = geoBend(b, params, error);
    if (ok) {
        *ok = result;
    }

    return b.finish();
}

GeoDetail
mountained(const GeoDetail& source,
           const GeoMountainParams& params,
           bool* ok = nullptr,
           std::string* error = nullptr)
{
    GeoDetailBuilder b(source);
    const bool result = geoMountain(b, params, error);
    if (ok) {
        *ok = result;
    }

    return b.finish();
}

double
length(const V3& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

GeoBendParams
yAxisBend()
{
    GeoBendParams p;
    p.captureDirection = { 0., 1., 0. };
    p.useUpVector = true;
    p.upVector = { 0., 0., 1. };
    p.captureLength = 1.;
    p.bendDegrees = 0.;

    return p;
}
} // anonymous namespace

TEST(GeoBendTest, QuarterBendPutsAxisPointsOnAnArc)
{
    std::vector<V3> line;
    for (int i = 0; i <= 10; ++i) {
        line.push_back({ 0., i / 10., 0. });
    }
    GeoBendParams p = yAxisBend();
    p.bendDegrees = 90.;
    bool ok = false;
    const std::vector<V3> out = positionsOf(bent(pointsDetail(line), p, &ok));
    ASSERT_TRUE(ok);
    ASSERT_EQ(out.size(), line.size());
    const double radius = 2. / kPi;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double angle = kPi / 2. * (double)i / 10.;
        EXPECT_NEAR(out[i][0], 0., kTolerance);
        EXPECT_NEAR(out[i][1], radius * std::sin(angle), kTolerance);
        EXPECT_NEAR(out[i][2], radius * (1. - std::cos(angle)), kTolerance);
    }
}

TEST(GeoBendTest, BendRotatesNormalsWithTheFrame)
{
    const std::vector<V3> points = { { 0., 1., 0. } };
    const std::vector<V3> normals = { { 0., 0., 1. } };
    GeoBendParams p = yAxisBend();
    p.bendDegrees = 90.;
    const GeoDetail out = bent(pointsDetail(points, &normals), p);
    const std::vector<V3> n = normalsOf(out);
    ASSERT_EQ(n.size(), 1u);
    EXPECT_NEAR(n[0][1], -1., kTolerance);
    EXPECT_NEAR(n[0][2], 0., kTolerance);

    p.modifyVectors = false;
    const std::vector<V3> kept = normalsOf(bent(pointsDetail(points, &normals), p));
    EXPECT_NEAR(kept[0][2], 1., kTolerance);
}

TEST(GeoBendTest, TwistTurnsTheEndAboutTheAxis)
{
    GeoBendParams p = yAxisBend();
    p.twistDegrees = 180.;
    const std::vector<V3> out = positionsOf(bent(pointsDetail({ { 1., 1., 0. }, { 1., 0., 0. } }), p));
    EXPECT_NEAR(out[0][0], -1., kTolerance);
    EXPECT_NEAR(out[0][1], 1., kTolerance);
    EXPECT_NEAR(out[0][2], 0., kTolerance);
    EXPECT_NEAR(out[1][0], 1., kTolerance);
}

TEST(GeoBendTest, TaperScalesTheEndTowardTheAxis)
{
    GeoBendParams p = yAxisBend();
    p.taper = 0.5;
    const std::vector<V3> out = positionsOf(bent(pointsDetail({ { 1., 1., 0. }, { 1., 0.5, 0. } }), p));
    EXPECT_NEAR(std::hypot(out[0][0], out[0][2]), 0.5, kTolerance);
    EXPECT_NEAR(std::hypot(out[1][0], out[1][2]), 0.75, kTolerance);
    EXPECT_NEAR(out[0][1], 1., kTolerance);
}

TEST(GeoBendTest, StretchScalesAlongTheAxisAndVolumeCompensates)
{
    GeoBendParams p = yAxisBend();
    p.squashStretch = 4.;
    p.volumePreservation = 1.;
    const std::vector<V3> out = positionsOf(bent(pointsDetail({ { 1., 1., 0. } }), p));
    EXPECT_NEAR(out[0][1], 4., kTolerance);
    EXPECT_NEAR(out[0][0], 0.5, kTolerance);
}

TEST(GeoBendTest, PointsBeyondTheRegionMoveRigidlyWhenLimited)
{
    GeoBendParams p = yAxisBend();
    p.bendDegrees = 90.;
    const double radius = 2. / kPi;
    const std::vector<V3> limited = positionsOf(bent(pointsDetail({ { 0., 2., 0. }, { 0.5, 2., 0. } }), p));
    EXPECT_NEAR(limited[0][1], radius, kTolerance);
    EXPECT_NEAR(limited[0][2], radius + 1., kTolerance);
    EXPECT_NEAR(length({ limited[1][0] - limited[0][0], limited[1][1] - limited[0][1], limited[1][2] - limited[0][2] }), 0.5, kTolerance);

    p.limitToRegion = false;
    const std::vector<V3> unlimited = positionsOf(bent(pointsDetail({ { 0., 2., 0. } }), p));
    const double angle = kPi;
    EXPECT_NEAR(unlimited[0][1], radius * std::sin(angle), kTolerance);
    EXPECT_NEAR(unlimited[0][2], radius * (1. - std::cos(angle)), kTolerance);
}

TEST(GeoBendTest, RejectsADegenerateCapture)
{
    GeoBendParams p = yAxisBend();
    p.captureDirection = { 0., 0., 0. };
    bool ok = true;
    std::string error;
    (void)bent(pointsDetail({ { 0., 1., 0. } }), p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(error.empty());

    p = yAxisBend();
    p.captureLength = 0.;
    ok = true;
    (void)bent(pointsDetail({ { 0., 1., 0. } }), p, &ok, &error);
    EXPECT_FALSE(ok);
}

namespace {
GeoDetail
sphereDetail(int count)
{
    std::vector<V3> points;
    for (int i = 0; i < count; ++i) {
        const double z = 1. - 2. * (i + 0.5) / count;
        const double r = std::sqrt(1. - z * z);
        const double phi = i * 2.399963229728653;
        points.push_back({ r * std::cos(phi), r * std::sin(phi), z });
    }

    return pointsDetail(points, &points);
}
} // anonymous namespace

TEST(GeoMountainTest, DeterministicPerSeedAndChangesWithIt)
{
    const GeoDetail source = sphereDetail(60);
    GeoMountainParams p;
    p.height = 0.3;
    p.elementSize = 0.5;
    const std::vector<V3> a = positionsOf(mountained(source, p));
    const std::vector<V3> b = positionsOf(mountained(source, p));
    EXPECT_EQ(a, b);
    p.seed = 7;
    const std::vector<V3> c = positionsOf(mountained(source, p));
    EXPECT_NE(a, c);
}

TEST(GeoMountainTest, AlongNormalOnASphereOnlyChangesRadii)
{
    const GeoDetail source = sphereDetail(60);
    const std::vector<V3> before = positionsOf(source);
    GeoMountainParams p;
    p.height = 0.2;
    p.elementSize = 0.5;
    bool ok = false;
    const GeoDetail out = mountained(source, p, &ok);
    ASSERT_TRUE(ok);
    const std::vector<V3> after = positionsOf(out);
    ASSERT_EQ(after.size(), before.size());
    bool moved = false;
    for (std::size_t i = 0; i < before.size(); ++i) {
        const double r0 = length(before[i]);
        const double r1 = length(after[i]);
        if (std::abs(r1 - r0) > 1e-3) {
            moved = true;
        }
        for (std::size_t c = 0; c < 3; ++c) {
            EXPECT_NEAR(after[i][c] / r1, before[i][c] / r0, kTolerance);
        }
    }
    EXPECT_TRUE(moved);
}

TEST(GeoMountainTest, FixedDirectionMovesOnlyAlongIt)
{
    const GeoDetail source = sphereDetail(30);
    const std::vector<V3> before = positionsOf(source);
    GeoMountainParams p;
    p.direction = eGeoMountainFixed;
    p.directionVector = { 0., 2., 0. };
    p.height = 0.2;
    const std::vector<V3> after = positionsOf(mountained(source, p));
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_NEAR(after[i][0], before[i][0], kTolerance);
        EXPECT_NEAR(after[i][2], before[i][2], kTolerance);
    }
}

TEST(GeoMountainTest, UncenteredNoiseOnlyMovesForward)
{
    const GeoDetail source = sphereDetail(60);
    const std::vector<V3> before = positionsOf(source);
    GeoMountainParams p;
    p.height = 0.2;
    p.centerNoise = false;
    p.fractal = 0;
    const std::vector<V3> after = positionsOf(mountained(source, p));
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_GE(length(after[i]), length(before[i]) - 1e-2);
    }
}

TEST(GeoMountainTest, RejectsABadElementSize)
{
    GeoMountainParams p;
    p.elementSize = 0.;
    bool ok = true;
    std::string error;
    (void)mountained(sphereDetail(4), p, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(error.empty());
}
