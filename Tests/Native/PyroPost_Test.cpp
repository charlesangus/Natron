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
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroPost.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroPostProcess.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// A fog grid of voxel size @p voxelSize with every voxel of @p box set to @p value.
openvdb::FloatGrid::Ptr
block(const openvdb::CoordBBox& box,
      float value,
      double voxelSize = 1.)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(voxelSize));
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int x = box.min().x(); x <= box.max().x(); ++x) {
        for (int y = box.min().y(); y <= box.max().y(); ++y) {
            for (int z = box.min().z(); z <= box.max().z(); ++z) {
                acc.setValueOn(openvdb::Coord(x, y, z), value);
            }
        }
    }

    return grid;
}

PyroPostGrid
entry(const std::string& name,
      const GeoVDBGridBaseConstPtr& grid)
{
    PyroPostGrid g;
    g.name = name;
    g.grid = grid;

    return g;
}

const PyroPostGrid*
find(const std::vector<PyroPostGrid>& grids,
     const std::string& name)
{
    for (const PyroPostGrid& g : grids) {
        if (g.name == name) {
            return &g;
        }
    }

    return nullptr;
}

// Post-processes @p grids with @p params, failing the test when it reports an error.
std::vector<PyroPostGrid>
run(std::vector<PyroPostGrid> grids,
    const PyroPostParams& params)
{
    std::string error;
    std::vector<std::string> notes;
    EXPECT_TRUE(pyroPostProcess(&grids, params, &notes, &error)) << error;

    return grids;
}

openvdb::FloatGrid::ConstPtr
floatOf(const std::vector<PyroPostGrid>& grids,
        const std::string& name)
{
    const PyroPostGrid* g = find(grids, name);
    EXPECT_TRUE(g != nullptr) << name;

    return g ? openvdb::gridConstPtrCast<openvdb::FloatGrid>(g->grid) : openvdb::FloatGrid::ConstPtr();
}

// A parameter set that does nothing until a test turns a step on.
PyroPostParams
idle()
{
    PyroPostParams p;
    p.vectorVdbs.clear();

    return p;
}

} // namespace

TEST(PyroPost, CullingABelowThresholdRegionDropsItsLeaves)
{
    openvdb::FloatGrid::Ptr grid = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 7, 7)), 1.f);
    openvdb::FloatGrid::Ptr faint = block(openvdb::CoordBBox(openvdb::Coord(64, 0, 0), openvdb::Coord(71, 7, 7)), 0.0001f);
    grid->tree().merge(faint->tree());
    const openvdb::Index64 leavesBefore = grid->tree().leafCount();
    ASSERT_EQ(3u, leavesBefore);

    PyroPostParams p = idle();
    p.cullVolume = true;
    p.cullMaskVolume.clear();
    p.cullThreshold = 0.01;
    const std::vector<PyroPostGrid> out = run({ entry("density", grid) }, p);
    const openvdb::FloatGrid::ConstPtr culled = floatOf(out, "density");
    ASSERT_TRUE(culled != nullptr);
    EXPECT_EQ(2u, culled->tree().leafCount());
    EXPECT_EQ(openvdb::Index64(16 * 8 * 8), culled->activeVoxelCount());
    EXPECT_EQ(3u, grid->tree().leafCount());
}

TEST(PyroPost, CullingByAMaskKeepsOnlyTheMaskRegion)
{
    const openvdb::FloatGrid::Ptr density = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 7, 7)), 1.f);
    const openvdb::FloatGrid::Ptr mask = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(7, 7, 7)), 1.f);

    PyroPostParams p = idle();
    p.cullVolume = true;
    p.cullMaskVolume = "mask";
    p.cullThreshold = 0.;
    const std::vector<PyroPostGrid> out = run({ entry("density", density), entry("mask", mask) }, p);
    const openvdb::FloatGrid::ConstPtr culled = floatOf(out, "density");
    ASSERT_TRUE(culled != nullptr);
    EXPECT_EQ(openvdb::Index64(8 * 8 * 8), culled->activeVoxelCount());
    EXPECT_EQ(1u, culled->tree().leafCount());
    const openvdb::FloatGrid::ConstPtr keptMask = floatOf(out, "mask");
    ASSERT_TRUE(keptMask != nullptr);
    EXPECT_EQ(openvdb::Index64(8 * 8 * 8), keptMask->activeVoxelCount());
}

TEST(PyroPost, VoxelSizeScaleTwoHalvesTheActiveVoxelsPerAxis)
{
    const openvdb::FloatGrid::Ptr grid = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(31, 31, 31)), 1.f, 0.1);

    PyroPostParams p = idle();
    p.voxelSizeScale = 2.;
    const std::vector<PyroPostGrid> out = run({ entry("density", grid) }, p);
    const openvdb::FloatGrid::ConstPtr resampled = floatOf(out, "density");
    ASSERT_TRUE(resampled != nullptr);
    EXPECT_NEAR(0.2, resampled->voxelSize()[0], 1e-9);
    const openvdb::Coord dim = resampled->evalActiveVoxelBoundingBox().dim();
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(16., double(dim[axis]), 2.) << axis;
    }
    EXPECT_EQ(openvdb::Index64(32 * 32 * 32), grid->activeVoxelCount());
}

TEST(PyroPost, ResampleVolumesLeavesUnmatchedVolumesAlone)
{
    const openvdb::FloatGrid::Ptr density = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 15, 15)), 1.f, 0.1);
    const openvdb::FloatGrid::Ptr flame = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 15, 15)), 1.f, 0.1);

    PyroPostParams p = idle();
    p.voxelSizeScale = 2.;
    p.resampleVolumes = "density";
    const std::vector<PyroPostGrid> out = run({ entry("density", density), entry("flame", flame) }, p);
    EXPECT_NEAR(0.2, floatOf(out, "density")->voxelSize()[0], 1e-9);
    EXPECT_NEAR(0.1, floatOf(out, "flame")->voxelSize()[0], 1e-9);
}

TEST(PyroPost, SixteenBitOutputRoundTripsWithinHalfPrecision)
{
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Accessor acc = grid->getAccessor();
    for (int i = 0; i < 200; ++i) {
        acc.setValueOn(openvdb::Coord(i, 0, 0), 0.0137f * float(i) + 0.001f);
    }

    PyroPostParams p = idle();
    p.use16BitFloat = true;
    const std::vector<PyroPostGrid> out = run({ entry("density", grid) }, p);
    const openvdb::FloatGrid::ConstPtr half = floatOf(out, "density");
    ASSERT_TRUE(half != nullptr);
    EXPECT_TRUE(half->saveFloatAsHalf());
    EXPECT_FALSE(grid->saveFloatAsHalf());
    openvdb::FloatGrid::ConstAccessor read = half->getConstAccessor();
    bool changed = false;
    for (int i = 0; i < 200; ++i) {
        const float original = 0.0137f * float(i) + 0.001f;
        const float stored = read.getValue(openvdb::Coord(i, 0, 0));
        EXPECT_LE(std::fabs(stored - original), std::fabs(original) * 0.00049f + 1e-7f) << i;
        changed = changed || (stored != original);
    }
    EXPECT_TRUE(changed);
}

TEST(PyroPost, SixteenBitOutputRoundsVectorGridsToo)
{
    geoInitializeOpenVDB();
    const openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    grid->getAccessor().setValueOn(openvdb::Coord(0, 0, 0), openvdb::Vec3s(0.1234567f, -3.14159f, 100.3f));

    PyroPostParams p = idle();
    p.use16BitFloat = true;
    const std::vector<PyroPostGrid> out = run({ entry("vel", grid) }, p);
    const PyroPostGrid* g = find(out, "vel");
    ASSERT_TRUE(g != nullptr);
    const openvdb::Vec3SGrid::ConstPtr half = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(g->grid);
    ASSERT_TRUE(half != nullptr);
    EXPECT_TRUE(half->saveFloatAsHalf());
    const openvdb::Vec3s v = half->getConstAccessor().getValue(openvdb::Coord(0, 0, 0));
    EXPECT_NEAR(0.1234567f, v[0], 0.1234567f * 0.0005f);
    EXPECT_NEAR(-3.14159f, v[1], 3.14159f * 0.0005f);
    EXPECT_NEAR(100.3f, v[2], 100.3f * 0.0005f);
}

TEST(PyroPost, ComponentVolumesMergeIntoAVectorVolume)
{
    const openvdb::CoordBBox box(openvdb::Coord(0, 0, 0), openvdb::Coord(3, 3, 3));
    PyroPostParams p = idle();
    p.vectorVdbs = "vel";
    const std::vector<PyroPostGrid> out = run({ entry("vel.x", block(box, 1.f)), entry("vel.y", block(box, 2.f)), entry("vel.z", block(box, 3.f)), entry("density", block(box, 5.f)) }, p);
    EXPECT_TRUE(find(out, "vel.x") == nullptr);
    EXPECT_TRUE(find(out, "vel.y") == nullptr);
    EXPECT_TRUE(find(out, "vel.z") == nullptr);
    EXPECT_TRUE(find(out, "density") != nullptr);
    const PyroPostGrid* vel = find(out, "vel");
    ASSERT_TRUE(vel != nullptr);
    const openvdb::Vec3SGrid::ConstPtr vec = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(vel->grid);
    ASSERT_TRUE(vec != nullptr);
    EXPECT_EQ(openvdb::Index64(64), vec->activeVoxelCount());
    const openvdb::Vec3s v = vec->getConstAccessor().getValue(openvdb::Coord(1, 2, 3));
    EXPECT_FLOAT_EQ(1.f, v[0]);
    EXPECT_FLOAT_EQ(2.f, v[1]);
    EXPECT_FLOAT_EQ(3.f, v[2]);
}

TEST(PyroPost, VolumesNotListedAsVectorsStaySeparate)
{
    const openvdb::CoordBBox box(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 1, 1));
    PyroPostParams p = idle();
    p.vectorVdbs = "other";
    const std::vector<PyroPostGrid> out = run({ entry("vel.x", block(box, 1.f)), entry("vel.y", block(box, 2.f)), entry("vel.z", block(box, 3.f)) }, p);
    EXPECT_EQ(3u, out.size());
    EXPECT_TRUE(find(out, "vel") == nullptr);
}

TEST(PyroPost, WindIsAddedToTheVelocityVolume)
{
    geoInitializeOpenVDB();
    const openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    grid->getAccessor().setValueOn(openvdb::Coord(0, 0, 0), openvdb::Vec3s(1.f, 1.f, 1.f));

    PyroPostParams p = idle();
    p.addWind = true;
    p.windDirection = { 0., 2., 0. };
    p.windSpeed = 3.;
    const std::vector<PyroPostGrid> out = run({ entry("vel", grid) }, p);
    const openvdb::Vec3SGrid::ConstPtr moved = openvdb::gridConstPtrCast<openvdb::Vec3SGrid>(find(out, "vel")->grid);
    ASSERT_TRUE(moved != nullptr);
    const openvdb::Vec3s v = moved->getConstAccessor().getValue(openvdb::Coord(0, 0, 0));
    EXPECT_FLOAT_EQ(1.f, v[0]);
    EXPECT_FLOAT_EQ(4.f, v[1]);
    EXPECT_FLOAT_EQ(1.f, v[2]);
    EXPECT_FLOAT_EQ(1.f, grid->getConstAccessor().getValue(openvdb::Coord(0, 0, 0))[1]);
}

TEST(PyroPost, FlameDensityRaisesTheDensityWhereFlameIsLarger)
{
    const openvdb::FloatGrid::Ptr density = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 0, 0)), 0.5f);
    const openvdb::FloatGrid::Ptr flame = block(openvdb::CoordBBox(openvdb::Coord(1, 0, 0), openvdb::Coord(2, 0, 0)), 1.f);

    PyroPostParams p = idle();
    p.flameDensity = 2.;
    const std::vector<PyroPostGrid> out = run({ entry("density", density), entry("flame", flame) }, p);
    const openvdb::FloatGrid::ConstPtr raised = floatOf(out, "density");
    ASSERT_TRUE(raised != nullptr);
    openvdb::FloatGrid::ConstAccessor acc = raised->getConstAccessor();
    EXPECT_FLOAT_EQ(0.5f, acc.getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_FLOAT_EQ(2.f, acc.getValue(openvdb::Coord(1, 0, 0)));
    EXPECT_FLOAT_EQ(2.f, acc.getValue(openvdb::Coord(2, 0, 0)));
    EXPECT_TRUE(acc.isValueOn(openvdb::Coord(2, 0, 0)));
}

TEST(PyroPost, MinMaxAreStoredAsGridMetadata)
{
    const openvdb::FloatGrid::Ptr grid = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 0, 0)), 2.f);
    grid->getAccessor().setValueOn(openvdb::Coord(5, 0, 0), 7.f);

    PyroPostParams p = idle();
    p.computeMinMax = true;
    const std::vector<PyroPostGrid> out = run({ entry("density", grid) }, p);
    const openvdb::FloatGrid::ConstPtr stored = floatOf(out, "density");
    ASSERT_TRUE(stored != nullptr);
    EXPECT_DOUBLE_EQ(0., stored->metaValue<double>(kPyroPostMinMeta));
    EXPECT_DOUBLE_EQ(7., stored->metaValue<double>(kPyroPostMaxMeta));
    EXPECT_TRUE((*grid)[kPyroPostMaxMeta] == nullptr);
}

TEST(PyroPost, MinMaxOfAScalarVolumeAreSigned)
{
    const openvdb::FloatGrid::Ptr grid = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 0, 0)), 2.f);
    grid->getAccessor().setValueOn(openvdb::Coord(5, 0, 0), -9.f);

    PyroPostParams p = idle();
    p.computeMinMax = true;
    const std::vector<PyroPostGrid> out = run({ entry("divergence", grid) }, p);
    const openvdb::FloatGrid::ConstPtr stored = floatOf(out, "divergence");
    ASSERT_TRUE(stored != nullptr);
    EXPECT_DOUBLE_EQ(-9., stored->metaValue<double>(kPyroPostMinMeta));
    EXPECT_DOUBLE_EQ(2., stored->metaValue<double>(kPyroPostMaxMeta));
}

TEST(PyroPost, MinMaxOfAVectorVolumeAreLengths)
{
    geoInitializeOpenVDB();
    const openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    openvdb::Vec3SGrid::Accessor acc = grid->getAccessor();
    acc.setValueOn(openvdb::Coord(0, 0, 0), openvdb::Vec3s(-3.f, 0.f, -4.f));
    acc.setValueOn(openvdb::Coord(1, 0, 0), openvdb::Vec3s(1.f, 0.f, 0.f));

    PyroPostParams p = idle();
    p.computeMinMax = true;
    const std::vector<PyroPostGrid> out = run({ entry("vel", grid) }, p);
    const PyroPostGrid* stored = find(out, "vel");
    ASSERT_TRUE(stored != nullptr);
    EXPECT_DOUBLE_EQ(0., stored->grid->metaValue<double>(kPyroPostMinMeta));
    EXPECT_DOUBLE_EQ(5., stored->grid->metaValue<double>(kPyroPostMaxMeta));
}

TEST(PyroPost, CullingBelowTheThresholdDropsNegativeValues)
{
    const openvdb::FloatGrid::Ptr grid = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 0, 0)), 1.f);
    grid->getAccessor().setValueOn(openvdb::Coord(5, 0, 0), -1.f);

    PyroPostParams p = idle();
    p.cullVolume = true;
    p.cullMaskVolume.clear();
    p.cullThreshold = 0.01;
    const std::vector<PyroPostGrid> out = run({ entry("density", grid) }, p);
    const openvdb::FloatGrid::ConstPtr culled = floatOf(out, "density");
    ASSERT_TRUE(culled != nullptr);
    EXPECT_EQ(openvdb::Index64(2), culled->activeVoxelCount());
    EXPECT_FALSE(culled->getConstAccessor().isValueOn(openvdb::Coord(5, 0, 0)));
}

TEST(PyroPost, CombineVolumesKeepsTheLargerValueOfSameNamedVolumes)
{
    const openvdb::FloatGrid::Ptr a = block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 0, 0)), 1.f);
    const openvdb::FloatGrid::Ptr b = block(openvdb::CoordBBox(openvdb::Coord(1, 0, 0), openvdb::Coord(2, 0, 0)), 3.f);

    PyroPostParams p = idle();
    p.combineVolumes = true;
    const std::vector<PyroPostGrid> out = run({ entry("density", a), entry("density", b) }, p);
    ASSERT_EQ(1u, out.size());
    const openvdb::FloatGrid::ConstPtr combined = floatOf(out, "density");
    ASSERT_TRUE(combined != nullptr);
    openvdb::FloatGrid::ConstAccessor acc = combined->getConstAccessor();
    EXPECT_FLOAT_EQ(1.f, acc.getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_FLOAT_EQ(3.f, acc.getValue(openvdb::Coord(1, 0, 0)));
    EXPECT_FLOAT_EQ(3.f, acc.getValue(openvdb::Coord(2, 0, 0)));

    PyroPostParams off = idle();
    EXPECT_EQ(2u, run({ entry("density", a), entry("density", b) }, off).size());
}

TEST(PyroPost, DetailPostProcessReplacesGridsAndDropsMergedComponents)
{
    const openvdb::CoordBBox box(openvdb::Coord(0, 0, 0), openvdb::Coord(3, 3, 3));
    GeoDetailBuilder builder;
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(block(box, 1.f)), "vel.x");
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(block(box, 2.f)), "vel.y");
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(block(box, 3.f)), "vel.z");
    (void)geoAppendVDB(builder, GeoVDBGridBaseConstPtr(block(box, 4.f)), "density");

    PyroPostParams p = idle();
    p.vectorVdbs = "vel";
    p.use16BitFloat = true;
    std::string error;
    std::vector<std::string> notes;
    ASSERT_TRUE(pyroPostProcessDetail(builder, p, &notes, &error)) << error;
    const GeoDetail detail = builder.finish();
    std::vector<std::string> names;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            names.push_back(std::string(geoVDBName(detail, prim)));
            EXPECT_TRUE(geoVDBGrid(detail, prim)->saveFloatAsHalf()) << names.back();
        }
    });
    std::sort(names.begin(), names.end());
    ASSERT_EQ(2u, names.size());
    EXPECT_EQ("density", names[0]);
    EXPECT_EQ("vel", names[1]);
}

TEST(PyroPost, AbortStopsThePostProcess)
{
    PyroPostParams p = idle();
    p.use16BitFloat = true;
    std::vector<PyroPostGrid> grids = { entry("density", block(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(1, 1, 1)), 1.f)) };
    std::string error;
    EXPECT_FALSE(pyroPostProcess(&grids, p, nullptr, &error, []() { return true; }));
    EXPECT_EQ("aborted", error);
}

class PyroPostProcessTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A PyroSolver sourcing a fog sphere of radius 0.5, both of voxel size 0.2.
    NodePtr solver()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!sphere || !volume || !node) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, 0.2);
        connectNodes(volume, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, 0.2);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }

        return node;
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    static GeoVDBGridBaseConstPtr gridNamed(const GeoDetailConstPtr& detail,
                                            const std::string& name)
    {
        GeoVDBGridBaseConstPtr found;
        detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (!found && detail->primitiveType(prim) == eGeoPrimitiveVDB && geoVDBName(*detail, prim) == name) {
                found = geoVDBGrid(*detail, prim);
            }
        });

        return found;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroPostProcessTest, RegisteredIdentityAndKnobs)
{
    expectNativeIdentity(PLUGINID_NATRON_PYROPOSTPROCESS, 1, "PyroPostProcess");
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROPOSTPROCESS));
    ASSERT_TRUE(node != nullptr);

    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kPyroPostParamAddWindToVelocityField, "Add Wind To Velocity Field" },
        { kPyroPostParamComputeMinMaxValues, "Compute Min Max Values" },
        { kPyroPostParamCombineVolumes, "Combine Volumes" },
        { kPyroPostParamUse16bitFloat, "Use 16bit Float" },
        { kPyroPostParamCullVolume, "Cull Volume" },
        { kPyroPostParamResampleVolumes, "Resample Volumes" },
        { kPyroPostParamVoxelSizeScale, "Voxel Size Scale" },
        { kPyroPostParamFlameDensity, "Flame Density" },
        { kPyroPostParamVectorVdbs, "Vector Vdbs" },
        { kPyroPostParamCullMaskVolume, "Cull Mask Volume" },
        { kPyroPostParamDensityVolume, "Density Volume" },
        { kPyroPostParamFlameVolume, "Flame Volume" },
        { kPyroPostParamWindDirection, "Wind Direction" },
        { kPyroPostParamWindSpeed, "Wind Speed" },
        { kPyroPostParamCullThreshold, "Cull Threshold" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = node->getKnobByName(k.name);
        ASSERT_TRUE(knob != nullptr) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
    const KnobDoublePtr scale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroPostParamVoxelSizeScale));
    ASSERT_TRUE(scale != nullptr);
    EXPECT_DOUBLE_EQ(1., scale->getValue());
}

TEST_F(PyroPostProcessTest, SolverPostKnobsEditTheOutputWithoutSolvingAgain)
{
    NodePtr node = solver();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    ASSERT_TRUE(pyro != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    const std::uint64_t solved = pyro->getSolvedFrameCount();
    EXPECT_GT(solved, 0u);
    const GeoVDBGridBaseConstPtr before = gridNamed(detail, "density");
    ASSERT_TRUE(before != NULL);
    EXPECT_FALSE(before->saveFloatAsHalf());

    setBool(node, kPyroPostParamUse16bitFloat, true);
    setBool(node, kPyroPostParamComputeMinMaxValues, true);
    setDouble(node, kPyroPostParamVoxelSizeScale, 2.);
    GeoDetailConstPtr edited;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    ASSERT_TRUE(edited != NULL);
    EXPECT_EQ(solved, pyro->getSolvedFrameCount());
    const GeoVDBGridBaseConstPtr after = gridNamed(edited, "density");
    ASSERT_TRUE(after != NULL);
    EXPECT_TRUE(after->saveFloatAsHalf());
    EXPECT_NEAR(before->voxelSize()[0] * 2., after->voxelSize()[0], 1e-9);
    EXPECT_TRUE((*after)[kPyroPostMaxMeta] != NULL);

    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &edited, &error)) << error;
    EXPECT_GT(pyro->getSolvedFrameCount(), solved);
}
