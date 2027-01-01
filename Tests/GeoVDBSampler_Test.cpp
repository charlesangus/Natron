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

#include <cstdint>
#include <memory>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBSampler.h"

NATRON_NAMESPACE_USING

namespace {

double
linear(double i,
       double j,
       double k)
{
    return i + 2. * j + 3. * k;
}

// value = i + 2j + 3k over [-4, 4]^3, in voxels 0.5 wide offset by (1, 2, 3).
openvdb::FloatGrid::Ptr
linearGrid()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::math::Transform::Ptr transform = openvdb::math::Transform::createLinearTransform(0.5);
    transform->postTranslate(openvdb::Vec3d(1., 2., 3.));
    grid->setTransform(transform);
    openvdb::FloatGrid::Accessor accessor = grid->getAccessor();
    for (int i = -4; i <= 4; ++i) {
        for (int j = -4; j <= 4; ++j) {
            for (int k = -4; k <= 4; ++k) {
                accessor.setValue(openvdb::Coord(i, j, k), (float)linear(i, j, k));
            }
        }
    }

    return grid;
}

} // namespace

TEST(GeoVDBSamplerTest, SamplesAtVoxelCentresAreTheVoxelValues)
{
    const openvdb::FloatGrid::Ptr grid = linearGrid();
    std::unique_ptr<GeoVDBReader> reader = geoMakeVDBReader(*grid);
    ASSERT_TRUE(reader != nullptr);
    EXPECT_EQ(1, reader->components());
    for (int i = -4; i <= 4; i += 2) {
        for (int j = -4; j <= 4; j += 3) {
            for (int k = -4; k <= 4; k += 4) {
                double at = 0.;
                double trilinear = 0.;
                double nearest = 0.;
                reader->at(openvdb::Coord(i, j, k), &at);
                reader->sample(openvdb::Vec3d(i, j, k), &trilinear);
                reader->sampleNearest(openvdb::Vec3d(i, j, k), &nearest);
                EXPECT_DOUBLE_EQ(linear(i, j, k), at);
                EXPECT_NEAR(linear(i, j, k), trilinear, 1e-5);
                EXPECT_DOUBLE_EQ(linear(i, j, k), nearest);
                EXPECT_TRUE(reader->isActive(openvdb::Coord(i, j, k)));
            }
        }
    }
    EXPECT_FALSE(reader->isActive(openvdb::Coord(5, 0, 0)));
}

TEST(GeoVDBSamplerTest, TrilinearSamplesBetweenCentresInterpolate)
{
    const openvdb::FloatGrid::Ptr grid = linearGrid();
    std::unique_ptr<GeoVDBReader> reader = geoMakeVDBReader(*grid);
    ASSERT_TRUE(reader != nullptr);
    const openvdb::Vec3d points[] = {
        { 0.5, 0., 0. },
        { 0., 0.5, 0. },
        { 0., 0., 0.5 },
        { 0.5, 0.5, 0.5 },
        { -1.5, 2.25, 0.75 },
    };
    for (const openvdb::Vec3d& p : points) {
        double value = 0.;
        reader->sample(p, &value);
        EXPECT_NEAR(linear(p[0], p[1], p[2]), value, 1e-5) << p;
    }
    // The nearest sample takes the voxel the position falls in.
    double nearest = 0.;
    reader->sampleNearest(openvdb::Vec3d(0.4, 1.6, -0.4), &nearest);
    EXPECT_DOUBLE_EQ(linear(0., 2., 0.), nearest);
}

TEST(GeoVDBSamplerTest, WorldSamplesGoThroughTheGridTransform)
{
    const openvdb::FloatGrid::Ptr grid = linearGrid();
    std::unique_ptr<GeoVDBReader> reader = geoMakeVDBReader(*grid);
    ASSERT_TRUE(reader != nullptr);
    const openvdb::Vec3d world = reader->indexToWorld(openvdb::Vec3d(1., -2., 0.5));
    EXPECT_NEAR(1.5, world[0], 1e-12);
    EXPECT_NEAR(1., world[1], 1e-12);
    EXPECT_NEAR(3.25, world[2], 1e-12);
    const openvdb::Vec3d back = reader->worldToIndex(world);
    EXPECT_NEAR(1., back[0], 1e-12);
    EXPECT_NEAR(-2., back[1], 1e-12);
    EXPECT_NEAR(0.5, back[2], 1e-12);
    double value = 0.;
    reader->sampleWorld(world, &value);
    EXPECT_NEAR(linear(1., -2., 0.5), value, 1e-5);
}

TEST(GeoVDBSamplerTest, VectorAndIntegerGridsRead)
{
    geoInitializeOpenVDB();
    openvdb::Vec3SGrid::Ptr vectors = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f, 0.f, 0.f));
    vectors->tree().setValue(openvdb::Coord(0, 0, 0), openvdb::Vec3s(1.f, 2.f, 3.f));
    vectors->tree().setValue(openvdb::Coord(1, 0, 0), openvdb::Vec3s(3.f, 4.f, 5.f));
    std::unique_ptr<GeoVDBReader> reader = geoMakeVDBReader(*vectors);
    ASSERT_TRUE(reader != nullptr);
    EXPECT_EQ(3, reader->components());
    double mid[3] = { 0., 0., 0. };
    reader->sample(openvdb::Vec3d(0.5, 0., 0.), mid);
    EXPECT_NEAR(2., mid[0], 1e-6);
    EXPECT_NEAR(3., mid[1], 1e-6);
    EXPECT_NEAR(4., mid[2], 1e-6);

    openvdb::Int32Grid::Ptr integers = openvdb::Int32Grid::create(0);
    integers->tree().setValue(openvdb::Coord(0, 0, 0), 7);
    integers->tree().setValue(openvdb::Coord(1, 0, 0), 9);
    reader = geoMakeVDBReader(*integers);
    ASSERT_TRUE(reader != nullptr);
    double value = 0.;
    reader->sample(openvdb::Vec3d(0.75, 0., 0.), &value);
    EXPECT_DOUBLE_EQ(9., value);
    EXPECT_FALSE(geoVDBIsFloatScalarGrid(*integers));
    EXPECT_TRUE(geoVDBIsFloatScalarGrid(*linearGrid()));
}

TEST(GeoVDBSamplerTest, ActiveIterationVisitsTilesWhole)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    // A box of whole 8^3 leaves becomes tiles, not voxels.
    grid->fill(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 15, 15)), 2.f, true);
    grid->tree().setValue(openvdb::Coord(100, 0, 0), 5.f);
    grid->tree().setValueOff(openvdb::Coord(200, 0, 0), 9.f);

    int calls = 0;
    std::uint64_t voxels = 0;
    double sum = 0.;
    EXPECT_TRUE(geoVDBForEachActiveValue(*grid, [&](const openvdb::CoordBBox& box, double value) {
        ++calls;
        voxels += box.volume();
        sum += value * (double)box.volume();

        return true;
    }));
    EXPECT_EQ(16u * 16u * 16u + 1u, voxels);
    EXPECT_DOUBLE_EQ(2. * 16. * 16. * 16. + 5., sum);
    EXPECT_LT(calls, 100);

    int visited = 0;
    EXPECT_FALSE(geoVDBForEachActiveValue(*grid, [&](const openvdb::CoordBBox&, double) {
        ++visited;

        return false;
    }));
    EXPECT_EQ(1, visited);

    openvdb::Vec3SGrid::Ptr vectors = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f, 0.f, 0.f));
    vectors->tree().setValue(openvdb::Coord(0, 0, 0), openvdb::Vec3s(1.f, 2.f, 3.f));
    EXPECT_FALSE(geoVDBForEachActiveValue(*vectors, [](const openvdb::CoordBBox&, double) {
        return true;
    }));
}

TEST(GeoVDBSamplerTest, UnknownValueTypesHaveNoReader)
{
    geoInitializeOpenVDB();
    openvdb::MaskGrid::Ptr mask = openvdb::MaskGrid::create();
    mask->tree().setValueOn(openvdb::Coord(0, 0, 0));
    EXPECT_TRUE(geoMakeVDBReader(*mask) == nullptr);
}
