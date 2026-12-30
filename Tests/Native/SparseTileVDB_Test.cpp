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

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

NATRON_NAMESPACE_USING

namespace {

const double kVoxel = 0.125;

openvdb::FloatGrid::Ptr
makeFogSphere(float voxelSize)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr sdf = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f, 0.f, 0.f), voxelSize);
    openvdb::tools::sdfToFogVolume(*sdf);
    sdf->tree().voxelizeActiveTiles(true);

    return sdf;
}

// A fog grid whose voxels are active exactly when they differ from the background, which is what
// a field can carry.
openvdb::FloatGrid::Ptr
makeCanonicalFog(const openvdb::FloatGrid& source)
{
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(source.transform().copy());
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (openvdb::FloatGrid::ValueOnCIter it = source.cbeginValueOn(); it; ++it) {
        if (it.getValue() != 0.f) {
            acc.setValue(it.getCoord(), it.getValue());
        }
    }

    return grid;
}

} // namespace

TEST(SparseTileVDBTest, FogSphereRoundTripKeepsContentHash)
{
    const openvdb::FloatGrid::Ptr source = makeCanonicalFog(*makeFogSphere(float(kVoxel)));
    ASSERT_GT(source->activeVoxelCount(), openvdb::Index64(0));

    SparseTileField field(kVoxel, { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    std::string error;
    ASSERT_TRUE(sparseTileImportScalar(field, density, source, &error)) << error;
    EXPECT_GT(field.tileCount(), std::size_t(0));

    for (openvdb::FloatGrid::ValueOnCIter it = source->cbeginValueOn(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        ASSERT_EQ(field.scalarValue(density, c.x(), c.y(), c.z()), it.getValue());
    }

    GeoDetailBuilder builder;
    const std::vector<GeoOffset> prims = sparseTileExportToDetail(field, builder);
    const GeoDetail detail = builder.finish();
    ASSERT_EQ(prims.size(), std::size_t(2));
    EXPECT_EQ(geoVDBName(detail, prims[0]), "density");

    const GeoVDBGrid original(source);
    EXPECT_EQ(geoVDB(detail, prims[0])->contentHash(), original.contentHash());
}

TEST(SparseTileVDBTest, ShiftedGridCopiesVoxelByVoxel)
{
    const openvdb::FloatGrid::Ptr source = makeCanonicalFog(*makeFogSphere(float(kVoxel)));

    // Field voxel (0, 0, 0) is grid voxel (3, 0, 0), so no leaf sits on a tile boundary.
    SparseTileField field(kVoxel, { 3. * kVoxel, 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    ASSERT_TRUE(sparseTileTransformAligned(field, source->transform(), false));
    std::string error;
    ASSERT_TRUE(sparseTileImportScalar(field, density, source, &error)) << error;

    for (openvdb::FloatGrid::ValueOnCIter it = source->cbeginValueOn(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        ASSERT_EQ(field.scalarValue(density, c.x() - 3, c.y(), c.z()), it.getValue());
    }
}

TEST(SparseTileVDBTest, DoubleVoxelSizeGridLandsWithinInterpolationTolerance)
{
    const openvdb::FloatGrid::Ptr source = makeFogSphere(float(2. * kVoxel));

    SparseTileField field(kVoxel, { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    ASSERT_FALSE(sparseTileTransformAligned(field, source->transform(), false));
    std::string error;
    ASSERT_TRUE(sparseTileImportScalar(field, density, source, &error)) << error;

    openvdb::FloatGrid::ConstAccessor acc = source->getConstAccessor();
    std::size_t checked = 0;
    for (openvdb::FloatGrid::ValueOnCIter it = source->cbeginValueOn(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        EXPECT_NEAR(field.scalarValue(density, 2 * c.x(), 2 * c.y(), 2 * c.z()), it.getValue(), 1e-4);
        const openvdb::Coord next(c.x() + 1, c.y(), c.z());
        if (acc.isValueOn(next)) {
            const float expected = 0.5f * (it.getValue() + acc.getValue(next));
            EXPECT_NEAR(field.scalarValue(density, 2 * c.x() + 1, 2 * c.y(), 2 * c.z()), expected, 1e-4);
        }
        ++checked;
    }
    EXPECT_GT(checked, std::size_t(0));
}

TEST(SparseTileVDBTest, VelocityRoundTripKeepsGridClass)
{
    const SparseTileVec3d origin { 0.3, -0.2, 0.05 };
    SparseTileField field(kVoxel, origin, 2.);
    const int density = field.addScalarField("density", 0.f);
    const int colour = field.addVectorField("colour", { 0.f, 0.f, 0.f });
    field.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 }, { -1, 2, 0 } });
    ASSERT_GT(field.velocityTileCount(), std::size_t(0));

    for (std::size_t n = 0; n < field.tileCount() * kSparseTileVoxels; ++n) {
        field.scalarData(density)[n] = (n % 3 == 0) ? 0.f : 0.25f * float(n % 17);
        for (int a = 0; a < 3; ++a) {
            field.vectorData(colour)[3 * n + std::size_t(a)] = (n % 5 == 0) ? 0.f : float(n % 11) + 0.5f * float(a);
        }
    }
    for (int a = 0; a < 3; ++a) {
        for (std::size_t n = 0; n < field.velocityTileCount() * kSparseTileVoxels; ++n) {
            field.velocityData(a)[n] = ((n + std::size_t(a)) % 4 == 0) ? 0.f : 0.125f * float(n % 23) - float(a);
        }
    }

    GeoDetailBuilder builder;
    const std::vector<GeoOffset> prims = sparseTileExportToDetail(field, builder);
    const GeoDetail detail = builder.finish();
    ASSERT_EQ(prims.size(), std::size_t(3));

    const GeoVDBGridBaseConstPtr& velocityGrid = geoVDBGrid(detail, prims[2]);
    EXPECT_EQ(geoVDBName(detail, prims[2]), kSparseTileVelocityGridName);
    EXPECT_TRUE(velocityGrid->isType<openvdb::Vec3fGrid>());
    EXPECT_EQ(velocityGrid->getGridClass(), openvdb::GRID_STAGGERED);
    EXPECT_EQ(velocityGrid->getVectorType(), openvdb::VEC_CONTRAVARIANT_RELATIVE);
    EXPECT_TRUE(sparseTileTransformAligned(field, velocityGrid->transform(), true));

    SparseTileField back(kVoxel, origin, 2.);
    back.addScalarField("density", 0.f);
    back.addVectorField("colour", { 0.f, 0.f, 0.f });
    back.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 }, { -1, 2, 0 } });
    std::string error;
    ASSERT_TRUE(sparseTileImportFromDetail(back, detail, &error)) << error;

    ASSERT_EQ(back.tileCount(), field.tileCount());
    ASSERT_EQ(back.velocityTileCount(), field.velocityTileCount());
    EXPECT_EQ(std::memcmp(back.scalarData(0), field.scalarData(density), field.tileCount() * kSparseTileVoxels * sizeof(float)), 0);
    EXPECT_EQ(std::memcmp(back.vectorData(0), field.vectorData(colour), field.tileCount() * kSparseTileVoxels * 3 * sizeof(float)), 0);
    for (int a = 0; a < 3; ++a) {
        EXPECT_EQ(std::memcmp(back.velocityData(a), field.velocityData(a), field.velocityTileCount() * kSparseTileVoxels * sizeof(float)), 0);
    }

    GeoDetailBuilder again;
    const std::vector<GeoOffset> prims2 = sparseTileExportToDetail(back, again);
    const GeoDetail detail2 = again.finish();
    ASSERT_EQ(prims2.size(), prims.size());
    for (std::size_t n = 0; n < prims.size(); ++n) {
        EXPECT_EQ(geoVDB(detail2, prims2[n])->contentHash(), geoVDB(detail, prims[n])->contentHash());
    }
}

TEST(SparseTileVDBTest, StaggeredFieldsRoundTripAfterTheVelocity)
{
    const SparseTileVec3d origin = { 0., 0., 0. };
    SparseTileField field(kVoxel, origin, 2.);
    (void)field.addScalarField("density", 0.f);
    field.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 }, { -1, 2, 0 } });
    const int carried = field.addStaggeredField("carried");
    for (int a = 0; a < 3; ++a) {
        for (std::size_t n = 0; n < field.velocityTileCount() * kSparseTileVoxels; ++n) {
            field.velocityData(a)[n] = 0.5f * float(n % 7);
            field.staggeredData(carried, a)[n] = ((n + std::size_t(a)) % 3 == 0) ? 0.f : 0.25f * float(n % 13) - float(a);
        }
    }

    GeoDetailBuilder builder;
    const std::vector<GeoOffset> prims = sparseTileExportToDetail(field, builder);
    const GeoDetail detail = builder.finish();
    ASSERT_EQ(prims.size(), std::size_t(3));
    EXPECT_EQ(geoVDBName(detail, prims[1]), kSparseTileVelocityGridName);
    EXPECT_EQ(geoVDBName(detail, prims[2]), "carried");
    const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(detail, prims[2]);
    EXPECT_TRUE(grid->isType<openvdb::Vec3fGrid>());
    EXPECT_EQ(grid->getGridClass(), openvdb::GRID_STAGGERED);
    EXPECT_TRUE(sparseTileTransformAligned(field, grid->transform(), true));

    SparseTileField back(kVoxel, origin, 2.);
    (void)back.addScalarField("density", 0.f);
    back.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 }, { -1, 2, 0 } });
    const int restored = back.addStaggeredField("carried");
    std::string error;
    ASSERT_TRUE(sparseTileImportFromDetail(back, detail, &error)) << error;
    ASSERT_EQ(back.velocityTileCount(), field.velocityTileCount());
    for (int a = 0; a < 3; ++a) {
        EXPECT_EQ(std::memcmp(back.staggeredData(restored, a), field.staggeredData(carried, a), field.velocityTileCount() * kSparseTileVoxels * sizeof(float)), 0);
        EXPECT_EQ(std::memcmp(back.velocityData(a), field.velocityData(a), field.velocityTileCount() * kSparseTileVoxels * sizeof(float)), 0);
    }
    EXPECT_FALSE(sparseTileImportStaggered(back, 1, grid, &error));
}

TEST(SparseTileVDBTest, CoarserVelocityGridIsSampledAtEveryFace)
{
    geoInitializeOpenVDB();
    openvdb::Vec3fGrid::Ptr coarse = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f, 0.f, 0.f));
    coarse->setTransform(openvdb::math::Transform::createLinearTransform(2. * kVoxel));
    coarse->setGridClass(openvdb::GRID_STAGGERED);
    coarse->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
    coarse->tree().fill(openvdb::CoordBBox(openvdb::Coord(-16, -16, -16), openvdb::Coord(15, 15, 15)), openvdb::Vec3f(1.f, 2.f, 3.f));
    coarse->tree().voxelizeActiveTiles(true);

    SparseTileField field(kVoxel, { 0., 0., 0. });
    field.addScalarField("density", 0.f);
    field.setActiveTiles({ { 0, 0, 0 }, { -1, -1, -1 } });
    ASSERT_FALSE(sparseTileTransformAligned(field, coarse->transform(), true));
    std::string error;
    ASSERT_TRUE(sparseTileImportVelocity(field, coarse, &error)) << error;

    for (int a = 0; a < 3; ++a) {
        EXPECT_NEAR(field.velocityValue(a, 1, 1, 1), float(a + 1), 1e-5);
        EXPECT_NEAR(field.velocityValue(a, -2, -2, -2), float(a + 1), 1e-5);
    }
}

TEST(SparseTileVDBTest, ScalarOnlyFieldRefusesVelocity)
{
    geoInitializeOpenVDB();
    openvdb::Vec3fGrid::Ptr vel = openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f, 0.f, 0.f));
    vel->setTransform(openvdb::math::Transform::createLinearTransform(kVoxel));
    vel->tree().setValueOn(openvdb::Coord(1, 1, 1), openvdb::Vec3f(1.f, 2.f, 3.f));

    SparseTileField field(kVoxel, { 0., 0., 0. }, 1., SparseTileField::Lattices::eScalarOnly);
    field.addScalarField("density", 0.f);
    field.setActiveTiles({ { 0, 0, 0 } });
    std::string error;
    EXPECT_FALSE(sparseTileImportVelocity(field, vel, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(field.velocityTileCount(), 0u);
}
