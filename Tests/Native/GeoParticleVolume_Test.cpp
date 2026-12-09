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
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoParticleCdf.h"
#include "Engine/Geo/GeoParticleVolume.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_USING

namespace {
constexpr double kPi = 3.14159265358979323846;

openvdb::FloatGrid::Ptr
sphereSdf(double radius,
          double voxel)
{
    geoInitializeOpenVDB();

    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(float(radius), openvdb::Vec3f(0.f, 0.f, 0.f), float(voxel));
}

double
length(const std::array<double, 3>& p)
{
    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

float
voxelValueAt(const openvdb::FloatGrid& grid,
             const std::array<double, 3>& world)
{
    const openvdb::Vec3d index = grid.transform().worldToIndex(openvdb::Vec3d(world[0], world[1], world[2]));
    const openvdb::Coord ijk((int)std::floor(index.x() + 0.5), (int)std::floor(index.y() + 0.5), (int)std::floor(index.z() + 0.5));

    return grid.tree().getValue(ijk);
}
} // anonymous namespace

TEST(GeoParticleVolume, SdfSamplesAllInside)
{
    const double radius = 1.;
    const double voxel = 0.1;
    const openvdb::FloatGrid::Ptr sdf = sphereSdf(radius, voxel);
    const GeoParticleVolumeCdf cdf = GeoParticleVolume::build(*sdf, eGeoParticleVolumeInsideSdf, 1.);

    ASSERT_FALSE(cdf.empty());
    EXPECT_NEAR(4. / 3. * kPi * radius * radius * radius, cdf.totalVolume, 0.05 * 4. / 3. * kPi);

    const GeoParticleRandom random(3, 1, 0, 0);
    for (std::uint64_t i = 0; i < 5000; ++i) {
        const std::array<double, 3> p = GeoParticleVolume::sample(cdf, random, i);
        EXPECT_LT(voxelValueAt(*sdf, p), 0.f) << i;
        EXPECT_LT(length(p), radius + voxel) << i;
    }
}

TEST(GeoParticleVolume, SdfCountsInactiveNegativeTiles)
{
    const double radius = 2.;
    const double voxel = 0.05;
    const openvdb::FloatGrid::Ptr sdf = sphereSdf(radius, voxel);

    bool tiles = false;
    for (openvdb::FloatGrid::ValueAllCIter it = sdf->cbeginValueAll(); it; ++it) {
        if (it.isTileValue() && !it.isValueOn() && (*it < 0.f)) {
            tiles = true;
            break;
        }
    }
    ASSERT_TRUE(tiles);

    const GeoParticleVolumeCdf cdf = GeoParticleVolume::build(*sdf, eGeoParticleVolumeInsideSdf, 1.);
    ASSERT_FALSE(cdf.empty());
    EXPECT_NEAR(4. / 3. * kPi * radius * radius * radius, cdf.totalVolume, 0.03 * 4. / 3. * kPi * radius * radius * radius);

    const GeoParticleRandom random(5, 1, 0, 0);
    const int count = 20000;
    int core = 0;
    for (int i = 0; i < count; ++i) {
        if (length(GeoParticleVolume::sample(cdf, random, (std::uint64_t)i)) < 0.5 * radius) {
            ++core;
        }
    }
    // A uniform ball holds an eighth of its points within half its radius.
    EXPECT_NEAR(0.125, (double)core / count, 0.02);
}

TEST(GeoParticleVolume, FogFollowsDensity)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
    fog->setGridClass(openvdb::GRID_FOG_VOLUME);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 15, 15)), 3.f, true);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(32, 0, 0), openvdb::Coord(47, 15, 15)), 1.f, true);

    const GeoParticleVolumeCdf cdf = GeoParticleVolume::build(*fog, eGeoParticleVolumeFogDensity, 2.);
    ASSERT_FALSE(cdf.empty());
    EXPECT_NEAR(2. * 4. * 16. * 16. * 16., cdf.totalVolume, 1e-6);

    const GeoParticleRandom random(7, 1, 0, 0);
    const int count = 20000;
    int dense = 0;
    int thin = 0;
    for (int i = 0; i < count; ++i) {
        const std::array<double, 3> p = GeoParticleVolume::sample(cdf, random, (std::uint64_t)i);
        if (p[0] < 16.) {
            ++dense;
        } else if (p[0] > 31.) {
            ++thin;
        }
    }
    EXPECT_EQ(count, dense + thin);
    ASSERT_GT(thin, 0);
    EXPECT_NEAR(3., (double)dense / thin, 0.15);
}

TEST(GeoParticleVolume, AffineTransformPlacesInWorld)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
    fog->setGridClass(openvdb::GRID_FOG_VOLUME);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(9, 9, 9)), 1.f, true);
    openvdb::math::Mat4d m = openvdb::math::Mat4d::identity();
    m.preScale(openvdb::Vec3d(1., 2., 3.));
    m.postRotate(openvdb::math::Z_AXIS, 0.5);
    m.postTranslate(openvdb::Vec3d(5., -1., 2.));
    fog->setTransform(openvdb::math::Transform::createLinearTransform(m));

    const GeoParticleVolumeCdf cdf = GeoParticleVolume::build(*fog, eGeoParticleVolumeFogDensity, 1.);
    ASSERT_FALSE(cdf.empty());
    EXPECT_NEAR(1000. * 6., cdf.totalVolume, 1e-6);

    const GeoParticleRandom random(11, 1, 0, 0);
    const int count = 20000;
    openvdb::Vec3d sum(0., 0., 0.);
    for (int i = 0; i < count; ++i) {
        const std::array<double, 3> p = GeoParticleVolume::sample(cdf, random, (std::uint64_t)i);
        const openvdb::Vec3d world(p[0], p[1], p[2]);
        const openvdb::Vec3d index = fog->transform().worldToIndex(world);
        for (int c = 0; c < 3; ++c) {
            EXPECT_GE(index[c], -0.5 - 1e-9) << i;
            EXPECT_LE(index[c], 9.5 + 1e-9) << i;
        }
        sum += world;
    }
    const openvdb::Vec3d centre = fog->transform().indexToWorld(openvdb::Vec3d(4.5, 4.5, 4.5));
    const openvdb::Vec3d mean = sum / (double)count;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(centre[c], mean[c], 0.3) << c;
    }
}

TEST(GeoParticleVolume, EmptyInteriorGivesZeroVolume)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr shell = openvdb::FloatGrid::create(0.3f);
    shell->setGridClass(openvdb::GRID_LEVEL_SET);
    shell->tree().setValue(openvdb::Coord(0, 0, 0), 0.1f);
    shell->tree().setValue(openvdb::Coord(1, 0, 0), 0.f);

    const GeoParticleVolumeCdf sdf = GeoParticleVolume::build(*shell, eGeoParticleVolumeInsideSdf, 1.);
    EXPECT_TRUE(sdf.empty());
    EXPECT_EQ(0., sdf.totalVolume);

    openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
    fog->tree().setValue(openvdb::Coord(0, 0, 0), 0.f);
    fog->tree().setValue(openvdb::Coord(1, 0, 0), -2.f);
    const GeoParticleVolumeCdf density = GeoParticleVolume::build(*fog, eGeoParticleVolumeFogDensity, 1.);
    EXPECT_TRUE(density.empty());
    EXPECT_EQ(0., density.totalVolume);

    const std::array<double, 3> origin = GeoParticleVolume::position(density, std::uint64_t(1) << 63, { 0.5, 0.5, 0.5 });
    EXPECT_EQ(0., origin[0]);
}

TEST(GeoParticleVolume, CacheHitsOnSameContent)
{
    GeoParticleVolume::clearCache();
    const openvdb::FloatGrid::Ptr sdf = sphereSdf(1., 0.1);
    const GeoVDBGrid a((GeoVDBGridBaseConstPtr(sdf)));
    const GeoVDBGrid b((GeoVDBGridBaseConstPtr(sdf->deepCopy())));

    GeoParticleVolumeCdf first;
    GeoParticleVolumeCdf second;
    ASSERT_TRUE(GeoParticleVolume::cached(a, eGeoParticleVolumeInsideSdf, 1., &first));
    ASSERT_TRUE(GeoParticleVolume::cached(b, eGeoParticleVolumeInsideSdf, 1., &second));
    EXPECT_EQ(a.contentHash(), b.contentHash());
    EXPECT_EQ(first.table.get(), second.table.get());
    EXPECT_EQ((std::size_t)1, GeoParticleVolume::cacheSize());

    GeoParticleVolumeCdf fog;
    ASSERT_TRUE(GeoParticleVolume::cached(a, eGeoParticleVolumeFogDensity, 1., &fog));
    EXPECT_NE(first.table.get(), fog.table.get());
    EXPECT_EQ((std::size_t)2, GeoParticleVolume::cacheSize());

    GeoParticleVolumeCdf scaled;
    ASSERT_TRUE(GeoParticleVolume::cached(a, eGeoParticleVolumeFogDensity, 2., &scaled));
    EXPECT_EQ(fog.table.get(), scaled.table.get());
    EXPECT_DOUBLE_EQ(2. * fog.totalVolume, scaled.totalVolume);

    const GeoVDBGrid doubles((GeoVDBGridBaseConstPtr(openvdb::DoubleGrid::create(0.))));
    GeoParticleVolumeCdf none;
    EXPECT_FALSE(GeoParticleVolume::cached(doubles, eGeoParticleVolumeInsideSdf, 1., &none));
    EXPECT_TRUE(none.empty());
    GeoParticleVolume::clearCache();
}

TEST(GeoParticleCdf, FixedPointCdfMatchesWeights)
{
    const std::vector<double> weights { 0., 1., 3., 0., 0.5, 2., -1., std::numeric_limits<double>::quiet_NaN(),
                                        std::numeric_limits<double>::infinity(), 0. };
    double sum = 0.;
    for (double w : weights) {
        if ((w > 0.) && std::isfinite(w)) {
            sum += w;
        }
    }
    GeoParticleCdf cdf;
    cdf.assign(weights);
    ASSERT_FALSE(cdf.empty());
    ASSERT_EQ(weights.size(), cdf.size());

    const GeoParticleRandom random(13, 1, 0, 0);
    const std::uint64_t picks = 1000000;
    std::vector<std::uint64_t> independent(weights.size(), 0);
    std::vector<std::uint64_t> stratified(weights.size(), 0);
    for (std::uint64_t i = 0; i < picks; ++i) {
        const std::uint64_t bits = random.bits(i, 0);
        ++independent[cdf.pick(bits)];
        std::uint64_t rest = 0;
        ++stratified[cdf.pick(GeoParticleCdf::stratified(i, picks, bits), &rest)];
    }
    for (std::size_t k = 0; k < weights.size(); ++k) {
        const double w = weights[k];
        if (!((w > 0.) && std::isfinite(w))) {
            EXPECT_EQ(0u, cdf.weightOf(k)) << k;
            EXPECT_EQ(0u, independent[k]) << k;
            EXPECT_EQ(0u, stratified[k]) << k;
            continue;
        }
        const double expected = w / sum * (double)picks;
        EXPECT_NEAR(expected, (double)independent[k], 0.01 * expected) << k;
        EXPECT_NEAR(expected, (double)stratified[k], 0.01 * expected) << k;
    }

    GeoParticleCdf none;
    const std::vector<double> zeros { 0., -2., 0. };
    none.assign(zeros);
    EXPECT_TRUE(none.empty());
    EXPECT_EQ(0u, none.total());

    GeoParticleCdf tiny;
    const std::vector<double> extremes { 1e308, 1e-300, 1e308 };
    tiny.assign(extremes);
    EXPECT_EQ(1u, tiny.weightOf(1));
    EXPECT_EQ(tiny.weightOf(0), tiny.weightOf(2));
}
