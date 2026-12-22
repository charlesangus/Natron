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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LevelSetDisplay.h"
#include "Engine/Nodes/Scene/LevelSetFields.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDVolume.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/tokens.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

openvdb::FloatGrid::Ptr
sphere(float radius)
{
    geoInitializeOpenVDB();

    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(radius, openvdb::Vec3f(0.f, 0.f, 0.f), 0.25f);
}

openvdb::FloatGrid::Ptr
fogCube()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(0.25));
    grid->tree().fill(openvdb::CoordBBox(openvdb::Coord(-2), openvdb::Coord(1)), 1.f, true);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);

    return grid;
}

std::string
writeGrid(const QTemporaryDir& dir,
          const char* file,
          const openvdb::GridBase& grid,
          const char* name)
{
    const std::string path = dir.filePath(QString::fromUtf8(file)).toStdString();
    std::string error;
    EXPECT_TRUE(geoWriteVDBFile(grid, name, path, &error)) << error;

    return path;
}

UsdVolOpenVDBAsset
defineField(const UsdStageRefPtr& stage,
            const UsdVolVolume& volume,
            const char* name,
            const TfToken& fieldClass)
{
    const UsdVolOpenVDBAsset asset = UsdVolOpenVDBAsset::Define(stage, volume.GetPath().AppendChild(TfToken(name)));
    asset.CreateFieldNameAttr().Set(TfToken(name));
    asset.CreateFieldClassAttr().Set(fieldClass);
    volume.CreateFieldRelationship(TfToken(name), asset.GetPath());

    return asset;
}

UsdVolVolume
defineVolume(const UsdStageRefPtr& stage,
             const char* path,
             const char* name,
             const TfToken& fieldClass,
             const std::string& file)
{
    const UsdVolVolume volume = UsdVolVolume::Define(stage, SdfPath(path));
    defineField(stage, volume, name, fieldClass).CreateFilePathAttr().Set(SdfAssetPath(file));

    return volume;
}

// Edits until nothing waits on a read or a mesh.
bool
settle(LevelSetDisplay& display,
       const UsdStageRefPtr& stage,
       const SdfLayerHandle& layer)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 60000) {
        display.prepare(stage, layer);
        display.edit(stage, layer);
        if ((display.getPendingCount() == 0) && display.isIdle()) {
            return true;
        }
        QThread::msleep(5);
    }

    return false;
}

// The largest distance of the mesh's points from the origin.
double
meshRadius(const UsdPrim& prim)
{
    VtVec3fArray points;
    EXPECT_TRUE(prim.GetAttribute(TfToken("points")).Get(&points));
    double radius = 0.;
    for (const GfVec3f& p : points) {
        radius = std::max(radius, double(p.GetLength()));
    }

    return radius;
}

// The middle of the box around the mesh's points.
GfVec3d
meshCentre(const UsdPrim& prim)
{
    VtVec3fArray points;
    EXPECT_TRUE(prim.GetAttribute(TfToken("points")).Get(&points));
    GfRange3d box;
    for (const GfVec3f& p : points) {
        box.UnionWith(GfVec3d(p));
    }

    return box.IsEmpty() ? GfVec3d(0.) : box.GetMidpoint();
}

bool
waitUntil(const std::function<bool()>& done,
          int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > milliseconds) {
            return false;
        }
        QThread::msleep(2);
    }

    return true;
}

} // namespace

TEST(LevelSetFieldsTest, LevelSetFieldResolvesToItsGrid)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineVolume(stage, "/sphere", "surface", UsdVolTokens->levelSet, file);

    LevelSetFields::Volume volume;
    ASSERT_TRUE(LevelSetFields::collectVolume(stage->GetPrimAtPath(SdfPath("/sphere")), UsdTimeCode(1.), &volume));
    ASSERT_EQ(1u, volume.fields.size());
    EXPECT_EQ(file, volume.fields[0].file);
    EXPECT_EQ(std::string("surface"), volume.fields[0].gridName);
    EXPECT_EQ(SdfPath("/sphere/surface"), volume.fields[0].path);
    EXPECT_FALSE(volume.timeVarying);

    GeoVDBGridBaseConstPtr grid;
    std::string error;
    ASSERT_TRUE(LevelSetFields::readGrid(volume.fields[0], &grid, &error)) << error;
    ASSERT_TRUE(bool(grid));
    EXPECT_TRUE(geoVDBDisplaysAsSurface(*grid));

    LevelSetGridLoader loader;
    EXPECT_FALSE(bool(loader.find(volume.fields[0])));
    loader.request(volume.fields);
    QElapsedTimer timer;
    timer.start();
    while (!loader.isIdle() && (timer.elapsed() < 30000)) {
        QThread::msleep(2);
    }
    bool failed = true;
    const GeoVDBGridConstPtr loaded = loader.find(volume.fields[0], &failed);
    EXPECT_FALSE(failed);
    ASSERT_TRUE(bool(loaded));
    EXPECT_NE(0u, loaded->contentHash());
    EXPECT_EQ(1u, loader.getReadCount());
    loader.request(volume.fields);
    EXPECT_TRUE(loader.isIdle());
    EXPECT_EQ(1u, loader.getReadCount());
}

TEST(LevelSetFieldsTest, FogFieldsAreSkipped)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string fog = writeGrid(dir, "fog.vdb", *fogCube(), "density");
    const std::string surface = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineVolume(stage, "/fog", "density", UsdVolTokens->fogVolume, fog);
    const UsdVolVolume mixed = defineVolume(stage, "/mixed", "surface", UsdVolTokens->levelSet, surface);
    defineField(stage, mixed, "density", UsdVolTokens->fogVolume).CreateFilePathAttr().Set(SdfAssetPath(fog));
    defineVolume(stage, "/mislabelled", "density", UsdVolTokens->levelSet, fog);

    LevelSetFields::Volume volume;
    EXPECT_FALSE(LevelSetFields::collectVolume(stage->GetPrimAtPath(SdfPath("/fog")), UsdTimeCode(1.), &volume));
    EXPECT_TRUE(volume.fields.empty());
    EXPECT_FALSE(LevelSetFields::collectVolume(stage->GetPrimAtPath(SdfPath("/mixed")), UsdTimeCode(1.), &volume));

    // A field that claims to be a level set but holds a fog grid is not drawn as a surface.
    ASSERT_TRUE(LevelSetFields::collectVolume(stage->GetPrimAtPath(SdfPath("/mislabelled")), UsdTimeCode(1.), &volume));
    ASSERT_EQ(1u, volume.fields.size());
    GeoVDBGridBaseConstPtr grid;
    std::string error;
    EXPECT_FALSE(LevelSetFields::readGrid(volume.fields[0], &grid, &error));
    EXPECT_FALSE(bool(grid));
    EXPECT_FALSE(error.empty());
}

TEST(LevelSetFieldsTest, SequenceResolvesAFilePerFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string first = writeGrid(dir, "sphere.0001.vdb", *sphere(1.f), "surface");
    const std::string second = writeGrid(dir, "sphere.0002.vdb", *sphere(2.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdVolVolume volume = UsdVolVolume::Define(stage, SdfPath("/sequence"));
    const UsdAttribute filePath = defineField(stage, volume, "surface", UsdVolTokens->levelSet).CreateFilePathAttr();
    filePath.Set(SdfAssetPath(first), UsdTimeCode(1.));
    filePath.Set(SdfAssetPath(second), UsdTimeCode(2.));

    LevelSetFields::Volume atFirst;
    LevelSetFields::Volume atSecond;
    ASSERT_TRUE(LevelSetFields::collectVolume(volume.GetPrim(), UsdTimeCode(1.), &atFirst));
    ASSERT_TRUE(LevelSetFields::collectVolume(volume.GetPrim(), UsdTimeCode(2.), &atSecond));
    ASSERT_EQ(1u, atFirst.fields.size());
    ASSERT_EQ(1u, atSecond.fields.size());
    EXPECT_EQ(first, atFirst.fields[0].file);
    EXPECT_EQ(second, atSecond.fields[0].file);
    EXPECT_TRUE(atFirst.timeVarying);
    EXPECT_TRUE(atSecond.timeVarying);
}

TEST(LevelSetDisplayTest, FollowsTheFrameOfASequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string first = writeGrid(dir, "sphere.0001.vdb", *sphere(1.f), "surface");
    const std::string second = writeGrid(dir, "sphere.0002.vdb", *sphere(2.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdVolVolume volume = UsdVolVolume::Define(stage, SdfPath("/sequence"));
    const UsdAttribute filePath = defineField(stage, volume, "surface", UsdVolTokens->levelSet).CreateFilePathAttr();
    filePath.Set(SdfAssetPath(first), UsdTimeCode(1.));
    filePath.Set(SdfAssetPath(second), UsdTimeCode(2.));

    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    EXPECT_FALSE(display.setTimeCode(1.));
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(1, display.getSurfaceCount());
    EXPECT_FALSE(display.hasPendingEdits());
    const UsdPrim prim = stage->GetPrimAtPath(SdfPath("/sequence"));
    EXPECT_EQ(TfToken("Mesh"), prim.GetTypeName());
    EXPECT_NEAR(1., meshRadius(prim), 0.3);

    EXPECT_TRUE(display.setTimeCode(2.));
    EXPECT_TRUE(display.hasPendingEdits());
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(1, display.getSurfaceCount());
    EXPECT_NEAR(2., meshRadius(stage->GetPrimAtPath(SdfPath("/sequence"))), 0.3);
    EXPECT_FALSE(display.setTimeCode(2.));
}

TEST(LevelSetDisplayTest, VolumeTurnedFogLosesItsMesh)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineVolume(stage, "/sphere", "surface", UsdVolTokens->levelSet, file);

    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(TfToken("Mesh"), stage->GetPrimAtPath(SdfPath("/sphere")).GetTypeName());

    UsdVolOpenVDBAsset(stage->GetPrimAtPath(SdfPath("/sphere/surface"))).GetFieldClassAttr().Set(UsdVolTokens->fogVolume);
    EXPECT_TRUE(display.hasPendingEdits());
    EXPECT_TRUE(display.edit(stage, layer));
    EXPECT_EQ(0, display.getSurfaceCount());
    EXPECT_EQ(TfToken("Volume"), stage->GetPrimAtPath(SdfPath("/sphere")).GetTypeName());
    EXPECT_FALSE(bool(layer->GetPrimAtPath(SdfPath("/sphere"))));
}

TEST(LevelSetFieldsTest, FindAndRequestNeverStatTheFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    LevelSetFields::Field field;
    field.path = SdfPath("/sphere/surface");
    field.file = writeGrid(dir, "unstamped.vdb", *sphere(1.f), "surface");
    field.gridName = "surface";

    std::mutex mutex;
    std::condition_variable released;
    bool release = false;
    LevelSetGridLoader loader;
    loader.setStartHook([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        released.wait_for(lock, std::chrono::seconds(30), [&release]() { return release; });
    });
    const std::uint64_t accesses = FileStampRegistry::instance().diskAccessCount();
    bool failed = true;
    EXPECT_FALSE(bool(loader.find(field, &failed)));
    EXPECT_FALSE(failed);
    loader.request(std::vector<LevelSetFields::Field>(1, field));
    EXPECT_EQ(accesses, FileStampRegistry::instance().diskAccessCount());
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    released.notify_all();
    ASSERT_TRUE(waitUntil([&loader]() { return loader.isIdle(); }, 30000));
    EXPECT_TRUE(bool(loader.find(field, &failed)));
    EXPECT_FALSE(failed);
}

TEST(LevelSetFieldsTest, FileReplacedSinceItsStampIsNotRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    LevelSetFields::Field field;
    field.path = SdfPath("/sphere/surface");
    field.file = writeGrid(dir, "replaced.vdb", *sphere(1.f), "surface");
    field.gridName = "surface";
    FileStampRegistry::instance().stamp(field.file);
    {
        // Another size, so the identity differs whatever the clock's resolution.
        std::ofstream append(field.file, std::ios::binary | std::ios::app);
        append << "replaced";
    }

    LevelSetGridLoader loader;
    loader.request(std::vector<LevelSetFields::Field>(1, field));
    ASSERT_TRUE(waitUntil([&loader]() { return loader.isIdle(); }, 30000));
    bool failed = false;
    std::string error;
    EXPECT_FALSE(bool(loader.find(field, &failed, &error)));
    EXPECT_TRUE(failed);
    EXPECT_EQ(FileStampRegistry::changedOnDiskMessage(field.file), error);
    FileStampRegistry::instance().invalidate(field.file);
}

TEST(LevelSetFieldsTest, StoppedReadDoesNotHoldUpTheNext)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    LevelSetFields::Field slow;
    slow.path = SdfPath("/slow/surface");
    slow.file = writeGrid(dir, "slow.vdb", *sphere(1.f), "surface");
    slow.gridName = "surface";
    LevelSetFields::Field next = slow;
    next.path = SdfPath("/next/surface");
    next.file = writeGrid(dir, "next.vdb", *sphere(2.f), "surface");

    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool release = false;
    {
        LevelSetGridLoader loader;
        loader.setReadHook([&](const LevelSetFields::Field& field) {
            if (field.file != slow.file) {
                return;
            }
            std::unique_lock<std::mutex> lock(mutex);
            entered = true;
            changed.notify_all();
            changed.wait_for(lock, std::chrono::seconds(30), [&release]() { return release; });
        });
        loader.request(std::vector<LevelSetFields::Field>(1, slow));
        {
            std::unique_lock<std::mutex> lock(mutex);
            ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(30), [&entered]() { return entered; }));
        }
        loader.request(std::vector<LevelSetFields::Field>(1, next));
        const bool landed = waitUntil([&loader, &next]() { return bool(loader.find(next)); }, 20000);
        bool stillBlocked = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stillBlocked = !release;
            release = true;
        }
        changed.notify_all();
        EXPECT_TRUE(landed);
        EXPECT_TRUE(stillBlocked);
        ASSERT_TRUE(waitUntil([&loader]() { return loader.isIdle(); }, 30000));
        bool failed = true;
        EXPECT_FALSE(bool(loader.find(slow, &failed)));
        EXPECT_FALSE(failed);
    }
}

TEST(LevelSetDisplayTest, MeshFollowsTheFieldTransform)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();

    // A field below its volume, moved within it.
    const UsdVolVolume moved = UsdVolVolume::Define(stage, SdfPath("/moved"));
    UsdGeomXformable(moved.GetPrim()).AddTranslateOp().Set(GfVec3d(10., 0., 0.));
    const UsdVolOpenVDBAsset own = defineField(stage, moved, "surface", UsdVolTokens->levelSet);
    own.CreateFilePathAttr().Set(SdfAssetPath(file));
    UsdGeomXformable(own.GetPrim()).AddTranslateOp().Set(GfVec3d(5., 0., 0.));

    // One field elsewhere in the scene, shared by two volumes placed apart.
    const UsdGeomXform fields = UsdGeomXform::Define(stage, SdfPath("/fields"));
    fields.AddTranslateOp().Set(GfVec3d(0., 3., 0.));
    const UsdVolOpenVDBAsset shared = UsdVolOpenVDBAsset::Define(stage, SdfPath("/fields/surface"));
    shared.CreateFieldNameAttr().Set(TfToken("surface"));
    shared.CreateFieldClassAttr().Set(UsdVolTokens->levelSet);
    shared.CreateFilePathAttr().Set(SdfAssetPath(file));
    const UsdVolVolume first = UsdVolVolume::Define(stage, SdfPath("/first"));
    first.CreateFieldRelationship(TfToken("surface"), shared.GetPath());
    UsdGeomXformable(first.GetPrim()).AddTranslateOp().Set(GfVec3d(1., 0., 0.));
    const UsdVolVolume second = UsdVolVolume::Define(stage, SdfPath("/second"));
    second.CreateFieldRelationship(TfToken("surface"), shared.GetPath());

    // A field whose parent moves over time.
    const UsdGeomXform animated = UsdGeomXform::Define(stage, SdfPath("/animated"));
    const UsdGeomXformOp animatedOp = animated.AddTranslateOp();
    animatedOp.Set(GfVec3d(0., 0., 0.), UsdTimeCode(1.));
    animatedOp.Set(GfVec3d(0., 0., 4.), UsdTimeCode(2.));
    const UsdVolOpenVDBAsset moving = UsdVolOpenVDBAsset::Define(stage, SdfPath("/animated/surface"));
    moving.CreateFieldNameAttr().Set(TfToken("surface"));
    moving.CreateFieldClassAttr().Set(UsdVolTokens->levelSet);
    moving.CreateFilePathAttr().Set(SdfAssetPath(file));
    const UsdVolVolume follower = UsdVolVolume::Define(stage, SdfPath("/follower"));
    follower.CreateFieldRelationship(TfToken("surface"), moving.GetPath());

    LevelSetFields::Volume volume;
    ASSERT_TRUE(LevelSetFields::collectVolume(moved.GetPrim(), UsdTimeCode(1.), &volume));
    EXPECT_FALSE(volume.timeVarying);
    ASSERT_TRUE(LevelSetFields::collectVolume(follower.GetPrim(), UsdTimeCode(1.), &volume));
    EXPECT_TRUE(volume.timeVarying);

    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    display.setTimeCode(1.);
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(4, display.getSurfaceCount());
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/moved"))), GfVec3d(5., 0., 0.), 0.1));
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/first"))), GfVec3d(-1., 3., 0.), 0.1));
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/second"))), GfVec3d(0., 3., 0.), 0.1));
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/follower"))), GfVec3d(0., 0., 0.), 0.1));
    const U64 reads = display.loader().getReadCount();
    EXPECT_EQ(1u, display.mesher().getLandedCount());

    EXPECT_TRUE(display.setTimeCode(2.));
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/follower"))), GfVec3d(0., 0., 4.), 0.1));
    EXPECT_TRUE(GfIsClose(meshCentre(stage->GetPrimAtPath(SdfPath("/moved"))), GfVec3d(5., 0., 0.), 0.1));
    EXPECT_EQ(reads, display.loader().getReadCount());
}

TEST(LevelSetDisplayTest, VolumesAreFoundByPrepareNotEdit)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineVolume(stage, "/sphere", "surface", UsdVolTokens->levelSet, file);

    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    EXPECT_FALSE(display.edit(stage, layer));
    EXPECT_EQ(0, display.getSurfaceCount());
    EXPECT_TRUE(display.hasPendingEdits());
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(1, display.getSurfaceCount());

    defineVolume(stage, "/added", "surface", UsdVolTokens->levelSet, file);
    EXPECT_TRUE(display.hasPendingEdits());
    display.edit(stage, layer);
    EXPECT_EQ(TfToken("Volume"), stage->GetPrimAtPath(SdfPath("/added")).GetTypeName());
    display.prepare(stage, layer);
    EXPECT_TRUE(display.hasPendingEdits());
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(2, display.getSurfaceCount());
    EXPECT_EQ(TfToken("Mesh"), stage->GetPrimAtPath(SdfPath("/added")).GetTypeName());
}

TEST(LevelSetDisplayTest, PrimsAddedWithoutVolumesOweNoEdit)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    stage->DefinePrim(SdfPath("/geometry"), TfToken("Xform"));
    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    display.prepare(stage, layer);
    EXPECT_TRUE(display.hasPendingEdits());
    EXPECT_FALSE(display.edit(stage, layer));
    EXPECT_FALSE(display.hasPendingEdits());

    // As a 3D view's own guides are authored, in the same sync, just before the display edits.
    stage->DefinePrim(SdfPath("/guides/points"), TfToken("Points"));
    EXPECT_TRUE(display.hasPendingEdits());
    EXPECT_FALSE(display.edit(stage, layer));
    EXPECT_FALSE(display.hasPendingEdits());
    display.prepare(stage, layer);
    EXPECT_FALSE(display.hasPendingEdits());
    EXPECT_EQ(0, display.getSurfaceCount());
}

TEST(LevelSetDisplayTest, RefusedLayerKeepsWhatWasAuthored)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineVolume(stage, "/sphere", "surface", UsdVolTokens->levelSet, file);

    LevelSetDisplay display;
    const SdfLayerHandle layer = stage->GetSessionLayer();
    ASSERT_TRUE(settle(display, stage, layer));
    const SdfLayerRefPtr loose = SdfLayer::CreateAnonymous("not-composed");
    display.prepare(stage, loose);
    EXPECT_FALSE(display.edit(stage, loose));
    EXPECT_EQ(1, display.getSurfaceCount());
    EXPECT_EQ(TfToken("Mesh"), stage->GetPrimAtPath(SdfPath("/sphere")).GetTypeName());

    // Still tracked: the edit that drops the volume removes its over.
    UsdVolOpenVDBAsset(stage->GetPrimAtPath(SdfPath("/sphere/surface"))).GetFieldClassAttr().Set(UsdVolTokens->fogVolume);
    display.prepare(stage, layer);
    EXPECT_TRUE(display.edit(stage, layer));
    EXPECT_EQ(0, display.getSurfaceCount());
    EXPECT_FALSE(bool(layer->GetPrimAtPath(SdfPath("/sphere"))));
    EXPECT_EQ(TfToken("Volume"), stage->GetPrimAtPath(SdfPath("/sphere")).GetTypeName());
}

class LevelSetDisplayNodeTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr createVolume(const std::string& file)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDVOLUME));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        KnobFilePtr knob = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDVolumeParamFile));
        EXPECT_TRUE(bool(knob));
        if (knob) {
            knob->setValue(file, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        }
        // The files are listed on a worker whose result is applied through the event loop.
        USDVolume* volume = dynamic_cast<USDVolume*>(node->getEffectInstance().get());
        EXPECT_TRUE(volume != NULL);
        QElapsedTimer timer;
        timer.start();
        while (volume && volume->isListingFiles() && (timer.elapsed() < 30000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }

        return node;
    }

    // As a 3D view stages it: the display's layer on top of the node's, since composed stages
    // have no session layer.
    static UsdStageRefPtr compose(const NodePtr& node,
                                  const SdfLayerRefPtr& displayLayer)
    {
        ScenePayload payload;
        std::string error;
        const bool evaluated = node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error) == EffectInstance::eRenderRoIRetCodeOk;
        EXPECT_TRUE(evaluated) << error;

        return evaluated ? SceneOps::compose(SceneOps::appendLayer(payload, displayLayer, 0x4c53446973706c79ULL)) : UsdStageRefPtr();
    }
};

TEST_F(LevelSetDisplayNodeTest, LevelSetVolumeShowsAsCachedMesh)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeGrid(dir, "sphere.vdb", *sphere(1.f), "surface");
    const NodePtr node = createVolume(file);
    ASSERT_TRUE(bool(node));
    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("level-set-display");
    ASSERT_TRUE(bool(layer));
    const UsdStageRefPtr stage = compose(node, layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(stage->HasLocalLayer(layer));
    const SdfPath path("/" + node->getScriptName());
    ASSERT_EQ(TfToken("Volume"), stage->GetPrimAtPath(path).GetTypeName());

    LevelSetDisplay display;
    EXPECT_TRUE(display.hasPendingEdits());
    ASSERT_TRUE(settle(display, stage, layer));
    EXPECT_EQ(1, display.getSurfaceCount());
    EXPECT_EQ(0, display.getPendingCount());
    const UsdPrim prim = stage->GetPrimAtPath(path);
    EXPECT_EQ(TfToken("Mesh"), prim.GetTypeName());
    VtIntArray counts;
    EXPECT_TRUE(prim.GetAttribute(TfToken("faceVertexCounts")).Get(&counts));
    EXPECT_FALSE(counts.empty());
    EXPECT_NEAR(1., meshRadius(prim), 0.3);
    const U64 reads = display.loader().getReadCount();
    const U64 meshes = display.mesher().getLandedCount();
    EXPECT_EQ(1u, reads);
    EXPECT_EQ(1u, meshes);

    // The view asks again from scratch: the grid and its mesh come from the caches.
    display.reset();
    layer->Clear();
    ASSERT_EQ(TfToken("Volume"), stage->GetPrimAtPath(path).GetTypeName());
    display.prepare(stage, layer);
    EXPECT_TRUE(display.edit(stage, layer));
    EXPECT_EQ(1, display.getSurfaceCount());
    EXPECT_EQ(0, display.getPendingCount());
    EXPECT_TRUE(display.isIdle());
    EXPECT_EQ(TfToken("Mesh"), stage->GetPrimAtPath(path).GetTypeName());
    EXPECT_EQ(reads, display.loader().getReadCount());
    EXPECT_EQ(meshes, display.mesher().getLandedCount());
}
