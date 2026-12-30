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
#include <limits>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/VolumeGuides.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {

constexpr int kDim = 16;
constexpr int kVoxels = kDim * kDim * kDim;
constexpr int kSlice = kDim * kDim;

openvdb::FloatGrid::Ptr
fogGrid()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int z = 0; z < kDim; ++z) {
        for (int y = 0; y < kDim; ++y) {
            for (int x = 0; x < kDim; ++x) {
                acc.setValueOn(openvdb::Coord(x, y, z), float(x) / float(kDim - 1));
            }
        }
    }

    return grid;
}

openvdb::Vec3SGrid::Ptr
vectorGrid(const openvdb::Vec3s& value)
{
    geoInitializeOpenVDB();
    openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f, 0.f, 0.f));
    grid->tree().fill(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(kDim - 1)), value, true);

    return grid;
}

GeoDetail
guidesOf(const std::vector<VolumeGuideGrid>& grids,
         const VolumeGuideSettings& settings,
         int* drawn,
         std::vector<std::string>* notes)
{
    GeoDetailBuilder builder;
    *drawn = volumeAppendGuides(builder, std::span<const VolumeGuideGrid>(grids), settings, notes);

    return builder.finish();
}

GeoDetail
guidesOf(const GeoVDBGridBaseConstPtr& grid,
         VolumeGuideMode mode,
         int* drawn,
         std::vector<std::string>* notes)
{
    VolumeGuideSettings s;
    s.mode = mode;

    return guidesOf({ VolumeGuideGrid { grid, "field" } }, s, drawn, notes);
}

int
countOf(const GeoDetail& d,
        GeoPrimitiveTypeEnum type)
{
    int n = 0;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        n += (d.primitiveType(prim) == type) ? 1 : 0;
    });

    return n;
}

float
pointFloat(const GeoDetail& d,
           const char* name,
           GeoOffset point)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);

    return a ? a->get<float>((std::size_t)point) : std::numeric_limits<float>::quiet_NaN();
}

std::array<float, 3>
pointColor(const GeoDetail& d,
           GeoOffset point)
{
    std::array<float, 3> c = { -1.f, -1.f, -1.f };
    if (const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, "Cd")) {
        a->getTuple<float>((std::size_t)point, std::span<float>(c.data(), 3));
    }

    return c;
}

} // namespace

TEST(VolumeGuides, PlaneDrawsOneQuadPerVoxelOfTheSlice)
{
    int drawn = 0;
    std::vector<std::string> notes;
    const GeoDetail d = guidesOf(fogGrid(), VolumeGuideMode::ePlane, &drawn, &notes);

    EXPECT_EQ(drawn, 1);
    EXPECT_TRUE(notes.empty());
    EXPECT_EQ(d.primitiveCount(), GeoIndex(kSlice));
    EXPECT_EQ(countOf(d, eGeoPrimitivePolygon), kSlice);
    EXPECT_EQ(d.pointCount(), GeoIndex(4 * kSlice));
    // Offset 0.5 over layers 0 to 15 rounds to layer 8, at z = 8 under the identity transform.
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        EXPECT_DOUBLE_EQ(d.pointPosition(p)[2], 8.);
    });
}

TEST(VolumeGuides, PlaneAxisAndOffsetPlaceTheSlice)
{
    VolumeGuideSettings s;
    s.planeAxis = VolumeGuideAxis::eX;
    s.planeOffset = 1.;
    int drawn = 0;
    const GeoDetail d = guidesOf({ VolumeGuideGrid { fogGrid(), "density" } }, s, &drawn, nullptr);

    ASSERT_EQ(d.primitiveCount(), GeoIndex(kSlice));
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        EXPECT_DOUBLE_EQ(d.pointPosition(p)[0], double(kDim - 1));
        EXPECT_FLOAT_EQ(pointFloat(d, kVolumeGuideValueAttrib, p), 1.f);
    });
}

TEST(VolumeGuides, PointsDrawOnePointPerActiveVoxel)
{
    int drawn = 0;
    const GeoDetail d = guidesOf(fogGrid(), VolumeGuideMode::ePoints, &drawn, nullptr);

    EXPECT_EQ(drawn, 1);
    EXPECT_EQ(d.primitiveCount(), GeoIndex(0));
    EXPECT_EQ(d.pointCount(), GeoIndex(kVoxels));
    ASSERT_NE(d.findAttribute(eGeoAttribClassPoint, "pscale"), nullptr);
    EXPECT_FLOAT_EQ(pointFloat(d, "pscale", 0), 0.5f);
}

TEST(VolumeGuides, PointsWalkActiveTilesVoxelByVoxel)
{
    int drawn = 0;
    const GeoDetail d = guidesOf(vectorGrid(openvdb::Vec3s(0.5f, 0.f, 0.f)), VolumeGuideMode::ePoints, &drawn, nullptr);

    EXPECT_EQ(d.pointCount(), GeoIndex(kVoxels));
    EXPECT_FLOAT_EQ(pointFloat(d, kVolumeGuideValueAttrib, 0), 0.5f);
}

TEST(VolumeGuides, VectorsDrawOneLinePerActiveVoxel)
{
    int drawn = 0;
    std::vector<std::string> notes;
    const GeoDetail d = guidesOf(vectorGrid(openvdb::Vec3s(0.f, 0.5f, 0.f)), VolumeGuideMode::eVectors, &drawn, &notes);

    EXPECT_EQ(drawn, 1);
    EXPECT_TRUE(notes.empty());
    EXPECT_EQ(countOf(d, eGeoPrimitivePolyline), kVoxels);
    EXPECT_EQ(d.primitiveCount(), GeoIndex(kVoxels));
    EXPECT_EQ(d.pointCount(), GeoIndex(2 * kVoxels));
    const GeoVertexRange line = d.primitiveVertices(0);
    ASSERT_EQ(line.count, GeoOffset(2));
    const std::array<double, 3> from = d.pointPosition(d.vertexPoint(line.start));
    const std::array<double, 3> to = d.pointPosition(d.vertexPoint(line.start + 1));
    EXPECT_NEAR(to[0] - from[0], 0., 1e-9);
    EXPECT_NEAR(to[1] - from[1], 0.5, 1e-6);
    EXPECT_NEAR(to[2] - from[2], 0., 1e-9);
}

TEST(VolumeGuides, VectorsOnAScalarGridDrawNothingAndSaySo)
{
    int drawn = 0;
    std::vector<std::string> notes;
    const GeoDetail d = guidesOf(fogGrid(), VolumeGuideMode::eVectors, &drawn, &notes);

    EXPECT_EQ(drawn, 0);
    EXPECT_EQ(d.pointCount(), GeoIndex(0));
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_NE(notes[0].find("field"), std::string::npos);
}

TEST(VolumeGuides, PlaneOnAVectorGridShowsTheMagnitude)
{
    int drawn = 0;
    const GeoDetail d = guidesOf(vectorGrid(openvdb::Vec3s(0.3f, 0.f, 0.4f)), VolumeGuideMode::ePlane, &drawn, nullptr);

    ASSERT_EQ(d.primitiveCount(), GeoIndex(kSlice));
    EXPECT_NEAR(pointFloat(d, kVolumeGuideValueAttrib, 0), 0.5f, 1e-6f);
    const std::array<float, 3> expected = volumeGuideColor({}, 0.5);
    const std::array<float, 3> c = pointColor(d, 0);
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(c[k], expected[k], 1e-5f);
    }
}

TEST(VolumeGuides, BoundsDrawOneBoxAroundTheActiveVoxels)
{
    int drawn = 0;
    const GeoDetail d = guidesOf(fogGrid(), VolumeGuideMode::eBounds, &drawn, nullptr);

    EXPECT_EQ(drawn, 1);
    EXPECT_EQ(d.pointCount(), GeoIndex(8));
    EXPECT_EQ(d.primitiveCount(), GeoIndex(6));
    EXPECT_EQ(countOf(d, eGeoPrimitivePolyline), 6);
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        for (const double v : d.pointPosition(p)) {
            EXPECT_TRUE((v == -0.5) || (v == kDim - 0.5)) << v;
        }
    });
}

TEST(VolumeGuides, LevelSetPlaneShowsTheSign)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sphere = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f, 0.f, 0.f), 0.1f);
    ASSERT_EQ(sphere->getGridClass(), openvdb::GRID_LEVEL_SET);
    int drawn = 0;
    const GeoDetail d = guidesOf(sphere, VolumeGuideMode::ePlane, &drawn, nullptr);

    ASSERT_EQ(drawn, 1);
    int inside = 0;
    int outside = 0;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const float value = pointFloat(d, kVolumeGuideValueAttrib, p);
        const std::array<float, 3> c = pointColor(d, p);
        // The default ramp has no red below its middle and no blue above it.
        if (value < 0.f) {
            ++inside;
            EXPECT_EQ(c[0], 0.f);
            EXPECT_GT(c[2], 0.f);
        } else if (value > 0.f) {
            ++outside;
            EXPECT_GT(c[0], 0.f);
            EXPECT_EQ(c[2], 0.f);
        }
    });
    EXPECT_GT(inside, 0);
    EXPECT_GT(outside, 0);
    // The interior beyond the band is inactive, at minus the background, and still drawn.
    const openvdb::FloatGrid::ConstAccessor acc = sphere->getConstAccessor();
    EXPECT_LT(acc.getValue(openvdb::Coord(0, 0, 0)), 0.f);
}

TEST(VolumeGuides, LevelSetPositionMapsTheBandAroundTheMiddle)
{
    EXPECT_DOUBLE_EQ(volumeGuideLevelSetPosition(0., 0.3), 0.5);
    EXPECT_DOUBLE_EQ(volumeGuideLevelSetPosition(-0.3, 0.3), 0.);
    EXPECT_DOUBLE_EQ(volumeGuideLevelSetPosition(0.15, 0.3), 0.75);
    EXPECT_DOUBLE_EQ(volumeGuideLevelSetPosition(5., 0.3), 1.);
    EXPECT_DOUBLE_EQ(volumeGuideLevelSetPosition(-2., 0.), 0.);
}

TEST(VolumeGuides, SeveralGridsGiveOneLabelledGuideEachSideBySide)
{
    const std::vector<VolumeGuideGrid> grids = {
        VolumeGuideGrid { fogGrid(), "density" },
        VolumeGuideGrid { fogGrid(), "temperature" },
    };
    VolumeGuideSettings s;
    int drawn = 0;
    const GeoDetail d = guidesOf(grids, s, &drawn, nullptr);

    EXPECT_EQ(drawn, 2);
    ASSERT_EQ(d.primitiveCount(), GeoIndex(2 * kSlice));
    const GeoAttribute* gridName = d.findAttribute(eGeoAttribClassPoint, kVolumeGuideGridAttrib);
    const GeoAttribute* primName = d.findAttribute(eGeoAttribClassPrimitive, kGeoNameAttr);
    ASSERT_NE(gridName, nullptr);
    ASSERT_NE(primName, nullptr);
    EXPECT_EQ(primName->getString(0), "density");
    EXPECT_EQ(primName->getString((std::size_t)kSlice), "temperature");
    double densityMax = -1e30;
    double temperatureMin = 1e30;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const double x = d.pointPosition(p)[0];
        if (gridName->getString((std::size_t)p) == "density") {
            densityMax = std::max(densityMax, x);
        } else {
            EXPECT_EQ(gridName->getString((std::size_t)p), "temperature");
            temperatureMin = std::min(temperatureMin, x);
        }
    });
    EXPECT_GT(temperatureMin, densityMax);
}

TEST(VolumeGuides, EmptyGridDrawsNothingWithoutANote)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr empty = openvdb::FloatGrid::create(0.f);
    const VolumeGuideMode modes[] = { VolumeGuideMode::ePlane, VolumeGuideMode::ePoints, VolumeGuideMode::eVectors, VolumeGuideMode::eBounds };
    for (const VolumeGuideMode mode : modes) {
        int drawn = -1;
        std::vector<std::string> notes;
        const GeoDetail d = guidesOf(empty, mode, &drawn, &notes);
        EXPECT_EQ(drawn, 0);
        EXPECT_EQ(d.pointCount(), GeoIndex(0));
        EXPECT_EQ(d.primitiveCount(), GeoIndex(0));
        EXPECT_TRUE(notes.empty());
    }
}

TEST(VolumeGuides, EmptyUnsupportedGridDrawsNothingWithoutANote)
{
    geoInitializeOpenVDB();
    const openvdb::MaskGrid::Ptr empty = openvdb::MaskGrid::create();
    const VolumeGuideMode modes[] = { VolumeGuideMode::ePlane, VolumeGuideMode::ePoints, VolumeGuideMode::eVectors };
    for (const VolumeGuideMode mode : modes) {
        int drawn = -1;
        std::vector<std::string> notes;
        const GeoDetail d = guidesOf(empty, mode, &drawn, &notes);
        EXPECT_EQ(drawn, 0);
        EXPECT_EQ(d.pointCount(), GeoIndex(0));
        EXPECT_TRUE(notes.empty());
    }
}

TEST(VolumeGuides, EmptyGridAmongOthersKeepsTheFirstGuideInPlace)
{
    geoInitializeOpenVDB();
    const std::vector<VolumeGuideGrid> grids = {
        VolumeGuideGrid { openvdb::FloatGrid::create(0.f), "empty" },
        VolumeGuideGrid { fogGrid(), "density" },
    };
    VolumeGuideSettings s;
    s.mode = VolumeGuideMode::eBounds;
    int drawn = 0;
    const GeoDetail d = guidesOf(grids, s, &drawn, nullptr);

    EXPECT_EQ(drawn, 1);
    ASSERT_EQ(d.pointCount(), GeoIndex(8));
    double low = 1e30;
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        low = std::min(low, d.pointPosition(p)[0]);
    });
    EXPECT_DOUBLE_EQ(low, -0.5);
}

TEST(VolumeGuides, AbortAppendsNothing)
{
    GeoDetailBuilder builder;
    const std::vector<VolumeGuideGrid> grids = { VolumeGuideGrid { fogGrid(), "density" } };
    const VolumeGuideSettings s;
    const int drawn = volumeAppendGuides(builder, std::span<const VolumeGuideGrid>(grids), s, nullptr, []() { return true; });
    const GeoDetail d = builder.finish();

    EXPECT_EQ(drawn, 0);
    EXPECT_EQ(d.pointCount(), GeoIndex(0));
}

TEST(VolumeGuides, GridsOfMatchesVDBNames)
{
    GeoDetailBuilder builder;
    (void)geoAppendVDB(builder, fogGrid(), "density");
    (void)geoAppendVDB(builder, vectorGrid(openvdb::Vec3s(1.f, 0.f, 0.f)), "vel");
    (void)geoAppendVDB(builder, fogGrid(), "temperature");
    const GeoDetail d = builder.finish();

    const std::vector<VolumeGuideGrid> all = volumeGuideGridsOf(d, "*");
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[1].name, "vel");
    const std::vector<VolumeGuideGrid> some = volumeGuideGridsOf(d, "* ^vel");
    ASSERT_EQ(some.size(), 2u);
    EXPECT_EQ(some[0].name, "density");
    EXPECT_EQ(some[1].name, "temperature");
}

TEST(VolumeGuides, ColorRampInterpolatesItsStops)
{
    const std::vector<VolumeGuideColor> ramp = { { 0.f, 0.f, 0.f }, { 1.f, 0.5f, 0.f } };
    const VolumeGuideColor mid = volumeGuideColor(ramp, 0.5);
    EXPECT_FLOAT_EQ(mid[0], 0.5f);
    EXPECT_FLOAT_EQ(mid[1], 0.25f);
    EXPECT_FLOAT_EQ(volumeGuideColor(ramp, 7.)[0], 1.f);
    EXPECT_DOUBLE_EQ(volumeGuideRampPosition(0.25, { 0., 1. }), 0.25);
    EXPECT_DOUBLE_EQ(volumeGuideRampPosition(2., { 1., 1. }), 1.);
}

TEST(VolumeGuides, OverrideDivisionsSamplesThePlaneOnTheLattice)
{
    VolumeGuideSettings s;
    s.overrideDivisions = true;
    s.divisions = { 4, 3, 5 };
    int drawn = 0;
    const GeoDetail d = guidesOf({ VolumeGuideGrid { fogGrid(), "density" } }, s, &drawn, nullptr);

    EXPECT_EQ(drawn, 1);
    EXPECT_EQ(countOf(d, eGeoPrimitivePolygon), 4 * 3);
    EXPECT_EQ(d.primitiveCount(), GeoIndex(4 * 3));
    // The 16 voxels span -0.5 to 15.5 in X, so each of the 4 cells is 4 wide; offset 0.5 sits
    // halfway between the centres of the first and last layers, at z = 7.5.
    double xmin = std::numeric_limits<double>::infinity();
    double xmax = -std::numeric_limits<double>::infinity();
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        const std::array<double, 3> pos = d.pointPosition(p);
        EXPECT_DOUBLE_EQ(pos[2], 7.5);
        xmin = std::min(xmin, pos[0]);
        xmax = std::max(xmax, pos[0]);
    });
    EXPECT_DOUBLE_EQ(xmin, -0.5);
    EXPECT_DOUBLE_EQ(xmax, 15.5);
    const GeoVertexRange quad = d.primitiveVertices(0);
    ASSERT_EQ(quad.count, GeoOffset(4));
    const std::array<double, 3> c0 = d.pointPosition(d.vertexPoint(quad.start));
    const std::array<double, 3> c2 = d.pointPosition(d.vertexPoint(quad.start + 2));
    // P is stored in single precision, and a third of 16 is not a float.
    EXPECT_NEAR(std::abs(c2[0] - c0[0]), 4., 1e-5);
    EXPECT_NEAR(std::abs(c2[1] - c0[1]), 16. / 3., 1e-5);
}

TEST(VolumeGuides, DivisionsAreIgnoredWithTheOverrideOff)
{
    VolumeGuideSettings s;
    s.divisions = { 4, 3, 5 };
    int drawn = 0;
    const GeoDetail plane = guidesOf({ VolumeGuideGrid { fogGrid(), "density" } }, s, &drawn, nullptr);
    s.mode = VolumeGuideMode::ePoints;
    const GeoDetail points = guidesOf({ VolumeGuideGrid { fogGrid(), "density" } }, s, &drawn, nullptr);

    EXPECT_EQ(countOf(plane, eGeoPrimitivePolygon), kSlice);
    EXPECT_EQ(plane.pointCount(), GeoIndex(4 * kSlice));
    EXPECT_EQ(points.pointCount(), GeoIndex(kVoxels));
    EXPECT_FLOAT_EQ(pointFloat(points, "pscale", 0), 0.5f);
}

TEST(VolumeGuides, OverrideDivisionsDrawsOnePointPerCellHalfACellAcross)
{
    VolumeGuideSettings s;
    s.mode = VolumeGuideMode::ePoints;
    s.overrideDivisions = true;
    s.divisions = { 4, 4, 2 };
    int drawn = 0;
    const GeoDetail d = guidesOf({ VolumeGuideGrid { fogGrid(), "density" } }, s, &drawn, nullptr);

    EXPECT_EQ(d.pointCount(), GeoIndex(4 * 4 * 2));
    EXPECT_FLOAT_EQ(pointFloat(d, "pscale", 0), 2.f);
}

TEST(VolumeGuides, OverrideDivisionsVectorsAreOneCellLongAtTheTopOfRange)
{
    VolumeGuideSettings s;
    s.mode = VolumeGuideMode::eVectors;
    s.overrideDivisions = true;
    s.divisions = { 4, 4, 4 };
    s.range = { 0., 0.5 };
    int drawn = 0;
    const GeoDetail d = guidesOf({ VolumeGuideGrid { vectorGrid(openvdb::Vec3s(0.f, 0.5f, 0.f)), "vel" } }, s, &drawn, nullptr);

    EXPECT_EQ(countOf(d, eGeoPrimitivePolyline), 4 * 4 * 4);
    const GeoVertexRange line = d.primitiveVertices(0);
    ASSERT_EQ(line.count, GeoOffset(2));
    const std::array<double, 3> from = d.pointPosition(d.vertexPoint(line.start));
    const std::array<double, 3> to = d.pointPosition(d.vertexPoint(line.start + 1));
    EXPECT_NEAR(to[0] - from[0], 0., 1e-9);
    EXPECT_NEAR(to[1] - from[1], 4., 1e-6);
    EXPECT_NEAR(to[2] - from[2], 0., 1e-9);
}
