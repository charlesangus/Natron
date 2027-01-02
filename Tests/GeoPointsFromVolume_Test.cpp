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
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPointsFromVolume.h"

NATRON_NAMESPACE_USING

static_assert(GeoPointsFromVolume::kNodeSpec.outputKind == eDataKindGeometry, "GeoPointsFromVolume produces geometry");

namespace {
typedef std::array<double, 3> Vec3;

// Output positions are stored as float32, so a coordinate near 0.5 is off by up to ~3e-8.
const double kPositionTolerance = 1e-6;

// A closed unit cube centred on the origin, faces wound outward; dropFace leaves one out.
GeoDetail
cube(bool dropFace = false)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(8);
    for (int n = 0; n < 8; ++n) {
        b.setPointPosition(first + n, (n & 1) ? 0.5 : -0.5, (n & 2) ? 0.5 : -0.5, (n & 4) ? 0.5 : -0.5);
    }
    const int faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int f = 0; f < (dropFace ? 5 : 6); ++f) {
        counts.push_back(4);
        for (int c = 0; c < 4; ++c) {
            corners.push_back(first + faces[f][c]);
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

GeoDetail
cubeVolume(bool fog)
{
    GeoPolygonsToSdfParams params;
    params.voxelSize = 0.05;
    GeoVDBConvertResult result;
    std::string error;
    EXPECT_TRUE(geoPolygonsToSdf(cube(), params, &result, &error)) << error;
    GeoDetailBuilder b;
    if (result.grids.empty()) {
        return b.finish();
    }
    GeoVDBGridBaseConstPtr grid = result.grids[0].grid;
    if (fog) {
        grid = geoSdfToFog(*grid, &error);
        EXPECT_TRUE(grid != nullptr) << error;
    }
    if (grid) {
        geoAppendVDB(b, grid, fog ? "density" : "surface");
    }

    return b.finish();
}

std::vector<Vec3>
positions(const GeoDetail& detail)
{
    std::vector<Vec3> out;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        out.push_back(detail.pointPosition(point));
    });

    return out;
}

std::vector<Vec3>
fill(const GeoDetail& source,
     const GeoPointsFromVolumeParams& params,
     GeoDetail* detail = nullptr)
{
    GeoDetailBuilder b;
    std::string error;
    EXPECT_TRUE(geoPointsFromVolume(source, params, b, &error)) << error;
    const GeoDetail out = b.finish();
    if (detail) {
        *detail = out;
    }

    return positions(out);
}

GeoPointsFromVolumeParams
cubeParams(GeoPointsFromVolumeConstructionEnum method)
{
    GeoPointsFromVolumeParams params;
    params.constructionMethod = method;
    params.pointSeparation = 0.1;
    params.gridOffset = { 0.05, 0.05, 0.05 };

    return params;
}

double
largestCoordinate(const std::vector<Vec3>& points)
{
    double largest = 0.;
    for (const Vec3& p : points) {
        for (double c : p) {
            largest = std::max(largest, std::abs(c));
        }
    }

    return largest;
}
} // anonymous namespace

TEST(GeoPointsFromVolume, DenseGridFillsClosedCube)
{
    const std::vector<Vec3> points = fill(cube(), cubeParams(eGeoPointsFromVolumeConstructionDenseGrid));
    EXPECT_EQ(points.size(), 1000u);
    EXPECT_LT(largestCoordinate(points), 0.5);
}

TEST(GeoPointsFromVolume, SparseVolumeFillsClosedCube)
{
    const std::vector<Vec3> points = fill(cube(), cubeParams(eGeoPointsFromVolumeConstructionSparseVolume));
    EXPECT_EQ(points.size(), 1000u);
    EXPECT_LT(largestCoordinate(points), 0.5);
}

TEST(GeoPointsFromVolume, DenseGridThroughVolumeMatchesPolygons)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.convertToFog = true;
    EXPECT_EQ(fill(cube(), params).size(), 1000u);
}

TEST(GeoPointsFromVolume, TetrahedralMatchesLatticeCount)
{
    GeoPointsFromVolumeParams params;
    params.constructionMethod = eGeoPointsFromVolumeConstructionDenseGrid;
    params.pointConfiguration = eGeoPointsFromVolumeConfigurationTetrahedral;
    params.pointSeparation = 0.1;
    params.gridOffset = { 0.013, 0.027, 0.041 };
    const std::vector<Vec3> points = fill(cube(), params);

    const double step = 0.1 / std::sqrt(2.);
    std::size_t expected = 0;
    for (int k = -20; k <= 20; ++k) {
        for (int j = -20; j <= 20; ++j) {
            for (int i = -20; i <= 20; ++i) {
                const Vec3 p = { 0.013 + i * step, 0.027 + j * step, 0.041 + k * step };
                if ((((i + j + k) % 2) == 0) && (std::abs(p[0]) < 0.5) && (std::abs(p[1]) < 0.5) && (std::abs(p[2]) < 0.5)) {
                    ++expected;
                }
            }
        }
    }
    EXPECT_EQ(points.size(), expected);

    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t a = 0; a < points.size(); ++a) {
        for (std::size_t b = a + 1; b < points.size(); ++b) {
            const double dx = points[a][0] - points[b][0];
            const double dy = points[a][1] - points[b][1];
            const double dz = points[a][2] - points[b][2];
            nearest = std::min(nearest, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    }
    EXPECT_NEAR(nearest, 0.1, kPositionTolerance);
}

TEST(GeoPointsFromVolume, JitterSeedMovesPointsNotCount)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.jitterScale = 0.5;
    params.jitterSeed = 1;
    const std::vector<Vec3> a = fill(cube(), params);
    params.jitterSeed = 2;
    const std::vector<Vec3> b = fill(cube(), params);
    ASSERT_EQ(a.size(), 1000u);
    ASSERT_EQ(b.size(), a.size());
    std::size_t moved = 0;
    for (std::size_t n = 0; n < a.size(); ++n) {
        if (a[n] != b[n]) {
            ++moved;
        }
        for (double c : a[n]) {
            const double fromPlace = c - 0.05 - 0.1 * std::round((c - 0.05) / 0.1);
            EXPECT_LE(std::abs(fromPlace), 0.025 + kPositionTolerance);
        }
    }
    EXPECT_GT(moved, 900u);
}

TEST(GeoPointsFromVolume, SdfIsovaluesShrinkAndHollow)
{
    const GeoDetail volume = cubeVolume(false);
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionSparseVolume);
    params.sourceType = eGeoPointsFromVolumeSourceSDF;
    EXPECT_EQ(fill(volume, params).size(), 1000u);

    params.isovalue = -0.1;
    const std::vector<Vec3> shrunk = fill(volume, params);
    EXPECT_EQ(shrunk.size(), 512u);
    EXPECT_LT(largestCoordinate(shrunk), 0.4);

    params.isovalue = 0.;
    params.useMinIsovalue = true;
    params.minIsovalue = -0.1;
    EXPECT_EQ(fill(volume, params).size(), 488u);
}

TEST(GeoPointsFromVolume, AutoReadsLevelSetAsSdf)
{
    EXPECT_EQ(fill(cubeVolume(false), cubeParams(eGeoPointsFromVolumeConstructionSparseVolume)).size(), 1000u);
}

TEST(GeoPointsFromVolume, FogStaysInside)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionSparseVolume);
    params.sourceType = eGeoPointsFromVolumeSourceFog;
    const std::vector<Vec3> points = fill(cubeVolume(true), params);
    EXPECT_GE(points.size(), 512u);
    EXPECT_LE(points.size(), 1000u);
    EXPECT_LT(largestCoordinate(points), 0.5);
}

TEST(GeoPointsFromVolume, ScaleAttributeAndGroup)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.addScaleAttribute = true;
    params.createOutputGroup = true;
    GeoDetail out;
    fill(cube(), params, &out);
    const GeoAttribute* pscale = out.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_TRUE(pscale);
    const GeoElementGroup* group = out.findGroup(eGeoAttribClassPoint, "pointsfromvolume");
    ASSERT_TRUE(group);
    std::size_t members = 0;
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        EXPECT_NEAR(pscale->get<float>((std::size_t)point), 0.2f, 1e-6f);
        members += group->contains(point) ? 1 : 0;
    });
    EXPECT_EQ(members, 1000u);
}

TEST(GeoPointsFromVolume, ScatterDensityAddsSurfacePoints)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.scatterDensity = 1.;
    const std::vector<Vec3> points = fill(cube(), params);
    ASSERT_GT(points.size(), 1000u);
    std::size_t onSurface = 0;
    for (const Vec3& p : points) {
        onSurface += (std::abs(largestCoordinate({ p }) - 0.5) < 1e-6) ? 1 : 0;
    }
    EXPECT_EQ(onSurface, points.size() - 1000u);
    EXPECT_GT(onSurface, 300u);
}

TEST(GeoPointsFromVolume, OpenMeshIsAnError)
{
    GeoDetailBuilder b;
    std::string error;
    EXPECT_FALSE(geoPointsFromVolume(cube(true), GeoPointsFromVolumeParams(), b, &error));
    EXPECT_NE(error.find("not closed"), std::string::npos);
}

TEST(GeoPointsFromVolume, NonPositiveSeparationIsAnError)
{
    GeoPointsFromVolumeParams params;
    params.pointSeparation = 0.;
    GeoDetailBuilder b;
    std::string error;
    EXPECT_FALSE(geoPointsFromVolume(cube(), params, b, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoPointsFromVolume, AbortStops)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.pointSeparation = 0.01;
    GeoDetailBuilder b;
    std::string error;
    EXPECT_FALSE(geoPointsFromVolume(cube(), params, b, &error, []() { return true; }));
}

namespace {
double
depthInCube(const Vec3& p)
{
    return 0.5 - largestCoordinate({ p });
}
} // anonymous namespace

TEST(GeoPointsFromVolume, DitherKeepsAFractionOfTheBand)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.gridOffset = { 0.02, 0.02, 0.02 };
    // The places 0.02 inside and outside each face lie within half a separation of the surface.
    EXPECT_EQ(1000u, fill(cube(), params).size());
    params.ditherSurface = true;
    const std::vector<Vec3> points = fill(cube(), params);

    std::size_t deep = 0;
    std::size_t innerBand = 0;
    std::size_t outerBand = 0;
    for (const Vec3& p : points) {
        const double depth = depthInCube(p);
        if (depth > 0.05) {
            ++deep;
        } else if (depth > 0.) {
            ++innerBand;
        } else {
            ++outerBand;
        }
    }
    EXPECT_EQ(729u, deep);
    EXPECT_GT(innerBand, 0u);
    EXPECT_LT(innerBand, 1000u - 729u);
    EXPECT_GT(outerBand, 0u);
}

TEST(GeoPointsFromVolume, DitherAngleLimitsDitherToFacesTowardTheNormal)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.gridOffset = { 0.02, 0.02, 0.02 };
    params.ditherSurface = true;
    params.ditherNormal = { 0., 1., 0. };
    params.ditherAngle = 10.;
    const std::vector<Vec3> points = fill(cube(), params);

    bool aboveTop = false;
    for (const Vec3& p : points) {
        EXPECT_LT(std::abs(p[0]), 0.5);
        EXPECT_LT(std::abs(p[2]), 0.5);
        EXPECT_GT(p[1], -0.5);
        aboveTop = aboveTop || (p[1] > 0.5);
    }
    EXPECT_TRUE(aboveTop);
}

TEST(GeoPointsFromVolume, OversamplingAddsPointsOnlyWithinTheBand)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.oversampling = 3;
    params.oversamplingBandwidth = 1.;
    const std::vector<Vec3> points = fill(cube(), params);
    EXPECT_GT(points.size(), 1000u);

    const double halfDiagonal = 0.05 * std::sqrt(3.);
    std::size_t onLattice = 0;
    for (const Vec3& p : points) {
        EXPECT_LT(largestCoordinate({ p }), 0.5);
        bool lattice = true;
        for (double c : p) {
            const double cell = (c - 0.05) / 0.1;
            lattice = lattice && (std::abs(cell - std::round(cell)) * 0.1 < kPositionTolerance);
        }
        if (lattice) {
            ++onLattice;
        } else {
            EXPECT_LE(depthInCube(p), 0.1 + halfDiagonal + kPositionTolerance);
        }
    }
    EXPECT_EQ(1000u, onLattice);
}

TEST(GeoPointsFromVolume, InvertUnderDenseGridFillsTheBoundsOutsideTheCube)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionDenseGrid);
    params.sourceType = eGeoPointsFromVolumeSourceSDF;
    EXPECT_EQ(1000u, fill(cubeVolume(false), params).size());
    params.invertVolume = true;
    const std::vector<Vec3> points = fill(cubeVolume(false), params);

    EXPECT_GT(points.size(), 0u);
    for (const Vec3& p : points) {
        EXPECT_GT(largestCoordinate({ p }), 0.5);
    }
}

TEST(GeoPointsFromVolume, InvertUnderSparseVolumeFillsTheBandOutsideTheCube)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionSparseVolume);
    params.invertVolume = true;
    const std::vector<Vec3> points = fill(cube(), params);

    EXPECT_GT(points.size(), 0u);
    for (const Vec3& p : points) {
        EXPECT_GT(largestCoordinate({ p }), 0.5);
        EXPECT_LT(largestCoordinate({ p }), 0.75);
    }
}

TEST(GeoPointsFromVolume, EmptySourceGivesNoPoints)
{
    EXPECT_TRUE(fill(GeoDetailBuilder().finish(), cubeParams(eGeoPointsFromVolumeConstructionSparseVolume)).empty());
    EXPECT_TRUE(fill(GeoDetailBuilder().finish(), cubeParams(eGeoPointsFromVolumeConstructionDenseGrid)).empty());
}

TEST(GeoPointsFromVolume, AbortStopsTheVolumeConversion)
{
    GeoPointsFromVolumeParams params = cubeParams(eGeoPointsFromVolumeConstructionSparseVolume);
    GeoDetailBuilder b;
    std::string error;
    EXPECT_FALSE(geoPointsFromVolume(cube(), params, b, &error, []() { return true; }));
    EXPECT_EQ("Aborted.", error);
}
