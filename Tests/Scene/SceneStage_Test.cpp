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

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/usd/usd/primRange.h>

#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
PXR_NS::SdfLayerRefPtr
makeLayer(const std::string& body,
          const std::string& header = std::string())
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneStageTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + header + "\n" + body));

    return layer;
}

ScenePayload
stack(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    ScenePayload payload;
    U64 hash = 1;

    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        payload = SceneOps::appendLayer(payload, layer, hash++);
    }

    return payload;
}

// Every prim, its type and every attribute's value at the default time and at time 1, plus the
// stage metadata, as text: two stages composing the same scene give the same text.
std::string
describe(const PXR_NS::UsdStageRefPtr& stage)
{
    std::ostringstream out;
    PXR_NS::TfToken upAxis;

    stage->GetMetadata(PXR_NS::UsdGeomTokens->upAxis, &upAxis);
    out << "upAxis=" << upAxis << " defaultPrim=" << stage->GetDefaultPrim().GetPath()
        << " tcps=" << stage->GetTimeCodesPerSecond() << "\n";
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        out << prim.GetPath() << " " << prim.GetTypeName() << "\n";
        for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
            PXR_NS::VtValue atDefault, atOne;
            attribute.Get(&atDefault);
            attribute.Get(&atOne, PXR_NS::UsdTimeCode(1.));
            out << "  " << attribute.GetName() << " " << atDefault << " " << atOne << "\n";
        }
    }

    return out.str();
}

// Records the ObjectsChanged notices one stage sends.
class NoticeLog
    : public PXR_NS::TfWeakBase {
public:
    explicit NoticeLog(const PXR_NS::UsdStageRefPtr& stage)
    {
        _key = PXR_NS::TfNotice::Register(PXR_NS::TfCreateWeakPtr(this), &NoticeLog::onObjectsChanged,
                                          PXR_NS::UsdStagePtr(stage));
    }

    ~NoticeLog()
    {
        PXR_NS::TfNotice::Revoke(_key);
    }

    void onObjectsChanged(const PXR_NS::UsdNotice::ObjectsChanged& notice)
    {
        ++notices;
        for (const PXR_NS::SdfPath& path : notice.GetResyncedPaths()) {
            resynced.push_back(path);
        }
        for (const PXR_NS::SdfPath& path : notice.GetChangedInfoOnlyPaths()) {
            for (const PXR_NS::TfToken& field : notice.GetChangedFields(path)) {
                if (path == PXR_NS::SdfPath::AbsoluteRootPath()) {
                    rootFields.push_back(field);
                }
            }
        }
    }

    void clear()
    {
        notices = 0;
        resynced.clear();
        rootFields.clear();
    }

    bool rootFieldChanged(const PXR_NS::TfToken& field) const
    {
        return std::find(rootFields.begin(), rootFields.end(), field) != rootFields.end();
    }

    int notices = 0;
    std::vector<PXR_NS::SdfPath> resynced;
    std::vector<PXR_NS::TfToken> rootFields;

private:
    PXR_NS::TfNotice::Key _key;
};

const char* const kZUp = "(\n    upAxis = \"Z\"\n    metersPerUnit = 1\n)\n";
} // anonymous namespace

TEST(SceneStageTest, StartsEmptyAndOpensOnce)
{
    const U64 opensBefore = SceneOps::getStageOpenCount();
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    EXPECT_EQ(opensBefore + 1, SceneOps::getStageOpenCount());
    EXPECT_TRUE(stage.getPayload().isEmpty());
    EXPECT_EQ(describe(SceneOps::compose(ScenePayload())), describe(stage.getStage()));
    const U64 opensAfterCompose = SceneOps::getStageOpenCount();

    const PXR_NS::UsdStageRefPtr first = stage.getStage();
    stage.sync(stack({ makeLayer("def Xform \"A\"\n{\n}\n") }));
    EXPECT_EQ(first, stage.getStage());
    EXPECT_EQ(opensAfterCompose, SceneOps::getStageOpenCount()) << "sync opens no stage";
}

// Swapping one node's layer for another notifies only the paths those two layers author.
TEST(SceneStageTest, EditingOneLayerResyncsOnlyItsPaths)
{
    const PXR_NS::SdfLayerRefPtr a = makeLayer("def Sphere \"A\"\n{\n    double radius = 1\n}\n", kZUp);
    const PXR_NS::SdfLayerRefPtr b = makeLayer("def Cube \"B\"\n{\n    double size = 1\n}\n");
    const PXR_NS::SdfLayerRefPtr edited = makeLayer("def Cube \"B\"\n{\n    double size = 2\n}\n\ndef Xform \"BExtra\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr c = makeLayer("over \"A\"\n{\n    double radius = 3\n}\n");
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    EXPECT_TRUE(stage.sync(stack({ a, b, c })));

    NoticeLog log(stage.getStage());
    const ScenePayload after = stack({ a, edited, c });
    EXPECT_TRUE(stage.sync(after));

    EXPECT_EQ(1, log.notices);
    ASSERT_FALSE(log.resynced.empty());
    for (const PXR_NS::SdfPath& path : log.resynced) {
        EXPECT_NE(PXR_NS::SdfPath::AbsoluteRootPath(), path);
        EXPECT_TRUE(path.HasPrefix(PXR_NS::SdfPath("/B")) || path.HasPrefix(PXR_NS::SdfPath("/BExtra"))) << path;
    }
    // The metadata did not change, so the root's metadata fields were not rewritten.
    EXPECT_FALSE(log.rootFieldChanged(PXR_NS::UsdGeomTokens->upAxis));
    EXPECT_FALSE(log.rootFieldChanged(PXR_NS::UsdGeomTokens->metersPerUnit));
    EXPECT_EQ(describe(SceneOps::compose(after)), describe(stage.getStage()));
}

TEST(SceneStageTest, SyncingTheAppliedStackSendsNothing)
{
    const PXR_NS::SdfLayerRefPtr a = makeLayer("def Sphere \"A\"\n{\n}\n", kZUp);
    const PXR_NS::SdfLayerRefPtr b = makeLayer("over \"A\"\n{\n    double radius = 2\n}\n");
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    stage.sync(stack({ a, b }));
    const U64 edits = stage.getEditCount();

    NoticeLog log(stage.getStage());
    // Another payload object over the same layers.
    EXPECT_FALSE(stage.sync(stack({ a, b })));
    EXPECT_EQ(0, log.notices);
    EXPECT_EQ(edits, stage.getEditCount());
}

// A layer of the stack edited in place leaves the same stack to sync, so only the count tells the
// owner the stage moved.
TEST(SceneStageTest, ALayerEditedInPlaceUnderTheBarrierCountsAsAnEdit)
{
    const PXR_NS::SdfLayerRefPtr a = makeLayer("def Sphere \"A\"\n{\n}\n", kZUp);
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    stage.sync(stack({ a }));
    const U64 edits = stage.getEditCount();

    a->GetPrimAtPath(PXR_NS::SdfPath("/A"))->SetDocumentation("outside the barrier");
    EXPECT_EQ(edits, stage.getEditCount());

    std::string error;
    ASSERT_TRUE(SceneWriteBarrier::runExclusive([&a]() { PXR_NS::SdfCreatePrimInLayer(a, PXR_NS::SdfPath("/B")); }, &error)) << error;
    EXPECT_NE(edits, stage.getEditCount());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/B")).IsValid());
    EXPECT_FALSE(stage.sync(stack({ a })));
}

// Metadata is written only when it changes, and a change notifies / as changed info, never as a
// resync.
TEST(SceneStageTest, MetadataIsWrittenOnlyWhenItChanges)
{
    const PXR_NS::SdfLayerRefPtr yUp = makeLayer("def Sphere \"A\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr zUp = makeLayer("", "(\n    upAxis = \"Z\"\n)\n");
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    stage.sync(stack({ yUp }));

    NoticeLog log(stage.getStage());
    const ScenePayload withZ = stack({ yUp, zUp });
    EXPECT_TRUE(stage.sync(withZ));
    EXPECT_TRUE(log.rootFieldChanged(PXR_NS::UsdGeomTokens->upAxis));
    EXPECT_FALSE(log.rootFieldChanged(PXR_NS::UsdGeomTokens->metersPerUnit));
    for (const PXR_NS::SdfPath& path : log.resynced) {
        EXPECT_NE(PXR_NS::SdfPath::AbsoluteRootPath(), path);
    }
    EXPECT_EQ(PXR_NS::UsdGeomTokens->z, PXR_NS::UsdGeomGetStageUpAxis(stage.getStage()));
    EXPECT_EQ(describe(SceneOps::compose(withZ)), describe(stage.getStage()));
}

// Chains, a merge of two branches and a diamond sharing one base, synced one after the other on
// the same stage: each time the stage reads the same as a freshly composed one.
TEST(SceneStageTest, MatchesAFreshlyComposedStage)
{
    const PXR_NS::SdfLayerRefPtr base = makeLayer("def Xform \"World\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius = 1\n    }\n}\n", kZUp);
    const PXR_NS::SdfLayerRefPtr left = makeLayer("over \"World\"\n{\n    over \"Ball\"\n    {\n        double radius.timeSamples = {\n            1: 2,\n            10: 4,\n        }\n    }\n}\n");
    const PXR_NS::SdfLayerRefPtr right = makeLayer("over \"World\"\n{\n    def Cube \"Box\"\n    {\n        double size = 5\n    }\n}\n",
                                                   "(\n    defaultPrim = \"World\"\n    timeCodesPerSecond = 30\n)\n");
    const PXR_NS::SdfLayerRefPtr top = makeLayer("over \"World\"\n{\n    over \"Ball\"\n    {\n        double radius = 7\n    }\n}\n");
    const PXR_NS::SdfLayerRefPtr other = makeLayer("def Xform \"Other\"\n{\n}\n");

    const std::vector<ScenePayload> payloads = {
        stack({ base }),
        stack({ base, left }), // chain
        stack({ base, left, top }), // longer chain
        stack({ other, base, right }), // merge of two branches
        stack({ base, left, right }), // diamond: both branches over one base
        stack({ base, right, left, top }), // reordered
        stack({ base }), // back to a prefix
        ScenePayload(), // empty
        stack({ base, left, right }),
    };

    SceneStage stage;
    ASSERT_TRUE(stage.isValid());
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        stage.sync(payloads[i]);
        EXPECT_EQ(describe(SceneOps::compose(payloads[i])), describe(stage.getStage())) << "payload " << i;
        EXPECT_TRUE(stage.getPayload().isSameStack(payloads[i]));
    }
}

TEST(SceneStageTest, CommonBaseLengthCountsSharedWeakestLayers)
{
    const PXR_NS::SdfLayerRefPtr a = makeLayer("def Xform \"A\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr b = makeLayer("def Xform \"B\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr c = makeLayer("def Xform \"C\"\n{\n}\n");
    SceneStage stage;

    ASSERT_TRUE(stage.isValid());
    EXPECT_EQ((std::size_t)0, stage.getCommonBaseLength(stack({ a })));
    stage.sync(stack({ a, b }));
    EXPECT_EQ((std::size_t)2, stage.getCommonBaseLength(stack({ a, b, c })));
    EXPECT_EQ((std::size_t)1, stage.getCommonBaseLength(stack({ a, c })));
    EXPECT_EQ((std::size_t)0, stage.getCommonBaseLength(stack({ b, a })));
}

namespace {
// A small city on disk: /World/Block_<b>/B_<n>, one payload file per building, the shape of what
// tools/bench/heavy_scene_make.py writes.
class PayloadCity {
public:
    PayloadCity(int blocks,
                int buildingsPerBlock)
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_stage_city_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir / "buildings");
        // Compared with what SdfLayer::GetRealPath() gives.
        _dir = std::filesystem::canonical(_dir);
        std::ofstream root((_dir / "root.usda").string());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n)\ndef Xform \"World\"\n{\n";
        for (int b = 0; b < blocks; ++b) {
            root << "    def Xform \"Block_" << b << "\"\n    {\n";
            for (int n = 0; n < buildingsPerBlock; ++n) {
                const std::string name = "b" + std::to_string(b) + "_" + std::to_string(n) + ".usda";
                writeBuilding(name, std::string());
                root << "        def Xform \"B_" << n << "\" (\n            prepend payload = @./buildings/" << name << "@\n        )\n        {\n        }\n";
            }
            root << "    }\n";
        }
        root << "}\n";
    }

    ~PayloadCity()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    // Replaces a building's file, with extra as more of its root prim's body.
    void writeBuilding(const std::string& name,
                       const std::string& extra) const
    {
        std::ofstream building(buildingPath(name));
        building << "#usda 1.0\n(\n    defaultPrim = \"Building\"\n)\ndef Xform \"Building\"\n{\n    def Cube \"Geo\"\n    {\n    }\n"
                 << extra << "}\n";
    }

    std::string buildingPath(const std::string& name) const
    {
        return (_dir / "buildings" / name).string();
    }

    void removeBuilding(const std::string& name) const
    {
        std::filesystem::remove(buildingPath(name));
    }

    PXR_NS::SdfLayerRefPtr root() const
    {
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen((_dir / "root.usda").string());

        EXPECT_TRUE(bool(layer));

        return layer;
    }

    ScenePayload payload() const
    {
        return stack({ root() });
    }

    // The buildings' files open anywhere in the process, by file name.
    std::vector<std::string> loadedBuildings() const
    {
        const std::string prefix = (_dir / "buildings").string();
        std::vector<std::string> names;

        for (const PXR_NS::SdfLayerHandle& layer : PXR_NS::SdfLayer::GetLoadedLayers()) {
            const std::string path = layer->GetRealPath();
            if (path.compare(0, prefix.size(), prefix) == 0) {
                names.push_back(std::filesystem::path(path).filename().string());
            }
        }
        std::sort(names.begin(), names.end());

        return names;
    }

private:
    std::filesystem::path _dir;
};

const SceneStage::LockedSection kNoLock = [](const std::function<void()>& section) { section(); };

PXR_NS::SdfPath
building(int block,
         int index)
{
    return PXR_NS::SdfPath("/World/Block_" + std::to_string(block) + "/B_" + std::to_string(index));
}
} // anonymous namespace

TEST(SceneStageLoads, OpenedUnloadedLeavesEveryBuildingClosed)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.isValid());
    ASSERT_TRUE(stage.sync(city.payload()));

    EXPECT_TRUE(city.loadedBuildings().empty());
    const PXR_NS::UsdPrim row = stage.getStage()->GetPrimAtPath(building(0, 0));
    ASSERT_TRUE(bool(row));
    EXPECT_TRUE(row.HasAuthoredPayloads());
    EXPECT_FALSE(row.IsLoaded());
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(building(0, 0).AppendChild(PXR_NS::TfToken("Geo")))));

    // The policy outlives the first sync.
    ASSERT_TRUE(stage.sync(stack({ makeLayer("def Xform \"Other\"\n{\n}\n") })));
    ASSERT_TRUE(stage.sync(city.payload()));
    EXPECT_TRUE(city.loadedBuildings().empty());
}

TEST(SceneStageLoads, DefaultStageStaysFullyLoaded)
{
    PayloadCity city(1, 2);
    SceneStage stage;
    ASSERT_TRUE(stage.sync(city.payload()));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(building(0, 1).AppendChild(PXR_NS::TfToken("Geo")))));
}

TEST(SceneStageLoads, RequestsBatchIntoOneLoadAndUnloadNamingOnlyTheirSubtrees)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    NoticeLog log(stage.getStage());

    stage.requestLoad({ building(0, 0) }, false);
    stage.requestLoad({ building(1, 2) }, false);
    EXPECT_TRUE(stage.hasPendingLoads());

    std::vector<std::string> openBeforeTheLock;
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        openBeforeTheLock = city.loadedBuildings();
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_FALSE(stage.hasPendingLoads());
    EXPECT_EQ(stage.getLoadEditCount(), U64(1));
    EXPECT_EQ(openBeforeTheLock, std::vector<std::string>({ "b0_0.usda", "b1_2.usda" }));
    EXPECT_EQ(city.loadedBuildings(), openBeforeTheLock);
    EXPECT_GE(stage.getLastLoadHoldMs(), 0.);

    EXPECT_EQ(log.notices, 1);
    std::vector<PXR_NS::SdfPath> resynced = log.resynced;
    std::sort(resynced.begin(), resynced.end());
    EXPECT_EQ(resynced, std::vector<PXR_NS::SdfPath>({ building(0, 0), building(1, 2) }));

    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(building(0, 0).AppendChild(PXR_NS::TfToken("Geo")))));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    // Edits of the layer stack and loads are told apart.
    EXPECT_EQ(stage.getEditCount(), U64(1));
}

TEST(SceneStageLoads, RequestDuringABatchGoesToTheNext)
{
    PayloadCity city(1, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        stage.requestLoad({ building(0, 1) }, false);
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());

    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_EQ(stage.getLoadEditCount(), U64(2));
}

TEST(SceneStageLoads, LoadingWhatIsLoadedDoesNoWork)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.requestLoad({ building(0, 0) }, false);
    stage.serviceLoads(kNoLock, kNoLock);
    NoticeLog log(stage.getStage());

    stage.requestLoad({ building(0, 0) }, false);
    int writes = 0;
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        ++writes;
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_EQ(writes, 0);
    EXPECT_EQ(stage.getLoadEditCount(), U64(1));
    EXPECT_EQ(log.notices, 0);
}

TEST(SceneStageLoads, UnloadTakesTheSubtreeAwayAndKeepsThePayloadPrim)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.requestLoad({ building(0, 0), building(0, 1) }, false);
    stage.serviceLoads(kNoLock, kNoLock);
    NoticeLog log(stage.getStage());

    stage.requestUnload({ building(0, 0) });
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    const PXR_NS::UsdPrim row = stage.getStage()->GetPrimAtPath(building(0, 0));
    ASSERT_TRUE(bool(row));
    EXPECT_FALSE(row.IsLoaded());
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(building(0, 0).AppendChild(PXR_NS::TfToken("Geo")))));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_EQ(log.resynced, std::vector<PXR_NS::SdfPath>({ building(0, 0) }));
}

TEST(SceneStageLoads, ALaterRequestForAPathReplacesAnEarlierOne)
{
    PayloadCity city(1, 1);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    stage.requestUnload({ building(0, 0) });
    stage.serviceLoads(kNoLock, kNoLock);

    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(city.loadedBuildings().empty());
}

TEST(SceneStageLoads, WithDescendantsReachesEveryBuildingBelowThePathOnly)
{
    PayloadCity city(2, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World/Block_0") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(1, 0)).IsLoaded());
}

TEST(SceneStageLoads, OwnLoadLeavesANestedPayloadClosed)
{
    PayloadCity city(1, 1);
    city.writeBuilding("nested.usda", std::string());
    city.writeBuilding("b0_0.usda", "    def Xform \"Wing\" (\n        prepend payload = @./nested.usda@\n    )\n    {\n    }\n");
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    const PXR_NS::UsdPrim wing = stage.getStage()->GetPrimAtPath(building(0, 0).AppendChild(PXR_NS::TfToken("Wing")));
    ASSERT_TRUE(bool(wing));
    EXPECT_FALSE(wing.IsLoaded());
}

TEST(SceneStageLoads, AFileThatDoesNotOpenIsReportedAndTheRestLoads)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    city.removeBuilding("b0_0.usda");

    stage.requestLoad({ building(0, 0), building(0, 1) }, false);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    const std::vector<SceneStage::LoadFailure> failures = stage.getLoadFailures();
    ASSERT_EQ(failures.size(), std::size_t(1));
    EXPECT_EQ(failures[0].prim, building(0, 0));
    EXPECT_FALSE(failures[0].error.empty());

    // Asking again tries again.
    city.writeBuilding("b0_0.usda", std::string());
    stage.requestLoad({ building(0, 0) }, false);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.getLoadFailures().empty());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
}

TEST(SceneStageLoads, CancelDropsWhatHasNotStarted)
{
    PayloadCity city(1, 1);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    stage.cancelPendingLoads();

    EXPECT_FALSE(stage.hasPendingLoads());
    EXPECT_FALSE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(city.loadedBuildings().empty());
}

TEST(SceneStageLoads, CancellingPathsDropsOnlyTheirLoads)
{
    PayloadCity city(1, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.requestLoad({ building(0, 0) }, false);
    stage.serviceLoads(kNoLock, kNoLock);

    stage.requestLoad({ building(0, 1), building(0, 2) }, false);
    stage.requestUnload({ building(0, 0) });
    stage.cancelPendingLoads({ building(0, 1), building(0, 0) });
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 2)).IsLoaded());
}

TEST(SceneStageLoads, WithDescendantsLeavesTheExcludedSubtreesClosed)
{
    PayloadCity city(3, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { PXR_NS::SdfPath("/World/Block_1"), building(2, 0) });
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda", "b2_1.usda" }));
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, APayloadAboveAnExclusionLoadsAloneThenItsOtherDescendants)
{
    PayloadCity city(1, 1);
    city.writeBuilding("keep.usda", std::string());
    city.writeBuilding("skip.usda", std::string());
    city.writeBuilding("b0_0.usda",
                       "    def Xform \"Keep\" (\n        prepend payload = @./keep.usda@\n    )\n    {\n    }\n"
                       "    def Xform \"Skip\" (\n        prepend payload = @./skip.usda@\n    )\n    {\n    }\n");
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const PXR_NS::SdfPath skip = building(0, 0).AppendChild(PXR_NS::TfToken("Skip"));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { skip });
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "keep.usda" }));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(skip).IsLoaded());
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, ACancelDuringASplitLoadAsksForNothingMore)
{
    PayloadCity city(1, 1);
    city.writeBuilding("keep.usda", std::string());
    city.writeBuilding("skip.usda", std::string());
    city.writeBuilding("b0_0.usda",
                       "    def Xform \"Keep\" (\n        prepend payload = @./keep.usda@\n    )\n    {\n    }\n"
                       "    def Xform \"Skip\" (\n        prepend payload = @./skip.usda@\n    )\n    {\n    }\n");
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { building(0, 0).AppendChild(PXR_NS::TfToken("Skip")) });
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads({ PXR_NS::SdfPath("/World") });
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, ASyncToAnotherSceneDuringABatchLoadsNoneOfIt)
{
    PayloadCity first(1, 1);
    PayloadCity second(1, 1);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(first.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    stage.requestLoad({ PXR_NS::SdfPath("/World/Block_0") }, true);
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        EXPECT_TRUE(stage.sync(second.payload()));
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    // The same path, composing another file than the one opened for it.
    const PXR_NS::UsdPrim prim = stage.getStage()->GetPrimAtPath(building(0, 0));
    ASSERT_TRUE(bool(prim));
    EXPECT_FALSE(prim.IsLoaded());
    EXPECT_TRUE(second.loadedBuildings().empty());
    EXPECT_EQ(stage.getLoadEditCount(), U64(0));
}

TEST(SceneStageLoads, AnEditLeavingThePayloadsAloneDuringABatchStillLoads)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0) }, false);
    stage.requestLoad({ building(0, 1) }, true);
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        EXPECT_TRUE(stage.sync(stack({ city.root(), makeLayer("def Xform \"Other\"\n{\n}\n") })));
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Other"))));
}

TEST(SceneStageLoads, WithDescendantsOpensNestedPayloadsBeforeTheLock)
{
    PayloadCity city(1, 1);
    city.writeBuilding("nested.usda", std::string());
    city.writeBuilding("b0_0.usda", "    def Xform \"Wing\" (\n        prepend payload = @./nested.usda@\n    )\n    {\n    }\n");
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World/Block_0") }, true);
    std::vector<std::string> openBeforeTheLock;
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        openBeforeTheLock = city.loadedBuildings();
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_EQ(openBeforeTheLock, std::vector<std::string>({ "b0_0.usda", "nested.usda" }));
    const PXR_NS::UsdPrim wing = stage.getStage()->GetPrimAtPath(building(0, 0).AppendChild(PXR_NS::TfToken("Wing")));
    ASSERT_TRUE(bool(wing));
    EXPECT_TRUE(wing.IsLoaded());
}

TEST(SceneStageLoads, WithACancelCheckTheFilesOpenAndCommit)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0), building(0, 1) }, false);
    int checks = 0;
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock, [&checks]() {
        ++checks;

        return false;
    }));

    EXPECT_GT(checks, 0);
    EXPECT_EQ(stage.getLoadEditCount(), U64(1));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
}

TEST(SceneStageLoads, ACancelledBatchOpensAndCommitsNothing)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ building(0, 0), building(0, 1) }, false);
    int writes = 0;
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        ++writes;
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked, []() { return true; }));

    EXPECT_EQ(writes, 0);
    EXPECT_EQ(stage.getLoadEditCount(), U64(0));
    EXPECT_FALSE(stage.hasOutstandingLoads());
    EXPECT_TRUE(city.loadedBuildings().empty());
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
}

namespace {
// Records whether one prim was ever composed active while the stage sent a notice.
class ActiveWatch
    : public PXR_NS::TfWeakBase {
public:
    ActiveWatch(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::SdfPath& path)
        : _stage(stage)
        , _path(path)
    {
        _key = PXR_NS::TfNotice::Register(PXR_NS::TfCreateWeakPtr(this), &ActiveWatch::onObjectsChanged,
                                          PXR_NS::UsdStagePtr(stage));
    }

    ~ActiveWatch()
    {
        PXR_NS::TfNotice::Revoke(_key);
    }

    void onObjectsChanged(const PXR_NS::UsdNotice::ObjectsChanged&)
    {
        ++notices;
        const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(_path);
        if (prim && prim.IsActive()) {
            everActive = true;
        }
    }

    int notices = 0;
    bool everActive = false;

private:
    PXR_NS::UsdStageRefPtr _stage;
    PXR_NS::SdfPath _path;
    PXR_NS::TfNotice::Key _key;
};
} // anonymous namespace

TEST(SceneStageLoads, APreparedSceneIsSyncedInTheSameCommitAsTheLoads)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    const ScenePayload base = city.payload();
    ASSERT_TRUE(stage.sync(base));
    const PXR_NS::SdfPath geo = building(0, 0).AppendChild(PXR_NS::TfToken("Geo"));
    ActiveWatch watch(stage.getStage(), geo);

    // What a node deactivating by pattern authors once the pattern can see inside the payload.
    const ScenePayload pruned = SceneOps::appendLayer(base, makeLayer("over \"World\"\n{\n    over \"Block_0\"\n    {\n        over \"B_0\"\n        {\n"
                                                                      "            over \"Geo\" (\n                active = false\n            )\n            {\n            }\n"
                                                                      "        }\n    }\n}\n"),
                                                      99);
    SceneLoadSetPtr prepared;
    bool openWhenPrepared = false;
    const SceneStage::LoadPreparer prepare = [&](const SceneLoadSetPtr& loadSet) -> std::function<void()> {
        prepared = loadSet;
        openWhenPrepared = !city.loadedBuildings().empty();

        return [&]() { EXPECT_TRUE(stage.sync(pruned)); };
    };
    stage.requestLoad({ building(0, 0) }, false);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock, std::function<bool()>(), prepare));

    ASSERT_TRUE(bool(prepared));
    EXPECT_TRUE(openWhenPrepared);
    const PXR_NS::UsdStageLoadRules rules = SceneOps::getLoadRules(prepared.get());
    EXPECT_TRUE(rules.IsLoaded(building(0, 0)));
    EXPECT_FALSE(rules.IsLoaded(building(0, 1)));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    const PXR_NS::UsdPrim prim = stage.getStage()->GetPrimAtPath(geo);
    ASSERT_TRUE(bool(prim));
    EXPECT_FALSE(prim.IsActive());
    EXPECT_GT(watch.notices, 0);
    EXPECT_FALSE(watch.everActive);
    ASSERT_TRUE(bool(stage.getLoadSet()));
    EXPECT_EQ(*stage.getLoadSet(), *prepared);
}

TEST(SceneStageLoads, AnEditWhilePreparingPutsTheBatchBack)
{
    PayloadCity city(1, 1);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const ScenePayload edited = SceneOps::appendLayer(city.payload(), makeLayer("def Xform \"Other\"\n{\n}\n"), 7);

    int commits = 0;
    const SceneStage::LoadPreparer prepare = [&](const SceneLoadSetPtr&) -> std::function<void()> {
        // The scene changes after it was evaluated for the batch: what was prepared is stale.
        EXPECT_TRUE(stage.sync(edited));

        return [&]() { ++commits; };
    };
    stage.requestLoad({ building(0, 0) }, false);
    stage.serviceLoads(kNoLock, kNoLock, std::function<bool()>(), prepare);

    EXPECT_EQ(commits, 0);
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(stage.hasPendingLoads());

    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
}

TEST(SceneStageLoads, ACancelWhileADiscardedPrepareIsRequeuedKeepsTheBatchGone)
{
    PayloadCity city(1, 1);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const ScenePayload edited = SceneOps::appendLayer(city.payload(), makeLayer("def Xform \"Other\"\n{\n}\n"), 7);

    int commits = 0;
    const SceneStage::LoadPreparer prepare = [&](const SceneLoadSetPtr&) -> std::function<void()> {
        EXPECT_TRUE(stage.sync(edited));

        return [&]() { ++commits; };
    };
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads();
        section();
    };
    stage.requestLoad({ building(0, 0) }, false);
    stage.serviceLoads(kNoLock, writeLocked, std::function<bool()>(), prepare);

    EXPECT_EQ(commits, 0);
    EXPECT_FALSE(stage.hasPendingLoads());

    EXPECT_FALSE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
}

TEST(SceneStageLoads, ACancelOfOnePathWhileADiscardedPrepareIsRequeuedPutsTheOthersBack)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const ScenePayload edited = SceneOps::appendLayer(city.payload(), makeLayer("def Xform \"Other\"\n{\n}\n"), 7);

    const SceneStage::LoadPreparer prepare = [&](const SceneLoadSetPtr&) -> std::function<void()> {
        EXPECT_TRUE(stage.sync(edited));

        return []() { };
    };
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads({ building(0, 0) });
        section();
    };
    stage.requestLoad({ building(0, 0), building(0, 1) }, false);
    stage.serviceLoads(kNoLock, writeLocked, std::function<bool()>(), prepare);

    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(building(0, 0)).IsLoaded());
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(0, 1)).IsLoaded());
    EXPECT_FALSE(stage.hasPendingLoads());
}

namespace {
// One building whose file authors two nested payloads, Keep and Skip.
void
writeNestedBuilding(const PayloadCity& city)
{
    city.writeBuilding("keep.usda", std::string());
    city.writeBuilding("skip.usda", std::string());
    city.writeBuilding("b0_0.usda",
                       "    def Xform \"Keep\" (\n        prepend payload = @./keep.usda@\n    )\n    {\n    }\n"
                       "    def Xform \"Skip\" (\n        prepend payload = @./skip.usda@\n    )\n    {\n    }\n");
}
} // anonymous namespace

TEST(SceneStageLoads, ACancelOfAnotherPathDuringASplitLoadKeepsItsFollowUp)
{
    PayloadCity city(1, 1);
    writeNestedBuilding(city);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { building(0, 0).AppendChild(PXR_NS::TfToken("Skip")) });
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads({ PXR_NS::SdfPath("/Elsewhere") });
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "keep.usda" }));
}

TEST(SceneStageLoads, ACancelOfTheSplitPayloadDuringItsLoadAsksForNothingBelowIt)
{
    PayloadCity city(1, 1);
    writeNestedBuilding(city);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { building(0, 0).AppendChild(PXR_NS::TfToken("Skip")) });
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads({ building(0, 0) });
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, ANewerRequestDuringASplitLoadTakesThePlaceOfItsFollowUp)
{
    PayloadCity city(1, 1);
    writeNestedBuilding(city);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const PXR_NS::SdfPath keep = building(0, 0).AppendChild(PXR_NS::TfToken("Keep"));
    const PXR_NS::SdfPath skip = building(0, 0).AppendChild(PXR_NS::TfToken("Skip"));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { skip });
    const SceneStage::LockedSection writeLocked = [&](const std::function<void()>& section) {
        stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { keep, skip });
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(keep).IsLoaded());
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, ExclusionsLeaveOutOnlyTheirOwnSubtrees)
{
    PayloadCity city(3, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true, { building(2, 1), PXR_NS::SdfPath("/World/Block_1"), building(0, 0) });
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_1.usda", "b2_0.usda" }));
}

namespace {
// Services the stage until nothing is pending, at most rounds times; returns the rounds it took.
int
serviceUntilSettled(SceneStage& stage,
                    int rounds)
{
    int round = 0;

    while (stage.hasPendingLoads() && (round < rounds)) {
        stage.serviceLoads(kNoLock, kNoLock);
        ++round;
    }

    return round;
}
} // anonymous namespace

TEST(SceneStageLoads, AChunkedLoadWithDescendantsCommitsAChunkAtATime)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
    EXPECT_EQ(stage.getLoadEditCount(), U64(1));
    EXPECT_TRUE(stage.hasPendingLoads());
    PXR_NS::SdfPathVector loaded;
    PXR_NS::SdfPathVector unloaded;
    stage.takeCommittedLoads(&loaded, &unloaded);
    std::sort(loaded.begin(), loaded.end());
    EXPECT_EQ(loaded, PXR_NS::SdfPathVector({ building(0, 0), building(0, 1) }));
    EXPECT_TRUE(unloaded.empty());
    stage.takeCommittedLoads(&loaded, &unloaded);
    EXPECT_TRUE(loaded.empty());

    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(4));
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(6));
    EXPECT_GE(stage.getLoadEditCount(), U64(3));
    EXPECT_FALSE(stage.hasHeldLoads());
}

TEST(SceneStageLoads, AChunkedLoadReachesNestedPayloads)
{
    PayloadCity city(1, 1);
    writeNestedBuilding(city);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(1);

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda" }));
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);

    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "keep.usda", "skip.usda" }));
}

TEST(SceneStageLoads, AChunkTheAdmissionRefusesIsHeldUntilReleased)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);
    bool admit = false;
    int asked = 0;
    stage.setLoadAdmission([&admit, &asked](bool /*overridden*/) {
        ++asked;

        return admit;
    });

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    // A request of its own is not a follow-up, so it is serviced without asking.
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(asked, 0);
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(2));

    EXPECT_FALSE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(2));
    EXPECT_FALSE(stage.hasPendingLoads());
    EXPECT_FALSE(stage.hasOutstandingLoads());
    EXPECT_TRUE(stage.hasHeldLoads());

    // A request made while chunks are held is serviced, and makes them pending again.
    stage.requestLoad({ building(1, 2) }, false);
    EXPECT_FALSE(stage.hasHeldLoads());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(building(1, 2)).IsLoaded());
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(3));
    EXPECT_TRUE(stage.hasHeldLoads());

    admit = true;
    stage.releaseHeldLoads();
    EXPECT_FALSE(stage.hasHeldLoads());
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(6));
}

TEST(SceneStageLoads, RequestingAHeldLoadAgainAdmitsItsChunksAsOverridden)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);
    std::vector<bool> asked;
    stage.setLoadAdmission([&asked](bool overridden) {
        asked.push_back(overridden);

        return overridden;
    });

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_FALSE(stage.serviceLoads(kNoLock, kNoLock));
    ASSERT_TRUE(stage.hasHeldLoads());
    EXPECT_EQ(asked, std::vector<bool>({ false }));
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(2));

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(6));
    EXPECT_FALSE(stage.hasHeldLoads());
    ASSERT_FALSE(asked.size() < 2);
    EXPECT_TRUE(asked[1]);

    // The override ends with its request: a new load is held at the admission again.
    stage.requestUnload({ PXR_NS::SdfPath("/World") });
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);
    asked.clear();
    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_FALSE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.hasHeldLoads());
    EXPECT_EQ(asked, std::vector<bool>({ false }));
}

TEST(SceneStageLoads, CancellingAChunkedLoadCancelsItsFollowUpsHeldOrPending)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    stage.requestLoad({ PXR_NS::SdfPath("/World/Block_1") }, true);
    stage.cancelPendingLoads({ PXR_NS::SdfPath("/World") });
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_LT(serviceUntilSettled(stage, 20), 20);
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda", "b1_0.usda", "b1_1.usda", "b1_2.usda" }));

    stage.setLoadAdmission([](bool /*overridden*/) { return false; });
    stage.requestLoad({ PXR_NS::SdfPath("/World/Block_0") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(6));
    stage.serviceLoads(kNoLock, kNoLock);
    stage.cancelPendingLoads({ PXR_NS::SdfPath("/World/Block_0") });
    EXPECT_FALSE(stage.hasHeldLoads());
    EXPECT_FALSE(stage.hasPendingLoads());
}

TEST(SceneStageLoads, ACancelDuringAChunkAsksForNoMoreChunks)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    const SceneStage::LockedSection writeLocked = [&stage](const std::function<void()>& section) {
        stage.cancelPendingLoads({ PXR_NS::SdfPath("/World") });
        section();
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, writeLocked));

    EXPECT_EQ(city.loadedBuildings().size(), std::size_t(2));
    EXPECT_FALSE(stage.hasPendingLoads());
    EXPECT_FALSE(stage.hasHeldLoads());
}

TEST(SceneStageFaces, MeshesInstancesAndPointInstancersCountTheirFaces)
{
    const PXR_NS::SdfLayerRefPtr layer = makeLayer(
        "class Xform \"Asset\"\n{\n"
        "    def Mesh \"Geo\"\n    {\n        int[] faceVertexCounts = [4, 4, 4]\n    }\n"
        "}\n"
        "def Xform \"World\"\n{\n"
        "    def Mesh \"Plane\"\n    {\n        int[] faceVertexCounts = [3, 3]\n    }\n"
        "    def Xform \"A\" (\n        instanceable = true\n        prepend references = </Asset>\n    )\n    {\n    }\n"
        "    def Xform \"B\" (\n        instanceable = true\n        prepend references = </Asset>\n    )\n    {\n    }\n"
        "    def PointInstancer \"Scatter\"\n    {\n"
        "        int[] protoIndices = [0, 0, 1, 0]\n"
        "        rel prototypes = [</World/Scatter/Protos/Big>, </World/Scatter/Protos/Small>]\n"
        "        def Xform \"Protos\"\n        {\n"
        "            def Mesh \"Big\"\n            {\n                int[] faceVertexCounts = [4, 4, 4, 4, 4]\n            }\n"
        "            def Mesh \"Small\"\n            {\n                int[] faceVertexCounts = [3]\n            }\n"
        "        }\n"
        "    }\n"
        "    def Mesh \"Off\" (\n        active = false\n    )\n    {\n        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4, 4]\n    }\n"
        "}\n");
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(stage));
    std::map<PXR_NS::SdfPath, U64> prototypes;

    EXPECT_EQ(sceneFacesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Plane")), &prototypes), U64(2));
    EXPECT_EQ(sceneFacesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")), &prototypes), U64(3));
    EXPECT_EQ(sceneFacesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Scatter")), &prototypes), U64(3 * 5 + 1));
    EXPECT_EQ(sceneFacesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")), &prototypes), U64(2 + 3 + 3 + 16));
    EXPECT_EQ(sceneFacesUnder(stage->GetPrimAtPath(PXR_NS::SdfPath("/World")), &prototypes, []() { return true; }) <= U64(24), true);
}

TEST(SceneStageLoads, ASyncToAnotherSceneDropsTheHeldLoadsItNoLongerHas)
{
    PayloadCity city(2, 3);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    stage.setLoadChunk(2);
    stage.setLoadAdmission([](bool /*overridden*/) { return false; });
    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    stage.serviceLoads(kNoLock, kNoLock);
    stage.serviceLoads(kNoLock, kNoLock);
    ASSERT_TRUE(stage.hasHeldLoads());

    ASSERT_TRUE(stage.sync(stack({ makeLayer("def Xform \"Other\"\n{\n}\n") })));

    EXPECT_FALSE(stage.hasHeldLoads());
    EXPECT_FALSE(stage.hasPendingLoads());
}

namespace {
// Instanceable copies of one payloaded element, whose water meshes are payloads of their own.
class PayloadSea {
public:
    PayloadSea(int instances,
               int meshes)
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_stage_seaPath" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _dir = std::filesystem::canonical(_dir);
        std::ofstream root((_dir / "root.usda").string());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n)\ndef Xform \"World\"\n{\n    def Xform \"Sea\"\n    {\n";
        for (int i = 0; i < instances; ++i) {
            root << "        def Xform \"I" << i << "\" (\n            instanceable = true\n            prepend payload = @./element.usda@\n        )\n        {\n        }\n";
        }
        root << "    }\n}\n";
        std::ofstream element((_dir / "element.usda").string());
        element << "#usda 1.0\n(\n    defaultPrim = \"Ocean\"\n)\ndef Xform \"Ocean\"\n{\n    def Scope \"geometry\"\n    {\n";
        for (int m = 0; m < meshes; ++m) {
            element << "        def Mesh \"water" << m << "\" (\n            prepend payload = @./model.usda@\n        )\n        {\n        }\n";
        }
        element << "    }\n}\n";
        std::ofstream((_dir / "model.usda").string())
            << "#usda 1.0\n(\n    defaultPrim = \"Water\"\n)\ndef Mesh \"Water\"\n{\n    int[] faceVertexCounts = [4, 4, 4]\n}\n";
    }

    ~PayloadSea()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    ScenePayload payload() const
    {
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen((_dir / "root.usda").string());

        EXPECT_TRUE(bool(layer));

        return stack({ layer });
    }

private:
    std::filesystem::path _dir;
};
} // anonymous namespace

TEST(SceneStageLoads, AChunkedLoadReachesThePayloadsInsideNativeInstances)
{
    const int instances = 6;
    const int meshes = 3;
    PayloadSea sea(instances, meshes);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(sea.payload()));
    stage.setLoadChunk(2);

    stage.requestLoad({ PXR_NS::SdfPath("/World") }, true);
    EXPECT_LT(serviceUntilSettled(stage, 40), 40);

    const PXR_NS::UsdStageRefPtr& usd = stage.getStage();
    const PXR_NS::SdfPath seaPath("/World/Sea");
    PXR_NS::SdfPath prototype;
    for (int i = 0; i < instances; ++i) {
        const PXR_NS::SdfPath root = seaPath.AppendChild(PXR_NS::TfToken("I" + std::to_string(i)));
        const PXR_NS::UsdPrim instance = usd->GetPrimAtPath(root);
        EXPECT_TRUE(instance.IsValid() && instance.IsInstance()) << root;
        if (instance.IsValid() && instance.IsInstance()) {
            if (prototype.IsEmpty()) {
                prototype = instance.GetPrototype().GetPath();
            }
            EXPECT_EQ(instance.GetPrototype().GetPath(), prototype) << root;
        }
        for (int m = 0; m < meshes; ++m) {
            const PXR_NS::SdfPath path = root.AppendPath(PXR_NS::SdfPath("geometry/water" + std::to_string(m)));
            const PXR_NS::UsdPrim water = usd->GetPrimAtPath(path);
            EXPECT_TRUE(water.IsValid() && water.IsLoaded()) << path;
        }
    }
    EXPECT_EQ(usd->GetPrototypes().size(), std::size_t(1));
    std::map<PXR_NS::SdfPath, U64> prototypes;
    EXPECT_EQ(sceneFacesUnder(usd->GetPrimAtPath(PXR_NS::SdfPath("/World")), &prototypes), U64(instances * meshes * 3));

    // A rule for each instance root and the stage's own, none for the payloads inside them.
    const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>>& rules = usd->GetLoadRules().GetRules();
    EXPECT_LE(rules.size(), std::size_t(instances + 1));
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::UsdStageLoadRules::Rule>& rule : rules) {
        EXPECT_TRUE((rule.first == PXR_NS::SdfPath::AbsoluteRootPath()) || (rule.first.GetParentPath() == seaPath)) << rule.first;
    }

    PXR_NS::SdfPathVector loaded;
    PXR_NS::SdfPathVector unloaded;
    stage.takeCommittedLoads(&loaded, &unloaded);
    for (const PXR_NS::SdfPath& path : loaded) {
        EXPECT_EQ(path.GetParentPath(), seaPath) << path;
    }
}

namespace {
// Files written into a directory of their own, removed with it.
class MaskFiles {
public:
    MaskFiles()
    {
        static std::atomic<int> counter(0);
        _dir = std::filesystem::temp_directory_path() / ("scene_stage_masks_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _dir = std::filesystem::canonical(_dir);
    }

    ~MaskFiles()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    PXR_NS::SdfLayerRefPtr write(const std::string& name,
                                 const std::string& body) const
    {
        const std::string path = (_dir / name).string();
        {
            std::ofstream file(path);
            file << "#usda 1.0\n"
                 << body;
        }
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path);
        EXPECT_TRUE(bool(layer));

        return layer;
    }

private:
    std::filesystem::path _dir;
};

const char* const kShadingVariants = "    variantSet \"shadingVariant\" = {\n"
                                     "        \"blue\" {\n            def Cube \"Blue\"\n            {\n            }\n        }\n"
                                     "        \"red\" {\n"
                                     "            def Xform \"Inner\" (\n                prepend variantSets = \"lod\"\n            )\n            {\n"
                                     "                variantSet \"lod\" = {\n"
                                     "                    \"high\" {\n                        def Cube \"High\"\n                        {\n                        }\n                    }\n"
                                     "                    \"low\" {\n                        def Cube \"Low\"\n                        {\n                        }\n                    }\n"
                                     "                }\n            }\n"
                                     "        }\n"
                                     "    }\n";

PXR_NS::SdfLayerRefPtr
makeVariantLayer()
{
    return makeLayer(std::string("def Xform \"Unselected\" (\n    prepend variantSets = \"shadingVariant\"\n)\n{\n") + kShadingVariants + "}\n"
                     + "def Xform \"Authored\" (\n    variants = {\n        string shadingVariant = \"blue\"\n    }\n    prepend variantSets = \"shadingVariant\"\n)\n{\n" + kShadingVariants + "}\n");
}

std::string
selectionOf(const SceneStage& stage,
            const std::string& path,
            const std::string& variantSet)
{
    const PXR_NS::UsdPrim prim = stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim ? prim.GetVariantSet(variantSet).GetVariantSelection() : std::string("<no prim>");
}

SceneLoadSet::Masks
fallingBackTo(const std::string& variantSet,
              const std::vector<std::string>& selections)
{
    SceneLoadSet::Masks masks;
    masks.variantFallbacks[variantSet] = selections;

    return masks;
}
} // anonymous namespace

TEST(SceneStageMasks, APopulationMaskLeavesOutThePrimsOutsideIt)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeLayer("def Xform \"A\"\n{\n    def Cube \"Geo\"\n    {\n    }\n}\ndef Xform \"B\"\n{\n}\n") })));

    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths.push_back("/A/Geo");
    EXPECT_TRUE(stage.applyMasks(masks));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/A/Geo"))));
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/B"))));
    const SceneLoadSetPtr reported = stage.getLoadSet();
    ASSERT_TRUE(bool(reported));
    EXPECT_TRUE(reported->hasPopulationMask());
    EXPECT_EQ(std::vector<std::string>({ "/A/Geo" }), reported->getPopulationPaths());

    // The same masks again change nothing; none populate everything.
    EXPECT_FALSE(stage.applyMasks(masks));
    EXPECT_TRUE(stage.applyMasks(SceneLoadSet::Masks()));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/B"))));

    // Masked with no path populates nothing.
    SceneLoadSet::Masks nothing;
    nothing.populationMasked = true;
    EXPECT_TRUE(stage.applyMasks(nothing));
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/A"))));
}

TEST(SceneStageMasks, AMutedLayerContributesNoOpinion)
{
    MaskFiles files;
    const PXR_NS::SdfLayerRefPtr strong = files.write("strong.usda", "over \"A\"\n{\n    double value = 2\n}\ndef Xform \"OnlyStrong\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr weak = files.write("weak.usda", "def Xform \"A\"\n{\n    double value = 1\n}\n");
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ weak, strong })));
    const auto valueOfA = [&stage]() {
        double value = 0.;
        stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/A")).GetAttribute(PXR_NS::TfToken("value")).Get(&value);

        return value;
    };
    ASSERT_EQ(2., valueOfA());

    SceneLoadSet::Masks masks;
    masks.mutedLayers.push_back(strong->GetIdentifier());
    EXPECT_TRUE(stage.applyLoadSet(std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>(), masks)));
    EXPECT_EQ(1., valueOfA());
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/OnlyStrong"))));
    EXPECT_EQ(masks.mutedLayers, stage.getLoadSet()->getMutedLayers());

    EXPECT_TRUE(stage.applyLoadSet(SceneLoadSetPtr()));
    EXPECT_EQ(2., valueOfA());
    EXPECT_FALSE(stage.getLoadSet()->getMasks().populationMasked);
}

TEST(SceneStageVariantFallbacks, AFallbackSelectsOnlyWhereNothingElseDoes)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeVariantLayer() })));
    ASSERT_EQ("", selectionOf(stage, "/Unselected", "shadingVariant"));

    EXPECT_TRUE(stage.applyMasks(fallingBackTo("shadingVariant", { "red" })));
    EXPECT_EQ("red", selectionOf(stage, "/Unselected", "shadingVariant"));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Unselected/Inner"))));
    EXPECT_EQ("blue", selectionOf(stage, "/Authored", "shadingVariant"));
}

TEST(SceneStageVariantFallbacks, AFallbackTheSetLacksTriesTheNext)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeVariantLayer() })));

    EXPECT_TRUE(stage.applyMasks(fallingBackTo("shadingVariant", { "green", "red" })));
    EXPECT_EQ("red", selectionOf(stage, "/Unselected", "shadingVariant"));

    // With none of them available, nothing is selected.
    EXPECT_TRUE(stage.applyMasks(fallingBackTo("shadingVariant", { "green" })));
    EXPECT_EQ("", selectionOf(stage, "/Unselected", "shadingVariant"));
}

TEST(SceneStageVariantFallbacks, AVariantASelectionBringsInGetsItsFallbackToo)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeVariantLayer() })));

    SceneLoadSet::Masks masks = fallingBackTo("shadingVariant", { "red" });
    masks.variantFallbacks["lod"] = std::vector<std::string>({ "low" });
    EXPECT_TRUE(stage.applyMasks(masks));
    EXPECT_EQ("low", selectionOf(stage, "/Unselected/Inner", "lod"));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Unselected/Inner/Low"))));
}

TEST(SceneStageVariantFallbacks, ClearingTheFallbacksRestoresTheUnselectedState)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeVariantLayer() })));
    const std::string before = describe(stage.getStage());

    SceneLoadSet::Masks masks = fallingBackTo("shadingVariant", { "red" });
    masks.variantFallbacks["lod"] = std::vector<std::string>({ "low" });
    ASSERT_TRUE(stage.applyMasks(masks));
    ASSERT_NE(before, describe(stage.getStage()));

    EXPECT_TRUE(stage.applyMasks(SceneLoadSet::Masks()));
    EXPECT_EQ("", selectionOf(stage, "/Unselected", "shadingVariant"));
    EXPECT_EQ(before, describe(stage.getStage()));
}

TEST(SceneStageVariantFallbacks, TheSelectionsOutliveASync)
{
    SceneStage stage;
    const PXR_NS::SdfLayerRefPtr variants = makeVariantLayer();
    ASSERT_TRUE(stage.sync(stack({ variants })));
    ASSERT_TRUE(stage.applyMasks(fallingBackTo("shadingVariant", { "red" })));

    ASSERT_TRUE(stage.sync(stack({ variants, makeLayer("def Xform \"Other\"\n{\n}\n") })));
    EXPECT_EQ("red", selectionOf(stage, "/Unselected", "shadingVariant"));

    // A layer that selects for the prim wins over the fallback.
    ASSERT_TRUE(stage.sync(stack({ variants, makeLayer("over \"Unselected\" (\n    variants = {\n        string shadingVariant = \"blue\"\n    }\n)\n{\n}\n") })));
    EXPECT_EQ("blue", selectionOf(stage, "/Unselected", "shadingVariant"));
}

TEST(SceneStageVariantFallbacks, ALoadedPayloadsOwnSelectionWithdrawsTheFallback)
{
    MaskFiles files;
    files.write("asset.usda", "(\n    defaultPrim = \"Asset\"\n)\ndef Xform \"Asset\" (\n    variants = {\n        string shadingVariant = \"blue\"\n    }\n)\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr root = files.write("root.usda", std::string("def Xform \"Asset\" (\n    prepend payload = @./asset.usda@\n    prepend variantSets = \"shadingVariant\"\n)\n{\n") + kShadingVariants + "}\n");
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(stack({ root })));

    ASSERT_TRUE(stage.applyMasks(fallingBackTo("shadingVariant", { "red" })));
    EXPECT_EQ("red", selectionOf(stage, "/Asset", "shadingVariant"));

    stage.requestLoad({ PXR_NS::SdfPath("/Asset") }, true);
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    ASSERT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Asset")).IsLoaded());
    EXPECT_EQ("blue", selectionOf(stage, "/Asset", "shadingVariant"));
}

TEST(SceneStageMasks, RequestedMasksApplyOnTheNextServiceInABatchOfTheirOwn)
{
    PayloadCity city(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(city.payload()));
    const PXR_NS::SdfPath kept = building(0, 0);
    const PXR_NS::SdfPath left = building(0, 1);

    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths.push_back(kept.GetString());
    stage.requestMasks(masks);
    stage.requestLoad({ kept }, false);
    EXPECT_TRUE(stage.hasPendingMasks());
    EXPECT_TRUE(stage.hasPendingLoads());
    // Requesting touches nothing.
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(left)));

    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_FALSE(stage.hasPendingMasks());
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(left)));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(kept).IsLoaded());
    const SceneLoadSetPtr reported = stage.getLoadSet();
    ASSERT_TRUE(bool(reported));
    EXPECT_EQ(std::vector<std::string>({ kept.GetString() }), reported->getPopulationPaths());

    // The load waited for the next batch, and cancelling loads leaves masks alone.
    EXPECT_TRUE(stage.hasPendingLoads());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(kept).IsLoaded());
    stage.requestMasks(SceneLoadSet::Masks());
    stage.cancelPendingLoads();
    EXPECT_TRUE(stage.hasPendingMasks());
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(left)));
}

TEST(SceneStageMasks, ANewerRequestSupersedesMasksBeingPrepared)
{
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ makeLayer("def Xform \"A\"\n{\n}\ndef Xform \"B\"\n{\n}\n") })));

    SceneLoadSet::Masks onlyA;
    onlyA.populationMasked = true;
    onlyA.populationPaths.push_back("/A");
    SceneLoadSet::Masks onlyB = onlyA;
    onlyB.populationPaths[0] = "/B";
    stage.requestMasks(onlyA);
    int committed = 0;
    std::vector<SceneLoadSetPtr> prepared;
    const SceneStage::LoadPreparer prepare = [&](const SceneLoadSetPtr& loadSet) -> std::function<void()> {
        prepared.push_back(loadSet);
        if (prepared.size() == 1) {
            stage.requestMasks(onlyB);
        }

        return [&committed]() { ++committed; };
    };
    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock, std::function<bool()>(), prepare));
    ASSERT_EQ(std::size_t(1), prepared.size());
    ASSERT_TRUE(bool(prepared[0]));
    EXPECT_EQ(onlyA.populationPaths, prepared[0]->getPopulationPaths());
    EXPECT_EQ(0, committed);
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/B"))));
    EXPECT_TRUE(stage.hasPendingMasks());

    EXPECT_TRUE(stage.serviceLoads(kNoLock, kNoLock, std::function<bool()>(), prepare));
    EXPECT_EQ(1, committed);
    EXPECT_FALSE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/A"))));
    EXPECT_TRUE(bool(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/B"))));
}

TEST(SceneStageMasks, ListsTheFileLayersAndVariantSetsItComposes)
{
    MaskFiles files;
    const PXR_NS::SdfLayerRefPtr strong = files.write("strong.usda", "def Xform \"OnlyStrong\"\n{\n}\n");
    const PXR_NS::SdfLayerRefPtr weak = files.write("weak.usda", "def Xform \"A\"\n{\n}\n");
    SceneStage stage;
    ASSERT_TRUE(stage.sync(stack({ weak, strong, makeVariantLayer() })));

    std::vector<std::string> owners;
    const std::vector<std::string> layers = SceneOps::getMutableLayers(stage.getStage(), &owners);
    std::vector<std::string> expected = { strong->GetIdentifier(), weak->GetIdentifier() };
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, layers);
    EXPECT_EQ(layers.size(), owners.size());
    EXPECT_EQ(std::vector<std::string>({ "shadingVariant" }), SceneOps::getVariantSetNames(stage.getStage()));

    SceneLoadSet::Masks masks;
    masks.mutedLayers.push_back(strong->GetIdentifier());
    ASSERT_TRUE(stage.applyMasks(masks));
    EXPECT_EQ(std::vector<std::string>({ weak->GetIdentifier() }), SceneOps::getMutableLayers(stage.getStage()));
}

// The thread a reader waits for may have to read a scene itself, while a writer waits for the
// reader: it must be let in, or all three wait for ever.
TEST(SceneWriteBarrierTest, AReaderIsLetInPastAPendingWriterWhileAnotherWaitsForIt)
{
    std::atomic<bool> written(false);
    std::future<void> writer;
    std::future<void> reader;
    {
        const SceneWriteBarrier::ReadScope reading;
        writer = std::async(std::launch::async, [&written]() {
            std::string error;
            EXPECT_TRUE(SceneWriteBarrier::runExclusive([&written]() { written = true; }, &error)) << error;
        });
        // Until the writer is pending a new reader gets in at once; from then on it is held out.
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool heldOut = false;
        while (!heldOut && (std::chrono::steady_clock::now() < deadline)) {
            reader = std::async(std::launch::async, []() { const SceneWriteBarrier::ReadScope scope; });
            heldOut = reader.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout;
        }
        EXPECT_TRUE(heldOut);
        if (heldOut) {
            const SceneWriteBarrier::WaitScope waiting;
            EXPECT_EQ(std::future_status::ready, reader.wait_for(std::chrono::seconds(10)));
            EXPECT_FALSE(written.load());
        }
    }
    writer.wait();
    reader.wait();
    EXPECT_TRUE(written.load());
}
