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
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativePluginIdentity.h"

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVolumeKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Geometry/VolumeWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

openvdb::math::Transform::Ptr
halfVoxels()
{
    return openvdb::math::Transform::createLinearTransform(0.5);
}

// Three active voxels, one in a leaf of its own, and an inactive voxel holding 7.
openvdb::FloatGrid::Ptr
smallDensity()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(halfVoxels());
    openvdb::FloatGrid::Accessor a = grid->getAccessor();
    a.setValueOn(openvdb::Coord(0, 0, 0), 1.f);
    a.setValueOn(openvdb::Coord(1, 2, 3), 2.5f);
    a.setValueOn(openvdb::Coord(20, -4, 9), -3.f);
    a.setValueOff(openvdb::Coord(2, 2, 2), 7.f);

    return grid;
}

GeoDetail
detailWith(const std::vector<std::pair<openvdb::GridBase::Ptr, std::string>>& grids)
{
    GeoDetailBuilder b;
    for (const auto& g : grids) {
        geoAppendVDB(b, g.first, g.second);
    }

    return b.finish();
}

openvdb::FloatGrid::ConstPtr
floatGrid(const GeoDetail& detail, const std::string& name)
{
    openvdb::FloatGrid::ConstPtr found;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!found && detail.primitiveType(prim) == eGeoPrimitiveVDB && geoVDBName(detail, prim) == name) {
            found = openvdb::gridConstPtrCast<openvdb::FloatGrid>(geoVDBGrid(detail, prim));
        }
    });

    return found;
}

GeoVolumeKernelRunResult
run(const std::string& source,
    const GeoDetail& input,
    const GeoDetail* second = nullptr,
    const GeoVolumeKernelSelection& selection = GeoVolumeKernelSelection(),
    const GeoVolumeKernelRunOptions& options = GeoVolumeKernelRunOptions())
{
    const std::array<const GeoDetail*, 2> inputs = { &input, second };

    return geoVolumeKernelRun(source, std::span<const GeoDetail* const>(inputs), selection, options);
}

} // namespace

TEST(VolumeWrangleKernel, DoublingDensityDoublesEveryActiveVoxel)
{
    const GeoDetail input = detailWith({ { smallDensity(), "density" } });
    const GeoVolumeKernelRunResult r = run("@density *= 2;", input);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;

    const openvdb::FloatGrid::ConstPtr out = floatGrid(r.detail, "density");
    ASSERT_TRUE(out != NULL);
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(3));
    openvdb::FloatGrid::ConstAccessor a = out->getConstAccessor();
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(0, 0, 0)), 2.f);
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(1, 2, 3)), 5.f);
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(20, -4, 9)), -6.f);
    EXPECT_FALSE(a.isValueOn(openvdb::Coord(2, 2, 2)));
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(2, 2, 2)), 7.f);

    const openvdb::FloatGrid::ConstPtr in = floatGrid(input, "density");
    EXPECT_FLOAT_EQ(in->getConstAccessor().getValue(openvdb::Coord(1, 2, 3)), 2.5f);
}

TEST(VolumeWrangleKernel, VolumeSampleCopiesTheSecondInputsGrid)
{
    openvdb::FloatGrid::Ptr target = smallDensity();
    target->tree().setValueOn(openvdb::Coord(0, 0, 0), 0.f);
    const GeoDetail input = detailWith({ { target, "density" } });

    openvdb::FloatGrid::Ptr source = openvdb::FloatGrid::create(0.f);
    source->setTransform(halfVoxels());
    openvdb::FloatGrid::Accessor s = source->getAccessor();
    s.setValueOn(openvdb::Coord(0, 0, 0), 11.f);
    s.setValueOn(openvdb::Coord(1, 2, 3), 12.f);
    s.setValueOn(openvdb::Coord(20, -4, 9), 13.f);
    const GeoDetail second = detailWith({ { source, "density" } });

    const GeoVolumeKernelRunResult r = run("@density = volumesample(1, \"density\", @P);", input, &second);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;

    const openvdb::FloatGrid::ConstPtr out = floatGrid(r.detail, "density");
    ASSERT_TRUE(out != NULL);
    openvdb::FloatGrid::ConstAccessor a = out->getConstAccessor();
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(0, 0, 0)), 11.f);
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(1, 2, 3)), 12.f);
    EXPECT_FLOAT_EQ(a.getValue(openvdb::Coord(20, -4, 9)), 13.f);
}

TEST(VolumeWrangleKernel, WritingAnUnboundGridIsACompileErrorNamingIt)
{
    const GeoDetail input = detailWith({ { smallDensity(), "density" } });
    const GeoVolumeKernelRunResult r = run("@temperature = @density + 1;", input);
    EXPECT_EQ(r.status, KernelRunStatus::eFailed);
    EXPECT_NE(r.error.find("temperature"), std::string::npos) << r.error;
    EXPECT_NE(r.error.find("Create Missing Grids"), std::string::npos) << r.error;
    EXPECT_EQ(r.detail.primitiveMap().size(), GeoIndex(1));
}

TEST(VolumeWrangleKernel, CreateMissingGridsCreatesTheGridOnTheVisitedVoxels)
{
    const GeoDetail input = detailWith({ { smallDensity(), "density" } });
    GeoVolumeKernelSelection selection;
    selection.createMissing = true;
    const GeoVolumeKernelRunResult r = run("@temperature = @density + 1;", input, nullptr, selection);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;

    const openvdb::FloatGrid::ConstPtr out = floatGrid(r.detail, "temperature");
    ASSERT_TRUE(out != NULL);
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(3));
    EXPECT_FLOAT_EQ(out->getConstAccessor().getValue(openvdb::Coord(1, 2, 3)), 3.5f);
    EXPECT_FALSE(out->getConstAccessor().isValueOn(openvdb::Coord(2, 2, 2)));
}

TEST(VolumeWrangleKernel, ActivateByValueDeactivatesVoxelsSetToTheBackground)
{
    const GeoDetail input = detailWith({ { smallDensity(), "density" } });
    const char* source = "if (@ix == 0) @density = 0;";

    const GeoVolumeKernelRunResult kept = run(source, input);
    ASSERT_EQ(kept.status, KernelRunStatus::eDone) << kept.error;
    EXPECT_EQ(floatGrid(kept.detail, "density")->activeVoxelCount(), openvdb::Index64(3));
    EXPECT_FLOAT_EQ(2.5f, floatGrid(kept.detail, "density")->getConstAccessor().getValue(openvdb::Coord(1, 2, 3)));

    GeoVolumeKernelRunOptions options;
    options.activation = eGeoVolumeActivationByValue;
    const GeoVolumeKernelRunResult cleared = run(source, input, nullptr, GeoVolumeKernelSelection(), options);
    ASSERT_EQ(cleared.status, KernelRunStatus::eDone) << cleared.error;
    const openvdb::FloatGrid::ConstPtr out = floatGrid(cleared.detail, "density");
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(2));
    EXPECT_FALSE(out->getConstAccessor().isValueOn(openvdb::Coord(0, 0, 0)));
}

TEST(VolumeWrangleKernel, AMaskedWriteLeavesTheUnmaskedVoxelsUnchanged)
{
    const GeoDetail input = detailWith({ { smallDensity(), "density" } });

    const GeoVolumeKernelRunResult r = run("if (@ix == 0) @density = 9;", input);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;
    const openvdb::FloatGrid::ConstPtr out = floatGrid(r.detail, "density");
    ASSERT_TRUE(out != NULL);
    const openvdb::FloatGrid::ConstAccessor access = out->getConstAccessor();
    EXPECT_FLOAT_EQ(9.f, access.getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_FLOAT_EQ(2.5f, access.getValue(openvdb::Coord(1, 2, 3)));
    EXPECT_FLOAT_EQ(-3.f, access.getValue(openvdb::Coord(20, -4, 9)));
}

TEST(VolumeWrangleKernel, AMaskedWriteKeepsUnmaskedDoubleValuesExactly)
{
    geoInitializeOpenVDB();
    const double precise = 1.0 + 1e-12;
    openvdb::DoubleGrid::Ptr grid = openvdb::DoubleGrid::create(0.);
    grid->setTransform(halfVoxels());
    grid->tree().setValueOn(openvdb::Coord(0, 0, 0), 2.);
    grid->tree().setValueOn(openvdb::Coord(1, 0, 0), precise);
    grid->tree().setValueOn(openvdb::Coord(40, 0, 0), 1e300);
    const GeoDetail input = detailWith({ { grid, "density" } });

    const GeoVolumeKernelRunResult r = run("if (@ix == 0) @density = 9;", input);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;
    openvdb::DoubleGrid::ConstPtr out;
    r.detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (r.detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            out = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(geoVDBGrid(r.detail, prim));
        }
    });
    ASSERT_TRUE(out != NULL);
    const openvdb::DoubleGrid::ConstAccessor a = out->getConstAccessor();
    EXPECT_EQ(9., a.getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_EQ(precise, a.getValue(openvdb::Coord(1, 0, 0)));
    EXPECT_EQ(1e300, a.getValue(openvdb::Coord(40, 0, 0)));
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(3));
}

TEST(VolumeWrangleKernel, AMaskedWriteKeepsUnmaskedInt64ValuesExactly)
{
    geoInitializeOpenVDB();
    const std::int64_t large = (std::int64_t(1) << 40) + 3;
    const std::int64_t negative = -(std::int64_t(1) << 50);
    openvdb::Int64Grid::Ptr grid = openvdb::Int64Grid::create(0);
    grid->setTransform(halfVoxels());
    grid->tree().setValueOn(openvdb::Coord(0, 0, 0), large);
    grid->tree().setValueOn(openvdb::Coord(1, 0, 0), large);
    grid->tree().setValueOn(openvdb::Coord(2, 0, 0), negative);
    const GeoDetail input = detailWith({ { grid, "id" } });

    GeoVolumeKernelRunOptions options;
    options.activation = eGeoVolumeActivationByValue;
    const GeoVolumeKernelRunResult r = run("if (@ix == 0) i@id = 1;", input, nullptr, GeoVolumeKernelSelection(), options);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;
    openvdb::Int64Grid::ConstPtr out;
    r.detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (r.detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            out = openvdb::gridConstPtrCast<openvdb::Int64Grid>(geoVDBGrid(r.detail, prim));
        }
    });
    ASSERT_TRUE(out != NULL);
    const openvdb::Int64Grid::ConstAccessor a = out->getConstAccessor();
    EXPECT_EQ(std::int64_t(1), a.getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_EQ(large, a.getValue(openvdb::Coord(1, 0, 0)));
    EXPECT_EQ(negative, a.getValue(openvdb::Coord(2, 0, 0)));
    EXPECT_EQ(out->activeVoxelCount(), openvdb::Index64(3));
}

TEST(VolumeWrangleKernel, ResolutionAndCenterSpanEveryIteratedGrid)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr a = openvdb::FloatGrid::create(0.f);
    a->setTransform(halfVoxels());
    a->tree().setValueOn(openvdb::Coord(0, 0, 0), 1.f);
    a->tree().setValueOn(openvdb::Coord(3, 1, 0), 1.f);
    openvdb::FloatGrid::Ptr b = openvdb::FloatGrid::create(0.f);
    b->setTransform(halfVoxels());
    b->tree().setValueOn(openvdb::Coord(40, 9, 19), 1.f);
    const GeoDetail input = detailWith({ { a, "a" }, { b, "b" } });

    GeoVolumeKernelRunOptions options;
    options.iterateOver = "a b";
    const GeoVolumeKernelRunResult r = run("@a = @resx * 10000 + @resy * 100 + @resz; @b = @center.x * 100 + @center.y * 10 + @center.z;",
                                           input,
                                           nullptr,
                                           GeoVolumeKernelSelection(),
                                           options);
    ASSERT_EQ(r.status, KernelRunStatus::eDone) << r.error;
    const openvdb::FloatGrid::ConstPtr outA = floatGrid(r.detail, "a");
    const openvdb::FloatGrid::ConstPtr outB = floatGrid(r.detail, "b");
    ASSERT_TRUE(outA != NULL);
    ASSERT_TRUE(outB != NULL);
    EXPECT_FLOAT_EQ(41.f * 10000.f + 10.f * 100.f + 20.f, outA->getConstAccessor().getValue(openvdb::Coord(0, 0, 0)));
    EXPECT_FLOAT_EQ(10.f * 100.f + 2.25f * 10.f + 4.75f, outB->getConstAccessor().getValue(openvdb::Coord(40, 9, 19)));
}

TEST(VolumeWrangleKernel, ResultsAreTheSameAtOneAndEightThreads)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr sphere = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.5f, openvdb::Vec3f(0.f, 0.f, 0.f), 0.1f);
    sphere->setName("surface");
    const GeoDetail input = detailWith({ { sphere, "surface" } });
    const char* source = "@surface = @surface * 0.5 + sin(@ix * 0.3) + volumesample(0, \"surface\", @P + @dPdx * 0.25);";

    GeoVolumeKernelRunOptions options;
    options.threads = 1;
    const GeoVolumeKernelRunResult one = run(source, input, nullptr, GeoVolumeKernelSelection(), options);
    options.threads = 8;
    const GeoVolumeKernelRunResult eight = run(source, input, nullptr, GeoVolumeKernelSelection(), options);
    ASSERT_EQ(one.status, KernelRunStatus::eDone) << one.error;
    ASSERT_EQ(eight.status, KernelRunStatus::eDone) << eight.error;

    const openvdb::FloatGrid::ConstPtr a = floatGrid(one.detail, "surface");
    const openvdb::FloatGrid::ConstPtr b = floatGrid(eight.detail, "surface");
    ASSERT_TRUE(a != NULL);
    ASSERT_TRUE(b != NULL);
    ASSERT_GT(a->tree().leafCount(), openvdb::Index32(8));
    ASSERT_EQ(a->activeVoxelCount(), b->activeVoxelCount());
    openvdb::FloatGrid::ConstAccessor bAccess = b->getConstAccessor();
    int mismatches = 0;
    for (openvdb::FloatGrid::ValueOnCIter it = a->cbeginValueOn(); it; ++it) {
        if (!bAccess.isValueOn(it.getCoord()) || bAccess.getValue(it.getCoord()) != *it) {
            ++mismatches;
        }
    }
    EXPECT_EQ(mismatches, 0);
}

class VolumeWrangleTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        if (_node) {
            appPTR->removeAllCacheEntriesForHolder(_node.get(), true);
            _node->destroyNode(false, false);
            _node.reset();
        }
        BaseTest::TearDown();
    }

    NodePtr _node;
};

TEST_F(VolumeWrangleTest, Identity)
{
    expectNativeIdentity(PLUGINID_NATRON_VOLUMEWRANGLE, 1, "VolumeWrangle");
}

TEST_F(VolumeWrangleTest, TheHelpPageCarriesTheNodeDoc)
{
    _node = createNode(QString::fromUtf8(PLUGINID_NATRON_VOLUMEWRANGLE));
    ASSERT_TRUE(_node != NULL);

    const QString page = _node->makeDocumentation(false);
    EXPECT_TRUE(page.contains(QString::fromUtf8("volumesample(input, grid, P)"))) << page.toStdString();
    EXPECT_FALSE(page.contains(QString::fromUtf8("Tolerance:")));
}

class VolumeWrangleNodeTest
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
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A wrangle over the "surface" distance grid of a cube.
    NodePtr wrangleOverACube()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        EXPECT_TRUE(cube != NULL);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        EXPECT_TRUE(volume != NULL);
        NodePtr wrangle = add(PLUGINID_NATRON_VOLUMEWRANGLE);
        EXPECT_TRUE(wrangle != NULL);
        if (!cube || !volume || !wrangle) {
            return NodePtr();
        }
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(cube->getKnobByName(kGeoPrimitiveParamType));
        EXPECT_TRUE(type != NULL);
        if (type) {
            type->setValue((int)eGeoShapeCube);
        }
        KnobDoublePtr voxelSize = std::dynamic_pointer_cast<KnobDouble>(volume->getKnobByName(kVDBFromPolygonsParamVoxelSize));
        EXPECT_TRUE(voxelSize != NULL);
        if (voxelSize) {
            voxelSize->setValue(0.1);
        }
        connectNodes(cube, volume, 0, true);
        connectNodes(volume, wrangle, 0, true);

        return wrangle;
    }

    static void setSnippet(const NodePtr& node,
                           const std::string& snippet)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kVolumeWrangleParamSnippet));
        ASSERT_TRUE(knob != NULL);
        knob->setValue(snippet);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(1.,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), detail, error);
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(VolumeWrangleNodeTest, AnUndoBackToACachedGoodSnippetClearsTheCompileError)
{
    NodePtr node = wrangleOverACube();
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    setSnippet(node, "@surface *= 1;");
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, &result, &error)) << error;
    setSnippet(node, "@surface = missing;");
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, pull(node, &result, &error));
    ASSERT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(std::string::npos, error.find("missing")) << error;

    // The cache would serve the good snippet without a cook, so only the re-check clears it.
    setSnippet(node, "@surface *= 1;");
    (void)node->getHashValue();
    QElapsedTimer timer;
    timer.start();
    while (node->hasPersistentMessage() && (timer.elapsed() < 10000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    EXPECT_FALSE(node->hasPersistentMessage());
}
