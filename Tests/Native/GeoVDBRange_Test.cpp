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
#include <atomic>
#include <cmath>
#include <limits>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_USING

TEST(GeoVDBRangeTest, ActiveVoxelsAndTilesWidenTheRangeAndInactiveValuesDoNot)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    acc.setValue(openvdb::Coord(0, 0, 0), 2.f);
    acc.setValue(openvdb::Coord(3, 1, 0), 5.5f);
    acc.setValue(openvdb::Coord(-20, 4, 9), 1.25f);
    // An inactive voxel holding a value outside the range must not widen it.
    acc.setValueOff(openvdb::Coord(1, 1, 1), 100.f);
    grid->tree().addTile(1, openvdb::Coord(1024, 0, 0), -3.f, true);

    std::array<double, 2> range = { 7., 7. };
    ASSERT_TRUE(geoVDBValueRange(*grid, &range));
    EXPECT_DOUBLE_EQ(-3., range[0]);
    EXPECT_DOUBLE_EQ(5.5, range[1]);
}

TEST(GeoVDBRangeTest, VectorGridsGiveTheRangeOfTheirLengths)
{
    geoInitializeOpenVDB();
    openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    openvdb::Vec3SGrid::Accessor acc = grid->getAccessor();
    acc.setValue(openvdb::Coord(0, 0, 0), openvdb::Vec3s(3.f, 4.f, 0.f));
    acc.setValue(openvdb::Coord(1, 0, 0), openvdb::Vec3s(0.f, -1.f, 0.f));
    acc.setValue(openvdb::Coord(2, 0, 0), openvdb::Vec3s(0.f, 0.f, -12.f));

    std::array<double, 2> range = { 0., 0. };
    ASSERT_TRUE(geoVDBValueRange(*grid, &range));
    EXPECT_NEAR(1., range[0], 1e-6);
    EXPECT_NEAR(12., range[1], 1e-6);
}

TEST(GeoVDBRangeTest, IntegerVectorLengthsAreNotRounded)
{
    geoInitializeOpenVDB();
    openvdb::Vec3IGrid::Ptr grid = openvdb::Vec3IGrid::create(openvdb::Vec3i(0));
    openvdb::Vec3IGrid::Accessor acc = grid->getAccessor();
    acc.setValue(openvdb::Coord(0, 0, 0), openvdb::Vec3i(1, 1, 0));
    acc.setValue(openvdb::Coord(1, 0, 0), openvdb::Vec3i(2, 3, 6));

    EXPECT_TRUE(geoVDBHasValueRange(*grid));
    std::array<double, 2> range = { 0., 0. };
    ASSERT_TRUE(geoVDBValueRange(*grid, &range));
    EXPECT_DOUBLE_EQ(std::sqrt(2.), range[0]);
    EXPECT_DOUBLE_EQ(7., range[1]);
}

TEST(GeoVDBRangeTest, AMaskLimitsTheRangeToTheVoxelsItCovers)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    acc.setValue(openvdb::Coord(0, 0, 0), 2.f);
    acc.setValue(openvdb::Coord(1, 0, 0), 3.f);
    acc.setValue(openvdb::Coord(40, 0, 0), 50.f);
    grid->tree().addTile(1, openvdb::Coord(1024, 0, 0), -3.f, true);

    openvdb::BoolGrid::Ptr mask = openvdb::BoolGrid::create(false);
    openvdb::BoolGrid::Accessor maskAcc = mask->getAccessor();
    maskAcc.setValue(openvdb::Coord(0, 0, 0), true);
    maskAcc.setValue(openvdb::Coord(1, 0, 0), true);
    maskAcc.setValue(openvdb::Coord(-500, 0, 0), true);

    std::array<double, 2> range = { 0., 0. };
    ASSERT_TRUE(geoVDBValueRange(*grid, &range, GeoVDBAbortFunc(), mask.get()));
    EXPECT_DOUBLE_EQ(2., range[0]);
    EXPECT_DOUBLE_EQ(3., range[1]);

    // A voxel of the mask inside the tile picks up the tile's value.
    maskAcc.setValue(openvdb::Coord(1030, 2, 2), true);
    ASSERT_TRUE(geoVDBValueRange(*grid, &range, GeoVDBAbortFunc(), mask.get()));
    EXPECT_DOUBLE_EQ(-3., range[0]);
    EXPECT_DOUBLE_EQ(3., range[1]);

    EXPECT_FALSE(geoVDBValueRange(*grid, &range, GeoVDBAbortFunc(), grid.get()));
}

TEST(GeoVDBRangeTest, NonFiniteValuesAreSkipped)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    acc.setValue(openvdb::Coord(0, 0, 0), std::numeric_limits<float>::quiet_NaN());
    acc.setValue(openvdb::Coord(1, 0, 0), std::numeric_limits<float>::infinity());
    acc.setValue(openvdb::Coord(2, 0, 0), 0.5f);
    acc.setValue(openvdb::Coord(3, 0, 0), 0.75f);

    std::array<double, 2> range = { 0., 0. };
    ASSERT_TRUE(geoVDBValueRange(*grid, &range));
    EXPECT_DOUBLE_EQ(0.5, range[0]);
    EXPECT_DOUBLE_EQ(0.75, range[1]);

    openvdb::FloatGrid::Ptr allNaN = openvdb::FloatGrid::create(0.f);
    allNaN->getAccessor().setValue(openvdb::Coord(0, 0, 0), std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(geoVDBValueRange(*allNaN, &range));
}

TEST(GeoVDBRangeTest, EmptyAndBoolGridsHaveNoRange)
{
    geoInitializeOpenVDB();
    std::array<double, 2> range = { 7., 8. };
    EXPECT_FALSE(geoVDBValueRange(*openvdb::FloatGrid::create(0.f), &range));

    openvdb::BoolGrid::Ptr mask = openvdb::BoolGrid::create(false);
    mask->getAccessor().setValue(openvdb::Coord(0, 0, 0), true);
    EXPECT_FALSE(geoVDBValueRange(*mask, &range));
    EXPECT_EQ(7., range[0]);
    EXPECT_EQ(8., range[1]);
    EXPECT_FALSE(geoVDBHasValueRange(*mask));
    EXPECT_FALSE(geoVDBHasValueRange(*openvdb::MaskGrid::create()));
    EXPECT_TRUE(geoVDBHasValueRange(*openvdb::FloatGrid::create(0.f)));
    EXPECT_EQ(std::string("bool"), geoVDBValueTypeName(*mask));
}

TEST(GeoVDBRangeTest, AnAbortedComputeReturnsFalse)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int i = 0; i < 256; ++i) {
        acc.setValue(openvdb::Coord(i * 8, 0, 0), float(i));
    }

    std::atomic<int> asked { 0 };
    std::array<double, 2> range = { 7., 8. };
    EXPECT_FALSE(geoVDBValueRange(*grid, &range, [&asked]() {
        ++asked;

        return true;
    }));
    EXPECT_GT(asked.load(), 0);
    EXPECT_EQ(7., range[0]);

    EXPECT_TRUE(geoVDBValueRange(*grid, &range, []() { return false; }));
    EXPECT_DOUBLE_EQ(0., range[0]);
    EXPECT_DOUBLE_EQ(255., range[1]);
}
