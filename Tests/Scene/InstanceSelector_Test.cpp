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

#include <cstdint>
#include <string>
#include <vector>

#include <pxr/usd/usd/payloads.h>
#include <pxr/usd/usd/references.h>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/InstanceSelector.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::vector<std::int64_t> Ids;
typedef std::vector<std::string> Texts;

// What split() makes of text: the plain expression, then each entry as format() writes it, or
// "error: ..." alone.
Texts
split(const std::string& text)
{
    std::string plain;
    std::vector<InstanceSelector::Entry> entries;
    std::string error;
    if (!InstanceSelector::split(text, &plain, &entries, &error)) {
        return Texts(1, "error: " + error);
    }
    Texts result(1, plain);
    for (const InstanceSelector::Entry& entry : entries) {
        result.push_back(InstanceSelector::format(entry));
    }

    return result;
}

InstanceSelector::Entry
entryOf(const std::string& text)
{
    std::string plain;
    std::vector<InstanceSelector::Entry> entries;
    std::string error;
    EXPECT_TRUE(InstanceSelector::split(text, &plain, &entries, &error)) << error;
    EXPECT_EQ(1u, entries.size());

    return entries.empty() ? InstanceSelector::Entry() : entries.front();
}

std::string
rangesText(const std::vector<InstanceSelector::IndexRange>& ranges)
{
    InstanceSelector::Entry entry;
    entry.ranges = ranges;

    return InstanceSelector::format(entry);
}

// A stage with the point instancer /World/inst of count instances, and the mesh /World/Box.
PXR_NS::UsdStageRefPtr
makeStage(int count,
          const Ids& ids = Ids())
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World"));
    PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/World/Box"));
    PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/World/inst"));
    instancer.CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray((std::size_t)count, 0));
    if (!ids.empty()) {
        instancer.CreateIdsAttr().Set(PXR_NS::VtInt64Array(ids.begin(), ids.end()));
    }

    return stage;
}

// Resolves text, which has to be one entry, and expects that to succeed.
InstanceSelector::Selection
resolve(const PXR_NS::UsdStageRefPtr& stage,
        const std::string& text,
        double time = 1.)
{
    InstanceSelector::Selection selection;
    std::string error;
    EXPECT_TRUE(InstanceSelector::resolve(stage, entryOf(text), PXR_NS::UsdTimeCode(time), &selection, &error)) << error;

    return selection;
}

// /World/inst with the ids of each of ids at times 1, 2, 3...
PXR_NS::UsdStageRefPtr
makeVaryingStage(const std::vector<Ids>& ids)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(0);
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    instancer.CreateIdsAttr();
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const PXR_NS::UsdTimeCode time((double)(i + 1));
        instancer.GetProtoIndicesAttr().Set(PXR_NS::VtIntArray(ids[i].size(), 0), time);
        instancer.GetIdsAttr().Set(PXR_NS::VtInt64Array(ids[i].begin(), ids[i].end()), time);
    }

    return stage;
}

const std::vector<PXR_NS::UsdTimeCode> kTimes = { PXR_NS::UsdTimeCode(1.), PXR_NS::UsdTimeCode(2.), PXR_NS::UsdTimeCode(3.) };

struct OverTime {
    InstanceSelector::Selection selection;
    InstanceSelector::TimedIds ids;
};

// Resolves text at kTimes and expects that to succeed.
OverTime
resolveOverTime(const PXR_NS::UsdStageRefPtr& stage,
                const std::string& text,
                InstanceSelector::InstanceSetEnum set,
                bool keepPerTime = true)
{
    OverTime result;
    std::string error;
    EXPECT_TRUE(InstanceSelector::resolveOverTime(stage, entryOf(text), set, kTimes, keepPerTime, nullptr, &result.selection, &result.ids, &error)) << error;

    return result;
}

std::vector<Ids>
perTime(const InstanceSelector::TimedIds& ids)
{
    std::vector<Ids> result;
    for (const PXR_NS::VtInt64Array& array : ids.perTime) {
        result.push_back(Ids(array.cbegin(), array.cend()));
    }

    return result;
}

std::string
resolveError(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& text)
{
    InstanceSelector::Selection selection;
    std::string error;
    EXPECT_FALSE(InstanceSelector::resolve(stage, entryOf(text), PXR_NS::UsdTimeCode(1.), &selection, &error));

    return error;
}
} // anonymous namespace

TEST(InstanceSelector, EntriesHoldIndicesRangesAndStars)
{
    EXPECT_EQ(Texts({ "", "/World/inst<3>" }), split("/World/inst<3>"));
    EXPECT_EQ(Texts({ "", "/World/inst<1 3>" }), split("/World/inst<1 3>"));
    EXPECT_EQ(Texts({ "", "/World/inst<2-5>" }), split("/World/inst<2-5>"));
    EXPECT_EQ(Texts({ "", "/World/inst<*>" }), split(" /World/inst< * > "));
    EXPECT_EQ(Texts({ "", "/World/inst<*>" }), split("/World/inst<1 * 7-9>"));
    EXPECT_EQ(Texts({ "", "/inst_2<7>" }), split("/inst_2<007>"));
}

TEST(InstanceSelector, EntriesAreSortedAndMergedPerInstancer)
{
    EXPECT_EQ(Texts({ "", "/a<0-6 9>" }), split("/a<9 2-5 0 1 4-6>"));
    EXPECT_EQ(Texts({ "", "/a<1 3-4>", "/b<2>" }), split("/a<3> /b<2> /a<1 4>"));
    EXPECT_EQ(Texts({ "", "/a<*>" }), split("/a<3> /a<*>"));
}

TEST(InstanceSelector, FormatWritesTheShortestForm)
{
    InstanceSelector::Entry entry;
    entry.path = "/World/inst";
    EXPECT_EQ("", InstanceSelector::format(entry));
    entry.ranges = { { 7, 7 }, { 2, 2 }, { 0, 0 }, { 3, 3 }, { 4, 4 }, { 2, 3 } };
    EXPECT_EQ("/World/inst<0 2-4 7>", InstanceSelector::format(entry));
    entry.all = true;
    EXPECT_EQ("/World/inst<*>", InstanceSelector::format(entry));
}

TEST(InstanceSelector, TheRestStaysAPlainExpression)
{
    EXPECT_EQ(Texts({ "/World/Box", "/World/inst<2>" }), split("/World/Box /World/inst<2>"));
    EXPECT_EQ(Texts({ "/World/Box  /World/Cam", "/World/inst<2>" }), split("/World/Box /World/inst<2> /World/Cam"));
    EXPECT_EQ(Texts({ "(/World/* - /World/Box)", "/World/inst<2>" }), split("(/World/* - /World/Box) /World/inst<2>"));
    EXPECT_EQ(Texts({ "~/World/Box", "/World/inst<2>" }), split("~/World/Box /World/inst<2>"));
    EXPECT_EQ(Texts({ "//{isa:Mesh and name:\"x} /y<2>\"}", "/World/inst<2>" }), split("//{isa:Mesh and name:\"x} /y<2>\"} /World/inst<2>"));
}

TEST(InstanceSelector, SquareBracketsStayInThePlainExpression)
{
    const char* const texts[] = {
        "", "  ", " /World/Box ", "/World/Box[ab]", "/World/Box[a-c]", "/World/Box[0-3]", "/World/B*[2]", "//inst[2]", "inst[2]",
        "/World/Box[0-3]/Geo", "/World/Box[0-3]*", "/World/inst.ids[2]", "/World/Box[1,3]/Geo", "/World/B*[1,3]", "/World/inst[1 3",
        "%/World/Set:all[2]", "//{name:\"a<2>\"}", "/World/* - /World/Box[0-3]", "(/World/Box[0-3] /World/Cam) - /World/Box2"
    };
    for (const char* text : texts) {
        EXPECT_EQ(Texts({ text }), split(text));
    }
    EXPECT_EQ(Texts({ std::string("/a\0[2]", 6) }), split(std::string("/a\0[2]", 6)));
    EXPECT_EQ(Texts({ "/World/Box[0-3]", "/World/inst<2>" }), split("/World/Box[0-3] /World/inst<2>"));
}

TEST(InstanceSelector, BadIndicesAreErrorsNamingThePathAndTheText)
{
    const auto notAnInstance = [](const std::string& item) {
        return Texts({ "error: \"" + item + "\" in /World/inst<...> is not an instance: write an index such as 3, a range such as 2-5 without spaces, or * for every instance." });
    };
    EXPECT_EQ(notAnInstance("-3"), split("/World/inst<1 -3>"));
    EXPECT_EQ(notAnInstance("1-"), split("/World/inst<1->"));
    EXPECT_EQ(notAnInstance("-"), split("/World/inst<1 - 3>"));
    EXPECT_EQ(notAnInstance("1-2-3"), split("/World/inst<1-2-3>"));
    EXPECT_EQ(notAnInstance("1*"), split("/World/inst<1*>"));
    EXPECT_EQ(notAnInstance("**"), split("/World/inst<**>"));
    EXPECT_EQ(Texts({ "error: /World/inst<> names no instance: write an index such as /World/inst<0>, or /World/inst<*> for every instance." }),
              split("/World/inst< >"));
    EXPECT_EQ(Texts({ "error: The range 5-2 in /World/inst<...> runs backwards: write 2-5." }), split("/World/inst<5-2>"));
    EXPECT_EQ(Texts({ "error: \"99999999999999999999\" in /World/inst<...> is too large to be an instance index." }),
              split("/World/inst<99999999999999999999>"));
    EXPECT_EQ(notAnInstance("1,a"), split("/World/inst<1,a>"));
    EXPECT_EQ(Texts({ "error: The < after /World/inst is never closed: write /World/inst<0> to select an instance." }), split("/World/inst<1 3"));
}

TEST(InstanceSelector, AnEntryIsALiteralPathAndItsIndicesAlone)
{
    const auto notLiteral = [](const std::string& path) {
        return Texts({ "error: \"" + path + "<\" cannot select instances: write the path of a point instancer, with no wildcard, bracket or "
                                            "property, before the <, as in /World/inst<0>." });
    };
    EXPECT_EQ(notLiteral("/World/B*"), split("/World/B*<2>"));
    EXPECT_EQ(notLiteral("//inst"), split("//inst<2>"));
    EXPECT_EQ(notLiteral("inst"), split("inst<2>"));
    EXPECT_EQ(notLiteral(""), split("/World/Box <2>"));
    EXPECT_EQ(notLiteral("/World/Box[0-3]"), split("/World/Box[0-3]<2>"));
    EXPECT_EQ(notLiteral("/World/inst.ids"), split("/World/inst.ids<2>"));

    const auto followed = [](const std::string& path) {
        return Texts({ "error: " + path + "<...> cannot be followed by more text: an entry ends at its >, and an instance inside an instance "
                                          "cannot be selected." });
    };
    EXPECT_EQ(followed("/World/inst"), split("/World/inst<2><7>"));
    EXPECT_EQ(followed("/World/inst"), split("/World/inst<2>[7]"));
    EXPECT_EQ(followed("/World/inst"), split("/World/inst<0-3>/Geo"));
    EXPECT_EQ(followed("/World/inst"), split("/World/inst<2>*"));
}

TEST(InstanceSelector, CommasAreErrorsSuggestingSpaces)
{
    EXPECT_EQ(Texts({ "error: /World/inst<1,3> separates its instances with commas. Use spaces instead: /World/inst<1 3>." }), split("/World/inst<1,3>"));
    EXPECT_EQ(Texts({ "error: /World/inst< 1, 3-5 ,*> separates its instances with commas. Use spaces instead: /World/inst<1 3-5 *>." }),
              split("/World/Box /World/inst< 1, 3-5 ,*> /World/Cam"));
    EXPECT_EQ(split("/World/inst<>"), split("/World/inst<,>"));
}

TEST(InstanceSelector, EntriesJoinedToSetOperatorsAreErrors)
{
    const Texts joined({ "error: /inst<...> is joined to a set operator (+, &, -, ~ or parentheses), which cannot select instances. Separate it from the rest "
                         "with a space, and put the rest in parentheses, as in (/World/* - /World/Box) /inst<0>." });
    EXPECT_EQ(joined, split("/World/* - /inst<2>"));
    EXPECT_EQ(joined, split("/inst<2>&/World/Box"));
    EXPECT_EQ(joined, split("/World/Box + /inst<2>"));
    EXPECT_EQ(joined, split("~ /inst<2>"));
    EXPECT_EQ(joined, split("(/World/Box /inst<2>)"));
    // The space joins tighter than the minus, so the instance would be subtracted.
    EXPECT_EQ(joined, split("/World/* - /World/Box /inst<2>"));
}

TEST(InstanceSelector, IndicesAreTheIdsWhenNoneAreAuthored)
{
    const InstanceSelector::Selection selection = resolve(makeStage(5), "/World/inst<1 3-4>");
    EXPECT_TRUE(selection.found);
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst"), selection.path);
    EXPECT_EQ(5, selection.instanceCount);
    EXPECT_EQ("<1 3-4>", rangesText(selection.indices));
    EXPECT_EQ(3, selection.getSelectedCount());
    EXPECT_EQ(Ids({ 1, 3, 4 }), selection.getSelectedIds());
    EXPECT_EQ(Ids({ 0, 2 }), selection.getUnselectedIds());
    EXPECT_EQ(Texts(), selection.warnings);
}

TEST(InstanceSelector, IndicesBecomeTheAuthoredIds)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(5, { 14, 13, 12, 11, 10 });
    const InstanceSelector::Selection selection = resolve(stage, "/World/inst<0 3>");
    EXPECT_EQ("<0 3>", rangesText(selection.indices));
    EXPECT_EQ(14, selection.getId(0));
    EXPECT_EQ(11, selection.getId(3));
    EXPECT_EQ(Ids({ 11, 14 }), selection.getSelectedIds());
    EXPECT_EQ(Ids({ 10, 12, 13 }), selection.getUnselectedIds());
    EXPECT_EQ(Ids({ 10, 11, 12, 13, 14 }), resolve(stage, "/World/inst<*>").getSelectedIds());
}

TEST(InstanceSelector, IndicesPastTheEndAreSkippedWithAWarning)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(5);
    InstanceSelector::Selection selection = resolve(stage, "/World/inst<3-7 9>");
    EXPECT_EQ("<3-4>", rangesText(selection.indices));
    EXPECT_EQ("<5-7 9>", rangesText(selection.missingIndices));
    EXPECT_EQ(Texts({ "/World/inst does not have these instances: 5-7 9. Its instances are numbered 0 to 4." }), selection.warnings);

    selection = resolve(stage, "/World/inst<5>");
    EXPECT_TRUE(selection.found);
    EXPECT_EQ(0, selection.getSelectedCount());

    selection = resolve(stage, "/World/inst<10 12 14 16 18 20 22 24 26 28 30 32-33>");
    EXPECT_EQ(Texts({ "/World/inst does not have these instances: 10 12 14 16 18 20 22 24 26 28 and 3 more. Its instances are numbered 0 to 4." }),
              selection.warnings);

    selection = resolve(makeStage(0), "/World/inst<*>");
    EXPECT_EQ(0, selection.getSelectedCount());
    EXPECT_EQ(Texts({ "/World/inst has no instances." }), selection.warnings);
}

TEST(InstanceSelector, InstancesSharingASelectedIdAreSelectedWithAWarning)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(5, { 10, 11, 11, 13, 11 });
    InstanceSelector::Selection selection = resolve(stage, "/World/inst<1 3>");
    EXPECT_EQ("<1-4>", rangesText(selection.indices));
    EXPECT_EQ("<2 4>", rangesText(selection.sharedIndices));
    EXPECT_EQ(Ids({ 11, 13 }), selection.getSelectedIds());
    EXPECT_EQ(Ids({ 10 }), selection.getUnselectedIds());
    EXPECT_EQ(Texts({ "/World/inst repeats ids, so these instances are selected too, each sharing its id with a selected one: 2 4." }), selection.warnings);

    selection = resolve(stage, "/World/inst<0>");
    EXPECT_EQ("<0>", rangesText(selection.indices));
    EXPECT_EQ(Texts(), selection.warnings);
}

TEST(InstanceSelector, InstancesAreReadAtTheGivenTime)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(2);
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    instancer.GetProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0), PXR_NS::UsdTimeCode(1.));
    instancer.GetProtoIndicesAttr().Set(PXR_NS::VtIntArray(4, 0), PXR_NS::UsdTimeCode(2.));
    instancer.CreateIdsAttr().Set(PXR_NS::VtInt64Array({ 5, 6, 7 }), PXR_NS::UsdTimeCode(1.));
    instancer.GetIdsAttr().Set(PXR_NS::VtInt64Array({ 6, 7, 8, 9 }), PXR_NS::UsdTimeCode(2.));

    EXPECT_EQ(Ids({ 5, 7 }), resolve(stage, "/World/inst<0 2-3>", 1.).getSelectedIds());
    EXPECT_EQ(Ids({ 6, 8, 9 }), resolve(stage, "/World/inst<0 2-3>", 2.).getSelectedIds());
}

TEST(InstanceSelector, AStaticInstancerHasTheSameIdsAtEveryTime)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(5, { 14, 13, 12, 11, 10 });
    for (const char* text : { "/World/inst<1 3>", "/World/inst<*>" }) {
        const InstanceSelector::Selection expected = resolve(stage, text);
        const OverTime selected = resolveOverTime(stage, text, InstanceSelector::eInstanceSetSelected);
        EXPECT_EQ(expected.getSelectedIds(), selected.ids.all);
        EXPECT_TRUE(selected.ids.perTime.empty());
        const OverTime others = resolveOverTime(stage, text, InstanceSelector::eInstanceSetUnselected);
        EXPECT_EQ(expected.getUnselectedIds(), others.ids.all);
        EXPECT_TRUE(others.ids.perTime.empty());
    }
}

TEST(InstanceSelector, InstancesBornLaterAreFollowedByStarAndByTheUnselected)
{
    // Born 8 at 2, dead 5 at 2, and reborn 5 at 3.
    const PXR_NS::UsdStageRefPtr stage = makeVaryingStage({ { 5, 6, 7 }, { 6, 7, 8 }, { 5, 6, 7 } });

    OverTime result = resolveOverTime(stage, "/World/inst<*>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Ids({ 5, 6, 7, 8 }), result.ids.all);
    EXPECT_EQ(std::vector<Ids>({ { 5, 6, 7 }, { 6, 7, 8 }, { 5, 6, 7 } }), perTime(result.ids));

    // Index 1 is id 6 at the first time, and 7 at the second.
    result = resolveOverTime(stage, "/World/inst<1>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Ids({ 6 }), result.ids.all);
    EXPECT_TRUE(result.ids.perTime.empty());

    result = resolveOverTime(stage, "/World/inst<1>", InstanceSelector::eInstanceSetUnselected);
    EXPECT_EQ(Ids({ 5, 7, 8 }), result.ids.all);
    EXPECT_EQ(std::vector<Ids>({ { 5, 7 }, { 7, 8 }, { 5, 7 } }), perTime(result.ids));

    result = resolveOverTime(stage, "/World/inst<1>", InstanceSelector::eInstanceSetUnselected, false);
    EXPECT_EQ(Ids({ 5, 7, 8 }), result.ids.all);
    EXPECT_TRUE(result.ids.perTime.empty());

    result = resolveOverTime(stage, "/World/inst<*>", InstanceSelector::eInstanceSetUnselected);
    EXPECT_EQ(Ids(), result.ids.all);
    EXPECT_TRUE(result.ids.perTime.empty());
}

TEST(InstanceSelector, EqualTimesShareTheirIds)
{
    // With no ids authored, only the number of instances counts.
    const PXR_NS::UsdStageRefPtr stage = makeStage(2);
    const PXR_NS::UsdAttribute protoIndices = PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetProtoIndicesAttr();
    protoIndices.Set(PXR_NS::VtIntArray({ 0, 0 }), PXR_NS::UsdTimeCode(1.));
    protoIndices.Set(PXR_NS::VtIntArray({ 0, 1 }), PXR_NS::UsdTimeCode(2.));
    OverTime result = resolveOverTime(stage, "/World/inst<*>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Ids({ 0, 1 }), result.ids.all);
    EXPECT_TRUE(result.ids.perTime.empty());

    protoIndices.Set(PXR_NS::VtIntArray({ 0, 1, 1 }), PXR_NS::UsdTimeCode(3.));
    result = resolveOverTime(stage, "/World/inst<*>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(std::vector<Ids>({ { 0, 1 }, { 0, 1 }, { 0, 1, 2 } }), perTime(result.ids));
    ASSERT_EQ(3u, result.ids.perTime.size());
    EXPECT_TRUE(result.ids.perTime[0].IsIdentical(result.ids.perTime[1]));
}

TEST(InstanceSelector, AnInstancerEmptyAtTheFirstTimeWarnsOnlyWhenNothingIsSelected)
{
    const PXR_NS::UsdStageRefPtr stage = makeVaryingStage({ {}, { 1 }, { 1, 2 } });
    OverTime result = resolveOverTime(stage, "/World/inst<*>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Ids({ 1, 2 }), result.ids.all);
    EXPECT_EQ(std::vector<Ids>({ {}, { 1 }, { 1, 2 } }), perTime(result.ids));
    EXPECT_EQ(Texts(), result.selection.warnings);

    const Texts later = { "/World/inst has no instances at the first frame, where indices are looked up, so none is selected. Use /World/inst<*> for all "
                          "the instances that appear later." };
    result = resolveOverTime(stage, "/World/inst<0>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Ids(), result.ids.all);
    EXPECT_EQ(later, result.selection.warnings);
    result = resolveOverTime(stage, "/World/inst<0>", InstanceSelector::eInstanceSetUnselected);
    EXPECT_EQ(Ids({ 1, 2 }), result.ids.all);
    EXPECT_EQ(later, result.selection.warnings);

    result = resolveOverTime(makeVaryingStage({ {}, {}, {} }), "/World/inst<*>", InstanceSelector::eInstanceSetSelected);
    EXPECT_EQ(Texts({ "/World/inst has no instances." }), result.selection.warnings);
}

TEST(InstanceSelector, ReadingOverTimeFailsOnABadTimeAndStopsWhenAborted)
{
    const PXR_NS::UsdStageRefPtr stage = makeVaryingStage({ { 1, 2 }, { 1, 2 }, { 1, 2 } });
    PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")))
        .GetIdsAttr()
        .Set(PXR_NS::VtInt64Array({ 1 }), PXR_NS::UsdTimeCode(3.));
    InstanceSelector::Selection selection;
    InstanceSelector::TimedIds ids;
    std::string error;
    EXPECT_FALSE(InstanceSelector::resolveOverTime(stage, entryOf("/World/inst<*>"), InstanceSelector::eInstanceSetSelected, kTimes, true, nullptr, &selection, &ids, &error));
    EXPECT_EQ("/World/inst has 2 instances but 1 ids, so its instances cannot be told apart. Give it one id per instance, or remove its ids attribute.", error);

    int polls = 0;
    const auto aborted = [&polls]() {
        return ++polls == 2;
    };
    EXPECT_FALSE(InstanceSelector::resolveOverTime(stage, entryOf("/World/inst<*>"), InstanceSelector::eInstanceSetSelected, kTimes, true, aborted, &selection, &ids, &error));
    EXPECT_EQ("", error);
    EXPECT_EQ(2, polls);

    EXPECT_FALSE(InstanceSelector::resolveOverTime(stage, entryOf("/World/inst<*>"), InstanceSelector::eInstanceSetSelected, {}, true, nullptr, &selection, &ids, &error));
    EXPECT_NE("", error);
}

TEST(InstanceSelector, PrimsWithNoInstancesToSelectAreErrors)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(5, { 1, 2, 3 });
    EXPECT_EQ("/World/Box is not a point instancer, so /World/Box<...> selects no instance. To select the prim itself, leave out the <...>.",
              resolveError(stage, "/World/Box<0-3>"));
    EXPECT_EQ("/World/inst has 5 instances but 3 ids, so its instances cannot be told apart. Give it one id per instance, or remove its ids attribute.",
              resolveError(stage, "/World/inst<0>"));

    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Asset"));
    PXR_NS::UsdGeomPointInstancer::Define(stage, PXR_NS::SdfPath("/Asset/Set/inst"));
    const PXR_NS::UsdPrim copy = PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/World/Copy")).GetPrim();
    copy.GetReferences().AddInternalReference(PXR_NS::SdfPath("/Asset"));
    copy.SetInstanceable(true);
    EXPECT_EQ("/World/Copy/Set/inst is inside the instance /World/Copy, and nothing inside an instance can be edited. Make /World/Copy not instanceable first.",
              resolveError(stage, "/World/Copy/Set/inst<0>"));
}

TEST(InstanceSelector, UnloadedInactiveAndMissingPrimsMatchNothing)
{
    PXR_NS::SdfLayerRefPtr asset = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    {
        const PXR_NS::UsdStageRefPtr assetStage = PXR_NS::UsdStage::Open(asset);
        PXR_NS::UsdGeomPointInstancer::Define(assetStage, PXR_NS::SdfPath("/inst")).CreateProtoIndicesAttr().Set(PXR_NS::VtIntArray(3, 0));
    }
    const PXR_NS::UsdStageRefPtr stage = makeStage(5);
    const PXR_NS::SdfPath lazy("/World/lazy");
    stage->DefinePrim(lazy).GetPayloads().AddPayload(asset->GetIdentifier(), PXR_NS::SdfPath("/inst"));
    EXPECT_EQ(3, resolve(stage, "/World/lazy<*>").getSelectedCount());

    stage->Unload(lazy);
    stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).SetActive(false);
    for (const std::string& path : Texts({ "/World/lazy", "/World/lazy/inner", "/World/inst", "/World/none" })) {
        const InstanceSelector::Selection selection = resolve(stage, path + "<*>");
        EXPECT_FALSE(selection.found);
        EXPECT_EQ(0, selection.getSelectedCount());
        EXPECT_EQ(Texts({ "No loaded prim is at " + path + ", so none of its instances is selected." }), selection.warnings);
    }
}

TEST(InstanceSelector, AMillionInstancesStayInRanges)
{
    const int count = 1000000;
    const PXR_NS::UsdStageRefPtr stage = makeStage(count);
    InstanceSelector::Selection selection = resolve(stage, "/World/inst<*>");
    EXPECT_EQ(1u, selection.indices.size());
    EXPECT_EQ(count, selection.getSelectedCount());

    std::string text = "/World/inst<";
    for (int i = 0; i < 2 * count; i += 2) {
        text += std::to_string(i) + ' ';
    }
    text += '>';
    selection = resolve(stage, text);
    EXPECT_EQ(count / 2, selection.getSelectedCount());
    EXPECT_EQ((std::size_t)count / 2, selection.missingIndices.size());
    EXPECT_EQ((std::size_t)count / 2, selection.getUnselectedIds().size());
}

TEST(InstanceSelector, AMillionChangingInstancesAreUnitedOverManyTimes)
{
    const std::size_t count = 1000000;
    const PXR_NS::UsdStageRefPtr stage = makeStage(0);
    const PXR_NS::UsdAttribute protoIndices = PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetProtoIndicesAttr();
    std::vector<PXR_NS::UsdTimeCode> times;
    for (std::size_t i = 0; i < 10; ++i) {
        times.push_back(PXR_NS::UsdTimeCode((double)i));
        protoIndices.Set(PXR_NS::VtIntArray(count + i, 0), times.back());
    }
    InstanceSelector::Selection selection;
    InstanceSelector::TimedIds ids;
    std::string error;
    ASSERT_TRUE(InstanceSelector::resolveOverTime(stage, entryOf("/World/inst<0>"), InstanceSelector::eInstanceSetUnselected, times, true, nullptr, &selection, &ids, &error)) << error;
    ASSERT_EQ(count + 8, ids.all.size());
    EXPECT_EQ(1, ids.all.front());
    EXPECT_EQ((std::int64_t)count + 8, ids.all.back());
    ASSERT_EQ(10u, ids.perTime.size());
    EXPECT_EQ(count - 1, ids.perTime.front().size());
    EXPECT_EQ(count + 8, ids.perTime.back().size());
}

namespace {
// mapPositions() of positions of /World/inst from time from to time to, expected to succeed.
Ids
mapped(const PXR_NS::UsdStageRefPtr& stage,
       double from,
       double to,
       const Ids& positions)
{
    Ids result = positions;
    std::string error;
    EXPECT_TRUE(InstanceSelector::mapPositions(stage, PXR_NS::SdfPath("/World/inst"), PXR_NS::UsdTimeCode(from), PXR_NS::UsdTimeCode(to), &result, &error)) << error;

    return result;
}
} // anonymous namespace

TEST(InstanceSelector, PositionsFollowTheirIdsFromOneTimeToAnother)
{
    // Id 5 dies at 2, id 8 is born there and 5 comes back at 3, in another place.
    const PXR_NS::UsdStageRefPtr stage = makeVaryingStage({ { 5, 6, 7 }, { 8, 6, 7 }, { 6, 7, 5 } });
    EXPECT_EQ(Ids({ 1, 2, -1 }), mapped(stage, 1., 2., { 1, 2, 0 }));
    EXPECT_EQ(Ids({ -1, 1, 2 }), mapped(stage, 2., 1., { 0, 1, 2 }));
    EXPECT_EQ(Ids({ 2, 0, 1 }), mapped(stage, 1., 3., { 0, 1, 2 }));
    EXPECT_EQ(Ids({ 2, 0 }), mapped(stage, 3., 1., { 1, 2 }));
    EXPECT_EQ(Ids({ -1, -1 }), mapped(stage, 1., 2., { -1, 3 })) << "positions the first time does not have";

    // The lookup table a large selection uses gives what the scan gives.
    Ids many;
    for (int i = 0; i < 40; ++i) {
        many.push_back(i % 3);
    }
    const Ids manyMapped = mapped(stage, 1., 3., many);
    for (std::size_t i = 0; i < many.size(); ++i) {
        EXPECT_EQ(Ids({ 2, 0, 1 })[(std::size_t)many[i]], manyMapped[i]);
    }
}

TEST(InstanceSelector, PositionsWithoutIdsStayWhileTheInstancerHasThem)
{
    const PXR_NS::UsdStageRefPtr stage = makeStage(0);
    const PXR_NS::UsdAttribute protoIndices = PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"))).GetProtoIndicesAttr();
    protoIndices.Set(PXR_NS::VtIntArray(4, 0), PXR_NS::UsdTimeCode(1.));
    protoIndices.Set(PXR_NS::VtIntArray(2, 0), PXR_NS::UsdTimeCode(2.));
    EXPECT_EQ(Ids({ 0, 1, -1 }), mapped(stage, 1., 2., { 0, 1, 3 }));
    EXPECT_EQ(Ids({ 1, -1 }), mapped(stage, 2., 1., { 1, 2 }));

    const PXR_NS::UsdStageRefPtr fixed = makeStage(3, { 9, 4, 7 });
    EXPECT_EQ(Ids({ 2, 0, -1 }), mapped(fixed, 1., 5., { 2, 0, 3 }));

    std::string error;
    Ids positions = { 0 };
    EXPECT_FALSE(InstanceSelector::mapPositions(stage, PXR_NS::SdfPath("/World/Box"), PXR_NS::UsdTimeCode(1.), PXR_NS::UsdTimeCode(2.), &positions, &error));
    EXPECT_FALSE(error.empty());
}
