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
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCollision.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
constexpr double kColliderVoxel = 0.05;
constexpr double kRadius = 0.4;
constexpr double kStep = 1. / 24.;
constexpr int kExtent = 16;
const SparseTileVec3d kCentre = { 0.8, 0.8, 0.8 };

std::vector<SparseTileCoord>
tileRange(int lo,
          int hi)
{
    std::vector<SparseTileCoord> coords;
    for (int x = lo; x <= hi; ++x) {
        for (int y = lo; y <= hi; ++y) {
            for (int z = lo; z <= hi; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

SparseTileField
fieldOver(std::vector<SparseTileCoord> coords)
{
    SparseTileField field(kVoxel, { 0., 0., 0. });
    field.setActiveTiles(std::move(coords));

    return field;
}

// A closed UV sphere: quads between the rings, triangles at the poles, no seam points.
GeoDetail
sphere(const SparseTileVec3d& centre,
       double radius)
{
    const int segments = 48;
    const int rings = 24;
    GeoDetailBuilder builder;
    const GeoOffset north = builder.appendPoints(1);
    builder.setPointPosition(north, centre[0], centre[1] + radius, centre[2]);
    const GeoOffset first = builder.appendPoints((GeoIndex)(segments * (rings - 1)));
    for (int r = 1; r < rings; ++r) {
        const double theta = M_PI * r / rings;
        for (int s = 0; s < segments; ++s) {
            const double phi = 2. * M_PI * s / segments;
            builder.setPointPosition(first + (r - 1) * segments + s,
                                     centre[0] + radius * std::sin(theta) * std::cos(phi),
                                     centre[1] + radius * std::cos(theta),
                                     centre[2] + radius * std::sin(theta) * std::sin(phi));
        }
    }
    const GeoOffset south = builder.appendPoints(1);
    builder.setPointPosition(south, centre[0], centre[1] - radius, centre[2]);
    const auto at = [&](int r, int s) { return first + (r - 1) * segments + (s % segments); };
    for (int s = 0; s < segments; ++s) {
        const GeoOffset top[3] = { north, at(1, s + 1), at(1, s) };
        builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(top, 3));
        const GeoOffset bottom[3] = { south, at(rings - 1, s), at(rings - 1, s + 1) };
        builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(bottom, 3));
    }
    for (int r = 1; r < rings - 1; ++r) {
        for (int s = 0; s < segments; ++s) {
            const GeoOffset quad[4] = { at(r, s), at(r, s + 1), at(r + 1, s + 1), at(r + 1, s) };
            builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(quad, 4));
        }
    }

    return builder.finish();
}

// @p source with every point moved by @p by, the same points live.
GeoDetail
moved(const GeoDetail& source,
      const SparseTileVec3d& by)
{
    GeoDetailBuilder builder(source);
    source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = source.pointPosition(point);
        builder.setPointPosition(point, p[0] + by[0], p[1] + by[1], p[2] + by[2]);
    });

    return builder.finish();
}

// One open quad across x and z, wider than the fields, at height y.
GeoDetail
openPlane(double y)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    const double corners[4][2] = { { -3., -3. }, { 3., -3. }, { 3., 3. }, { -3., 3. } };
    for (int i = 0; i < 4; ++i) {
        builder.setPointPosition(first + i, corners[i][0], y, corners[i][1]);
    }
    const GeoOffset points[4] = { first, first + 1, first + 2, first + 3 };
    builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(points, 4));

    return builder.finish();
}

PyroCollisionSettings
geometrySettings()
{
    PyroCollisionSettings settings;
    settings.type = PyroCollisionType::eGeometry;
    settings.voxelSize = kColliderVoxel;

    return settings;
}

PyroColliderFramePtr
build(const GeoDetail& collider,
      const GeoDetail* other,
      const PyroCollisionSettings& settings,
      std::vector<std::string>* notes = nullptr)
{
    std::string error;
    PyroColliderFramePtr frame = pyroBuildColliderFrame(collider, other, other ? kStep : 0., settings, PyroColliderFramePtr(), notes, &error);
    EXPECT_TRUE(error.empty()) << error;

    return frame;
}

bool
anyNoteContains(const std::vector<std::string>& notes,
                const std::string& text)
{
    for (const std::string& n : notes) {
        if (n.find(text) != std::string::npos) {
            return true;
        }
    }

    return false;
}

} // anonymous namespace

TEST(PyroCollisionTest, TileLayoutsGiveTheSameVoxels)
{
    const GeoDetail a = sphere(kCentre, kRadius);
    const GeoDetail b = moved(a, { 0.1, 0., 0. });
    const PyroCollisionSettings settings = geometrySettings();
    const PyroColliderFramePtr frame = build(a, &b, settings);
    ASSERT_TRUE(frame != nullptr);
    EXPECT_TRUE(frame->isMoving());

    SparseTileField small = fieldOver(tileRange(0, 1));
    SparseTileField large = fieldOver(tileRange(-1, 2));
    pyroRasterizeCollision(small, { frame }, settings);
    pyroRasterizeCollision(large, { frame }, settings);

    const int ds = small.scalarFieldIndex(kPyroCollisionField);
    const int dl = large.scalarFieldIndex(kPyroCollisionField);
    const int vs = small.vectorFieldIndex(kPyroCollisionVelocityField);
    const int vl = large.vectorFieldIndex(kPyroCollisionVelocityField);
    ASSERT_GE(ds, 0);
    ASSERT_GE(dl, 0);
    ASSERT_GE(vs, 0);
    ASSERT_GE(vl, 0);
    int inside = 0;
    int moving = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                const float d = small.scalarValue(ds, i, j, k);
                EXPECT_EQ(d, large.scalarValue(dl, i, j, k)) << i << " " << j << " " << k;
                const SparseTileVec3f u = small.vectorValue(vs, i, j, k);
                const SparseTileVec3f w = large.vectorValue(vl, i, j, k);
                for (std::size_t c = 0; c < 3; ++c) {
                    EXPECT_EQ(u[c], w[c]) << i << " " << j << " " << k;
                }
                inside += (d < 0.f) ? 1 : 0;
                moving += (u[0] != 0.f) ? 1 : 0;
            }
        }
    }
    EXPECT_GT(inside, 0);
    EXPECT_GT(moving, 0);
}

TEST(PyroCollisionTest, OffsetDilatesByItsDistance)
{
    const GeoDetail a = sphere(kCentre, kRadius);
    PyroCollisionSettings settings = geometrySettings();
    const PyroColliderFramePtr frame = build(a, nullptr, settings);
    ASSERT_TRUE(frame != nullptr);
    EXPECT_FALSE(frame->isShell());

    SparseTileField plain = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(plain, { frame }, settings);
    const double offset = 0.1;
    settings.offset = offset;
    SparseTileField grown = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(grown, { frame }, settings);

    const int dp = plain.scalarFieldIndex(kPyroCollisionField);
    const int dg = grown.scalarFieldIndex(kPyroCollisionField);
    const double band = settings.bandwidth * kVoxel;
    int compared = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                const double d0 = plain.scalarValue(dp, i, j, k);
                const double d1 = grown.scalarValue(dg, i, j, k);
                if ((std::abs(d0) < band) && (std::abs(d0 - offset) < band)) {
                    EXPECT_NEAR(d1, d0 - offset, 1e-5) << i << " " << j << " " << k;
                    ++compared;
                }
            }
        }
    }
    EXPECT_GT(compared, 0);

    // The centre lies past the collider's band and keeps its interior sign; (12, 8, 8) is on the
    // surface and (13, 8, 8) a voxel outside it, on the surface once grown by a voxel.
    EXPECT_LT(plain.scalarValue(dp, 8, 8, 8), 0.f);
    EXPECT_NEAR(plain.scalarValue(dp, 12, 8, 8), 0., 0.01);
    EXPECT_NEAR(plain.scalarValue(dp, 13, 8, 8), kVoxel, 0.01);
    EXPECT_GT(plain.scalarValue(dp, 13, 8, 8), 0.f);
    EXPECT_LE(grown.scalarValue(dg, 13, 8, 8), 0.01f);
    EXPECT_NEAR(grown.scalarValue(dg, 12, 8, 8), -offset, 0.01);
}

TEST(PyroCollisionTest, OpenMeshGivesAShell)
{
    const GeoDetail plane = openPlane(0.8);
    const PyroCollisionSettings settings = geometrySettings();
    std::vector<std::string> notes;
    const PyroColliderFramePtr frame = build(plane, nullptr, settings, &notes);
    ASSERT_TRUE(frame != nullptr);
    EXPECT_TRUE(frame->isShell());
    EXPECT_TRUE(anyNoteContains(notes, "not closed"));

    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, { frame }, settings);
    const int d = field.scalarFieldIndex(kPyroCollisionField);
    for (int i = 0; i < kExtent; ++i) {
        for (int k = 0; k < kExtent; ++k) {
            EXPECT_LT(field.scalarValue(d, i, 8, k), 0.f) << i << " " << k;
            EXPECT_GT(field.scalarValue(d, i, 5, k), 0.f) << i << " " << k;
            EXPECT_GT(field.scalarValue(d, i, 11, k), 0.f) << i << " " << k;
            EXPECT_GT(field.scalarValue(d, i, 1, k), 0.f) << i << " " << k;
            EXPECT_GT(field.scalarValue(d, i, 15, k), 0.f) << i << " " << k;
        }
    }
}

TEST(PyroCollisionTest, MovingSphereVelocityMatchesItsMotion)
{
    const SparseTileVec3d shift = { 0.1, 0., 0. };
    const double speed = shift[0] / kStep;
    const GeoDetail a = sphere(kCentre, kRadius);
    const GeoDetail b = moved(a, shift);
    PyroCollisionSettings settings = geometrySettings();
    settings.velocityScale = 1.;
    const PyroColliderFramePtr frame = build(a, &b, settings);
    ASSERT_TRUE(frame != nullptr);

    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, { frame }, settings);
    const int d = field.scalarFieldIndex(kPyroCollisionField);
    const int v = field.vectorFieldIndex(kPyroCollisionVelocityField);
    int checked = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (std::abs(field.scalarValue(d, i, j, k)) > kVoxel) {
                    continue;
                }
                const SparseTileVec3f u = field.vectorValue(v, i, j, k);
                EXPECT_NEAR(u[0], speed, 0.02 * speed) << i << " " << j << " " << k;
                EXPECT_NEAR(u[1], 0., 0.02 * speed) << i << " " << j << " " << k;
                EXPECT_NEAR(u[2], 0., 0.02 * speed) << i << " " << j << " " << k;
                ++checked;
            }
        }
    }
    EXPECT_GT(checked, 0);

    settings.velocityScale = 2.;
    SparseTileField scaled = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(scaled, { frame }, settings);
    const int vs = scaled.vectorFieldIndex(kPyroCollisionVelocityField);
    EXPECT_FLOAT_EQ(scaled.vectorValue(vs, 12, 8, 8)[0], 2.f * field.vectorValue(v, 12, 8, 8)[0]);
}

TEST(PyroCollisionTest, VolumeVelocityFollowsTheSurfaceNormal)
{
    const SparseTileVec3d shift = { 0.05, 0., 0. };
    const double speed = shift[0] / kStep;
    const GeoDetail a = sphere(kCentre, kRadius);
    const GeoDetail b = moved(a, shift);
    PyroCollisionSettings settings = geometrySettings();
    settings.usePointVelocity = false;
    settings.useVolumeVelocity = true;
    const PyroColliderFramePtr frame = build(a, &b, settings);
    ASSERT_TRUE(frame != nullptr);
    ASSERT_TRUE(frame->isMoving());

    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, { frame }, settings);
    const int v = field.vectorFieldIndex(kPyroCollisionVelocityField);
    // (12, 8, 8) is where the sphere's leading pole starts; at its top, (8, 12, 8), the surface
    // slides along itself.
    const SparseTileVec3f leading = field.vectorValue(v, 12, 8, 8);
    EXPECT_NEAR(leading[0], speed, 0.1 * speed);
    EXPECT_NEAR(leading[1], 0., 0.1 * speed);
    EXPECT_NEAR(leading[2], 0., 0.1 * speed);
    const SparseTileVec3f top = field.vectorValue(v, 8, 12, 8);
    EXPECT_NEAR(top[0], 0., 0.15 * speed);
    EXPECT_NEAR(top[1], 0., 0.15 * speed);
}

TEST(PyroCollisionTest, MissingNamedGridIsANote)
{
    const GeoDetail a = sphere(kCentre, kRadius);
    PyroCollisionSettings settings = geometrySettings();
    settings.type = PyroCollisionType::eSdfVolumeVelocity;
    std::vector<std::string> notes;
    const PyroColliderFramePtr frame = build(a, nullptr, settings, &notes);
    EXPECT_TRUE(frame == nullptr);
    EXPECT_TRUE(anyNoteContains(notes, "no VDB named collision"));

    SparseTileField field = fieldOver(tileRange(0, 0));
    pyroRasterizeCollision(field, { frame }, settings);
    const int d = field.scalarFieldIndex(kPyroCollisionField);
    EXPECT_FLOAT_EQ(field.scalarValue(d, 3, 3, 3), pyroCollisionBackground(field, settings));
}

TEST(PyroCollisionTest, CacheReusesAFrame)
{
    const GeoDetail a = sphere(kCentre, kRadius);
    const PyroCollisionSettings settings = geometrySettings();
    PyroColliderCache cache;
    std::vector<std::string> first;
    std::vector<std::string> second;
    std::string error;
    const PyroColliderFramePtr f1 = cache.get(a, nullptr, 0., settings, &first, &error);
    const PyroColliderFramePtr f2 = cache.get(a, nullptr, 0., settings, &second, &error);
    EXPECT_TRUE(error.empty()) << error;
    ASSERT_TRUE(f1 != nullptr);
    EXPECT_TRUE(f1 == f2);
    EXPECT_EQ(first, second);
}
