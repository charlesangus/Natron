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

#include <algorithm>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QTemporaryDir>

#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_USING

using SceneOps::SceneDiffTimes;
using SceneOps::ScenePrimDiff;
using SceneOps::SceneStageDiff;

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

TEST(SceneDiff, WithoutAttributeValuesOnlyTypeConnectionsAndMetadataDiffer)
{
    const std::string bodyA = "def Xform \"P\"\n{\n    double y = 4\n    float z = 1\n}\n";
    const std::string bodyB = "def Xform \"P\"\n{\n    double y = 5\n    double z = 1\n}\n";
    ScenePrimDiff diff;

    ASSERT_TRUE(SceneOps::diffPrim(stageOf(bodyA), "/P", stageOf(bodyB), "/P", rangeOf(1., 3.), &diff, false));
    ASSERT_EQ(1u, diff.entries.size()) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "z", ScenePrimDiff::eChanged, "typeName")) << describe(diff);
}

TEST(SceneDiff, SameSchemasInAnotherListOpFormGiveNoEntry)
{
    const std::string prepended = "def Xform \"P\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n}\n";
    const std::string explicitly = "def Xform \"P\" (\n    apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n}\n";
    const ScenePrimDiff same = diffOf(prepended, explicitly, SceneDiffTimes());

    EXPECT_TRUE(same.entries.empty()) << describe(same);

    const ScenePrimDiff removed = diffOf(prepended, "def Xform \"P\"\n{\n}\n", SceneDiffTimes());

    EXPECT_TRUE(hasEntry(removed, "", ScenePrimDiff::eRemoved, "apiSchemas")) << describe(removed);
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

namespace {
std::string
describe(const SceneStageDiff& diff)
{
    std::ostringstream text;

    for (const std::string& field : diff.stageFields) {
        text << "{stage " << field << "} ";
    }
    for (const SceneStageDiff::Prim& prim : diff.prims) {
        text << prim.path << ": " << describe(prim.diff);
    }

    return text.str();
}

const SceneStageDiff::Prim*
primOf(const SceneStageDiff& diff,
       const std::string& path)
{
    for (const SceneStageDiff::Prim& prim : diff.prims) {
        if (prim.path == path) {
            return &prim;
        }
    }

    return nullptr;
}

bool
hasWarning(const std::vector<std::string>& warnings,
           const std::string& text)
{
    return std::find(warnings.begin(), warnings.end(), text) != warnings.end();
}

bool
mentions(const std::vector<std::string>& warnings,
         const std::string& text)
{
    for (const std::string& warning : warnings) {
        if (warning.find(text) != std::string::npos) {
            return true;
        }
    }

    return false;
}

std::string
joined(const std::vector<std::string>& warnings)
{
    std::string text;

    for (const std::string& warning : warnings) {
        text += warning + "; ";
    }

    return text;
}

struct Delta {
    PXR_NS::UsdStageRefPtr base;
    PXR_NS::UsdStageRefPtr layer;
    SceneStageDiff diff;
    PXR_NS::SdfLayerRefPtr delta;
    std::vector<std::string> warnings;
};

Delta
deltaOf(const std::string& baseBody,
        const std::string& layerBody,
        const SceneDiffTimes& times)
{
    Delta result;

    result.base = stageOf(baseBody);
    result.layer = stageOf(layerBody);
    EXPECT_TRUE(SceneOps::diffStages(result.base, result.layer, times, std::function<bool()>(), &result.diff));
    result.delta = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    EXPECT_TRUE(SceneOps::authorDelta(result.base, result.layer, result.diff, times, result.delta, &result.warnings));

    return result;
}

// The delta is the root of the composed stage, so the stage metadata it authors applies.
SceneStageDiff
roundTrip(const Delta& delta,
          const SceneDiffTimes& times)
{
    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    root->TransferContent(delta.delta);
    root->InsertSubLayerPath(delta.base->GetRootLayer()->GetIdentifier());

    const PXR_NS::UsdStageRefPtr composed = PXR_NS::UsdStage::Open(root, PXR_NS::UsdStage::LoadNone);
    SceneStageDiff diff;
    EXPECT_TRUE(SceneOps::diffStages(composed, delta.layer, times, std::function<bool()>(), &diff));

    return diff;
}

std::string
exported(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::string text;

    layer->ExportToString(&text);

    return text;
}

const char* const kAddedBase = R"(
def Xform "World"
{
    def Sphere "A"
    {
    }
}
)";

const char* const kAddedLayer = R"(
def Xform "World"
{
    def Sphere "A"
    {
    }

    def Xform "New" (
        kind = "group"
    )
    {
        def Cube "C2"
        {
            double size = 2
            double x.timeSamples = {
                1: 1,
                3: 5,
            }
        }

        def Sphere "C1"
        {
            rel link = </World/New/C2>
        }
    }
}
)";

const char* const kRemovedBase = R"(
def Xform "World"
{
    def Sphere "A"
    {
    }

    def Xform "B"
    {
        def Sphere "C"
        {
        }
    }
}
)";

const char* const kRemovedLayer = R"(
def Xform "World"
{
    def Sphere "A"
    {
    }
}
)";

const char* const kChangedBase = R"(
def Xform "World"
{
    def Sphere "A" (
        kind = "component"
    )
    {
        double radius = 1
        double x.timeSamples = {
            1: 1,
            2: 2,
            3: 3,
        }
        double y = 4
        double z.timeSamples = {
            1: 1,
            3: 3,
        }
        float primvars:w = 0.5 (
            interpolation = "constant"
        )
        rel link = </World/A>
    }
}
)";

const char* const kChangedLayer = R"(
def Xform "World"
{
    def Sphere "A" (
        kind = "assembly"
    )
    {
        double radius = 2
        double x.timeSamples = {
            1: 1,
            2: 5,
            3: 3,
        }
        double y.timeSamples = {
            1: 4,
            3: 8,
        }
        double z = 7
        float primvars:w = 0.5 (
            interpolation = "vertex"
        )
        rel link = </World>
        custom double fresh = 1
    }
}
)";

const char* const kInstancedBase = R"(
def Xform "Proto"
{
    def Sphere "Ball"
    {
        double radius = 1
    }
}

def Xform "World"
{
    def Xform "I1" (
        instanceable = true
        prepend references = </Proto>
    )
    {
    }

    def Xform "I2" (
        instanceable = true
        prepend references = </Proto>
    )
    {
    }
}
)";

const char* const kInstancedLayer = R"(
def Xform "Proto"
{
    def Sphere "Ball"
    {
        double radius = 1
    }
}

def Xform "Proto2"
{
    def Sphere "Ball"
    {
        double radius = 3
    }
}

def Xform "World"
{
    def Xform "I1" (
        instanceable = true
        prepend references = </Proto2>
    )
    {
    }

    def Xform "I2" (
        instanceable = true
        prepend references = </Proto>
    )
    {
    }
}
)";

const char* const kOrderBase = R"(
def Xform "World"
{
    def Xform "A"
    {
    }

    def Xform "B"
    {
    }

    def Xform "C"
    {
    }
}
)";

const char* const kOrderLayer = R"(
def Xform "World"
{
    def Xform "C"
    {
    }

    def Xform "A"
    {
    }

    def Xform "D"
    {
    }

    def Xform "B"
    {
    }
}
)";
} // anonymous namespace

TEST(SceneDiffStages, IdenticalStagesGiveAnEmptyDiff)
{
    const Delta delta = deltaOf(kChangedBase, kChangedBase, rangeOf(1., 3.));

    EXPECT_TRUE(delta.diff.empty()) << describe(delta.diff);
    EXPECT_TRUE(delta.warnings.empty()) << joined(delta.warnings);
    EXPECT_TRUE(delta.delta->GetRootPrims().empty()) << exported(delta.delta);
    EXPECT_TRUE(delta.delta->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis));
    EXPECT_TRUE(delta.delta->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->metersPerUnit));

    SceneStageDiff same;
    ASSERT_TRUE(SceneOps::diffStages(delta.base, delta.base, rangeOf(1., 3.), std::function<bool()>(), &same));
    EXPECT_TRUE(same.empty()) << describe(same);
}

TEST(SceneDiffStages, AddedPrimTreeRoundTrips)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kAddedBase, kAddedLayer, times);

    ASSERT_EQ(1u, delta.diff.prims.size()) << describe(delta.diff);
    EXPECT_EQ("/World/New", delta.diff.prims.front().path);
    EXPECT_TRUE(hasEntry(delta.diff.prims.front().diff, "", ScenePrimDiff::eAdded, "")) << describe(delta.diff);

    const PXR_NS::SdfPrimSpecHandle added = delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/New"));
    ASSERT_TRUE(bool(added)) << exported(delta.delta);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, added->GetSpecifier());
    EXPECT_EQ("Xform", added->GetTypeName().GetString());
    EXPECT_TRUE(bool(delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/New/C1")))) << exported(delta.delta);
    EXPECT_EQ(2u, delta.delta->GetNumTimeSamplesForPath(PXR_NS::SdfPath("/World/New/C2.x"))) << exported(delta.delta);
    EXPECT_FALSE(bool(delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/A")))) << exported(delta.delta);

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, RemovedPrimIsDeactivated)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kRemovedBase, kRemovedLayer, times);

    ASSERT_EQ(1u, delta.diff.prims.size()) << describe(delta.diff);
    EXPECT_EQ("/World/B", delta.diff.prims.front().path);
    EXPECT_TRUE(hasEntry(delta.diff.prims.front().diff, "", ScenePrimDiff::eRemoved, "")) << describe(delta.diff);

    const PXR_NS::SdfPrimSpecHandle removed = delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/B"));
    ASSERT_TRUE(bool(removed)) << exported(delta.delta);
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, removed->GetSpecifier());
    EXPECT_TRUE(removed->HasActive());
    EXPECT_FALSE(removed->GetActive());
    EXPECT_FALSE(bool(delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/B/C")))) << exported(delta.delta);

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, ChangedAndAnimatedAttributesRoundTrip)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kChangedBase, kChangedLayer, times);

    ASSERT_EQ(1u, delta.diff.prims.size()) << describe(delta.diff);
    const ScenePrimDiff& diff = delta.diff.prims.front().diff;
    EXPECT_TRUE(hasEntry(diff, "", ScenePrimDiff::eChanged, "kind")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "radius", ScenePrimDiff::eChanged, "default")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "x", ScenePrimDiff::eChanged, "timeSamples")) << describe(diff);
    EXPECT_TRUE(hasEntry(diff, "fresh", ScenePrimDiff::eAdded, "")) << describe(diff);
    EXPECT_TRUE(delta.warnings.empty()) << joined(delta.warnings);

    const PXR_NS::SdfPrimSpecHandle changed = delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/A"));
    ASSERT_TRUE(bool(changed)) << exported(delta.delta);
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, changed->GetSpecifier());

    // Static in Base and animated in Layer: samples, with the default Layer lacks blocked.
    const PXR_NS::SdfPath y("/World/A.y");
    EXPECT_EQ(2u, delta.delta->GetNumTimeSamplesForPath(y)) << exported(delta.delta);
    const PXR_NS::SdfAttributeSpecHandle ySpec = delta.delta->GetAttributeAtPath(y);
    ASSERT_TRUE(bool(ySpec)) << exported(delta.delta);
    EXPECT_TRUE(ySpec->GetDefaultValue().IsHolding<PXR_NS::SdfValueBlock>()) << exported(delta.delta);

    // Animated in Base and static in Layer: Layer's value as samples over Base's.
    const PXR_NS::SdfPath z("/World/A.z");
    EXPECT_EQ(2u, delta.delta->GetNumTimeSamplesForPath(z)) << exported(delta.delta);
    const PXR_NS::SdfAttributeSpecHandle zSpec = delta.delta->GetAttributeAtPath(z);
    ASSERT_TRUE(bool(zSpec)) << exported(delta.delta);
    EXPECT_TRUE(zSpec->GetDefaultValue() == PXR_NS::VtValue(7.)) << exported(delta.delta);

    EXPECT_EQ(3u, delta.delta->GetNumTimeSamplesForPath(PXR_NS::SdfPath("/World/A.x"))) << exported(delta.delta);

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, ChangeInsideAnInstanceDeinstancesIt)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kInstancedBase, kInstancedLayer, times);

    const SceneStageDiff::Prim* ball = primOf(delta.diff, "/World/I1/Ball");
    ASSERT_TRUE(ball != nullptr) << describe(delta.diff);
    EXPECT_TRUE(hasEntry(ball->diff, "radius", ScenePrimDiff::eChanged, "default")) << describe(delta.diff);
    EXPECT_TRUE(primOf(delta.diff, "/World/I2") == nullptr) << describe(delta.diff);
    EXPECT_TRUE(primOf(delta.diff, "/World/I2/Ball") == nullptr) << describe(delta.diff);
    EXPECT_TRUE(primOf(delta.diff, "/Proto2") != nullptr) << describe(delta.diff);

    const PXR_NS::SdfPrimSpecHandle instance = delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/I1"));
    ASSERT_TRUE(bool(instance)) << exported(delta.delta);
    EXPECT_TRUE(instance->HasInstanceable());
    EXPECT_FALSE(instance->GetInstanceable());
    EXPECT_TRUE(bool(delta.delta->GetAttributeAtPath(PXR_NS::SdfPath("/World/I1/Ball.radius")))) << exported(delta.delta);
    EXPECT_FALSE(bool(delta.delta->GetPrimAtPath(PXR_NS::SdfPath("/World/I2")))) << exported(delta.delta);
    EXPECT_TRUE(mentions(delta.warnings, "/World/I1")) << joined(delta.warnings);
    EXPECT_FALSE(mentions(delta.warnings, "/World/I2")) << joined(delta.warnings);

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, ReorderedChildrenWritePrimOrder)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kOrderBase, kOrderLayer, times);

    const SceneStageDiff::Prim* world = primOf(delta.diff, "/World");
    ASSERT_TRUE(world != nullptr) << describe(delta.diff);
    EXPECT_TRUE(hasEntry(world->diff, "", ScenePrimDiff::eChanged, "primOrder")) << describe(delta.diff);
    EXPECT_TRUE(primOf(delta.diff, "/World/D") != nullptr) << describe(delta.diff);

    std::vector<PXR_NS::TfToken> order;
    ASSERT_TRUE(delta.delta->HasField(PXR_NS::SdfPath("/World"), PXR_NS::SdfFieldKeys->PrimOrder, &order)) << exported(delta.delta);
    const std::vector<PXR_NS::TfToken> expected = { PXR_NS::TfToken("C"), PXR_NS::TfToken("A"), PXR_NS::TfToken("D"), PXR_NS::TfToken("B") };
    EXPECT_TRUE(order == expected) << exported(delta.delta);

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, StageMetadataComesFromLayer)
{
    const SceneDiffTimes times = rangeOf(1., 3.);
    const Delta delta = deltaOf(kOrderBase, std::string("(\n    metersPerUnit = 1\n    upAxis = \"Z\"\n)\n") + kOrderBase, times);

    EXPECT_TRUE(delta.diff.prims.empty()) << describe(delta.diff);
    ASSERT_EQ(2u, delta.diff.stageFields.size()) << describe(delta.diff);
    PXR_NS::TfToken upAxis;
    ASSERT_TRUE(delta.delta->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis, &upAxis)) << exported(delta.delta);
    EXPECT_EQ(PXR_NS::UsdGeomTokens->z, upAxis);
    EXPECT_FALSE(delta.delta->HasDefaultPrim());

    const SceneStageDiff check = roundTrip(delta, times);
    EXPECT_TRUE(check.empty()) << describe(check) << exported(delta.delta);
}

TEST(SceneDiffStages, RemovedMetadataAndPropertiesWarnOrBlock)
{
    const Delta delta = deltaOf("def Xform \"P\" (\n    kind = \"component\"\n)\n{\n    custom double old = 1\n    rel gone = </P>\n}\n",
                                "def Xform \"P\"\n{\n}\n",
                                rangeOf(1., 3.));

    EXPECT_TRUE(hasWarning(delta.warnings, "kind on /P cannot be removed by a layer")) << joined(delta.warnings);

    const PXR_NS::SdfAttributeSpecHandle old = delta.delta->GetAttributeAtPath(PXR_NS::SdfPath("/P.old"));
    ASSERT_TRUE(bool(old)) << exported(delta.delta);
    EXPECT_TRUE(old->GetDefaultValue().IsHolding<PXR_NS::SdfValueBlock>()) << exported(delta.delta);

    PXR_NS::SdfPathListOp targets;
    ASSERT_TRUE(delta.delta->HasField(PXR_NS::SdfPath("/P.gone"), PXR_NS::SdfFieldKeys->TargetPaths, &targets)) << exported(delta.delta);
    EXPECT_TRUE(targets.IsExplicit());
    EXPECT_TRUE(targets.GetExplicitItems().empty());
}

TEST(SceneDiffStages, AssetMetadataIsAnchoredToTheLayerAuthoringIt)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string root = tmp.path().toStdString();
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QString::fromUtf8("inner")));
    {
        std::ofstream inner(root + "/inner/inner.usda");
        inner << "#usda 1.0\nover \"P\" (\n    assetInfo = {\n        asset identifier = @./tex/a.png@\n    }\n"
                 "    customData = {\n        asset texture = @./tex/b.png@\n    }\n)\n{\n}\n";
    }
    {
        std::ofstream layer(root + "/layer.usda");
        layer << "#usda 1.0\n(\n    subLayers = [\n        @inner/inner.usda@\n    ]\n)\n\ndef Xform \"P\"\n{\n}\n";
    }
    const PXR_NS::UsdStageRefPtr base = stageOf("def Xform \"P\"\n{\n}\n");
    const PXR_NS::UsdStageRefPtr layer = PXR_NS::UsdStage::Open(root + "/layer.usda", PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(layer));
    const SceneDiffTimes times = rangeOf(1., 3.);
    SceneStageDiff diff;
    ASSERT_TRUE(SceneOps::diffStages(base, layer, times, std::function<bool()>(), &diff));
    const PXR_NS::SdfLayerRefPtr delta = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    std::vector<std::string> warnings;
    ASSERT_TRUE(SceneOps::authorDelta(base, layer, diff, times, delta, &warnings));

    const PXR_NS::SdfPrimSpecHandle spec = delta->GetPrimAtPath(PXR_NS::SdfPath("/P"));
    ASSERT_TRUE(bool(spec)) << exported(delta);
    const std::string anchored = root + "/inner/tex/";
    const std::pair<PXR_NS::TfToken, std::string> expected[] = {
        { PXR_NS::SdfFieldKeys->AssetInfo, "identifier" },
        { PXR_NS::SdfFieldKeys->CustomData, "texture" },
    };
    const std::string files[] = { "a.png", "b.png" };
    for (int i = 0; i < 2; ++i) {
        const PXR_NS::VtValue info = spec->GetInfo(expected[i].first);
        ASSERT_TRUE(info.IsHolding<PXR_NS::VtDictionary>()) << expected[i].first.GetString() << "\n"
                                                            << exported(delta);
        const PXR_NS::VtDictionary& dictionary = info.UncheckedGet<PXR_NS::VtDictionary>();
        const auto entry = dictionary.find(expected[i].second);
        ASSERT_TRUE(entry != dictionary.end()) << exported(delta);
        ASSERT_TRUE(entry->second.IsHolding<PXR_NS::SdfAssetPath>()) << exported(delta);
        EXPECT_EQ(anchored + files[i], entry->second.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath()) << exported(delta);
    }
}

TEST(SceneDiffStages, AbortStopsTheWalk)
{
    const PXR_NS::UsdStageRefPtr base = stageOf(kOrderBase);
    const PXR_NS::UsdStageRefPtr layer = stageOf(kOrderLayer);
    SceneStageDiff diff;

    EXPECT_FALSE(SceneOps::diffStages(base, layer, rangeOf(1., 3.), [] { return true; }, &diff));

    EXPECT_FALSE(SceneOps::diffStages(base, PXR_NS::UsdStageRefPtr(), rangeOf(1., 3.), std::function<bool()>(), &diff));
    EXPECT_TRUE(diff.empty());
}
