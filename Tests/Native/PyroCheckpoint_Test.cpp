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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Geo/Pyro/PyroCheckpoint.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

double
largestDifference(const float* a,
                  const float* b,
                  std::size_t count)
{
    double largest = 0.;
    for (std::size_t i = 0; i < count; ++i) {
        largest = std::max(largest, std::abs((double)a[i] - (double)b[i]));
    }

    return largest;
}

// Expects the same tiles, and the same values in every scalar field and in the velocity.
void
expectSameFields(const SparseTileField& a,
                 const SparseTileField& b)
{
    ASSERT_TRUE(a.topology().coords() == b.topology().coords());
    ASSERT_TRUE(a.velocityTopology().coords() == b.velocityTopology().coords());
    ASSERT_EQ(a.scalarFieldCount(), b.scalarFieldCount());
    for (int f = 0; f < a.scalarFieldCount(); ++f) {
        ASSERT_EQ(a.scalarFieldName(f), b.scalarFieldName(f));
        EXPECT_EQ(0., largestDifference(a.scalarData(f), b.scalarData(f), a.tileCount() * (std::size_t)kSparseTileVoxels)) << a.scalarFieldName(f);
    }
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_EQ(0., largestDifference(a.velocityData(axis), b.velocityData(axis), a.velocityTileCount() * (std::size_t)kSparseTileVoxels)) << "velocity " << axis;
    }
}

double
largestValue(const float* data,
             std::size_t count)
{
    return (count > 0) ? (double)*std::max_element(data, data + count) : 0.;
}

std::size_t
countFiles(const std::string& folder,
           const std::string& extension)
{
    std::size_t count = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(folder)) {
        if (entry.is_regular_file() && (entry.path().extension().string() == extension)) {
            ++count;
        }
    }

    return count;
}

PyroCheckpointSettings
settingsIn(const QTemporaryDir& dir)
{
    PyroCheckpointSettings s;
    s.save = true;
    s.folder = dir.path().toStdString();

    return s;
}

} // anonymous namespace

TEST(PyroCheckpointFiles, NamesAndIntervalFollowTheSettings)
{
    PyroCheckpointSettings s;
    s.folder = "/checkpoints";
    s.baseName = "smoke";
    s.version = 3;
    EXPECT_EQ(std::string("/checkpoints/smoke.v3.0012.ngeo"), pyroCheckpointPath(s, 12));
    EXPECT_FALSE(pyroCheckpointsEnabled(s));
    s.save = true;
    EXPECT_TRUE(pyroCheckpointsEnabled(s));

    s.interval = 5;
    EXPECT_FALSE(pyroCheckpointDue(s, 1, 4));
    EXPECT_TRUE(pyroCheckpointDue(s, 1, 5));
    EXPECT_TRUE(pyroCheckpointDue(s, 1, 10));
    EXPECT_FALSE(pyroCheckpointDue(s, 1, 0));
    s.interval = 1;
    EXPECT_TRUE(pyroCheckpointDue(s, 1, 1));
}

TEST(PyroCheckpointFiles, TheIdentityTellsRenderContextsAndViewsApart)
{
    const U64 hash = 0x1234abcdULL;
    EXPECT_EQ(hash, pyroCheckpointIdentity(hash, 0, 0));
    const U64 context = pyroCheckpointIdentity(hash, 0x77ULL, 0);
    const U64 view = pyroCheckpointIdentity(hash, 0, 1);
    EXPECT_NE(hash, context);
    EXPECT_NE(hash, view);
    EXPECT_NE(context, view);
    EXPECT_NE(context, pyroCheckpointIdentity(hash, 0x78ULL, 0));
    EXPECT_NE(view, pyroCheckpointIdentity(hash, 0, 2));
    EXPECT_EQ(view, pyroCheckpointIdentity(hash, 0, 1));
}

TEST(PyroCheckpointFiles, EachViewAndRenderContextKeepsCheckpointsOfItsOwn)
{
    EXPECT_EQ(std::string(), pyroCheckpointSeries(0, 0));
    EXPECT_EQ(std::string("view1"), pyroCheckpointSeries(0, 1));
    EXPECT_EQ(std::string("ctx0000000000000077"), pyroCheckpointSeries(0x77ULL, 0));
    EXPECT_EQ(std::string("view2_ctx0000000000000077"), pyroCheckpointSeries(0x77ULL, 2));

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings primary = settingsIn(dir);
    PyroCheckpointSettings right = primary;
    right.series = pyroCheckpointSeries(0, 1);
    PyroCheckpointSettings context = primary;
    context.series = pyroCheckpointSeries(0x77ULL, 0);
    EXPECT_NE(pyroCheckpointPath(primary, 5), pyroCheckpointPath(right, 5));
    EXPECT_NE(pyroCheckpointPath(primary, 5), pyroCheckpointPath(context, 5));
    EXPECT_NE(pyroCheckpointPath(right, 5), pyroCheckpointPath(context, 5));

    const SparseTileField field = pyroMakeField(0.1, 1.);
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(field, builder);
    const GeoDetail solved = builder.finish();
    const U64 hash = 0x1234abcdULL;
    std::string error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(primary, 5, pyroCheckpointIdentity(hash, 0, 0), solved, pyroCheckpointTiles(field), &error)) << error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(right, 5, pyroCheckpointIdentity(hash, 0, 1), solved, pyroCheckpointTiles(field), &error)) << error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(right, 10, pyroCheckpointIdentity(hash, 0, 1), solved, pyroCheckpointTiles(field), &error)) << error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(context, 5, pyroCheckpointIdentity(hash, 0x77ULL, 0), solved, pyroCheckpointTiles(field), &error)) << error;

    EXPECT_EQ(std::vector<int>({ 5 }), pyroCheckpointFrames(primary));
    EXPECT_EQ(std::vector<int>({ 5, 10 }), pyroCheckpointFrames(right));
    EXPECT_EQ(std::vector<int>({ 5 }), pyroCheckpointFrames(context));

    const std::vector<PyroCheckpointFile> listed = pyroListCheckpoints(primary, pyroCheckpointIdentity(hash, 0, 0));
    ASSERT_EQ(1u, listed.size());
    EXPECT_EQ(PyroCheckpointFileState::eMatching, listed[0].state);

    const PyroCheckpointSearch fromMain = pyroFindCheckpoint(primary, 1, 10, pyroCheckpointIdentity(hash, 0, 0));
    ASSERT_TRUE(fromMain.found);
    EXPECT_EQ(5, fromMain.checkpoint.frame);
    EXPECT_TRUE(fromMain.mismatched.empty());
    const PyroCheckpointSearch fromContext = pyroFindCheckpoint(context, 1, 10, pyroCheckpointIdentity(hash, 0x77ULL, 0));
    ASSERT_TRUE(fromContext.found);
    EXPECT_EQ(5, fromContext.checkpoint.frame);
    EXPECT_TRUE(fromContext.mismatched.empty());

    PyroCheckpointSettings pruned = right;
    pruned.trailLength = 1;
    EXPECT_EQ(1, pyroPruneCheckpoints(pruned, 10));
    EXPECT_EQ(std::vector<int>({ 10 }), pyroCheckpointFrames(right));
    EXPECT_EQ(std::vector<int>({ 5 }), pyroCheckpointFrames(primary));
    EXPECT_EQ(std::vector<int>({ 5 }), pyroCheckpointFrames(context));
}

TEST(PyroCheckpointFiles, AnAbortedWriteLeavesNoFileBehind)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings s = settingsIn(dir);

    SparseTileField field = pyroMakeField(0.1, 1.);
    // Noise compresses badly, so the file outgrows the writer's abort polling interval and the
    // write stops partway rather than at the end.
    std::vector<SparseTileCoord> tiles;
    for (int z = 0; z < 16; ++z) {
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                tiles.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(tiles);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    std::uint32_t seed = 12345u;
    float* values = field.scalarData(density);
    for (std::size_t i = 0; i < tiles.size() * (std::size_t)kSparseTileVoxels; ++i) {
        seed = seed * 1664525u + 1013904223u;
        values[i] = (float)(seed >> 8) / 16777216.f;
    }
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(field, builder);
    const GeoDetail solved = builder.finish();

    int polls = 0;
    std::string error;
    EXPECT_EQ(PyroCheckpointWriteResult::eAborted, pyroWriteCheckpoint(s, 7, 0x1234abcdULL, solved, pyroCheckpointTiles(field), &error, [&polls]() {
                  ++polls;

                  return true;
              }));
    EXPECT_EQ(1, polls);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_FALSE(std::filesystem::exists(pyroCheckpointPath(s, 7)));
    EXPECT_TRUE(std::filesystem::is_empty(s.folder));

    EXPECT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(s, 7, 0x1234abcdULL, solved, pyroCheckpointTiles(field), &error, []() {
                  return false;
              }))
        << error;
    EXPECT_TRUE(std::filesystem::exists(pyroCheckpointPath(s, 7)));
}

TEST(PyroCheckpointFiles, AMissingFolderHasNoneOnDisk)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PyroCheckpointSettings s = settingsIn(dir);
    s.folder = dir.path().toStdString() + "/missing";
    EXPECT_EQ(std::string("None written yet; none on disk"), pyroCheckpointStatus(s, PyroCheckpointWritten(), 1));
    EXPECT_TRUE(pyroListCheckpoints(s, 1).empty());
}

TEST(PyroCheckpointFiles, TheStatusTellsMatchingFromStaleAndUnreadable)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings s = settingsIn(dir);
    const SparseTileField field = pyroMakeField(0.1, 1.);
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(field, builder);
    const GeoDetail solved = builder.finish();
    std::string error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(s, 5, 0x11ULL, solved, pyroCheckpointTiles(field), &error)) << error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(s, 10, 0x22ULL, solved, pyroCheckpointTiles(field), &error)) << error;
    {
        std::FILE* junk = std::fopen(pyroCheckpointPath(s, 15).c_str(), "wb");
        ASSERT_TRUE(junk != NULL);
        std::fputs("not a geometry file", junk);
        std::fclose(junk);
    }

    const std::vector<PyroCheckpointFile> files = pyroListCheckpoints(s, 0x11ULL);
    ASSERT_EQ(3u, files.size());
    EXPECT_EQ(5, files[0].frame);
    EXPECT_EQ(PyroCheckpointFileState::eMatching, files[0].state);
    EXPECT_GT(files[0].bytes, 0u);
    EXPECT_EQ(10, files[1].frame);
    EXPECT_EQ(PyroCheckpointFileState::eStale, files[1].state);
    EXPECT_EQ(15, files[2].frame);
    EXPECT_EQ(PyroCheckpointFileState::eUnreadable, files[2].state);
    EXPECT_FALSE(files[2].error.empty());

    PyroCheckpointWritten last;
    last.written = true;
    last.frame = 10;
    last.path = pyroCheckpointPath(s, 10);
    EXPECT_EQ("Last written: frame 10 \u2192 " + last.path + "; 3 on disk (frames 5, 10, 15); stale: frame 10; unreadable: frame 15",
              pyroCheckpointStatus(s, last, 0x11ULL));
    EXPECT_EQ("Last written: frame 10 \u2192 " + last.path + "; 3 on disk (frames 5, 10, 15); stale: frames 5, 10; unreadable: frame 15",
              pyroCheckpointStatus(s, last, 0x33ULL));

    ASSERT_TRUE(std::filesystem::remove(pyroCheckpointPath(s, 15)));
    EXPECT_EQ("Last written: frame 10 \u2192 " + last.path + "; 2 on disk (frames 5, 10); stale: frame 10", pyroCheckpointStatus(s, last, 0x11ULL));
    EXPECT_EQ("Last written: frame 10 \u2192 " + last.path + "; 2 on disk (frames 5, 10), stale: the solve changed since they were written",
              pyroCheckpointStatus(s, last, 0x33ULL));
    EXPECT_EQ(std::string("None written yet; 2 on disk (frames 5, 10); stale: frame 5"), pyroCheckpointStatus(s, PyroCheckpointWritten(), 0x22ULL));
}

TEST(PyroCheckpointFiles, AFileStampedWithoutTilesIsListedUnreadable)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings s = settingsIn(dir);
    {
        GeoDetailBuilder builder;
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointFormatAttr, eGeoStorageInt64 }).set<std::int64_t>(0, kPyroCheckpointFormat);
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointFrameAttr, eGeoStorageInt64 }).set<std::int64_t>(0, 5);
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointSolveHashAttr, eGeoStorageInt64 }).set<std::int64_t>(0, 0x11);
        geoFileWrite(builder.finish(), pyroCheckpointPath(s, 5));
    }

    const std::vector<PyroCheckpointFile> files = pyroListCheckpoints(s, 0x11ULL);
    ASSERT_EQ(1u, files.size());
    EXPECT_EQ(PyroCheckpointFileState::eUnreadable, files[0].state);
    EXPECT_NE(std::string::npos, files[0].error.find("is not a simulation checkpoint")) << files[0].error;
    PyroCheckpoint checkpoint;
    std::string error;
    EXPECT_FALSE(pyroReadCheckpoint(pyroCheckpointPath(s, 5), &checkpoint, &error));
}

TEST(PyroCheckpointFiles, AWrittenCheckpointReadsBackWithItsTilesAndHash)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings s = settingsIn(dir);

    SparseTileField field = pyroMakeField(0.1, 1.);
    // The last tile holds only the background, so only the stored tile list keeps it active.
    const std::vector<SparseTileCoord> tiles = { { 0, 0, 0 }, { 1, 0, 0 }, { 5, 5, 5 } };
    field.setActiveTiles(tiles);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    field.scalarData(density)[0] = 0.75f;
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(field, builder);
    const GeoDetail solved = builder.finish();

    std::string error;
    ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(s, 7, 0x1234abcdULL, solved, pyroCheckpointTiles(field), &error)) << error;
    EXPECT_TRUE(std::filesystem::exists(pyroCheckpointPath(s, 7)));
    EXPECT_EQ(std::vector<int>({ 7 }), pyroCheckpointFrames(s));

    PyroCheckpoint read;
    ASSERT_TRUE(pyroReadCheckpoint(pyroCheckpointPath(s, 7), &read, &error)) << error;
    EXPECT_EQ(7, read.frame);
    EXPECT_EQ(0x1234abcdULL, read.solveHash);
    ASSERT_TRUE(read.solved != nullptr);
    EXPECT_TRUE(read.solved->findAttribute(eGeoAttribClassDetail, kPyroCheckpointSolveHashAttr) == nullptr);
    EXPECT_EQ(tiles.size(), read.tiles.size());

    std::unique_ptr<PyroStepper> resumed = PyroSolver::stepperFrom(read.solved, 0.1, 1., &error, read.tiles);
    ASSERT_TRUE(resumed.get() != nullptr) << error;
    EXPECT_EQ(tiles.size(), resumed->field().tileCount());
    for (const SparseTileCoord& c : tiles) {
        EXPECT_TRUE(resumed->field().isTileActive(c)) << c.x << " " << c.y << " " << c.z;
    }
    const int resumedDensity = resumed->field().scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(resumedDensity, 0);
    const std::int32_t slot = resumed->field().topology().slotOf(SparseTileCoord { 0, 0, 0 });
    ASSERT_GE(slot, 0);
    EXPECT_FLOAT_EQ(0.75f, resumed->field().scalarData(resumedDensity)[(std::size_t)slot * kSparseTileVoxels]);

    const PyroCheckpointSearch other = pyroFindCheckpoint(s, 1, 10, 0x9999ULL);
    EXPECT_FALSE(other.found);
    EXPECT_EQ(std::vector<int>({ 7 }), other.mismatched);
    const PyroCheckpointSearch same = pyroFindCheckpoint(s, 1, 10, 0x1234abcdULL);
    EXPECT_TRUE(same.found);
    EXPECT_EQ(7, same.checkpoint.frame);
    EXPECT_FALSE(pyroFindCheckpoint(s, 1, 6, 0x1234abcdULL).found);
}

TEST(PyroCheckpointFiles, AnAbortedSearchReadsNoCheckpointAndStops)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const PyroCheckpointSettings s = settingsIn(dir);

    SparseTileField field = pyroMakeField(0.1, 1.);
    field.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 } });
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    field.scalarData(density)[0] = 0.5f;
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(field, builder);
    const GeoDetail solved = builder.finish();
    std::string error;
    for (const int frame : { 5, 10 }) {
        ASSERT_EQ(PyroCheckpointWriteResult::eWritten, pyroWriteCheckpoint(s, frame, 0x1234abcdULL, solved, pyroCheckpointTiles(field), &error)) << error;
    }

    PyroCheckpoint read;
    int readPolls = 0;
    EXPECT_FALSE(pyroReadCheckpoint(pyroCheckpointPath(s, 10), &read, &error, [&readPolls]() {
        ++readPolls;

        return readPolls > 1;
    }));
    EXPECT_EQ(2, readPolls) << "the read went on after the abort";
    EXPECT_TRUE(read.solved == nullptr);

    int searchPolls = 0;
    const PyroCheckpointSearch stopped = pyroFindCheckpoint(s, 1, 10, 0x1234abcdULL, [&searchPolls]() {
        ++searchPolls;

        return true;
    });
    EXPECT_TRUE(stopped.aborted);
    EXPECT_FALSE(stopped.found);
    EXPECT_TRUE(stopped.unreadable.empty());
    EXPECT_TRUE(stopped.mismatched.empty());
    EXPECT_EQ(1, searchPolls) << "the search read a checkpoint after the abort";

    const PyroCheckpointSearch whole = pyroFindCheckpoint(s, 1, 10, 0x1234abcdULL, []() {
        return false;
    });
    EXPECT_FALSE(whole.aborted);
    ASSERT_TRUE(whole.found);
    EXPECT_EQ(10, whole.checkpoint.frame);
}

class PyroCheckpointTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        pyrotest::registerPushMicrosolverOnce();
        BaseTest::SetUp();
    }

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

    // A fog sphere of radius 0.5 named density.
    NodePtr sphereVolume()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        if (!sphere || !volume) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, kVoxel);

        return volume;
    }

    // A sparse PyroSolver of voxel 0.2 sourcing a fog sphere, with a push microsolver in Forces
    // that reads the sphere as its side input.
    NodePtr smallSolver()
    {
        NodePtr volume = sphereVolume();
        NodePtr push = add(kPyroTestPushMicrosolverID);
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!volume || !push || !node) {
            return NodePtr();
        }
        setDouble(push, kPyroTestPushParamVelocity, 0.03);
        connectNodes(volume, push, pyrotest::kPushSideInput, true);
        connectNodes(volume, node, 0, true);
        connectNodes(push, node, kForcesInput, true);
        // The test microsolver's kernel is not in the application's GPU runtime.
        setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        setDouble(node, kPyroSolverParamVoxelSize, kVoxel);
        setChoice(node, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }

        return node;
    }

    static void expectCheckpointIgnoredNote(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_TRUE(message.contains(QString::fromUtf8("the checkpoint at frame 2 ("))) << message.toStdString();
        EXPECT_TRUE(message.contains(QString::fromUtf8("was saved by another simulation and is ignored"))) << message.toStdString();
        EXPECT_EQ((int)eMessageTypeInfo, type);
    }

    // Checkpoint Status lists the folder on a worker and is set through the main thread's events.
    static std::string statusOnceItHolds(const KnobStringPtr& status,
                                         const std::string& part)
    {
        for (int i = 0; (i < 1000) && (status->getValue().find(part) == std::string::npos); ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(10);
        }
        QCoreApplication::processEvents();

        return status->getValue();
    }

    static void saveCheckpointsTo(const NodePtr& node,
                                  const QTemporaryDir& dir,
                                  int trailLength,
                                  int interval = 2)
    {
        setBool(node, kPyroSolverParamSaveCheckpoints, true);
        KnobPathPtr folder = std::dynamic_pointer_cast<KnobPath>(node->getKnobByName(kPyroSolverParamCheckpointFolder));
        ASSERT_TRUE(folder != NULL);
        folder->setValue(dir.path().toStdString());
        setInt(node, kPyroSolverParamCheckpointInterval, interval);
        setInt(node, kPyroSolverParamCheckpointTrailLength, trailLength);
    }

    static std::shared_ptr<PyroSolver> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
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

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error,
                                          ViewIdx view = ViewIdx(0))
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 view,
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, view, true), detail, error);
    }

    SparseTileField solvedAt(const NodePtr& node,
                             double time,
                             ViewIdx view = ViewIdx(0))
    {
        GeoDetailConstPtr detail;
        std::string error;
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error, view)) << error;
        EXPECT_TRUE(detail != NULL);
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    static constexpr int kForcesInput = 2;
    static constexpr double kVoxel = 0.2;
    std::vector<NodePtr> _nodes;
};

TEST_F(PyroCheckpointTest, ColdCacheGoesOnFromTheNewestCheckpoint)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 2);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 6.);
    ASSERT_EQ(6u, pyro->getSolvedFrameCount());
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0004.ngeo"));
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0006.ngeo"));

    EXPECT_FALSE(pyro->getResumedFrame(nullptr));

    pyro->forgetSolvedFrames();
    EXPECT_EQ(0u, pyro->getSimCache().ramFrameCount());
    EXPECT_FALSE(pyro->getResidentFrame(nullptr));
    const SparseTileField resumed = solvedAt(node, 8.);
    EXPECT_EQ(8u, pyro->getSolvedFrameCount()) << "only frames 7 and 8 should be solved";
    int resumeFrame = 0;
    EXPECT_TRUE(pyro->getResumedFrame(&resumeFrame));
    EXPECT_EQ(6, resumeFrame);
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_TRUE(message.contains(QString::fromUtf8("Resumed from checkpoint frame 6 ("))) << message.toStdString();
        EXPECT_TRUE(message.contains(QString::fromUtf8("/pyro.v1.0006.ngeo); solving 7\u20268"))) << message.toStdString();
        EXPECT_EQ((int)eMessageTypeInfo, type);
    }
    pyro->forgetSolvedFrames();
    EXPECT_FALSE(pyro->getResumedFrame(nullptr));

    NodePtr reference = smallSolver();
    ASSERT_TRUE(reference != NULL);
    const SparseTileField whole = solvedAt(reference, 8.);
    EXPECT_EQ(8u, solver(reference)->getSolvedFrameCount());
    const int density = whole.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    ASSERT_GT(largestValue(whole.scalarData(density), whole.tileCount() * (std::size_t)kSparseTileVoxels), 0.);
    // The resumed frames differ from these if they miss the microsolver or its side input.
    ASSERT_GT(largestValue(whole.velocityData(1), whole.velocityTileCount() * (std::size_t)kSparseTileVoxels), 0.);
    expectSameFields(whole, resumed);
}

TEST_F(PyroCheckpointTest, EachViewWritesAndResumesFromCheckpointsOfItsOwn)
{
    getApp()->getProject()->createProjectViews(std::vector<std::string>(1, "Right"));
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string folder = dir.path().toStdString();
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 2);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);

    (void)solvedAt(node, 4., ViewIdx(0));
    (void)solvedAt(node, 4., ViewIdx(1));
    EXPECT_TRUE(std::filesystem::exists(folder + "/pyro.v1.0004.ngeo"));
    EXPECT_TRUE(std::filesystem::exists(folder + "/pyro.v1.view1.0004.ngeo"));
    EXPECT_EQ(4u, countFiles(folder, ".ngeo")) << "a view pruned or overwrote the other's checkpoints";

    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    const std::string right = statusOnceItHolds(status, "/pyro.v1.view1.0004.ngeo; 2 on disk (frames 2, 4)");
    EXPECT_NE(std::string::npos, right.find("/pyro.v1.view1.0004.ngeo; 2 on disk (frames 2, 4)")) << right;
    EXPECT_EQ(std::string::npos, right.find("stale")) << right;

    for (int v = 0; v < 2; ++v) {
        pyro->forgetSolvedFrames();
        const std::uint64_t solvedBefore = pyro->getSolvedFrameCount();
        (void)solvedAt(node, 5., ViewIdx(v));
        int resumeFrame = 0;
        EXPECT_TRUE(pyro->getResumedFrame(&resumeFrame)) << "view " << v;
        EXPECT_EQ(4, resumeFrame) << "view " << v;
        EXPECT_EQ(solvedBefore + 1, pyro->getSolvedFrameCount()) << "view " << v << " solved more than frame 5";
    }
}

TEST_F(PyroCheckpointTest, AMicrosolverEditMakesTheCheckpointsStale)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0002.ngeo"));

    NodePtr push = node->getInput(kForcesInput);
    ASSERT_TRUE(push != NULL);
    setDouble(push, kPyroTestPushParamVelocity, 0.06);
    (void)solvedAt(node, 4.);
    EXPECT_EQ(7u, pyro->getSolvedFrameCount()) << "the checkpoint at frame 2 was resumed from";
    expectCheckpointIgnoredNote(node);
}

TEST_F(PyroCheckpointTest, ACheckpointOfAnotherSimulationIsIgnored)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    ASSERT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0002.ngeo"));

    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    (void)solvedAt(node, 4.);
    EXPECT_EQ(7u, pyro->getSolvedFrameCount()) << "the checkpoint at frame 2 was resumed from";
    expectCheckpointIgnoredNote(node);
    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    // The solve started over and replaced frame 2's checkpoint with its own.
    const std::string text = statusOnceItHolds(status, "Last written: frame 4 ");
    EXPECT_NE(std::string::npos, text.find("/pyro.v1.0004.ngeo; 2 on disk (frames 2, 4)")) << text;
    EXPECT_EQ(std::string::npos, text.find("stale")) << text;
}

TEST_F(PyroCheckpointTest, TheStatusNamesTheLastCheckpointAndTheTrail)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    saveCheckpointsTo(node, dir, 2);
    EXPECT_EQ(std::string("None written yet; none on disk"), statusOnceItHolds(status, "None written yet; none on disk"));

    (void)solvedAt(node, 6.);
    const std::string written = statusOnceItHolds(status, "frame 6");
    EXPECT_EQ(0u, written.find("Last written: frame 6 \u2192 ")) << written;
    EXPECT_NE(std::string::npos, written.find("/pyro.v1.0006.ngeo; 2 on disk (frames 4, 6)")) << written;
    EXPECT_EQ(2u, countFiles(dir.path().toStdString(), ".ngeo"));

    setInt(node, kPyroSolverParamCheckpointVersion, 2);
    const std::string otherVersion = statusOnceItHolds(status, "none on disk");
    EXPECT_EQ(0u, otherVersion.find("Last written: frame 6 \u2192 ")) << otherVersion;
    EXPECT_NE(std::string::npos, otherVersion.find("/pyro.v1.0006.ngeo; none on disk")) << otherVersion;
}

TEST_F(PyroCheckpointTest, AMicrosolverEditListsEveryCheckpointStale)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    (void)solvedAt(node, 6.);
    PyroCheckpointSettings s = settingsIn(dir);
    s.trailLength = 0;
    const std::vector<PyroCheckpointFile> before = pyroListCheckpoints(s, pyro->currentCheckpointIdentity());
    ASSERT_EQ(3u, before.size());
    for (const PyroCheckpointFile& file : before) {
        EXPECT_EQ(PyroCheckpointFileState::eMatching, file.state) << file.path << " " << file.error;
    }
    const std::string matching = statusOnceItHolds(status, "Last written: frame 6 ");
    EXPECT_NE(std::string::npos, matching.find("/pyro.v1.0006.ngeo; 3 on disk (frames 2, 4, 6)")) << matching;
    EXPECT_EQ(std::string::npos, matching.find("stale")) << matching;

    NodePtr push = node->getInput(kForcesInput);
    ASSERT_TRUE(push != NULL);
    setDouble(push, kPyroTestPushParamVelocity, 0.06);
    // Below the first checkpoint frame, so the solve writes none to replace a stale one.
    (void)solvedAt(node, 1.);
    const std::vector<PyroCheckpointFile> after = pyroListCheckpoints(s, pyro->currentCheckpointIdentity());
    ASSERT_EQ(3u, after.size());
    for (const PyroCheckpointFile& file : after) {
        EXPECT_EQ(PyroCheckpointFileState::eStale, file.state) << file.path << " " << file.error;
    }
    const std::string stale = statusOnceItHolds(status, "stale");
    EXPECT_NE(std::string::npos, stale.find("/pyro.v1.0006.ngeo; 3 on disk (frames 2, 4, 6), stale: the solve changed since they were written")) << stale;
}

TEST_F(PyroCheckpointTest, BeforeAnyRenderTheStatusMatchesWhatTheSolverResumesFrom)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    (void)solvedAt(node, 4.);

    // A node made like the first stands in for the project reopened: it has rendered nothing.
    NodePtr reopened = smallSolver();
    ASSERT_TRUE(reopened != NULL);
    saveCheckpointsTo(reopened, dir, 0);
    const std::shared_ptr<PyroSolver> again = solver(reopened);
    ASSERT_TRUE(again != NULL);
    PyroCheckpointSettings s = settingsIn(dir);
    s.trailLength = 0;
    const std::vector<PyroCheckpointFile> listed = pyroListCheckpoints(s, again->currentCheckpointIdentity());
    ASSERT_EQ(2u, listed.size());
    for (const PyroCheckpointFile& file : listed) {
        EXPECT_EQ(PyroCheckpointFileState::eMatching, file.state) << file.path << " " << file.error;
    }
    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(reopened->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    EXPECT_EQ(std::string("None written yet; 2 on disk (frames 2, 4)"), statusOnceItHolds(status, "None written yet; 2 on disk (frames 2, 4)"));

    (void)solvedAt(reopened, 5.);
    EXPECT_EQ(1u, again->getSolvedFrameCount()) << "only frame 5 should be solved";
    int resumeFrame = 0;
    EXPECT_TRUE(again->getResumedFrame(&resumeFrame));
    EXPECT_EQ(4, resumeFrame);
    const std::vector<PyroCheckpointFile> after = pyroListCheckpoints(s, again->currentCheckpointIdentity());
    ASSERT_EQ(2u, after.size());
    for (const PyroCheckpointFile& file : after) {
        EXPECT_EQ(PyroCheckpointFileState::eMatching, file.state) << file.path << " " << file.error;
    }
}

TEST_F(PyroCheckpointTest, TrailLengthTwoKeepsTwoFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 2);
    (void)solvedAt(node, 6.);
    EXPECT_EQ(2u, countFiles(dir.path().toStdString(), ".ngeo"));
    EXPECT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0004.ngeo"));
    EXPECT_TRUE(std::filesystem::exists(dir.path().toStdString() + "/pyro.v1.0006.ngeo"));
}

TEST_F(PyroCheckpointTest, TrailLengthZeroKeepsEveryFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    (void)solvedAt(node, 6.);
    EXPECT_EQ(3u, countFiles(dir.path().toStdString(), ".ngeo"));
}

TEST_F(PyroCheckpointTest, CheckpointKnobsLeaveTheSolveHashAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    saveCheckpointsTo(node, dir, 4, 5);
    setInt(node, kPyroSolverParamCheckpointVersion, 2);
    (void)solvedAt(node, 3.);
    EXPECT_EQ(3u, pyro->getSolvedFrameCount()) << "a checkpoint knob started the simulation over";

    const char* labels[][2] = {
        { kPyroSolverParamSaveCheckpoints, "Save Checkpoints" },
        { kPyroSolverParamCheckpointBaseName, "Checkpoint Base Name" },
        { kPyroSolverParamCheckpointFolder, "Checkpoint Folder" },
        { kPyroSolverParamCheckpointVersion, "Checkpoint Version" },
        { kPyroSolverParamCheckpointTrailLength, "Checkpoint Trail Length" },
        { kPyroSolverParamCheckpointInterval, "Checkpoint Interval" },
        { kPyroSolverParamCheckpointStatus, "Checkpoint Status" },
    };
    for (const auto& pair : labels) {
        KnobIPtr knob = node->getKnobByName(pair[0]);
        ASSERT_TRUE(knob != NULL) << pair[0];
        EXPECT_EQ(std::string(pair[1]), knob->getLabel()) << pair[0];
        EXPECT_FALSE(knob->isRenderHashed()) << pair[0];
    }

    QCoreApplication::processEvents();
    KnobStringPtr status = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kPyroSolverParamCheckpointStatus));
    ASSERT_TRUE(status != NULL);
    EXPECT_FALSE(status->getIsPersistent());
    (void)status->setValue(std::string("edited"));
    (void)solvedAt(node, 3.);
    EXPECT_EQ(3u, pyro->getSolvedFrameCount()) << "Checkpoint Status started the simulation over";
}

TEST_F(PyroCheckpointTest, AResetHoldsAcrossAReopenWithoutLosingNewerCheckpoints)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr node = smallSolver();
    ASSERT_TRUE(node != NULL);
    saveCheckpointsTo(node, dir, 0);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    KnobIntPtr epoch = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kPyroSolverParamSimulationEpoch));
    ASSERT_TRUE(epoch != NULL);
    EXPECT_EQ(std::string("Simulation Epoch"), epoch->getLabel());
    EXPECT_TRUE(epoch->getIsSecret());
    EXPECT_TRUE(epoch->getIsPersistent());
    EXPECT_TRUE(epoch->isRenderHashed());
    EXPECT_EQ(0, epoch->getValue());

    (void)solvedAt(node, 3.);
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    pyro->resetSimulation();
    EXPECT_EQ(1, epoch->getValue());
    (void)solvedAt(node, 3.);
    EXPECT_EQ(6u, pyro->getSolvedFrameCount()) << "the checkpoint from before the reset was resumed from";

    // A node made like the saved one stands in for the project reopened: no state of the session
    // that reset it reaches it, only the saved knobs.
    NodePtr reopened = smallSolver();
    ASSERT_TRUE(reopened != NULL);
    saveCheckpointsTo(reopened, dir, 0);
    setInt(reopened, kPyroSolverParamSimulationEpoch, epoch->getValue());
    const std::shared_ptr<PyroSolver> again = solver(reopened);
    ASSERT_TRUE(again != NULL);
    (void)solvedAt(reopened, 4.);
    EXPECT_EQ(2u, again->getSolvedFrameCount()) << "the checkpoint written since the reset was not resumed from";
}
