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
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroCollision.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"

#ifdef NATRON_HAVE_GPU
#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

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

TEST(PyroCollisionTest, SourceSdfTakesTheNearestBarePointVelocity)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sdf = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(
        (float)kRadius, openvdb::Vec3f((float)kCentre[0], (float)kCentre[1], (float)kCentre[2]), (float)kColliderVoxel);
    const SparseTileVec3d positions[2] = { { kCentre[0] - 0.5, kCentre[1], kCentre[2] }, { kCentre[0] + 0.5, kCentre[1], kCentre[2] } };
    const float velocities[2][3] = { { 1.f, 0.f, 0.f }, { 0.f, 2.f, -1.f } };
    GeoDetailBuilder builder;
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(sdf), "surface");
    const GeoOffset first = builder.appendPoints(2);
    for (int p = 0; p < 2; ++p) {
        builder.setPointPosition(first + p, positions[p][0], positions[p][1], positions[p][2]);
    }
    GeoAttributeDesc desc { "v", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false };
    GeoAttribute& v = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (int p = 0; p < 2; ++p) {
        v.setTuple<float>((std::size_t)(first + p), std::span<const float>(velocities[p], 3));
    }
    const GeoDetail collider = builder.finish();

    PyroCollisionSettings settings = geometrySettings();
    settings.type = PyroCollisionType::eSource;
    const PyroColliderFramePtr frame = build(collider, nullptr, settings);
    ASSERT_TRUE(frame != nullptr);
    ASSERT_TRUE(frame->isMoving());

    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, { frame }, settings);
    const int d = field.scalarFieldIndex(kPyroCollisionField);
    const int u = field.vectorFieldIndex(kPyroCollisionVelocityField);
    const float band = (float)(settings.bandwidth * kVoxel);
    int checked[2] = { 0, 0 };
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!(std::abs(field.scalarValue(d, i, j, k)) < band)) {
                    continue;
                }
                const SparseTileVec3d world = field.indexToWorld({ (double)i, (double)j, (double)k });
                double distance2[2];
                for (int p = 0; p < 2; ++p) {
                    distance2[p] = 0.;
                    for (std::size_t a = 0; a < 3; ++a) {
                        distance2[p] += (world[a] - positions[p][a]) * (world[a] - positions[p][a]);
                    }
                }
                if (std::abs(distance2[0] - distance2[1]) < 1e-6) {
                    continue;
                }
                const int nearest = (distance2[0] < distance2[1]) ? 0 : 1;
                const SparseTileVec3f got = field.vectorValue(u, i, j, k);
                for (int a = 0; a < 3; ++a) {
                    EXPECT_FLOAT_EQ(velocities[nearest][a], got[(std::size_t)a]) << i << " " << j << " " << k;
                }
                ++checked[nearest];
            }
        }
    }
    EXPECT_GT(checked[0], 0);
    EXPECT_GT(checked[1], 0);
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

// A scalar grid is never read as a velocity, not even one copied to all three components.
TEST(PyroCollisionTest, ScalarVdbUnderTheVelocityNameIsANote)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sdf = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(
        (float)kRadius, openvdb::Vec3f((float)kCentre[0], (float)kCentre[1], (float)kCentre[2]), (float)kColliderVoxel);
    const openvdb::FloatGrid::Ptr speed = openvdb::FloatGrid::create(0.f);
    speed->setTransform(openvdb::math::Transform::createLinearTransform(kColliderVoxel));
    openvdb::FloatGrid::Accessor accessor = speed->getAccessor();
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            for (int k = 0; k < 32; ++k) {
                accessor.setValueOn(openvdb::Coord(i, j, k), 2.f);
            }
        }
    }
    GeoDetailBuilder builder;
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(sdf), "collision");
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(speed), "v");
    const GeoDetail collider = builder.finish();

    PyroCollisionSettings settings = geometrySettings();
    settings.type = PyroCollisionType::eSdfVolumeVelocity;
    ASSERT_EQ(std::string("v"), settings.velocityName);
    std::vector<std::string> notes;
    const PyroColliderFramePtr frame = build(collider, nullptr, settings, &notes);
    ASSERT_TRUE(frame != nullptr);
    EXPECT_TRUE(anyNoteContains(notes, "no vector VDB named v"));
    EXPECT_FALSE(frame->isMoving());

    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, { frame }, settings);
    const int d = field.scalarFieldIndex(kPyroCollisionField);
    const int u = field.vectorFieldIndex(kPyroCollisionVelocityField);
    EXPECT_LT(field.scalarValue(d, 8, 8, 8), 0.f);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                const SparseTileVec3f got = field.vectorValue(u, i, j, k);
                for (std::size_t a = 0; a < 3; ++a) {
                    EXPECT_EQ(0.f, got[a]) << i << " " << j << " " << k;
                }
            }
        }
    }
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

namespace {

constexpr double kBuoyancy = 8.;

// Calls body(i, j, k, world centre) for every voxel of the field's active tiles.
void
forEachVoxel(const SparseTileField& field,
             const std::function<void(int, int, int, const SparseTileVec3d&)>& body)
{
    const std::vector<SparseTileCoord> coords = field.topology().coords();
    for (const SparseTileCoord& t : coords) {
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int i = t.x * kSparseTileDim + x;
                    const int j = t.y * kSparseTileDim + y;
                    const int k = t.z * kSparseTileDim + z;
                    body(i, j, k, field.indexToWorld({ (double)i, (double)j, (double)k }));
                }
            }
        }
    }
}

// A dense box of tiles -2..1 on every axis, the same box the step settings keep.
SparseTileField
stepField()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileRange(-2, 1));

    return field;
}

void
fillBall(SparseTileField& field,
         const SparseTileVec3d& centre,
         double radius)
{
    const int density = field.scalarFieldIndex(kPyroDensityField);
    forEachVoxel(field, [&](int i, int j, int k, const SparseTileVec3d& p) {
        const double dx = p[0] - centre[0];
        const double dy = p[1] - centre[1];
        const double dz = p[2] - centre[2];
        if (dx * dx + dy * dy + dz * dz <= radius * radius) {
            (void)field.setScalarValue(density, i, j, k, 1.f);
        }
    });
}

PyroStepSettings
stepSettings()
{
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { 3.2, 3.2, 3.2 };
    s.bounds.center = { 0., 0., 0. };
    s.collision = geometrySettings();

    return s;
}

// Adds strength * density * dt to every velocity y face, the density clamped to [0, 1].
PyroMicrosolverStepConstPtr
lift(double strength)
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 0.;
    s.gravityAcceleration = 1.;
    s.gravityDirection = { 0., 1., 0. };
    s.densityInfluencesGravity = true;
    s.gravityScale = strength;
    s.densityRamp = { 0.f, 1.f };

    return std::make_shared<PyroBuoyancyStep>(s);
}

std::function<void(SparseTileField&, const PyroSubstep&)>
rasterize(const PyroColliderFramePtr& frame,
          const PyroCollisionSettings& settings)
{
    return [frame, settings](SparseTileField& field, const PyroSubstep&) {
        pyroRasterizeCollision(field, { frame }, settings);
    };
}

#ifdef NATRON_HAVE_GPU
// The largest |a - b| / max(|a|, |b|, floor) over n floats.
double
worstRelative(const float* a,
              const float* b,
              std::size_t n,
              double floor)
{
    double worst = 0.;
    for (std::size_t i = 0; i < n; ++i) {
        const double scale = std::max({ std::abs((double)a[i]), std::abs((double)b[i]), floor });
        worst = std::max(worst, std::abs((double)a[i] - (double)b[i]) / scale);
    }

    return worst;
}
#endif

} // anonymous namespace

TEST(PyroCollisionTest, GroundPlanesFoldIntoTheCollisionField)
{
    const PyroCollisionSettings settings = geometrySettings();
    SparseTileField field = fieldOver(tileRange(0, 1));
    pyroRasterizeCollision(field, {}, settings);
    PyroGroundPlanes planes;
    planes[0] = { PyroGroundPlaneMode::eClosedAbove, 1.27 };
    planes[1] = { PyroGroundPlaneMode::eClosedBelow, 0.43 };
    pyroApplyGroundPlanes(field, planes, settings);

    const int d = field.scalarFieldIndex(kPyroCollisionField);
    const int v = field.vectorFieldIndex(kPyroCollisionVelocityField);
    const double band = settings.bandwidth * kVoxel;
    forEachVoxel(field, [&](int i, int j, int k, const SparseTileVec3d& p) {
        const double expected = std::clamp(std::min(p[1] - 0.43, 1.27 - p[0]), -band, band);
        EXPECT_NEAR(field.scalarValue(d, i, j, k), expected, 1e-6) << i << " " << j << " " << k;
        EXPECT_EQ(0.f, field.vectorValue(v, i, j, k)[0]);
    });
}

TEST(PyroCollisionTest, StaticSphereTurnsRisingSmokeAside)
{
    const SparseTileVec3d centre = { 0., 0.5, 0. };
    const double radius = 0.35;
    PyroStepSettings settings = stepSettings();
    settings.correctCollisions = true;
    settings.correctFields = { kPyroDensityField };
    const PyroColliderFramePtr frame = build(sphere(centre, radius), nullptr, settings.collision);
    ASSERT_TRUE(frame != nullptr);

    SparseTileField field = stepField();
    fillBall(field, { 0., -0.2, 0. }, 0.3);
    PyroStepper stepper(std::move(field));
    PyroStepHooks hooks;
    hooks.collision = rasterize(frame, settings.collision);
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });
    for (int f = 1; f <= 6; ++f) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(f, settings, hooks, nullptr, &error)) << error;
    }
    const SparseTileField& out = stepper.field();
    const int collision = out.scalarFieldIndex(kPyroCollisionField);
    const int density = out.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(collision, 0);

    int inside = 0;
    float touching = 0.f;
    double sideways = 0.;
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d& p) {
        const float d = out.scalarValue(collision, i, j, k);
        const float rho = out.scalarValue(density, i, j, k);
        if (d < 0.f) {
            EXPECT_EQ(0.f, rho) << i << " " << j << " " << k;
            ++inside;
        } else if ((d < 2. * kVoxel) && (p[1] < centre[1])) {
            touching = std::max(touching, rho);
            const SparseTileVec3f u = out.sampleVelocity(p);
            sideways = std::max(sideways, std::hypot((double)u[0], (double)u[2]));
        }
    });
    EXPECT_GT(inside, 0);
    EXPECT_GT(touching, 0.01f);
    EXPECT_GT(sideways, 1e-3);

    // A face beside a voxel a full half voxel inside the still sphere is closed, and holds its velocity, 0.
    int closed = 0;
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d&) {
        for (int a = 0; a < 3; ++a) {
            const int q[3] = { i - (a == 0 ? 1 : 0), j - (a == 1 ? 1 : 0), k - (a == 2 ? 1 : 0) };
            const float d = std::min(out.scalarValue(collision, i, j, k), out.scalarValue(collision, q[0], q[1], q[2]));
            if (d <= -0.6 * kVoxel) {
                EXPECT_NEAR(0., out.velocityValue(a, i, j, k), 1e-6) << a << ": " << i << " " << j << " " << k;
                ++closed;
            }
        }
    });
    EXPECT_GT(closed, 0);
}

TEST(PyroCollisionTest, MovingSpherePushesTheSmoke)
{
    const SparseTileVec3d centre = { 0., 0., 0. };
    const SparseTileVec3d shift = { 0.05, 0., 0. };
    const double speed = shift[0] / kStep;
    PyroStepSettings settings = stepSettings();
    const GeoDetail a = sphere(centre, kRadius);
    const GeoDetail b = moved(a, shift);
    const PyroColliderFramePtr frame = build(a, &b, settings.collision);
    ASSERT_TRUE(frame != nullptr);
    ASSERT_TRUE(frame->isMoving());

    SparseTileField field = stepField();
    fillBall(field, { kRadius + 0.3, 0., 0. }, 0.2);
    PyroStepper stepper(std::move(field));
    PyroStepHooks hooks;
    hooks.collision = rasterize(frame, settings.collision);
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, settings, hooks, nullptr, &error)) << error;

    // The fluid a voxel and a half off the leading and the trailing surface moves with the sphere.
    const SparseTileField& out = stepper.field();
    const double gap = kRadius + 1.5 * kVoxel;
    const SparseTileVec3f ahead = out.sampleVelocity({ centre[0] + gap, centre[1], centre[2] });
    const SparseTileVec3f behind = out.sampleVelocity({ centre[0] - gap, centre[1], centre[2] });
    EXPECT_GT(ahead[0], 0.2 * speed);
    EXPECT_LT(ahead[0], 1.2 * speed);
    EXPECT_GT(behind[0], 0.2 * speed);
    EXPECT_LT(behind[0], 1.2 * speed);
}

TEST(PyroCollisionTest, GroundPlaneClosedBelowKeepsSmokeAbove)
{
    const double floorY = -0.43;
    PyroStepSettings settings = stepSettings();
    settings.groundPlanes[1] = { PyroGroundPlaneMode::eClosedBelow, floorY };

    SparseTileField field = stepField();
    fillBall(field, { 0., -0.15, 0. }, 0.2);
    PyroStepper stepper(std::move(field));
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(-kBuoyancy) });
    for (int f = 1; f <= 6; ++f) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(f, settings, hooks, nullptr, &error)) << error;
    }
    const SparseTileField& out = stepper.field();
    const int density = out.scalarFieldIndex(kPyroDensityField);
    float resting = 0.f;
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d& p) {
        const float rho = out.scalarValue(density, i, j, k);
        if (p[1] < floorY - 1.5 * kVoxel) {
            EXPECT_LE(rho, 1e-4f) << i << " " << j << " " << k;
        } else if (p[1] < floorY + 0.3) {
            resting = std::max(resting, rho);
        }
    });
    EXPECT_GT(resting, 0.01f);

    int faces = 0;
    for (const SparseTileCoord& c : out.velocityTopology().coords()) {
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int i = c.x * kSparseTileDim + x;
                    const int j = c.y * kSparseTileDim + y;
                    const int k = c.z * kSparseTileDim + z;
                    const SparseTileVec3d p = out.velocityFaceToWorld(1, i, j, k);
                    if ((p[1] <= floorY) && (p[1] > floorY - 0.5) && (std::abs(p[0]) < 1.) && (std::abs(p[2]) < 1.)) {
                        EXPECT_NEAR(0., out.velocityValue(1, i, j, k), 1e-6) << i << " " << j << " " << k;
                        ++faces;
                    }
                }
            }
        }
    }
    EXPECT_GT(faces, 0);
}

TEST(PyroCollisionTest, GroundPlaneWallsCloseOnlyTheVoxelsWhollyPastAPlane)
{
    const SparseTileField field = fieldOver(tileRange(0, 1));
    PyroGroundPlanes planes;
    planes[0] = { PyroGroundPlaneMode::eClosedAbove, 1.27 };
    planes[1] = { PyroGroundPlaneMode::eClosedBelow, 0.43 };
    // On the face between velocity voxels 2 and 3.
    planes[2] = { PyroGroundPlaneMode::eClosedBelow, 0.25 };
    PyroMultigridWalls walls;
    pyroGroundPlaneWalls(field, planes, walls);
    EXPECT_TRUE(walls.enabled);
    EXPECT_EQ(14, walls.max[0]);
    EXPECT_TRUE(walls.closed[1]);
    EXPECT_FALSE(walls.closed[0]);
    EXPECT_EQ(4, walls.min[1]);
    EXPECT_TRUE(walls.closed[2]);
    EXPECT_FALSE(walls.closed[3]);
    EXPECT_EQ(3, walls.min[2]);
    EXPECT_TRUE(walls.closed[4]);
    EXPECT_FALSE(walls.closed[5]);
    EXPECT_TRUE(walls.cut[1]);
    EXPECT_TRUE(walls.cut[2]);
    EXPECT_FALSE(walls.cut[4]);
    EXPECT_TRUE(walls.inside(13, 4, 3));
    EXPECT_TRUE(walls.inside(0, 4, 1000000));
    EXPECT_FALSE(walls.inside(14, 4, 3));
    EXPECT_FALSE(walls.inside(0, 3, 3));
    EXPECT_FALSE(walls.inside(0, 4, 2));
}

TEST(PyroCollisionTest, GroundPlaneWallsRoundOnFacesAndCellCentres)
{
    const SparseTileField field = fieldOver(tileRange(0, 1));
    PyroGroundPlanes planes;
    // On the face between velocity voxels 5 and 6, at index 5.500000000000001.
    planes[0] = { PyroGroundPlaneMode::eClosedAbove, 0.55 };
    // On the centres of velocity voxels 4 and 7.
    planes[1] = { PyroGroundPlaneMode::eClosedBelow, 0.4 };
    planes[2] = { PyroGroundPlaneMode::eClosedAbove, 0.7 };
    PyroMultigridWalls walls;
    pyroGroundPlaneWalls(field, planes, walls);
    EXPECT_EQ(6, walls.max[0]);
    EXPECT_TRUE(walls.closed[1]);
    EXPECT_FALSE(walls.cut[1]);
    EXPECT_EQ(4, walls.min[1]);
    EXPECT_TRUE(walls.closed[2]);
    EXPECT_TRUE(walls.cut[2]);
    EXPECT_EQ(8, walls.max[2]);
    EXPECT_TRUE(walls.closed[5]);
    EXPECT_TRUE(walls.cut[5]);
}

namespace {

std::size_t
velocityCell(const SparseTileField& field,
             int i,
             int j,
             int k)
{
    const std::int32_t slot = field.velocityTopology().slotOf(sparseTileOfVoxel(i, j, k));
    EXPECT_GE(slot, 0) << i << " " << j << " " << k;

    return (std::size_t)std::max(slot, 0) * kSparseTileVoxels + (std::size_t)sparseTileVoxelOffset(i & (kSparseTileDim - 1), j & (kSparseTileDim - 1), k & (kSparseTileDim - 1));
}

} // anonymous namespace

// Where no scalar tile holds the voxel a plane cuts, the face between it and the solve's domain
// would border vacuum; the solve closes that face, per cell, while the walls stay where the plane
// alone puts them whichever tiles are active.
TEST(PyroCollisionTest, GroundPlaneCuttingAVoxelOutsideTheTilesClosesItsInnerFace)
{
    {
        const SparseTileField field = fieldOver(tileRange(0, 1));
        PyroGroundPlanes planes;
        planes[0] = { PyroGroundPlaneMode::eClosedAbove, 1.58 };
        planes[1] = { PyroGroundPlaneMode::eClosedBelow, -0.08 };
        PyroPressureSettings pressure;
        pyroGroundPlaneWalls(field, planes, pressure.walls);
        EXPECT_EQ(17, pressure.walls.max[0]);
        EXPECT_TRUE(pressure.walls.cut[1]);
        EXPECT_EQ(-1, pressure.walls.min[1]);
        EXPECT_TRUE(pressure.walls.cut[2]);

        const PyroPressureSystem system = pyroPressureSystem(field, pressure);
        for (int j = 0; j < 2 * kSparseTileDim; j += 5) {
            for (int k = 0; k < 2 * kSparseTileDim; k += 5) {
                EXPECT_EQ((std::uint8_t)PyroCellType::eFluid, system.cellTypes[velocityCell(field, 15, j, k)]);
                EXPECT_EQ((std::uint8_t)PyroCellType::eVacuum, system.cellTypes[velocityCell(field, 16, j, k)]);
                EXPECT_EQ(0.f, system.faceWeights[0][velocityCell(field, 16, j, k)]) << j << " " << k;
                EXPECT_EQ(1.f, system.faceWeights[0][velocityCell(field, 15, j, k)]) << j << " " << k;
                EXPECT_EQ(0.f, system.faceWeights[1][velocityCell(field, j, 0, k)]) << j << " " << k;
                EXPECT_EQ(1.f, system.faceWeights[1][velocityCell(field, j, 1, k)]) << j << " " << k;
            }
        }
    }

    // The cut voxels of row 7 lie in tile row 0, their inner neighbours in tile row 1; only the
    // second field has a tile column whose tile row 0 is inactive.
    PyroGroundPlanes planes;
    planes[1] = { PyroGroundPlaneMode::eClosedBelow, 0.72 };
    {
        const SparseTileField field = fieldOver({ { 0, 0, 0 }, { 0, 1, 0 } });
        PyroMultigridWalls walls;
        pyroGroundPlaneWalls(field, planes, walls);
        EXPECT_EQ(7, walls.min[1]);
        EXPECT_TRUE(walls.cut[2]);
    }
    const SparseTileField field = fieldOver({ { 0, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } });
    PyroPressureSettings pressure;
    pyroGroundPlaneWalls(field, planes, pressure.walls);
    EXPECT_EQ(7, pressure.walls.min[1]);
    EXPECT_TRUE(pressure.walls.cut[2]);
    const PyroPressureSystem system = pyroPressureSystem(field, pressure);
    for (int k = 0; k < kSparseTileDim; ++k) {
        EXPECT_EQ((std::uint8_t)PyroCellType::eFluid, system.cellTypes[velocityCell(field, 3, 7, k)]);
        EXPECT_EQ(1.f, system.faceWeights[1][velocityCell(field, 3, 8, k)]) << k;
        EXPECT_EQ((std::uint8_t)PyroCellType::eVacuum, system.cellTypes[velocityCell(field, 11, 7, k)]);
        EXPECT_EQ((std::uint8_t)PyroCellType::eFluid, system.cellTypes[velocityCell(field, 11, 8, k)]);
        EXPECT_EQ(0.f, system.faceWeights[1][velocityCell(field, 11, 8, k)]) << k;
        EXPECT_EQ(1.f, system.faceWeights[1][velocityCell(field, 11, 9, k)]) << k;
    }
}

TEST(PyroCollisionTest, GroundPlaneLeavesTheVoxelItCutsToTheCollisionDistance)
{
    const double floorY = 0.32;
    const PyroCollisionSettings collision = geometrySettings();
    SparseTileField field = stepField();
    pyroRasterizeCollision(field, {}, collision);
    PyroGroundPlanes planes;
    planes[1] = { PyroGroundPlaneMode::eClosedBelow, floorY };
    pyroApplyGroundPlanes(field, planes, collision);
    PyroPressureSettings pressure;
    pressure.solidDistanceField = field.scalarFieldIndex(kPyroCollisionField);
    pressure.solidVelocityField = field.vectorFieldIndex(kPyroCollisionVelocityField);
    pyroGroundPlaneWalls(field, planes, pressure.walls);
    EXPECT_EQ(3, pressure.walls.min[1]);

    const PyroPressureSystem system = pyroPressureSystem(field, pressure);
    const auto at = [&](int i, int j, int k) { return velocityCell(field, i, j, k); };
    // Voxel 3 is 70% below the plane.
    EXPECT_EQ((std::uint8_t)PyroCellType::eFluid, system.cellTypes[at(0, 3, 0)]);
    EXPECT_EQ((std::uint8_t)PyroCellType::eSolid, system.cellTypes[at(0, 2, 0)]);
    EXPECT_EQ(0.f, system.faceWeights[1][at(0, 3, 0)]);
    EXPECT_NEAR(0.3, system.faceWeights[1][at(0, 4, 0)], 1e-4);
    EXPECT_NEAR(0.3, system.faceWeights[0][at(0, 3, 0)], 1e-4);
    EXPECT_EQ(1.f, system.faceWeights[1][at(0, 5, 0)]);

    PyroStepSettings settings = stepSettings();
    settings.groundPlanes = planes;
    SparseTileField smoke = stepField();
    fillBall(smoke, { 0., 0.6, 0. }, 0.2);
    PyroStepper stepper(std::move(smoke));
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(-kBuoyancy) });
    for (int f = 1; f <= 6; ++f) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(f, settings, hooks, nullptr, &error)) << error;
    }
    const SparseTileField& out = stepper.field();
    const int density = out.scalarFieldIndex(kPyroDensityField);
    // Every voxel row wholly past the plane stays empty. Row 3, which the plane cuts, takes smoke
    // only because its faces are left open in part: closed whole, no flow could carry smoke in.
    float resting = 0.f;
    float cut = 0.f;
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d& p) {
        const float rho = out.scalarValue(density, i, j, k);
        if (p[1] < floorY - 0.5 * kVoxel) {
            EXPECT_LE(rho, 1e-4f) << i << " " << j << " " << k;
        } else if (p[1] < floorY + 0.3) {
            resting = std::max(resting, rho);
        }
        if (j == 3) {
            cut = std::max(cut, rho);
        }
    });
    EXPECT_GT(resting, 0.01f);
    EXPECT_GT(cut, 1e-3f);
}

// The velocity tiles past the last scalar tile along +x hold faces past the floor that no scalar
// voxel covers, so only the projection's walls can clear them. Advection runs before the
// projection, so the first substep's advection still reads the seeded flow; only the clearing,
// and that it holds over later steps, is checked.
TEST(PyroCollisionTest, GroundPlaneClearsVelocityPastItBeyondTheScalarTiles)
{
    PyroStepSettings settings = stepSettings();
    settings.fixedSubsteps = true;
    settings.groundPlanes[1] = { PyroGroundPlaneMode::eClosedBelow, -0.83 };
    const int lastScalar = kSparseTileDim * 2 - 1;
    const int below = -9;
    const auto make = [&]() {
        SparseTileField field = stepField();
        fillBall(field, { 0., -0.3, 0. }, 0.25);
        for (int i = lastScalar + 1; i <= lastScalar + kSparseTileDim; ++i) {
            for (int j = -2 * kSparseTileDim; j <= below; ++j) {
                for (int k = -2 * kSparseTileDim; k <= lastScalar; ++k) {
                    EXPECT_TRUE(field.setVelocityValue(0, i, j, k, 1.f));
                    EXPECT_TRUE(field.setVelocityValue(2, i, j, k, 1.f));
                }
            }
        }

        return field;
    };
    const auto expectCleared = [&](const SparseTileField& out) {
        for (int i = lastScalar + 1; i <= lastScalar + kSparseTileDim; ++i) {
            for (int j = -2 * kSparseTileDim; j <= below; ++j) {
                for (int k = -2 * kSparseTileDim; k <= lastScalar; ++k) {
                    EXPECT_EQ(0.f, out.velocityValue(0, i, j, k)) << i << " " << j << " " << k;
                    EXPECT_EQ(0.f, out.velocityValue(2, i, j, k)) << i << " " << j << " " << k;
                }
            }
        }
    };
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(-kBuoyancy) });
    PyroStepper seeded(make());
    std::string error;
    for (int f = 1; f <= 2; ++f) {
        ASSERT_EQ(PyroStepResult::eOk, seeded.step(f, settings, hooks, nullptr, &error)) << error;
        expectCleared(seeded.field());
    }

#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroStepper gpu(make());
    gpu.setGpu(&rt->runtime());
    for (int f = 1; f <= 2; ++f) {
        ASSERT_EQ(PyroStepResult::eOk, gpu.step(f, settings, hooks, nullptr, &error)) << error;
    }
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(gpu.usesGpu());
    expectCleared(gpu.field());
    gpu.releaseGpu();
#endif
}

// The plane lies on the lower face of the lowest tiles, so no active voxel lies past it and the
// collision field alone cannot close that face.
TEST(PyroCollisionTest, GroundPlaneOnTheActiveRegionEdgeStaysClosed)
{
    const double floorY = -16 * kVoxel - 0.5 * kVoxel;
    PyroStepSettings settings = stepSettings();
    settings.groundPlanes[1] = { PyroGroundPlaneMode::eClosedBelow, floorY };

    SparseTileField field = stepField();
    fillBall(field, { 0., -1.3, 0. }, 0.25);
    PyroStepper stepper(std::move(field));
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(-kBuoyancy) });
    for (int f = 1; f <= 4; ++f) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(f, settings, hooks, nullptr, &error)) << error;
    }
    const SparseTileField& out = stepper.field();
    int faces = 0;
    for (int i = -16; i < 16; ++i) {
        for (int k = -16; k < 16; ++k) {
            ASSERT_NEAR(floorY, out.velocityFaceToWorld(1, i, -16, k)[1], 1e-9);
            EXPECT_NEAR(0., out.velocityValue(1, i, -16, k), 1e-6) << i << " " << k;
            ++faces;
        }
    }
    EXPECT_GT(faces, 0);
    const int density = out.scalarFieldIndex(kPyroDensityField);
    float resting = 0.f;
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d& p) {
        if (p[1] < floorY + 0.3) {
            resting = std::max(resting, out.scalarValue(density, i, j, k));
        }
    });
    EXPECT_GT(resting, 0.01f);
}

TEST(PyroCollisionTest, CollisionOffClearsTheCollisionFields)
{
    PyroStepSettings settings = stepSettings();
    settings.groundPlanes[1] = { PyroGroundPlaneMode::eClosedBelow, -0.43 };
    const PyroColliderFramePtr frame = build(sphere({ 0., 0., 0. }, kRadius), nullptr, settings.collision);
    ASSERT_TRUE(frame != nullptr);

    PyroStepper stepper(stepField());
    PyroStepHooks hooks;
    hooks.collision = rasterize(frame, settings.collision);
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, settings, hooks, nullptr, &error)) << error;
    const int collision = stepper.field().scalarFieldIndex(kPyroCollisionField);
    ASSERT_GE(collision, 0);
    EXPECT_LT(stepper.field().scalarValue(collision, 0, 0, 0), 0.f);

    settings.groundPlanes[1] = PyroGroundPlane();
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(2, settings, PyroStepHooks(), nullptr, &error)) << error;
    const SparseTileField& out = stepper.field();
    const int collisionVelocity = out.vectorFieldIndex(kPyroCollisionVelocityField);
    ASSERT_GE(collisionVelocity, 0);
    const float background = out.scalarBackground(collision);
    forEachVoxel(out, [&](int i, int j, int k, const SparseTileVec3d&) {
        EXPECT_EQ(background, out.scalarValue(collision, i, j, k)) << i << " " << j << " " << k;
        const SparseTileVec3f v = out.vectorValue(collisionVelocity, i, j, k);
        EXPECT_EQ(0.f, std::abs(v[0]) + std::abs(v[1]) + std::abs(v[2])) << i << " " << j << " " << k;
    });
}

TEST(PyroCollisionTest, CorrectCollisionsResetsInsideAndOffLeavesIt)
{
    const SparseTileVec3d centre = { 0., 0., 0. };
    const SparseTileVec3f tintBackground = { 0.2f, 0.3f, 0.4f };
    PyroStepSettings settings = stepSettings();
    settings.correctFields = { kPyroDensityField, "tint" };
    const PyroColliderFramePtr frame = build(sphere(centre, kRadius), nullptr, settings.collision);
    ASSERT_TRUE(frame != nullptr);

    const auto run = [&](bool correct) {
        SparseTileField field = stepField();
        const int density = field.scalarFieldIndex(kPyroDensityField);
        const int tint = field.addVectorField("tint", tintBackground);
        forEachVoxel(field, [&](int i, int j, int k, const SparseTileVec3d&) {
            (void)field.setScalarValue(density, i, j, k, 1.f);
            (void)field.setVectorValue(tint, i, j, k, { 1.f, 1.f, 1.f });
        });
        settings.correctCollisions = correct;
        PyroStepper stepper(std::move(field));
        PyroStepHooks hooks;
        hooks.collision = rasterize(frame, settings.collision);
        std::string error;
        EXPECT_EQ(PyroStepResult::eOk, stepper.step(1, settings, hooks, nullptr, &error)) << error;

        return stepper.field();
    };

    const SparseTileField on = run(true);
    const int collision = on.scalarFieldIndex(kPyroCollisionField);
    const int density = on.scalarFieldIndex(kPyroDensityField);
    const int tint = on.vectorFieldIndex("tint");
    int inside = 0;
    forEachVoxel(on, [&](int i, int j, int k, const SparseTileVec3d&) {
        const float d = on.scalarValue(collision, i, j, k);
        if (d < 0.f) {
            EXPECT_EQ(0.f, on.scalarValue(density, i, j, k)) << i << " " << j << " " << k;
            const SparseTileVec3f t = on.vectorValue(tint, i, j, k);
            for (std::size_t c = 0; c < 3; ++c) {
                EXPECT_EQ(tintBackground[c], t[c]) << i << " " << j << " " << k;
            }
            ++inside;
        } else if (d > 2. * kVoxel) {
            EXPECT_GT(on.scalarValue(density, i, j, k), 0.5f) << i << " " << j << " " << k;
            EXPECT_EQ(1.f, on.vectorValue(tint, i, j, k)[0]) << i << " " << j << " " << k;
        }
    });
    EXPECT_GT(inside, 0);

    const SparseTileField off = run(false);
    const int offCollision = off.scalarFieldIndex(kPyroCollisionField);
    const int offDensity = off.scalarFieldIndex(kPyroDensityField);
    const int offTint = off.vectorFieldIndex("tint");
    int kept = 0;
    forEachVoxel(off, [&](int i, int j, int k, const SparseTileVec3d&) {
        if (off.scalarValue(offCollision, i, j, k) < -kVoxel) {
            EXPECT_GT(off.scalarValue(offDensity, i, j, k), 0.5f) << i << " " << j << " " << k;
            EXPECT_EQ(1.f, off.vectorValue(offTint, i, j, k)[0]) << i << " " << j << " " << k;
            ++kept;
        }
    });
    EXPECT_GT(kept, 0);
}

TEST(PyroCollisionTest, CorrectionGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const std::vector<std::string> names = { kPyroDensityField, "tint" };
    const auto make = []() {
        SparseTileField field = stepField();
        (void)pyroAddCollisionFields(field, geometrySettings());
        const int collision = field.scalarFieldIndex(kPyroCollisionField);
        const int density = field.scalarFieldIndex(kPyroDensityField);
        const int tint = field.addVectorField("tint", { 0.2f, 0.3f, 0.4f });
        forEachVoxel(field, [&](int i, int j, int k, const SparseTileVec3d& p) {
            const double r = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            (void)field.setScalarValue(collision, i, j, k, (float)std::clamp(r - kRadius, -0.3, 0.3));
            (void)field.setScalarValue(density, i, j, k, (float)(0.5 + 0.5 * std::cos(0.25 * i - 0.15 * j + 0.35 * k)));
            (void)field.setVectorValue(tint, i, j, k, { (float)(0.1 * i), (float)(0.2 * j), (float)(0.3 * k) });
        });

        return field;
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
    const SparseTileField before = cpu;
    pyroCorrectCollisions(cpu, names);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const gpu::GpuStatus recorded = pyroCorrectCollisionsGpu(*context, gpu, device, names);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    const std::size_t voxels = cpu.tileCount() * (std::size_t)kSparseTileVoxels;
    const int density = cpu.scalarFieldIndex(kPyroDensityField);
    const int tint = cpu.vectorFieldIndex("tint");
    EXPECT_LT(worstRelative(cpu.scalarData(density), gpu.scalarData(density), voxels, 1e-3), 1e-4);
    EXPECT_LT(worstRelative(cpu.vectorData(tint), gpu.vectorData(tint), voxels * 3, 1e-3), 1e-4);
    EXPECT_NE(0, std::memcmp(before.scalarData(density), cpu.scalarData(density), voxels * sizeof(float)));
    EXPECT_NE(0, std::memcmp(before.vectorData(tint), cpu.vectorData(tint), voxels * 3 * sizeof(float)));
    device.release();
#endif
}

TEST(PyroCollisionTest, StepWithAColliderGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroStepSettings settings = stepSettings();
    settings.maxSubsteps = 2;
    settings.fixedSubsteps = true;
    settings.groundPlanes[1] = { PyroGroundPlaneMode::eClosedBelow, -0.83 };
    settings.correctCollisions = true;
    settings.correctFields = { kPyroDensityField };
    settings.project.pressure.tolerance = 1e-6;
    settings.project.pressure.maxIterations = 200;
    const PyroColliderFramePtr frame = build(sphere({ 0., 0.5, 0. }, 0.35), nullptr, settings.collision);
    ASSERT_TRUE(frame != nullptr);
    PyroStepHooks hooks;
    hooks.collision = rasterize(frame, settings.collision);
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });

    const auto make = []() {
        SparseTileField field = stepField();
        fillBall(field, { 0., -0.2, 0. }, 0.3);

        return field;
    };
    PyroStepper cpu(make());
    PyroStepper gpu(make());
    gpu.setGpu(&rt->runtime());
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, cpu.step(1, settings, hooks, nullptr, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, gpu.step(1, settings, hooks, nullptr, &error)) << error;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(gpu.usesGpu());

    const SparseTileField& a = cpu.field();
    const SparseTileField& b = gpu.field();
    ASSERT_EQ(a.tileCount(), b.tileCount());
    ASSERT_EQ(a.velocityTileCount(), b.velocityTileCount());
    ASSERT_TRUE(a.topology().coords() == b.topology().coords());
    ASSERT_TRUE(a.velocityTopology().coords() == b.velocityTopology().coords());
    const int density = a.scalarFieldIndex(kPyroDensityField);
    const std::size_t voxels = a.tileCount() * (std::size_t)kSparseTileVoxels;
    EXPECT_LT(worstRelative(a.scalarData(density), b.scalarData(density), voxels, 1e-3), 1e-4);

    // The pressure solves stop at a tolerance, not at one answer, so the velocity's floor is a
    // hundredth of its peak.
    const double peak = pyroMaxSpeed(a);
    ASSERT_GT(peak, 0.);
    const std::size_t faces = a.velocityTileCount() * (std::size_t)kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_LT(worstRelative(a.velocityData(axis), b.velocityData(axis), faces, 1e-2 * peak), 1e-4) << "axis " << axis;
    }
    gpu.releaseGpu();
#endif
}
