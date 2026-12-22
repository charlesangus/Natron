// ***** BEGIN LICENSE BLOCK *****
// This file is part of Natron <https://natrongithub.github.io/>,
// (C) 2018-2023 The Natron developers
// (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
//
// Natron is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 3 of the License, or
// (at your option) any later version.
//
// Natron is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
// ***** END LICENSE BLOCK *****

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_USING

using SceneOps::SceneDiffTimes;
using SceneOps::ScenePrimDiff;

namespace {
PXR_NS::UsdStageRefPtr
stageOf(const std::string& body)
{
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString("#usda 1.0\n" + body));

    return PXR_NS::UsdStage::Open(layer, PXR_NS::UsdStage::LoadNone);
}

SceneDiffTimes
rangeOf(double first,
        double last)
{
    SceneDiffTimes times;

    times.hasRange = true;
    times.firstTimeCode = first;
    times.lastTimeCode = last;

    return times;
}

SceneDiffTimes
atTime(double timeCode)
{
    SceneDiffTimes times;

    times.timeCodes.push_back(timeCode);

    return times;
}

ScenePrimDiff
diffOf(const std::string& bodyA,
       const std::string& bodyB,
       const SceneDiffTimes& times,
       const std::string& path = "/P")
{
    ScenePrimDiff diff;

    EXPECT_TRUE(SceneOps::diffPrim(stageOf(bodyA), path, stageOf(bodyB), path, times, &diff));

    return diff;
}

const char*
kindName(ScenePrimDiff::Kind kind)
{
    switch (kind) {
    case ScenePrimDiff::eAdded:
        return "added";
    case ScenePrimDiff::eRemoved:
        return "removed";
    case ScenePrimDiff::eChanged:
        break;
    }

    return "changed";
}

std::string
describe(const ScenePrimDiff& diff)
{
    std::ostringstream text;

    for (const ScenePrimDiff::Entry& entry : diff.entries) {
        text << "[" << entry.name << " " << kindName(entry.kind) << " " << entry.field << " @" << entry.timeCode << "] ";
    }

    return text.str();
}

bool
hasEntry(const ScenePrimDiff& diff,
         const std::string& name,
         ScenePrimDiff::Kind kind,
         const std::string& field)
{
    for (const ScenePrimDiff::Entry& entry : diff.entries) {
        if ((entry.name == name) && (entry.kind == kind) && (entry.field == field)) {
            return true;
        }
    }

    return false;
}

const char* const kAnimated = R"(
def Xform "P" (
    kind = "component"
)
{
    double x.timeSamples = {
        1: 1,
        2: 2,
        3: 3,
    }
    double y = 4
    float primvars:w = 0.5 (
        interpolation = "constant"
    )
    rel link = </P/Target>
    custom double fresh = 1
}
)";
} // anonymous namespace

TEST(SceneDiff, IdenticalPrimsGiveNoEntries)
{
    const ScenePrimDiff diff = diffOf(kAnimated, kAnimated, rangeOf(0., 10.));

    EXPECT_TRUE(diff.presentA);
    EXPECT_TRUE(diff.presentB);
    EXPECT_TRUE(diff.entries.empty()) << describe(diff);

    const PXR_NS::UsdStageRefPtr stage = stageOf(kAnimated);
    ScenePrimDiff same;
    ASSERT_TRUE(SceneOps::diffPrim(stage, "/P", stage, "/P", rangeOf(0., 10.), &same));
    EXPECT_TRUE(same.presentA);
    EXPECT_TRUE(same.entries.empty()) << describe(same);
}

TEST(SceneDiff, DefaultOnlyChangeIsOneDefaultEntry)
{
    const ScenePrimDiff diff = diffOf("def Xform \"P\"\n{\n    double y = 4\n}\n",
                                      "def Xform \"P\"\n{\n    double y = 5\n}\n",
                                      rangeOf(1., 3.));

    ASSERT_EQ(1u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "y", ScenePrimDiff::eChanged, "default")) << describe(diff);
}

TEST(SceneDiff, OneChangedSampleIsReportedAtItsTime)
{
    const ScenePrimDiff diff = diffOf("def Xform \"P\"\n{\n    double x.timeSamples = { 1: 1, 2: 2, 3: 3 }\n}\n",
                                      "def Xform \"P\"\n{\n    double x.timeSamples = { 1: 1, 2: 7, 3: 3 }\n}\n",
                                      rangeOf(1., 3.));

    ASSERT_EQ(1u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "x", ScenePrimDiff::eChanged, "timeSamples")) << describe(diff);
    EXPECT_EQ(2., diff.entries.front().timeCode);
}

TEST(SceneDiff, ChangeOutsideTheRangeIsNotReported)
{
    const std::string a = "def Xform \"P\"\n{\n    double x.timeSamples = { 1: 1, 2: 1, 10: 1 }\n}\n";
    const std::string b = "def Xform \"P\"\n{\n    double x.timeSamples = { 1: 1, 2: 1, 10: 4 }\n}\n";

    const ScenePrimDiff inside = diffOf(a, b, rangeOf(1., 2.));
    EXPECT_TRUE(inside.entries.empty()) << describe(inside);

    const ScenePrimDiff wider = diffOf(a, b, rangeOf(1., 10.));
    ASSERT_EQ(1u, wider.entries.size()) << describe(wider);
    EXPECT_TRUE(hasEntry(wider, "x", ScenePrimDiff::eChanged, "timeSamples")) << describe(wider);
    EXPECT_EQ(10., wider.entries.front().timeCode);

    const ScenePrimDiff atTwo = diffOf(a, b, atTime(2.));
    EXPECT_TRUE(atTwo.entries.empty()) << describe(atTwo);

    const ScenePrimDiff atTen = diffOf(a, b, atTime(10.));
    EXPECT_TRUE(hasEntry(atTen, "x", ScenePrimDiff::eChanged, "timeSamples")) << describe(atTen);

    const ScenePrimDiff defaultsOnly = diffOf(a, b, SceneDiffTimes());
    EXPECT_TRUE(defaultsOnly.entries.empty()) << describe(defaultsOnly);
}

TEST(SceneDiff, AddedAndRemovedProperties)
{
    const ScenePrimDiff diff = diffOf("def Xform \"P\"\n{\n    custom double old = 1\n}\n",
                                      "def Xform \"P\"\n{\n    custom double fresh = 1\n}\n",
                                      rangeOf(1., 3.));

    ASSERT_EQ(2u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "old", ScenePrimDiff::eRemoved, "")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "fresh", ScenePrimDiff::eAdded, "")) << describe(diff);
}

TEST(SceneDiff, RetargetedRelationship)
{
    const ScenePrimDiff diff = diffOf("def Xform \"P\"\n{\n    rel link = </A>\n}\n",
                                      "def Xform \"P\"\n{\n    rel link = </B>\n}\n",
                                      rangeOf(1., 3.));

    ASSERT_EQ(1u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "link", ScenePrimDiff::eChanged, "targets")) << describe(diff);
}

TEST(SceneDiff, TypeChange)
{
    const ScenePrimDiff diff = diffOf("def Sphere \"P\"\n{\n}\n",
                                      "def Cube \"P\"\n{\n}\n",
                                      rangeOf(1., 3.));

    EXPECT_TRUE(hasEntry(diff, "", ScenePrimDiff::eChanged, "typeName")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "radius", ScenePrimDiff::eRemoved, "")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "size", ScenePrimDiff::eAdded, "")) << describe(diff);
}

TEST(SceneDiff, MetadataOfPrimAndProperty)
{
    const ScenePrimDiff diff = diffOf("def Xform \"P\"\n{\n    float primvars:w = 0.5 (\n        interpolation = \"constant\"\n    )\n}\n",
                                      "def Xform \"P\" (\n    kind = \"component\"\n)\n{\n    float primvars:w = 0.5 (\n        interpolation = \"vertex\"\n    )\n}\n",
                                      rangeOf(1., 3.));

    ASSERT_EQ(2u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "", ScenePrimDiff::eAdded, "kind")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "primvars:w", ScenePrimDiff::eChanged, "interpolation")) << describe(diff);
}

TEST(SceneDiff, PrimOnOneSideOnly)
{
    const ScenePrimDiff added = diffOf("def Xform \"Q\"\n{\n}\n", kAnimated, rangeOf(1., 3.));

    EXPECT_FALSE(added.presentA);
    EXPECT_TRUE(added.presentB);
    ASSERT_EQ(1u, added.entries.size()) << describe(added);
    EXPECT_TRUE(hasEntry(added, "", ScenePrimDiff::eAdded, "")) << describe(added);

    const ScenePrimDiff removed = diffOf(kAnimated, "def Xform \"Q\"\n{\n}\n", rangeOf(1., 3.));
    ASSERT_EQ(1u, removed.entries.size()) << describe(removed);
    EXPECT_TRUE(hasEntry(removed, "", ScenePrimDiff::eRemoved, "")) << describe(removed);

    const ScenePrimDiff deactivated = diffOf(kAnimated, "over \"P\" (\n    active = false\n)\n{\n}\n", rangeOf(1., 3.));
    EXPECT_TRUE(hasEntry(deactivated, "", ScenePrimDiff::eChanged, "active")) << describe(deactivated);
    EXPECT_TRUE(hasEntry(deactivated, "", ScenePrimDiff::eChanged, "specifier")) << describe(deactivated);
}

TEST(SceneDiff, InvalidPathFails)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf(kAnimated);
    ScenePrimDiff diff;

    EXPECT_FALSE(SceneOps::diffPrim(stage, "P", stage, "/P", SceneDiffTimes(), &diff));
    EXPECT_FALSE(SceneOps::diffPrim(stage, "/P.x", stage, "/P", SceneDiffTimes(), &diff));
    EXPECT_TRUE(diff.entries.empty());
}
