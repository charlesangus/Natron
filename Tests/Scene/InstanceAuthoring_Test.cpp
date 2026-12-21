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
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/InstanceAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<std::int64_t> Ids;
typedef std::vector<bool> Mask;

const PXR_NS::SdfPath kInstancer("/World/inst");

PXR_NS::VtInt64Array
arrayOf(const Ids& ids)
{
    return PXR_NS::VtInt64Array(ids.begin(), ids.end());
}

Ids
idsOf(const PXR_NS::VtInt64Array& array)
{
    return Ids(array.cbegin(), array.cend());
}

// An input layer holding a point instancer, and a node's layer over it.
struct Fixture {
    PXR_NS::SdfLayerRefPtr inputLayer;
    PXR_NS::UsdStageRefPtr input;
    PXR_NS::UsdGeomPointInstancer instancer;
    SceneLayerEdit edit;

    explicit Fixture(std::size_t count = 5)
        : inputLayer(PXR_NS::SdfLayer::CreateAnonymous(".usda"))
        , input(PXR_NS::UsdStage::Open(inputLayer))
    {
        instancer = PXR_NS::UsdGeomPointInstancer::Define(input, kInstancer);
        instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(count, 0));
        edit.layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        edit.firstFrame = 1.;
        edit.lastFrame = 3.;
    }

    InstanceAuthoring::Removal read(InstanceAuthoring::RemovalModeEnum mode,
                                    const Ids& ids,
                                    const std::vector<double>& frames = { 1., 2., 3. }) const
    {
        InstanceAuthoring::Removal removal;
        std::string error;
        EXPECT_TRUE(InstanceAuthoring::readRemoval(input, kInstancer, mode, ids, frames, [](double frame) { return frame; }, nullptr, &removal, &error)) << error;

        return removal;
    }

    InstanceAuthoring::Removal readOverTime(InstanceAuthoring::RemovalModeEnum mode,
                                            const InstanceSelector::TimedIds& ids) const
    {
        InstanceAuthoring::Removal removal;
        std::string error;
        EXPECT_TRUE(InstanceAuthoring::readRemovalOverTime(input, kInstancer, mode, ids, { 1., 2., 3. }, [](double frame) { return frame; }, nullptr, &removal, &error)) << error;

        return removal;
    }

    // The node's layer over the input, once removal is authored.
    PXR_NS::UsdGeomPointInstancer author(const InstanceAuthoring::Removal& removal)
    {
        std::string error;
        EXPECT_TRUE(InstanceAuthoring::authorRemovals(edit, { removal }, &error)) << error;
        root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        root->SetSubLayerPaths({ edit.layer->GetIdentifier(), inputLayer->GetIdentifier() });
        output = PXR_NS::UsdStage::Open(root);

        return PXR_NS::UsdGeomPointInstancer(output->GetPrimAtPath(kInstancer));
    }

    PXR_NS::SdfLayerRefPtr root;
    PXR_NS::UsdStageRefPtr output;
};

Mask
maskAt(const PXR_NS::UsdGeomPointInstancer& instancer,
       double time)
{
    return instancer.ComputeMaskAtTime(PXR_NS::UsdTimeCode(time));
}

Ids
invisibleAt(const PXR_NS::UsdGeomPointInstancer& instancer,
            double time)
{
    PXR_NS::VtInt64Array ids;
    instancer.GetInvisibleIdsAttr().Get(&ids, PXR_NS::UsdTimeCode(time));

    return idsOf(ids);
}

std::size_t
authoredSamples(const PXR_NS::UsdGeomPointInstancer& instancer)
{
    return instancer.GetInvisibleIdsAttr().GetNumTimeSamples();
}
} // anonymous namespace

TEST(InstanceAuthoring, DeactivateAddsToWhatTheInputDeactivates)
{
    {
        Fixture f;
        const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalDeactivate, { 3, 1, 3 }));
        EXPECT_EQ(Mask({ true, false, true, false, true }), maskAt(result, 1.));
        EXPECT_FALSE(result.GetInvisibleIdsAttr().HasAuthoredValue());
    }
    PXR_NS::SdfInt64ListOp appended;
    appended.SetAppendedItems({ 0 });
    PXR_NS::SdfInt64ListOp explicitIds;
    explicitIds.SetExplicitItems({ 0 });
    for (const PXR_NS::SdfInt64ListOp& inputIds : { appended, explicitIds }) {
        Fixture f;
        f.instancer.GetPrim().SetMetadata(PXR_NS::UsdGeomTokens->inactiveIds, inputIds);
        const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalDeactivate, { 1, 3 }));
        EXPECT_EQ(Mask({ false, false, true, false, true }), maskAt(result, 1.));
    }
}

TEST(InstanceAuthoring, HideAddsToAStaticInputValueAsADefault)
{
    Fixture f;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 4, 1, 0 }));
    const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalHide, { 3, 1 }));
    EXPECT_EQ(0u, authoredSamples(result));
    EXPECT_EQ(Ids({ 0, 1, 3, 4 }), invisibleAt(result, 1.));
    EXPECT_EQ(Mask({ false, false, true, false, false }), maskAt(result, 1.));
    EXPECT_FALSE(result.GetPrim().HasAuthoredMetadata(PXR_NS::UsdGeomTokens->inactiveIds));
}

TEST(InstanceAuthoring, HideAddsToEverySampleOfAVaryingInputValue)
{
    Fixture f;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 0 }), PXR_NS::UsdTimeCode(1.));
    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 1, 4 }), PXR_NS::UsdTimeCode(3.));
    const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalHide, { 1, 3 }));
    EXPECT_EQ(3u, authoredSamples(result));
    EXPECT_EQ(Ids({ 0, 1, 3 }), invisibleAt(result, 1.));
    EXPECT_EQ(Ids({ 0, 1, 3 }), invisibleAt(result, 2.));
    EXPECT_EQ(Ids({ 1, 3, 4 }), invisibleAt(result, 3.));
}

TEST(InstanceAuthoring, OneFrameAuthorsADefaultOverAVaryingInputValue)
{
    Fixture f;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 0 }), PXR_NS::UsdTimeCode(1.));
    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 4 }), PXR_NS::UsdTimeCode(3.));
    const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalHide, { 1 }, { 3. }));
    EXPECT_EQ(0u, authoredSamples(result));
    EXPECT_EQ(Ids({ 1, 4 }), invisibleAt(result, 1.));
}

TEST(InstanceAuthoring, VaryingIdsAreSampledSoThatTheMaskFollowsThem)
{
    Fixture f(3);
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 7 }));
    f.instancer.CreateIdsAttr().Set(arrayOf({ 5, 6, 7 }), PXR_NS::UsdTimeCode(1.));
    f.instancer.GetIdsAttr().Set(arrayOf({ 6, 7, 8 }), PXR_NS::UsdTimeCode(2.));
    const InstanceAuthoring::Removal removal = f.read(InstanceAuthoring::eRemovalHide, { 6 });
    ASSERT_EQ(3u, removal.invisibleIds.size());
    EXPECT_TRUE(removal.invisibleIds[0].IsIdentical(removal.invisibleIds[2]));

    const PXR_NS::UsdGeomPointInstancer result = f.author(removal);
    EXPECT_EQ(3u, authoredSamples(result));
    EXPECT_TRUE(result.GetInvisibleIdsAttr().ValueMightBeTimeVarying());
    EXPECT_EQ(Mask({ true, false, false }), maskAt(result, 1.));
    EXPECT_EQ(Mask({ false, false, true }), maskAt(result, 2.));
}

TEST(InstanceAuthoring, AVaryingNumberOfInstancesIsSampledSoThatTheMaskFollowsIt)
{
    Fixture f(2);
    f.instancer.GetProtoIndicesAttr().Set(PXR_NS::VtIntArray(2, 0), PXR_NS::UsdTimeCode(1.));
    f.instancer.GetProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0), PXR_NS::UsdTimeCode(2.));
    const PXR_NS::UsdGeomPointInstancer result = f.author(f.read(InstanceAuthoring::eRemovalHide, { 1 }));
    EXPECT_EQ(3u, authoredSamples(result));
    EXPECT_EQ(Mask({ true, false }), maskAt(result, 1.));
    EXPECT_EQ(Mask({ true, false, true }), maskAt(result, 2.));
}

TEST(InstanceAuthoring, IdsOfEachFrameAreHiddenThereAndDeactivatedTogether)
{
    InstanceSelector::TimedIds ids;
    ids.all = { 1, 3, 4 };
    ids.perTime = { arrayOf({ 1 }), arrayOf({}), arrayOf({ 3, 4 }) };
    Fixture f;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 0 }));
    const InstanceAuthoring::Removal hidden = f.readOverTime(InstanceAuthoring::eRemovalHide, ids);
    PXR_NS::UsdGeomPointInstancer result = f.author(hidden);
    EXPECT_EQ(3u, authoredSamples(result));
    EXPECT_EQ(Ids({ 0, 1 }), invisibleAt(result, 1.));
    EXPECT_EQ(Ids({ 0 }), invisibleAt(result, 2.));
    EXPECT_EQ(Ids({ 0, 3, 4 }), invisibleAt(result, 3.));

    // The same ids altogether, at other frames.
    InstanceSelector::TimedIds moved = ids;
    std::swap(moved.perTime[0], moved.perTime[2]);
    EXPECT_NE(hidden.digest, f.readOverTime(InstanceAuthoring::eRemovalHide, moved).digest);

    f.edit.layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    result = f.author(f.readOverTime(InstanceAuthoring::eRemovalDeactivate, ids));
    EXPECT_EQ(Ids({ 0 }), invisibleAt(result, 3.));
    EXPECT_EQ(Mask({ false, false, true, false, false }), maskAt(result, 2.));
}

TEST(InstanceAuthoring, IdsOfOtherFramesAreAnError)
{
    InstanceSelector::TimedIds ids;
    ids.all = { 1 };
    ids.perTime = { arrayOf({ 1 }), arrayOf({}) };
    Fixture f;
    InstanceAuthoring::Removal removal;
    std::string error;
    EXPECT_FALSE(InstanceAuthoring::readRemovalOverTime(f.input, kInstancer, InstanceAuthoring::eRemovalHide, ids, { 1., 2., 3. }, [](double frame) { return frame; }, nullptr, &removal, &error));
    EXPECT_NE("", error);
}

TEST(InstanceAuthoring, SamplesAreReadAndWrittenAtTheirOwnTimeCodes)
{
    Fixture f;
    f.edit.framesPerSecond = 12.;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 0 }), PXR_NS::UsdTimeCode(2.));
    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 4 }), PXR_NS::UsdTimeCode(4.));
    InstanceAuthoring::Removal removal;
    std::string error;
    ASSERT_TRUE(InstanceAuthoring::readRemoval(f.input, kInstancer, InstanceAuthoring::eRemovalHide, { 1 }, { 1., 2. }, [](double frame) { return 2. * frame; }, nullptr, &removal, &error));
    // With no upstream payload the layer runs at the project's rate, one time code a frame.
    const PXR_NS::UsdGeomPointInstancer result = f.author(removal);
    std::vector<double> times;
    result.GetInvisibleIdsAttr().GetTimeSamples(&times);
    EXPECT_EQ(std::vector<double>({ 1., 2. }), times);
    EXPECT_EQ(Ids({ 0, 1 }), invisibleAt(result, 1.));
    EXPECT_EQ(Ids({ 1, 4 }), invisibleAt(result, 2.));
}

TEST(InstanceAuthoring, TheDigestFollowsWhatWasRead)
{
    Fixture f;
    f.instancer.CreateInvisibleIdsAttr().Set(arrayOf({ 0 }));
    const U64 digest = f.read(InstanceAuthoring::eRemovalHide, { 1, 3 }).digest;
    EXPECT_NE(0u, digest);
    EXPECT_EQ(digest, f.read(InstanceAuthoring::eRemovalHide, { 3, 1 }).digest);
    EXPECT_NE(digest, f.read(InstanceAuthoring::eRemovalHide, { 1 }).digest);
    EXPECT_NE(digest, f.read(InstanceAuthoring::eRemovalDeactivate, { 1, 3 }).digest);

    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 0, 2 }));
    EXPECT_NE(digest, f.read(InstanceAuthoring::eRemovalHide, { 1, 3 }).digest);

    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 0 }), PXR_NS::UsdTimeCode(1.));
    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 0 }), PXR_NS::UsdTimeCode(2.));
    const U64 sampled = f.read(InstanceAuthoring::eRemovalHide, { 1, 3 }).digest;
    EXPECT_NE(digest, sampled);
    f.instancer.GetInvisibleIdsAttr().Set(arrayOf({ 2 }), PXR_NS::UsdTimeCode(2.));
    EXPECT_NE(sampled, f.read(InstanceAuthoring::eRemovalHide, { 1, 3 }).digest);
}

TEST(InstanceAuthoring, NoIdsAuthorNothingAndBadInputFails)
{
    Fixture f;
    f.author(f.read(InstanceAuthoring::eRemovalHide, Ids()));
    EXPECT_TRUE(f.edit.layer->GetRootPrims().empty());

    PXR_NS::UsdGeomMesh::Define(f.input, PXR_NS::SdfPath("/World/Box"));
    const auto same = [](double frame) { return frame; };
    InstanceAuthoring::Removal removal;
    std::string error;
    EXPECT_FALSE(InstanceAuthoring::readRemoval(f.input, PXR_NS::SdfPath("/World/Box"), InstanceAuthoring::eRemovalHide, { 1 }, { 1. }, same, nullptr, &removal, &error));
    EXPECT_EQ("/World/Box is not a point instancer.", error);
    EXPECT_FALSE(InstanceAuthoring::readRemoval(f.input, kInstancer, InstanceAuthoring::eRemovalHide, { 1 }, {}, same, nullptr, &removal, &error));
    EXPECT_EQ("There is no frame to read /World/inst at.", error);
    EXPECT_FALSE(InstanceAuthoring::readRemoval(f.input, kInstancer, InstanceAuthoring::eRemovalHide, { 1 }, { 1. }, same, []() { return true; }, &removal, &error));
    EXPECT_EQ("", error);
}

TEST(InstanceAuthoring, ALargeSelectionIsRemovedInBothModes)
{
    const std::size_t count = 100000;
    Ids ids(count - 1);
    std::iota(ids.begin(), ids.end(), 1);
    for (InstanceAuthoring::RemovalModeEnum mode : { InstanceAuthoring::eRemovalDeactivate, InstanceAuthoring::eRemovalHide }) {
        Fixture f(count);
        const Mask mask = maskAt(f.author(f.read(mode, ids)), 1.);
        ASSERT_EQ(count, mask.size());
        EXPECT_TRUE(mask[0]);
        EXPECT_EQ(1, (int)std::count(mask.begin(), mask.end(), true));
    }
}
