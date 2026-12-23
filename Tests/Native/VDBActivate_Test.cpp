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

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativePluginIdentity.h"

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/VDBActivate.h"

NATRON_NAMESPACE_USING

namespace {

// A fog grid with every voxel of @p box active and set to @p value at its coordinate.
openvdb::FloatGrid::Ptr
block(const openvdb::CoordBBox& box,
      const std::function<float(const openvdb::Coord&)>& value,
      const openvdb::math::Transform::Ptr& transform = openvdb::math::Transform::createLinearTransform(1.))
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->setTransform(transform);
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int x = box.min().x(); x <= box.max().x(); ++x) {
        for (int y = box.min().y(); y <= box.max().y(); ++y) {
            for (int z = box.min().z(); z <= box.max().z(); ++z) {
                const openvdb::Coord c(x, y, z);
                acc.setValueOn(c, value(c));
            }
        }
    }

    return grid;
}

openvdb::FloatGrid::Ptr
uniformBlock(int lo,
             int hi,
             float value = 1.f)
{
    return block(openvdb::CoordBBox(openvdb::Coord(lo), openvdb::Coord(hi)), [value](const openvdb::Coord&) { return value; });
}

GeoDetail
detailOf(const openvdb::GridBase::ConstPtr& grid,
         const std::string& name = "density")
{
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, name);

    return b.finish();
}

openvdb::FloatGrid::ConstPtr
activated(const GeoDetail& source,
          const VDBActivateParams& params,
          const GeoDetail* reference = nullptr,
          VDBNotes* notes = nullptr)
{
    GeoDetailBuilder b(source);
    std::string error;
    EXPECT_TRUE(VDBActivate::apply(b, params, reference, notes, &error)) << error;
    const GeoDetail out = b.finish();
    openvdb::FloatGrid::ConstPtr grid;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!grid && (out.primitiveType(prim) == eGeoPrimitiveVDB)) {
            grid = openvdb::gridConstPtrCast<openvdb::FloatGrid>(geoVDBGrid(out, prim));
        }
    });

    return grid;
}

} // namespace

TEST(VDBActivateTest, CullDeactivatesExactlyTheVoxelsBelowTheThreshold)
{
    // Half the block sits just below the threshold and every eighth voxel of the rest exactly at it.
    const openvdb::FloatGrid::Ptr source = block(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(15)), [](const openvdb::Coord& c) {
        if (c.x() < 8) {
            return 0.0009f;
        }

        return ((c.y() % 8) == 0) ? 0.001f : 0.5f;
    });
    VDBActivateParams params;
    params.cull = true;
    params.cullThreshold = double(0.001f);
    params.prune = false;
    const openvdb::FloatGrid::ConstPtr out = activated(detailOf(source), params);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(8 * 16 * 16));
    EXPECT_FALSE(out->tree().isValueOn(openvdb::Coord(3, 3, 3)));
    EXPECT_EQ(out->tree().getValue(openvdb::Coord(3, 3, 3)), 0.f);
    EXPECT_TRUE(out->tree().isValueOn(openvdb::Coord(9, 0, 3)));
    EXPECT_EQ(source->activeVoxelCount(), openvdb::Index64(16 * 16 * 16));

    params.cullThreshold = 0.;
    EXPECT_EQ(activated(detailOf(source), params)->activeVoxelCount(), openvdb::Index64(16 * 16 * 16));
}

TEST(VDBActivateTest, BoundsClipToTheVoxelsCentredInside)
{
    const GeoDetail source = detailOf(uniformBlock(0, 15));
    VDBActivateParams params;
    params.region = eVDBActivateRegionBounds;
    params.regionOperation = eVDBActivateRegionOperationClip;
    params.boundsMin = { 2.2, 2.2, 2.2 };
    params.boundsMax = { 5.7, 5.7, 5.7 };
    const openvdb::FloatGrid::ConstPtr clipped = activated(source, params);
    ASSERT_NE(clipped, nullptr);
    EXPECT_EQ(clipped->activeVoxelCount(), openvdb::Index64(3 * 3 * 3));
    const openvdb::CoordBBox inside = clipped->evalActiveVoxelBoundingBox();
    EXPECT_EQ(inside.min(), openvdb::Coord(3));
    EXPECT_EQ(inside.max(), openvdb::Coord(5));
    EXPECT_EQ(clipped->tree().getValue(openvdb::Coord(10)), 0.f);
    EXPECT_EQ(clipped->tree().getValue(openvdb::Coord(4)), 1.f);

    params.boundsMin = { -2.5, -2.5, -2.5 };
    params.boundsMax = { 1.5, 1.5, 1.5 };
    params.regionOperation = eVDBActivateRegionOperationActivate;
    EXPECT_EQ(activated(source, params)->activeVoxelCount(), openvdb::Index64(16 * 16 * 16 + 4 * 4 * 4 - 2 * 2 * 2));
    params.regionOperation = eVDBActivateRegionOperationActivateAndClip;
    EXPECT_EQ(activated(source, params)->activeVoxelCount(), openvdb::Index64(4 * 4 * 4));

    params.boundsMax = { 1.5, -3., 1.5 };
    GeoDetailBuilder b(source);
    std::string error;
    EXPECT_FALSE(VDBActivate::apply(b, params, nullptr, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(VDBActivateTest, AReferenceGridGivesTheRegionInEitherVoxelSize)
{
    const GeoDetail source = detailOf(uniformBlock(0, 15));
    VDBActivateParams params;
    params.region = eVDBActivateRegionReference;
    params.regionOperation = eVDBActivateRegionOperationClip;
    const GeoDetail sameVoxels = detailOf(uniformBlock(4, 7), "mask");
    EXPECT_EQ(activated(source, params, &sameVoxels)->activeVoxelCount(), openvdb::Index64(4 * 4 * 4));

    openvdb::math::Transform::Ptr coarse = openvdb::math::Transform::createLinearTransform(2.);
    coarse->postTranslate(openvdb::Vec3d(0.25));
    const GeoDetail coarser = detailOf(block(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(1)), [](const openvdb::Coord&) { return 1.f; }, coarse), "mask");
    const openvdb::FloatGrid::ConstPtr clipped = activated(source, params, &coarser);
    ASSERT_NE(clipped, nullptr);
    EXPECT_EQ(clipped->activeVoxelCount(), openvdb::Index64(4 * 4 * 4));
    EXPECT_EQ(clipped->evalActiveVoxelBoundingBox().max(), openvdb::Coord(3));

    GeoDetailBuilder b(source);
    std::string error;
    EXPECT_FALSE(VDBActivate::apply(b, params, nullptr, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(VDBActivateTest, PruneDropsTheLeavesTheCullEmptied)
{
    const openvdb::FloatGrid::Ptr source = block(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(31)), [](const openvdb::Coord& c) {
        return (c.x() < 16) ? 0.f : 1.f;
    });
    ASSERT_EQ(std::size_t(source->tree().leafCount()), std::size_t(64));
    VDBActivateParams params;
    params.cull = true;
    params.prune = false;
    const openvdb::FloatGrid::ConstPtr kept = activated(detailOf(source), params);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(std::size_t(kept->tree().leafCount()), std::size_t(64));

    params.prune = true;
    const openvdb::FloatGrid::ConstPtr pruned = activated(detailOf(source), params);
    ASSERT_NE(pruned, nullptr);
    EXPECT_EQ(std::size_t(pruned->tree().leafCount()), std::size_t(32));
    EXPECT_EQ(pruned->activeVoxelCount(), kept->activeVoxelCount());
}

TEST(VDBActivateTest, SdfsSkipTheCull)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sphere = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f), 0.1f);
    VDBActivateParams params;
    params.cull = true;
    params.cullThreshold = 0.05;
    VDBNotes notes;
    const openvdb::FloatGrid::ConstPtr out = activated(detailOf(sphere), params, nullptr, &notes);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->activeVoxelCount(), sphere->activeVoxelCount());
    EXPECT_TRUE(notes.warnings.empty());
    EXPECT_EQ(notes.info.size(), 1u);
}

TEST(VDBActivateTest, ClippedSdfInteriorKeepsItsSignThroughThePrune)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sphere = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f), 0.1f);
    ASSERT_LT(sphere->tree().getValue(openvdb::Coord(-3)), 0.f);
    VDBActivateParams params;
    params.region = eVDBActivateRegionBounds;
    params.regionOperation = eVDBActivateRegionOperationClip;
    params.boundsMin = { 0.5, -0.1, -0.1 };
    params.boundsMax = { 0.6, 0.1, 0.1 };
    params.prune = true;
    const openvdb::FloatGrid::ConstPtr out = activated(detailOf(sphere), params);
    ASSERT_NE(out, nullptr);
    EXPECT_FALSE(out->tree().isValueOn(openvdb::Coord(-3)));
    EXPECT_LT(out->tree().getValue(openvdb::Coord(-3)), 0.f);
    EXPECT_GT(out->tree().getValue(openvdb::Coord(30)), 0.f);
}

TEST(VDBActivateTest, DeactivateBackgroundDropsTheVoxelsWithinTheTolerance)
{
    const openvdb::FloatGrid::Ptr source = block(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(15)), [](const openvdb::Coord& c) {
        return (c.x() < 8) ? 0.0005f : 0.5f;
    });
    VDBActivateParams params;
    params.deactivateBackground = true;
    params.backgroundTolerance = 0.001;
    params.prune = false;
    const openvdb::FloatGrid::ConstPtr out = activated(detailOf(source), params);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(8 * 16 * 16));
    EXPECT_FALSE(out->tree().isValueOn(openvdb::Coord(3, 3, 3)));
    EXPECT_TRUE(out->tree().isValueOn(openvdb::Coord(9, 3, 3)));

    params.backgroundTolerance = 0.;
    EXPECT_EQ(activated(detailOf(source), params)->activeVoxelCount(), openvdb::Index64(16 * 16 * 16));
}

TEST(VDBActivateTest, ActivateByReferenceAddsTheReferenceVoxels)
{
    const GeoDetail source = detailOf(uniformBlock(0, 3));
    const GeoDetail reference = detailOf(uniformBlock(4, 7), "mask");
    VDBActivateParams params;
    params.region = eVDBActivateRegionReference;
    params.regionOperation = eVDBActivateRegionOperationActivate;
    params.prune = false;
    EXPECT_EQ(activated(source, params, &reference)->activeVoxelCount(), openvdb::Index64(2 * 4 * 4 * 4));
    params.regionOperation = eVDBActivateRegionOperationActivateAndClip;
    EXPECT_EQ(activated(source, params, &reference)->activeVoxelCount(), openvdb::Index64(4 * 4 * 4));
}

template <typename GridT>
typename GridT::ConstPtr
culledVectors(const typename GridT::ValueType& value,
              double threshold)
{
    geoInitializeOpenVDB();
    typename GridT::Ptr grid = GridT::create(typename GridT::ValueType(0));
    grid->tree().setValueOn(openvdb::Coord(1), value);
    VDBActivateParams params;
    params.cull = true;
    params.cullThreshold = threshold;
    params.prune = false;
    GeoDetailBuilder b(detailOf(grid));
    std::string error;
    EXPECT_TRUE(VDBActivate::apply(b, params, nullptr, nullptr, &error)) << error;
    const GeoDetail out = b.finish();
    typename GridT::ConstPtr result;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!result && (out.primitiveType(prim) == eGeoPrimitiveVDB)) {
            result = openvdb::gridConstPtrCast<GridT>(geoVDBGrid(out, prim));
        }
    });

    return result;
}

TEST(VDBActivateTest, CullMeasuresTheVectorLengthInFullPrecision)
{
    const openvdb::Vec3SGrid::ConstPtr kept = culledVectors<openvdb::Vec3SGrid>(openvdb::Vec3f(1.f, 1.f, 0.f), 1.2);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(kept->activeVoxelCount(), openvdb::Index64(1));
    const openvdb::Vec3SGrid::ConstPtr dropped = culledVectors<openvdb::Vec3SGrid>(openvdb::Vec3f(1.f, 0.f, 0.f), 1.2);
    ASSERT_NE(dropped, nullptr);
    EXPECT_EQ(dropped->activeVoxelCount(), openvdb::Index64(0));

    const openvdb::Vec3IGrid::ConstPtr intKept = culledVectors<openvdb::Vec3IGrid>(openvdb::Vec3i(1, 1, 0), 1.2);
    ASSERT_NE(intKept, nullptr);
    EXPECT_EQ(intKept->activeVoxelCount(), openvdb::Index64(1));
}

class VDBActivateNodeTest
    : public BaseTest {
};

TEST_F(VDBActivateNodeTest, RegisteredIdentityAndKnobs)
{
    expectNativeIdentity(PLUGINID_NATRON_VDBACTIVATE, 1, "VDBActivate");
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBACTIVATE));
    ASSERT_TRUE(node != nullptr);
    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kVDBActivateParamGroup, "Group" },
        { kVDBActivateParamRegion, "Region" },
        { kVDBActivateParamRegionOperation, "Region Operation" },
        { kVDBActivateParamBoundsMin, "Bounds Min" },
        { kVDBActivateParamBoundsMax, "Bounds Max" },
        { kVDBActivateParamReferenceVDB, "Reference VDB" },
        { kVDBActivateParamCull, "Cull" },
        { kVDBActivateParamCullThreshold, "Cull Threshold" },
        { kVDBActivateParamDeactivateBackground, "Deactivate Background" },
        { kVDBActivateParamBackgroundTolerance, "Background Tolerance" },
        { kVDBActivateParamPrune, "Prune" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = node->getKnobByName(k.name);
        ASSERT_TRUE(knob != nullptr) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
}
