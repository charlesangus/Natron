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

#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "Engine/Geo/GeoOpenVDB.h"

#include "BaseTest.h"
#include "GeoRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/VDBRead.h"
#include "Engine/Nodes/Geometry/VDBWrite.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

static_assert(VDBWrite::kNodeSpec.isWriter, "VDBWrite is a render target");
static_assert(VDBWrite::kNodeSpec.outputKind == eDataKindGeometry, "VDBWrite passes geometry through");

namespace {

openvdb::FloatGrid::Ptr
makeDensity()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    density->setName("gridOwnName");
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    density->setTransform(openvdb::math::Transform::createLinearTransform(0.5));
    density->insertMeta("artist", openvdb::StringMetadata("someone"));
    density->tree().setValue(openvdb::Coord(1, 2, 3), 0.3f);
    density->tree().setValue(openvdb::Coord(-4, 0, 7), 1.f);

    return density;
}

openvdb::FloatGrid::Ptr
makeSurface()
{
    geoInitializeOpenVDB();

    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.5f, 0.f, 0.f), 0.25f);
}

// A fog "density" then a level set "surface", as primitives 0 and 1.
GeoDetail
makeDetail()
{
    GeoDetailBuilder builder;
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(makeDensity()), "density");
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(makeSurface()), "surface");

    return builder.finish();
}

openvdb::GridPtrVec
readGrids(const std::string& path)
{
    openvdb::io::File file(path);
    file.open();
    openvdb::GridPtrVecPtr grids = file.getGrids();
    file.close();

    return grids ? *grids : openvdb::GridPtrVec();
}

std::vector<std::string>
gridNames(const openvdb::GridPtrVec& grids)
{
    std::vector<std::string> names;
    for (const openvdb::GridBase::Ptr& grid : grids) {
        names.push_back(grid->getName());
    }

    return names;
}

// Every voxel of either grid, active or not, holds the same value in both.
void
expectSameVoxels(const openvdb::FloatGrid& expected,
                 const openvdb::FloatGrid& actual)
{
    EXPECT_EQ(expected.activeVoxelCount(), actual.activeVoxelCount());
    EXPECT_EQ(expected.background(), actual.background());
    openvdb::FloatGrid::ConstAccessor a = actual.getConstAccessor();
    for (openvdb::FloatGrid::ValueOnCIter it = expected.cbeginValueOn(); it; ++it) {
        ASSERT_EQ(*it, a.getValue(it.getCoord())) << it.getCoord();
        ASSERT_TRUE(a.isValueOn(it.getCoord())) << it.getCoord();
    }
}

std::string
tmpPath(const QTemporaryDir& dir,
        const char* name)
{
    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

} // namespace

TEST(VDBWrite, WritesEveryGridWithItsNameClassTransformAndVoxels)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = tmpPath(dir, "out.vdb");
    const GeoDetail detail = makeDetail();

    std::string error;
    ASSERT_TRUE(VDBWrite::writeFile(detail, VDBWriteParams(), path, &error)) << error;

    const openvdb::GridPtrVec grids = readGrids(path);
    ASSERT_EQ((std::vector<std::string> { "density", "surface" }), gridNames(grids));

    const openvdb::FloatGrid::Ptr density = openvdb::gridPtrCast<openvdb::FloatGrid>(grids[0]);
    const openvdb::FloatGrid::Ptr surface = openvdb::gridPtrCast<openvdb::FloatGrid>(grids[1]);
    ASSERT_TRUE(density != nullptr);
    ASSERT_TRUE(surface != nullptr);
    EXPECT_EQ(openvdb::GRID_FOG_VOLUME, density->getGridClass());
    EXPECT_EQ(openvdb::GRID_LEVEL_SET, surface->getGridClass());
    EXPECT_TRUE(*density->transformPtr() == *makeDensity()->transformPtr());
    EXPECT_TRUE(*surface->transformPtr() == *makeSurface()->transformPtr());
    EXPECT_EQ(std::string("someone"), density->metaValue<std::string>("artist"));
    EXPECT_FALSE(density->saveFloatAsHalf());
    expectSameVoxels(*makeDensity(), *density);
    expectSameVoxels(*makeSurface(), *surface);

    GeoDetailBuilder readBack;
    ASSERT_TRUE(VDBRead::readFile(path, "*", readBack, &error)) << error;
    const GeoDetail read = readBack.finish();
    ASSERT_EQ(GeoIndex(2), read.primitiveCount());
    EXPECT_EQ(std::string("density"), std::string(geoVDBName(read, GeoOffset(0))));
    EXPECT_EQ(std::string("surface"), std::string(geoVDBName(read, GeoOffset(1))));
}

TEST(VDBWrite, KeepsEveryGridOfASharedName)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoDetailBuilder builder;
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(makeDensity()), "density");
    geoAppendVDB(builder, GeoVDBGridBaseConstPtr(makeSurface()), "density");
    const std::string path = tmpPath(dir, "dup.vdb");

    std::string error;
    ASSERT_TRUE(VDBWrite::writeFile(builder.finish(), VDBWriteParams(), path, &error)) << error;
    const openvdb::GridPtrVec grids = readGrids(path);
    ASSERT_EQ((std::vector<std::string> { "density", "density" }), gridNames(grids));
    EXPECT_EQ(openvdb::GRID_FOG_VOLUME, grids[0]->getGridClass());
    EXPECT_EQ(openvdb::GRID_LEVEL_SET, grids[1]->getGridClass());
}

TEST(VDBWrite, SaveFloatAsHalfStoresHalfPrecision)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoDetail detail = makeDetail();
    VDBWriteParams params;
    params.group = "@name==density";
    params.saveFloatAsHalf = true;
    const std::string path = tmpPath(dir, "half.vdb");

    std::string error;
    ASSERT_TRUE(VDBWrite::writeFile(detail, params, path, &error)) << error;
    const openvdb::GridPtrVec grids = readGrids(path);
    ASSERT_EQ(std::size_t(1), grids.size());
    const openvdb::FloatGrid::Ptr density = openvdb::gridPtrCast<openvdb::FloatGrid>(grids[0]);
    ASSERT_TRUE(density != nullptr);
    EXPECT_TRUE(density->saveFloatAsHalf());
    const float value = density->tree().getValue(openvdb::Coord(1, 2, 3));
    EXPECT_NE(0.3f, value);
    EXPECT_EQ(float(openvdb::math::half(0.3f)), value);
}

TEST(VDBWrite, EveryCompressionReadsBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoDetail detail = makeDetail();
    const VDBWriteCompressionEnum compressions[] = { eVDBWriteCompressionNone, eVDBWriteCompressionZip, eVDBWriteCompressionBlosc };
    for (VDBWriteCompressionEnum compression : compressions) {
        VDBWriteParams params;
        params.compression = compression;
        const std::string path = tmpPath(dir, "c.vdb");
        std::string error;
        ASSERT_TRUE(VDBWrite::writeFile(detail, params, path, &error)) << compression << ": " << error;
        const openvdb::GridPtrVec grids = readGrids(path);
        ASSERT_EQ(std::size_t(2), grids.size()) << compression;
        expectSameVoxels(*makeSurface(), *openvdb::gridPtrCast<openvdb::FloatGrid>(grids[1]));
    }
}

TEST(VDBWrite, TheGroupChoosesThePrimitives)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const GeoDetail detail = makeDetail();
    const std::string path = tmpPath(dir, "group.vdb");
    std::string error;

    VDBWriteParams byName;
    byName.group = "@name==surface";
    ASSERT_TRUE(VDBWrite::writeFile(detail, byName, path, &error)) << error;
    EXPECT_EQ((std::vector<std::string> { "surface" }), gridNames(readGrids(path)));

    VDBWriteParams byNumber;
    byNumber.group = "0";
    byNumber.groupType = eGeoSelectionClassPrimitives;
    ASSERT_TRUE(VDBWrite::writeFile(detail, byNumber, path, &error)) << error;
    EXPECT_EQ((std::vector<std::string> { "density" }), gridNames(readGrids(path)));

    VDBWriteParams none;
    none.group = "@name==missing";
    error.clear();
    EXPECT_FALSE(VDBWrite::writeFile(detail, none, path, &error));
    EXPECT_NE(std::string::npos, error.find("group selects no VDB")) << error;
}

TEST(VDBWrite, Errors)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string error;

    EXPECT_FALSE(VDBWrite::writeFile(GeoDetailBuilder().finish(), VDBWriteParams(), tmpPath(dir, "empty.vdb"), &error));
    EXPECT_NE(std::string::npos, error.find("no VDB primitive")) << error;
    EXPECT_FALSE(QFile::exists(QString::fromStdString(tmpPath(dir, "empty.vdb"))));

    // A directory under a regular file can never be created.
    QFile blocker(QString::fromStdString(tmpPath(dir, "blocker")));
    ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    const std::string unwritable = tmpPath(dir, "blocker/out.vdb");
    error.clear();
    EXPECT_FALSE(VDBWrite::writeFile(makeDetail(), VDBWriteParams(), unwritable, &error));
    EXPECT_NE(std::string::npos, error.find(unwritable)) << error;
}

class VDBWriteNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_tmp.isValid());

        const std::string fixture = path("in.vdb");
        openvdb::GridPtrVec grids { makeSurface() };
        grids[0]->setName("surface");
        openvdb::io::File file(fixture);
        file.write(grids);
        file.close();

        _reader = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBREAD));
        ASSERT_TRUE(_reader != NULL);
        KnobFilePtr readerFile = std::dynamic_pointer_cast<KnobFile>(_reader->getKnobByName(kVDBReadParamFile));
        ASSERT_TRUE(readerFile != NULL);
        readerFile->setValue(fixture);

        _writer = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBWRITE));
        ASSERT_TRUE(_writer != NULL);
        connectNodes(_reader, _writer, 0, true);
        KnobChoicePtr frameRange = std::dynamic_pointer_cast<KnobChoice>(_writer->getKnobByName(kVDBWriteParamFrameRange));
        ASSERT_TRUE(frameRange != NULL);
        frameRange->setValue((int)VDBWrite::eFrameRangeManual);
        setInt(kVDBWriteParamFirstFrame, 1);
        setInt(kVDBWriteParamLastFrame, 2);
    }

    virtual void TearDown() OVERRIDE
    {
        NodePtr* nodes[] = { &_writer, &_reader };
        for (NodePtr* node : nodes) {
            if (*node) {
                appPTR->removeAllCacheEntriesForHolder(node->get(), true);
                (*node)->destroyNode(false, false);
                node->reset();
            }
        }
        BaseTest::TearDown();
    }

    std::string path(const char* name) const
    {
        return _tmp.filePath(QString::fromUtf8(name)).toStdString();
    }

    void setInt(const char* name,
                int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(_writer->getKnobByName(name));
        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    void setFile(const std::string& value)
    {
        KnobOutputFilePtr knob = std::dynamic_pointer_cast<KnobOutputFile>(_writer->getKnobByName(kVDBWriteParamFile));
        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    void render(int first,
                int last,
                bool runQueuedSlots = true)
    {
        std::list<AppInstance::RenderWork> works;
        OutputEffectInstance* writer = dynamic_cast<OutputEffectInstance*>(_writer->getEffectInstance().get());
        ASSERT_TRUE(writer != NULL);
        works.push_back(AppInstance::RenderWork(writer, first, last, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
        if (runQueuedSlots) {
            QCoreApplication::processEvents();
        }
    }

    U64 hashAt(const NodePtr& node,
               double time)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false /*byPassCache*/), &detail, &error))
            << error;

        return detail ? detail->contentHash() : 0;
    }

    QTemporaryDir _tmp;
    NodePtr _reader;
    NodePtr _writer;
};

TEST_F(VDBWriteNodeTest, RenderingWritesOneFilePerFrame)
{
    setFile(path("hash/vol.####.vdb"));
    render(1, 2);
    EXPECT_EQ((std::vector<std::string> { "surface" }), gridNames(readGrids(path("hash/vol.0001.vdb"))));
    EXPECT_EQ((std::vector<std::string> { "surface" }), gridNames(readGrids(path("hash/vol.0002.vdb"))));
    EXPECT_FALSE(QFile::exists(QString::fromStdString(path("hash/vol.0003.vdb"))));

    setFile(path("printf/vol.%03d.vdb"));
    render(2, 2);
    EXPECT_TRUE(QFile::exists(QString::fromStdString(path("printf/vol.002.vdb"))));
}

TEST_F(VDBWriteNodeTest, EvaluatingPassesTheInputThroughAndWritesNothing)
{
    setFile(path("cook/vol.####.vdb"));
    EXPECT_EQ(hashAt(_reader, 1.), hashAt(_writer, 1.));
    EXPECT_FALSE(QFile::exists(QString::fromStdString(path("cook/vol.0001.vdb"))));
}

TEST_F(VDBWriteNodeTest, ARangeWithoutAFrameNumberFails)
{
    setFile(path("single.vdb"));
    render(1, 2);
    EXPECT_FALSE(QFile::exists(QString::fromStdString(path("single.vdb"))));
    QString message;
    int type = 0;
    _writer->getPersistentMessage(&message, &type, false);
    EXPECT_NE(-1, message.indexOf(QString::fromUtf8("no frame number"))) << message.toStdString();
}

// A script that renders again at once leaves the slots the first render queued until later: the
// first render's success must not erase the second one's failure.
TEST_F(VDBWriteNodeTest, AnEarlierSuccessKeepsTheNextFailureShown)
{
    setFile(path("single.vdb"));
    render(2, 2, false);
    ASSERT_TRUE(QFile::exists(QString::fromStdString(path("single.vdb"))));
    render(1, 2, false);
    QCoreApplication::processEvents();
    QString message;
    int type = 0;
    _writer->getPersistentMessage(&message, &type, false);
    EXPECT_NE(-1, message.indexOf(QString::fromUtf8("no frame number"))) << message.toStdString();
}

TEST_F(VDBWriteNodeTest, AnInputThatFailsToEvaluateShowsOnTheWriter)
{
    KnobFilePtr readerFile = std::dynamic_pointer_cast<KnobFile>(_reader->getKnobByName(kVDBReadParamFile));
    ASSERT_TRUE(readerFile != NULL);
    readerFile->setValue(path("missing.vdb"));
    setFile(path("failed/vol.####.vdb"));
    render(1, 1);
    EXPECT_FALSE(QFile::exists(QString::fromStdString(path("failed/vol.0001.vdb"))));
    QString message;
    int type = 0;
    _writer->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeError, type) << message.toStdString();
}

// A solver walk cancelled from the progress panel aborts the frame being written rather than the
// render; the writer must take it as the cancel it is, not as a failure of its own.
TEST_F(VDBWriteNodeTest, AnInputThatAbortsItsFrameLeavesTheWriterQuiet)
{
    geoRenderTestTriangleRenderCount() = 0;
    NodePtr triangle = createNode(QString::fromUtf8(kTestPluginIDGeoRenderTriangle));
    ASSERT_TRUE(triangle != NULL);
    disconnectNodes(_reader, _writer, true);
    connectNodes(triangle, _writer, 0, true);
    const NodeWPtr weak = triangle;
    geoRenderTestTriangleHook() = [weak]() {
        const NodePtr node = weak.lock();
        bool userInteraction = false;
        AbortableRenderInfoPtr abortInfo;
        EffectInstancePtr treeRoot;
        if (node && node->getEffectInstance()->getAbortState(&userInteraction, &abortInfo, &treeRoot) && abortInfo) {
            abortInfo->setAborted();
        }
    };
    setFile(path("cancelled/vol.####.vdb"));
    render(1, 1);
    geoRenderTestTriangleHook() = std::function<void()>();

    EXPECT_GE(geoRenderTestTriangleRenderCount().load(), 1);
    EXPECT_FALSE(QFile::exists(QString::fromStdString(path("cancelled/vol.0001.vdb"))));
    QString message;
    int type = 0;
    _writer->getPersistentMessage(&message, &type, false);
    EXPECT_NE((int)eMessageTypeError, type) << message.toStdString();

    appPTR->removeAllCacheEntriesForHolder(triangle.get(), true);
    triangle->destroyNode(false, false);
}
