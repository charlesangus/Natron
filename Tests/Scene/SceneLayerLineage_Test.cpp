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

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>

#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kCamPath = "/World/Cam";
const char* const kOpPath = "/World/Cam.xformOp:translate";

SceneLayerMemo::Key
makeKey(U64 digest)
{
    SceneLayerMemo::Key key;

    key.nodeDigest = digest;
    key.firstFrame = 1.;
    key.lastFrame = 100.;
    key.framesPerSecond = 24.;

    return key;
}

// The scene an edit transform sits on: a camera under /World.
ScenePayload
baseScene()
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("SceneLayerLineageTest");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n\ndef Xform \"World\"\n{\n    def Camera \"Cam\"\n    {\n    }\n}\n"));

    return SceneOps::appendLayer(ScenePayload(), layer, 1);
}

// Authors an over on the camera translating it by z at the default time, and by each of
// samples' values at its time when there are any.
SceneLayerMemo::AuthorFunc
translateBy(double z,
            const std::map<double, double>& samples = std::map<double, double>())
{
    return [z, samples](const SceneLayerEdit& edit, std::string* errorMessage) {
        PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, PXR_NS::SdfPath(kCamPath));
        if (!prim) {
            *errorMessage = "could not create the camera's over";

            return false;
        }
        PXR_NS::SdfAttributeSpecHandle op = PXR_NS::SdfAttributeSpec::New(prim, "xformOp:translate", PXR_NS::SdfValueTypeNames->Double3);
        if (!op) {
            *errorMessage = "could not create the translate op";

            return false;
        }
        op->SetDefaultValue(PXR_NS::VtValue(PXR_NS::GfVec3d(0., 0., z)));
        for (const std::pair<const double, double>& sample : samples) {
            edit.layer->SetTimeSample(op->GetPath(), sample.first, PXR_NS::GfVec3d(0., 0., sample.second));
        }

        return true;
    };
}

ScenePayload
produce(SceneLayerMemo& memo,
        U64 digest,
        const ScenePayload& upstream,
        const SceneLayerMemo::AuthorFunc& author)
{
    ScenePayload output;
    std::string error;

    EXPECT_TRUE(memo.produce(makeKey(digest), upstream, "SceneLayerLineageTest", author, &output, &error)) << error;

    return output;
}

SceneLayerEntry
topEntry(const ScenePayload& payload)
{
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);

    return layers.empty() ? SceneLayerEntry() : layers.back();
}

double
translateZ(const PXR_NS::UsdStageRefPtr& stage,
           const PXR_NS::UsdTimeCode& time = PXR_NS::UsdTimeCode::Default())
{
    PXR_NS::GfVec3d value(0.);

    stage->GetAttributeAtPath(PXR_NS::SdfPath(kOpPath)).Get(&value, time);

    return value[2];
}

// The ObjectsChanged notices one stage sends: resynced paths, and changed-info paths with their fields.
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
            std::vector<PXR_NS::TfToken>& fields = changedInfo[path];
            for (const PXR_NS::TfToken& field : notice.GetChangedFields(path)) {
                fields.push_back(field);
            }
        }
    }

    void clear()
    {
        notices = 0;
        resynced.clear();
        changedInfo.clear();
    }

    int notices = 0;
    std::vector<PXR_NS::SdfPath> resynced;
    std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>> changedInfo;

private:
    PXR_NS::TfNotice::Key _key;
};

std::vector<std::string>
rootSubLayers(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::SdfSubLayerProxy paths = stage->GetRootLayer()->GetSubLayerPaths();

    return std::vector<std::string>(paths.begin(), paths.end());
}

bool
hasField(const std::vector<PXR_NS::TfToken>& fields,
         const PXR_NS::TfToken& field)
{
    return std::find(fields.begin(), fields.end(), field) != fields.end();
}
} // anonymous namespace

TEST(SceneLayerLineage, ReauthoringTheSameContentKeepsTheLayer)
{
    SceneLayerMemo memo;
    const ScenePayload base = baseScene();

    const ScenePayload first = produce(memo, 1, base, translateBy(5.));
    const ScenePayload second = produce(memo, 2, base, translateBy(5.));

    EXPECT_EQ((U64)2, memo.getAuthorCount());
    // The key moved the hash caches use, but the layer, which is what isSameStack compares and
    // what stages compose, is the one already handed out.
    EXPECT_TRUE(first.isSameStack(second));
    EXPECT_NE(first.getStackHash(), second.getStackHash());
    ASSERT_TRUE(bool(topEntry(first).layer));
    EXPECT_EQ(topEntry(first).layer, topEntry(second).layer);
    EXPECT_FALSE(topEntry(second).layer->PermissionToEdit());

    const ScenePayload changed = produce(memo, 3, base, translateBy(6.));
    EXPECT_NE(topEntry(second).layer, topEntry(changed).layer);
}

TEST(SceneLayerLineage, ALineageMemoTagsEveryLayerWithOneLineageOfItsOwn)
{
    SceneLayerMemo plain;
    SceneLayerMemo memo;
    SceneLayerMemo other;
    memo.setLineage(true);
    other.setLineage(true);
    const ScenePayload base = baseScene();

    EXPECT_EQ((U64)0, topEntry(produce(plain, 1, base, translateBy(1.))).lineage);
    const SceneLayerEntry first = topEntry(produce(memo, 1, base, translateBy(1.)));
    const SceneLayerEntry second = topEntry(produce(memo, 2, base, translateBy(2.)));
    EXPECT_NE((U64)0, first.lineage);
    EXPECT_EQ(first.lineage, second.lineage);
    EXPECT_NE(first.layer, second.layer);
    EXPECT_NE(first.lineage, topEntry(produce(other, 1, base, translateBy(1.))).lineage);

    memo.setLineage(false);
    EXPECT_EQ((U64)0, topEntry(produce(memo, 3, base, translateBy(3.))).lineage);
}

// A stage synced to a lineage's successive layers keeps the layer it composes them through, and
// hears of the edited value as changed info on the op alone: nothing is resynced.
TEST(SceneLayerLineage, ASyncedStageHearsOnlyTheEditedValue)
{
    SceneLayerMemo memo;
    memo.setLineage(true);
    const ScenePayload base = baseScene();
    SceneStage stage;
    ASSERT_TRUE(stage.isValid());

    const ScenePayload first = produce(memo, 1, base, translateBy(1.));
    ASSERT_TRUE(stage.sync(first));
    EXPECT_EQ(1., translateZ(stage.getStage()));
    const std::vector<std::string> subLayers = rootSubLayers(stage.getStage());

    NoticeLog log(stage.getStage());
    const ScenePayload moved = produce(memo, 2, base, translateBy(2.));
    ASSERT_TRUE(stage.sync(moved));
    EXPECT_EQ(2., translateZ(stage.getStage()));
    EXPECT_EQ(subLayers, rootSubLayers(stage.getStage()));
    EXPECT_TRUE(log.resynced.empty()) << log.resynced.front();
    ASSERT_EQ((std::size_t)1, log.changedInfo.size());
    EXPECT_EQ(PXR_NS::SdfPath(kOpPath), log.changedInfo.begin()->first);
    EXPECT_TRUE(hasField(log.changedInfo.begin()->second, PXR_NS::SdfFieldKeys->Default));
    EXPECT_TRUE(stage.isSyncedTo(moved));

    // Time samples come across the same way.
    log.clear();
    const ScenePayload animated = produce(memo, 3, base, translateBy(2., { { 1., 10. }, { 3., 30. } }));
    ASSERT_TRUE(stage.sync(animated));
    EXPECT_EQ(20., translateZ(stage.getStage(), PXR_NS::UsdTimeCode(2.)));
    EXPECT_TRUE(log.resynced.empty());
    ASSERT_EQ((std::size_t)1, log.changedInfo.size());
    EXPECT_TRUE(hasField(log.changedInfo.begin()->second, PXR_NS::SdfFieldKeys->TimeSamples));

    // Back to the first edit, as an undo brings it.
    log.clear();
    ASSERT_TRUE(stage.sync(produce(memo, 1, base, translateBy(1.))));
    EXPECT_EQ(1., translateZ(stage.getStage(), PXR_NS::UsdTimeCode(2.)));
    EXPECT_TRUE(log.resynced.empty());
    EXPECT_EQ(subLayers, rootSubLayers(stage.getStage()));

    // The composed stage is the one the stack composes on its own.
    PXR_NS::UsdStageRefPtr fresh = SceneOps::compose(moved);
    ASSERT_TRUE(bool(fresh));
    ASSERT_TRUE(stage.sync(moved));
    EXPECT_EQ(translateZ(fresh), translateZ(stage.getStage()));
}

// An upstream edit under the lineage still reaches the stage, which keeps composing the lineage
// through the same layer.
TEST(SceneLayerLineage, AnUpstreamEditBelowTheLineageStillReachesTheStage)
{
    SceneLayerMemo memo;
    memo.setLineage(true);
    SceneStage stage;
    ASSERT_TRUE(stage.isValid());

    ASSERT_TRUE(stage.sync(produce(memo, 1, baseScene(), translateBy(1.))));
    const std::string lineageLayer = rootSubLayers(stage.getStage())[1];

    PXR_NS::SdfLayerRefPtr extra = SceneOps::createNodeLayer("SceneLayerLineageTest");
    ASSERT_TRUE(extra->ImportFromString("#usda 1.0\n\ndef Xform \"Other\"\n{\n}\n"));
    const ScenePayload upstream = SceneOps::appendLayer(baseScene(), extra, 2);
    const ScenePayload edited = produce(memo, 1, upstream, translateBy(1.));
    ASSERT_TRUE(stage.sync(edited));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Other")).IsValid());
    EXPECT_EQ(1., translateZ(stage.getStage()));
    EXPECT_EQ(lineageLayer, rootSubLayers(stage.getStage())[1]);
}

// A lineage edit that adds or removes a prim swaps in a new layer, so the stage resyncs what the
// lineage authors, as it does for a layer outside a lineage; the next value edit transfers again.
TEST(SceneLayerLineage, AnEditThatAddsOrRemovesAPrimSwapsTheLayer)
{
    SceneLayerMemo memo;
    memo.setLineage(true);
    const ScenePayload base = baseScene();
    SceneStage stage;
    ASSERT_TRUE(stage.isValid());

    const PXR_NS::SdfPath added("/World/Cam/Added");
    const SceneLayerMemo::AuthorFunc moveAndAdd = [added](const SceneLayerEdit& edit, std::string* errorMessage) {
        if (!translateBy(3.)(edit, errorMessage)) {
            return false;
        }
        if (!PXR_NS::SdfCreatePrimInLayer(edit.layer, added)) {
            *errorMessage = "could not create the added prim";
            return false;
        }
        return true;
    };

    ASSERT_TRUE(stage.sync(produce(memo, 1, base, translateBy(1.))));
    const std::vector<std::string> subLayers = rootSubLayers(stage.getStage());

    NoticeLog log(stage.getStage());
    ASSERT_TRUE(stage.sync(produce(memo, 2, base, moveAndAdd)));
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(added).IsValid());
    EXPECT_EQ(3., translateZ(stage.getStage()));
    EXPECT_NE(subLayers, rootSubLayers(stage.getStage()));
    EXPECT_FALSE(log.resynced.empty());
    const std::vector<std::string> withAdded = rootSubLayers(stage.getStage());

    log.clear();
    ASSERT_TRUE(stage.sync(produce(memo, 3, base, translateBy(4.))));
    EXPECT_FALSE(stage.getStage()->GetPrimAtPath(added).IsValid());
    EXPECT_EQ(4., translateZ(stage.getStage()));
    EXPECT_NE(withAdded, rootSubLayers(stage.getStage()));
    EXPECT_FALSE(log.resynced.empty());
    const std::vector<std::string> removed = rootSubLayers(stage.getStage());

    log.clear();
    ASSERT_TRUE(stage.sync(produce(memo, 4, base, translateBy(5.))));
    EXPECT_EQ(5., translateZ(stage.getStage()));
    EXPECT_EQ(removed, rootSubLayers(stage.getStage()));
    EXPECT_TRUE(log.resynced.empty());
}
