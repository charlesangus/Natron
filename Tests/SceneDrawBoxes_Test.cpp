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
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Gui/SceneDrawBoxes.h"

#ifdef emit
#undef emit
#endif
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformable.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
const std::chrono::milliseconds kWait(10000);

// /World/A and /World/Moving hold a 2-unit cube, /World/B a 4-unit one; /World/Empty has nothing to
// bound. /World/Moving goes from x=0 at time 1 to x=5 at time 2.
const char* const kScene = R"(#usda 1.0
def Xform "World"
{
    def Xform "A"
    {
        double3 xformOp:translate = (10, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        def Cube "Cube"
        {
            float3[] extent = [(-1, -1, -1), (1, 1, 1)]
        }
    }
    def Xform "B"
    {
        def Cube "Cube"
        {
            double size = 4
            float3[] extent = [(-2, -2, -2), (2, 2, 2)]
        }
    }
    def Xform "Moving"
    {
        double3 xformOp:translate.timeSamples = {
            1: (0, 0, 0),
            2: (5, 0, 0),
        }
        uniform token[] xformOpOrder = ["xformOp:translate"]
        def Cube "Cube"
        {
            float3[] extent = [(-1, -1, -1), (1, 1, 1)]
        }
    }
    def Xform "Empty"
    {
        double3 xformOp:translate = (3, 4, 5)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
)";

UsdStageRefPtr
openScene()
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString(kScene));

    return UsdStage::Open(layer);
}

std::unique_ptr<SceneDrawBoxes>
boxesOver(const UsdStageRefPtr& stage,
          const std::atomic<U64>* version = nullptr,
          const std::atomic<U64>* loadVersion = nullptr)
{
    return std::unique_ptr<SceneDrawBoxes>(new SceneDrawBoxes(
        [stage, version, loadVersion](const SceneDrawBoxes::StageRead& read) {
            read(stage, version ? version->load() : 0, loadVersion ? loadVersion->load() : 0);
        },
        std::function<bool()>(),
        std::function<void()>()));
}

SceneDrawBoxes::ListPtr
latest(const SceneDrawBoxes& boxes)
{
    EXPECT_TRUE(boxes.waitForList(boxes.getGeneration(), kWait));

    return boxes.getList();
}

const SceneDrawBoxes::Box*
boxOf(const SceneDrawBoxes::ListPtr& list,
      const std::string& path)
{
    if (!list) {
        return nullptr;
    }
    for (const SceneDrawBoxes::Box& box : list->boxes) {
        if (box.path == SdfPath(path)) {
            return &box;
        }
    }

    return nullptr;
}

void
expectBox(const SceneDrawBoxes::ListPtr& list,
          const std::string& path,
          const GfVec3f& min,
          const GfVec3f& max,
          SceneDrawBoxes::KindEnum kind = SceneDrawBoxes::eKindBox)
{
    const SceneDrawBoxes::Box* box = boxOf(list, path);

    ASSERT_NE(box, nullptr) << path;
    EXPECT_EQ(box->min, min) << path;
    EXPECT_EQ(box->max, max) << path;
    EXPECT_EQ(box->kind, kind) << path;
}

SceneDrawFilter::Rules
rules(std::initializer_list<std::pair<const char*, SceneDrawFilter::RuleEnum>> entries)
{
    SceneDrawFilter::Rules result;

    for (const std::pair<const char*, SceneDrawFilter::RuleEnum>& entry : entries) {
        result[SdfPath(entry.first)] = entry.second;
    }

    return result;
}
// A 100 x 100 view from z = 10 down -Z, 60 degrees across.
GfMatrix4d
viewProjection()
{
    GfFrustum frustum;

    frustum.SetPosition(GfVec3d(0, 0, 10));
    frustum.SetPerspective(60., 1., 1., 100.);

    return frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
}

SceneDrawBoxes::Box
makeBox(const char* path,
        const GfVec3f& min,
        const GfVec3f& max,
        SceneDrawBoxes::KindEnum kind = SceneDrawBoxes::eKindBox)
{
    SceneDrawBoxes::Box box;

    box.path = SdfPath(path);
    box.min = min;
    box.max = max;
    box.kind = kind;

    return box;
}

int
pickAt(const SceneDrawBoxes::List& list,
       double x,
       double y,
       GfVec3d* point = nullptr)
{
    GfVec3d hit;
    const int index = SceneDrawBoxes::pick(list, viewProjection(), 100, 100, GfVec2d(x, y), 6., &hit);

    if (point) {
        *point = hit;
    }

    return index;
}
} // anon namespace

TEST(SceneDrawBoxes, APickTakesTheNearestBoxOnTheRayAtItsNearFace)
{
    SceneDrawBoxes::List list;
    list.boxes.push_back(makeBox("/Far", GfVec3f(-5, -5, -4), GfVec3f(5, 5, -2)));
    list.boxes.push_back(makeBox("/Near", GfVec3f(-1, -1, 2), GfVec3f(1, 1, 4)));

    GfVec3d point;
    EXPECT_EQ(pickAt(list, 50, 50, &point), 1);
    EXPECT_NEAR(point[2], 4., 1e-6);
    // Past /Near's side, still inside /Far.
    EXPECT_EQ(pickAt(list, 67.5, 50, &point), 0);
    EXPECT_NEAR(point[2], -2., 1e-6);
    EXPECT_EQ(pickAt(list, 99, 1), -1);
}

TEST(SceneDrawBoxes, ABoxAroundTheEyeIsNeverPicked)
{
    SceneDrawBoxes::List list;
    list.boxes.push_back(makeBox("/Around", GfVec3f(-50, -50, -50), GfVec3f(50, 50, 50)));

    EXPECT_EQ(pickAt(list, 50, 50), -1);
    list.boxes.push_back(makeBox("/Near", GfVec3f(-1, -1, 2), GfVec3f(1, 1, 4)));
    EXPECT_EQ(pickAt(list, 50, 50), 1);
}

TEST(SceneDrawBoxes, AMarkerIsPickedNearItsCentreOnScreenAndByDepthAgainstBoxes)
{
    SceneDrawBoxes::List list;
    list.boxes.push_back(makeBox("/Marker", GfVec3f(0, 0, 0), GfVec3f(0, 0, 0), SceneDrawBoxes::eKindMarker));

    GfVec3d point;
    EXPECT_EQ(pickAt(list, 53, 47, &point), 0);
    EXPECT_EQ(point, GfVec3d(0, 0, 0));
    EXPECT_EQ(pickAt(list, 60, 50), -1);

    list.boxes.push_back(makeBox("/Near", GfVec3f(-1, -1, 2), GfVec3f(1, 1, 4)));
    EXPECT_EQ(pickAt(list, 50, 50), 1);
    list.boxes.push_back(makeBox("/Pending", GfVec3f(0, 0, 6), GfVec3f(0, 0, 6), SceneDrawBoxes::eKindPending));
    EXPECT_EQ(pickAt(list, 50, 50), 2);
}

TEST(SceneDrawBoxes, ABBoxRowAndAPassThroughRowsUnruledChildrenGetTheirWorldBounds)
{
    const UsdStageRefPtr stage = openScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setTime(1.);
    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide } }));
    SceneDrawBoxes::ListPtr list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->boxes.size(), 1u);
    expectBox(list, "/World/A", GfVec3f(9, -1, -1), GfVec3f(11, 1, 1));

    boxes->setRules(rules({ { "/World", SceneDrawFilter::eRulePassThrough }, { "/World/B", SceneDrawFilter::eRuleShow } }));
    list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->boxes.size(), 3u);
    expectBox(list, "/World/A", GfVec3f(9, -1, -1), GfVec3f(11, 1, 1));
    expectBox(list, "/World/Moving", GfVec3f(-1, -1, -1), GfVec3f(1, 1, 1));
    expectBox(list, "/World/Empty", GfVec3f(3, 4, 5), GfVec3f(3, 4, 5), SceneDrawBoxes::eKindMarker);
    EXPECT_EQ(boxOf(list, "/World/B"), nullptr);
}

TEST(SceneDrawBoxes, HiddenRowsAndRowsUnderAHidingRowHaveNoBox)
{
    const UsdStageRefPtr stage = openScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHidden }, { "/World/Nowhere", SceneDrawFilter::eRuleHide } }));
    SceneDrawBoxes::ListPtr list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    EXPECT_TRUE(list->boxes.empty());

    boxes->setRules(rules({ { "/World", SceneDrawFilter::eRuleHide }, { "/World/A", SceneDrawFilter::eRuleHide } }));
    list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->boxes.size(), 1u);
    expectBox(list, "/World", GfVec3f(-2, -2, -2), GfVec3f(11, 2, 2));
}

TEST(SceneDrawBoxes, AFrameChangeRecomputesOnlyAnimatedRows)
{
    const UsdStageRefPtr stage = openScene();
    std::atomic<U64> version { 0 };
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage, &version);

    boxes->setTime(1.);
    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide }, { "/World/Moving", SceneDrawFilter::eRuleHide } }));
    SceneDrawBoxes::ListPtr list = latest(*boxes);
    expectBox(list, "/World/Moving", GfVec3f(-1, -1, -1), GfVec3f(1, 1, 1));

    // Unannounced, so only a row read again can show it.
    bool resetsStack = false;
    UsdGeomXformable(stage->GetPrimAtPath(SdfPath("/World/A"))).GetOrderedXformOps(&resetsStack)[0].Set(GfVec3d(20, 0, 0));
    boxes->setTime(2.);
    list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->time, 2.);
    expectBox(list, "/World/Moving", GfVec3f(4, -1, -1), GfVec3f(6, 1, 1));
    expectBox(list, "/World/A", GfVec3f(9, -1, -1), GfVec3f(11, 1, 1));

    version = 1;
    boxes->setStageVersion(1);
    list = latest(*boxes);
    expectBox(list, "/World/A", GfVec3f(19, -1, -1), GfVec3f(21, 1, 1));
}

TEST(SceneDrawBoxes, AListFromRulesThatChangedDuringItsPassIsDropped)
{
    const UsdStageRefPtr stage = openScene();
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    std::mutex publishedMutex;
    std::condition_variable publishedChanged;
    std::vector<U64> published;
    SceneDrawBoxes* self = nullptr;
    SceneDrawBoxes boxes(
        [&](const SceneDrawBoxes::StageRead& read) {
            {
                std::unique_lock<std::mutex> lock(mutex);
                entered = true;
                changed.notify_all();
                changed.wait(lock, [&]() { return released; });
            }
            read(stage, 0, 0);
        },
        std::function<bool()>(),
        [&]() {
            {
                std::lock_guard<std::mutex> lock(publishedMutex);
                published.push_back(self->getList()->generation);
            }
            publishedChanged.notify_all();
        });
    self = &boxes;

    boxes.setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide } }));
    const U64 stale = boxes.getGeneration();
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, kWait, [&]() { return entered; }));
    }
    boxes.setRules(rules({ { "/World/B", SceneDrawFilter::eRuleHide } }));
    const U64 fresh = boxes.getGeneration();
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    ASSERT_TRUE(boxes.waitForList(fresh, kWait));
    const SceneDrawBoxes::ListPtr list = boxes.getList();
    ASSERT_EQ(list->boxes.size(), 1u);
    expectBox(list, "/World/B", GfVec3f(-2, -2, -2), GfVec3f(2, 2, 2));
    // The list is out before the callback runs, so the wait above can end ahead of it.
    std::unique_lock<std::mutex> lock(publishedMutex);
    ASSERT_TRUE(publishedChanged.wait_for(lock, kWait, [&]() { return !published.empty(); }));
    EXPECT_EQ(published, std::vector<U64>({ fresh }));
    EXPECT_NE(stale, fresh);
}

TEST(SceneDrawBoxes, AWaitingWriterEndsTheHoldAfterEachRowAndTheRowsToComeShowAsPending)
{
    const UsdStageRefPtr stage = openScene();
    std::atomic<int> reads { 0 };
    // A writer arrives during every hold and is gone once the hold lets go.
    std::atomic<bool> writerWaiting { false };
    std::mutex publishedMutex;
    std::condition_variable publishedChanged;
    std::vector<SceneDrawBoxes::ListPtr> published;
    SceneDrawBoxes* self = nullptr;
    SceneDrawBoxes boxes(
        [&](const SceneDrawBoxes::StageRead& read) {
            ++reads;
            writerWaiting = true;
            read(stage, 0, 0);
        },
        [&]() { return writerWaiting.exchange(false); },
        [&]() {
            {
                std::lock_guard<std::mutex> lock(publishedMutex);
                published.push_back(self->getList());
            }
            publishedChanged.notify_all();
        });
    self = &boxes;

    boxes.setRules(rules({ { "/World", SceneDrawFilter::eRulePassThrough } }));
    const SceneDrawBoxes::ListPtr list = latest(boxes);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->boxes.size(), 4u);
    // Four rows' transforms, then four rows' bounds.
    EXPECT_EQ(reads.load(), 8);

    std::unique_lock<std::mutex> lock(publishedMutex);
    ASSERT_TRUE(publishedChanged.wait_for(lock, kWait, [&]() { return published.size() >= 2u; }));
    ASSERT_EQ(published.size(), 2u);
    const SceneDrawBoxes::ListPtr& early = published.front();
    EXPECT_FALSE(early->complete);
    ASSERT_EQ(early->boxes.size(), 4u);
    expectBox(early, "/World/A", GfVec3f(9, -1, -1), GfVec3f(11, 1, 1));
    expectBox(early, "/World/B", GfVec3f(0, 0, 0), GfVec3f(0, 0, 0), SceneDrawBoxes::eKindPending);
    expectBox(early, "/World/Empty", GfVec3f(3, 4, 5), GfVec3f(3, 4, 5), SceneDrawBoxes::eKindPending);
    EXPECT_TRUE(published.back()->complete);
    expectBox(published.back(), "/World/B", GfVec3f(-2, -2, -2), GfVec3f(2, 2, 2));
}

TEST(SceneDrawBoxes, AnUnloadedPayloadIsBoxedByItsHintAndMarkedWithoutOne)
{
    SdfLayerRefPtr asset = SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(asset->ImportFromString(R"(#usda 1.0
(
    defaultPrim = "Asset"
)
def Xform "Asset"
{
    def Cube "Cube"
    {
        float3[] extent = [(-1, -1, -1), (1, 1, 1)]
    }
}
)"));
    SdfLayerRefPtr root = SdfLayer::CreateAnonymous(".usda");
    const std::string payload = "@" + asset->GetIdentifier() + "@";
    ASSERT_TRUE(root->ImportFromString(std::string("#usda 1.0\n") + "def Xform \"City\" (\n    kind = \"group\"\n)\n{\n"
                                                                    "    def Xform \"Hinted\" (\n        kind = \"component\"\n        payload = "
                                       + payload + "\n    )\n    {\n"
                                                   "        float3[] extentsHint = [(0, 0, 0), (2, 2, 2)]\n    }\n"
                                                   "    def Xform \"Plain\" (\n        payload = "
                                       + payload + "\n    )\n    {\n"
                                                   "        double3 xformOp:translate = (5, 0, 0)\n"
                                                   "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                                                   "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(root, UsdStage::LoadNone);
    ASSERT_TRUE(stage);
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setRules(rules({ { "/City", SceneDrawFilter::eRulePassThrough } }));
    SceneDrawBoxes::ListPtr list = latest(*boxes);
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->boxes.size(), 2u);
    expectBox(list, "/City/Hinted", GfVec3f(0, 0, 0), GfVec3f(2, 2, 2), SceneDrawBoxes::eKindUnloaded);
    expectBox(list, "/City/Plain", GfVec3f(5, 0, 0), GfVec3f(5, 0, 0), SceneDrawBoxes::eKindMarker);
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/City/Hinted")).IsLoaded());
}

namespace {
// /World/Cube is a six-face mesh, /World/Lines two linear curves of 3 and 4 vertices, /World/Bezier
// one cubic Bezier curve of 7, /World/Cloud three points, and /World/Instancer three instances of a
// six-face prototype along X.
const char* const kCountScene = R"(#usda 1.0
def Xform "World"
{
    def Mesh "Cube"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]
        point3f[] points = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)]
        float3[] extent = [(-1, -1, -1), (1, 1, 1)]
    }
    def BasisCurves "Lines"
    {
        uniform token type = "linear"
        int[] curveVertexCounts = [3, 4]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 1, 0), (1, 1, 0), (2, 1, 0), (3, 1, 0)]
        float3[] extent = [(0, 0, 0), (3, 1, 0)]
    }
    def BasisCurves "Bezier"
    {
        uniform token type = "cubic"
        uniform token basis = "bezier"
        int[] curveVertexCounts = [7]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (3, 0, 0), (4, 0, 0), (5, 0, 0), (6, 0, 0)]
        float3[] extent = [(0, 0, 0), (6, 0, 0)]
    }
    def Points "Cloud"
    {
        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0)]
        float3[] extent = [(0, 0, 0), (2, 0, 0)]
    }
    def PointInstancer "Instancer"
    {
        rel prototypes = [</World/Instancer/Prototypes/Box>]
        int[] protoIndices = [0, 0, 0]
        point3f[] positions = [(0, 0, 0), (10, 0, 0), (20, 0, 0)]
        def Scope "Prototypes"
        {
            def Mesh "Box"
            {
                int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
                int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]
                point3f[] points = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)]
                float3[] extent = [(-1, -1, -1), (1, 1, 1)]
            }
        }
    }
}
)";

UsdStageRefPtr
openCountScene()
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString(kCountScene));

    return UsdStage::Open(layer);
}

SceneDrawBoxes::UnitsPtr
latestUnits(const SceneDrawBoxes& boxes)
{
    EXPECT_TRUE(boxes.waitForUnits(boxes.getGeneration(), kWait));

    return boxes.getUnits();
}

const SceneDrawBoxes::Unit*
unitOf(const SceneDrawBoxes::UnitsPtr& units,
       const std::string& path)
{
    if (!units) {
        return nullptr;
    }
    for (const SceneDrawBoxes::Unit& unit : units->units) {
        if (unit.path == SdfPath(path)) {
            return &unit;
        }
    }

    return nullptr;
}
} // anon namespace

TEST(SceneDrawBoxes, NoUnitsAreCountedUntilCountingIsOn)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setTime(1.);
    ASSERT_NE(latest(*boxes), nullptr);
    EXPECT_EQ(boxes->getUnits(), nullptr);

    boxes->setCounting(true);
    EXPECT_NE(latestUnits(*boxes), nullptr);
    boxes->setCounting(false);
    EXPECT_EQ(boxes->getUnits(), nullptr);
}

TEST(SceneDrawBoxes, MeshesCountFacesCurvesSegmentsAndPointsPoints)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);

    const SceneDrawBoxes::Unit* cube = unitOf(units, "/World/Cube");
    ASSERT_NE(cube, nullptr);
    EXPECT_EQ(cube->faces, 6u);
    EXPECT_TRUE(cube->bounded);
    EXPECT_EQ(cube->state, SceneViewBudget::eStateDrawn);
    EXPECT_TRUE(cube->mesh);
    EXPECT_EQ(cube->min, GfVec3f(-1, -1, -1));
    EXPECT_EQ(cube->max, GfVec3f(1, 1, 1));
    EXPECT_EQ(cube->instances, nullptr);

    const SceneDrawBoxes::Unit* lines = unitOf(units, "/World/Lines");
    ASSERT_NE(lines, nullptr);
    EXPECT_EQ(lines->faces, 5u);
    EXPECT_FALSE(lines->mesh);
    const SceneDrawBoxes::Unit* bezier = unitOf(units, "/World/Bezier");
    ASSERT_NE(bezier, nullptr);
    EXPECT_EQ(bezier->faces, 2u);
    const SceneDrawBoxes::Unit* cloud = unitOf(units, "/World/Cloud");
    ASSERT_NE(cloud, nullptr);
    EXPECT_EQ(cloud->faces, 3u);
    EXPECT_EQ(unitOf(units, "/World"), nullptr);
}

TEST(SceneDrawBoxes, AnInstancerIsOneUnitWithItsPrototypesAndInstanceArrays)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    const SceneDrawBoxes::Unit* instancer = unitOf(units, "/World/Instancer");
    ASSERT_NE(instancer, nullptr);
    EXPECT_EQ(instancer->faces, 18u);
    EXPECT_EQ(instancer->min, GfVec3f(-1, -1, -1));
    EXPECT_EQ(instancer->max, GfVec3f(21, 1, 1));
    ASSERT_NE(instancer->instances, nullptr);
    const SceneDrawBoxes::Instances& instances = *instancer->instances;
    ASSERT_EQ(instances.size(), 3u);
    ASSERT_EQ(instances.prototypes.size(), 1u);
    EXPECT_EQ(instances.prototypes[0].path, SdfPath("/World/Instancer/Prototypes/Box"));
    EXPECT_EQ(instances.prototypes[0].faces, 6u);
    EXPECT_TRUE(instances.prototypes[0].bounded);
    EXPECT_EQ(instances.prototypes[0].min, GfVec3f(-1, -1, -1));
    EXPECT_EQ(instances.prototypes[0].max, GfVec3f(1, 1, 1));
    EXPECT_TRUE(instances.draws(2));
    EXPECT_EQ(instances.instanceTransform(1).ExtractTranslation(), GfVec3d(10, 0, 0));
    // The prototype draws through its instancer alone.
    EXPECT_EQ(unitOf(units, "/World/Instancer/Prototypes/Box"), nullptr);
}

TEST(SceneDrawBoxes, AnInstanceTheInstancerTurnsOffCountsNoFaces)
{
    const UsdStageRefPtr stage = openCountScene();
    UsdGeomPointInstancer(stage->GetPrimAtPath(SdfPath("/World/Instancer"))).CreateInvisibleIdsAttr().Set(VtInt64Array { 2 });
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    const SceneDrawBoxes::Unit* instancer = unitOf(latestUnits(*boxes), "/World/Instancer");
    ASSERT_NE(instancer, nullptr);
    EXPECT_EQ(instancer->faces, 12u);
    ASSERT_NE(instancer->instances, nullptr);
    EXPECT_TRUE(instancer->instances->draws(1));
    EXPECT_FALSE(instancer->instances->draws(2));
}

// Each of the outer instancer's two instances is an inner instancer's three six-face boxes and a
// one-face ground, 19 faces.
TEST(SceneDrawBoxes, NestedInstancersCountEachInstanceOfEachLevelOnce)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString(R"(#usda 1.0
def Xform "World"
{
    def PointInstancer "Outer"
    {
        rel prototypes = [</World/Outer/Prototypes/Patch>]
        int[] protoIndices = [0, 0]
        point3f[] positions = [(0, 0, 0), (100, 0, 0)]
        def Scope "Prototypes"
        {
            def Xform "Patch"
            {
                def Mesh "Ground"
                {
                    int[] faceVertexCounts = [4]
                    int[] faceVertexIndices = [0, 1, 2, 3]
                    point3f[] points = [(-5, 0, -5), (5, 0, -5), (5, 0, 5), (-5, 0, 5)]
                    float3[] extent = [(-5, 0, -5), (5, 0, 5)]
                }
                def PointInstancer "Inner"
                {
                    rel prototypes = [</World/Outer/Prototypes/Patch/Inner/Prototypes/Box>]
                    int[] protoIndices = [0, 0, 0]
                    point3f[] positions = [(-3, 1, 0), (0, 1, 0), (3, 1, 0)]
                    def Scope "Prototypes"
                    {
                        def Mesh "Box"
                        {
                            int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
                            int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]
                            point3f[] points = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)]
                            float3[] extent = [(-1, -1, -1), (1, 1, 1)]
                        }
                    }
                }
            }
        }
    }
}
)"));
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    ASSERT_TRUE(stage);
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    const SceneDrawBoxes::Unit* outer = unitOf(units, "/World/Outer");
    ASSERT_NE(outer, nullptr);
    ASSERT_NE(outer->instances, nullptr);
    ASSERT_EQ(outer->instances->prototypes.size(), 1u);
    EXPECT_EQ(outer->instances->prototypes[0].faces, 19u);
    EXPECT_EQ(outer->faces, 38u);
    // What lies under an instancer draws through it alone.
    EXPECT_EQ(unitOf(units, "/World/Outer/Prototypes/Patch/Inner"), nullptr);
    EXPECT_EQ(unitOf(units, "/World/Outer/Prototypes/Patch/Ground"), nullptr);
    U64 total = 0;
    for (const SceneDrawBoxes::Unit& unit : units->units) {
        total += unit.faces;
    }
    EXPECT_EQ(total, 38u);

    SceneViewBudget::Camera camera;
    camera.eye = GfVec3d(50, 50, 200);
    camera.valid = true;
    SceneViewBudget::Settings settings;
    settings.countWholeScene = true;
    settings.limit = 1000;
    const SceneViewBudget::Result result = SceneViewBudget::solve(units->units, camera, settings, SceneViewBudget::Result());
    EXPECT_EQ(result.counted, 38u);
    EXPECT_EQ(result.drawn, 38u);
    EXPECT_EQ(result.demotedCount, 0u);
}

TEST(SceneDrawBoxes, OnlyWhatTheRulesDrawIsAUnit)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    boxes->setRules(rules({ { "/World/Cube", SceneDrawFilter::eRuleHide }, { "/World/Lines", SceneDrawFilter::eRuleHidden } }));
    SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    EXPECT_EQ(unitOf(units, "/World/Cube"), nullptr);
    EXPECT_EQ(unitOf(units, "/World/Lines"), nullptr);
    EXPECT_NE(unitOf(units, "/World/Bezier"), nullptr);

    boxes->setRules(rules({ { "/World", SceneDrawFilter::eRulePassThrough }, { "/World/Cube", SceneDrawFilter::eRuleShow } }));
    units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    ASSERT_EQ(units->units.size(), 1u);
    EXPECT_EQ(units->units[0].path, SdfPath("/World/Cube"));
}

TEST(SceneDrawBoxes, UnitsTheRulesTookAwayComeBackWithoutBeingReadAgain)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    const std::size_t all = units->units.size();
    ASSERT_GT(all, 1u);
    const U64 computed = boxes->getUnitsComputed();
    EXPECT_GE(computed, all);

    boxes->setRules(rules({ { "/World", SceneDrawFilter::eRulePassThrough } }));
    units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    EXPECT_LT(units->units.size(), all);

    boxes->setRules(SceneDrawFilter::Rules());
    units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    EXPECT_EQ(units->units.size(), all);
    EXPECT_EQ(boxes->getUnitsComputed(), computed);
}

TEST(SceneDrawBoxes, AnUnloadedPayloadCountsNoFacesUntilItLoads)
{
    SdfLayerRefPtr asset = SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(asset->ImportFromString(R"(#usda 1.0
(
    defaultPrim = "Asset"
)
def Xform "Asset"
{
    def Cube "Cube"
    {
        float3[] extent = [(-1, -1, -1), (1, 1, 1)]
    }
}
)"));
    SdfLayerRefPtr root = SdfLayer::CreateAnonymous(".usda");
    const std::string payload = "@" + asset->GetIdentifier() + "@";
    ASSERT_TRUE(root->ImportFromString(std::string("#usda 1.0\n") + "def Xform \"City\" (\n    kind = \"group\"\n)\n{\n"
                                                                    "    def Xform \"Hinted\" (\n        kind = \"component\"\n        payload = "
                                       + payload + "\n    )\n    {\n"
                                                   "        float3[] extentsHint = [(0, 0, 0), (2, 2, 2)]\n    }\n"
                                                   "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(root, UsdStage::LoadNone);
    ASSERT_TRUE(stage);
    std::atomic<U64> version { 0 };
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage, &version);

    boxes->setCounting(true);
    SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    const SceneDrawBoxes::Unit* hinted = unitOf(units, "/City/Hinted");
    ASSERT_NE(hinted, nullptr);
    EXPECT_EQ(hinted->state, SceneViewBudget::eStateUnloaded);
    EXPECT_TRUE(hinted->bounded);
    EXPECT_EQ(hinted->faces, 0u);
    EXPECT_EQ(hinted->min, GfVec3f(0, 0, 0));
    EXPECT_EQ(hinted->max, GfVec3f(2, 2, 2));
    EXPECT_EQ(unitOf(units, "/City/Hinted/Cube"), nullptr);

    stage->Load(SdfPath("/City/Hinted"));
    version = 1;
    boxes->setStageVersion(1);
    units = latestUnits(*boxes);
    EXPECT_EQ(unitOf(units, "/City/Hinted"), nullptr);
    const SceneDrawBoxes::Unit* cube = unitOf(units, "/City/Hinted/Cube");
    ASSERT_NE(cube, nullptr);
    EXPECT_EQ(cube->faces, 6u);
}

// A budget solved before a load stands for what is drawn while the load is held back, so its boxes
// stay through every chunk: only a change of anything else makes it another scene's.
TEST(SceneDrawBoxes, ALoadAloneKeepsTheDrawnGenerationAndAnyOtherChangeMovesIt)
{
    const UsdStageRefPtr stage = openCountScene();
    std::atomic<U64> version { 0 };
    std::atomic<U64> loadVersion { 0 };
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage, &version, &loadVersion);

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr first = latestUnits(*boxes);
    ASSERT_NE(first, nullptr);
    const U64 drawn = boxes->getDrawnGeneration();
    EXPECT_EQ(first->drawnGeneration, drawn);

    for (U64 load = 1; load <= 4; ++load) {
        loadVersion = load;
        boxes->setStageVersion(0, load);
        const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
        ASSERT_NE(units, nullptr);
        EXPECT_GT(units->generation, first->generation);
        EXPECT_GT(units->contentGeneration, first->contentGeneration);
        EXPECT_EQ(units->drawnGeneration, drawn);
        EXPECT_EQ(boxes->getDrawnGeneration(), drawn);
    }

    // The same versions again ask for nothing.
    const U64 generation = boxes->getGeneration();
    boxes->setStageVersion(0, 4);
    EXPECT_EQ(boxes->getGeneration(), generation);

    version = 1;
    boxes->setStageVersion(1, 4);
    const U64 edited = boxes->getDrawnGeneration();
    EXPECT_GT(edited, drawn);
    EXPECT_EQ(latestUnits(*boxes)->drawnGeneration, edited);

    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide } }));
    const U64 ruled = boxes->getDrawnGeneration();
    EXPECT_GT(ruled, edited);

    boxes->setTime(3.);
    EXPECT_GT(boxes->getDrawnGeneration(), ruled);
}

// n chunks of a load wait for about log2(n) budgets, the first chunk after the first among them.
TEST(SceneDrawBoxes, ALoadsChunksWaitForABudgetALogarithmicNumberOfTimes)
{
    EXPECT_FALSE(SceneViewBudget::loadChunkWaits(0));
    std::vector<U64> waits;
    for (U64 followUp = 1; followUp <= 1000; ++followUp) {
        if (SceneViewBudget::loadChunkWaits(followUp)) {
            waits.push_back(followUp);
        }
    }
    EXPECT_EQ(waits, (std::vector<U64> { 1, 2, 4, 8, 16, 32, 64, 128, 256, 512 }));
}

TEST(SceneDrawBoxes, TheCameraIsKeptWithoutStartingAPass)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    const U64 generation = boxes->getGeneration();
    SceneDrawBoxes::Camera camera;
    camera.eye = GfVec3d(0, 0, 10);
    camera.viewProjection = viewProjection();
    camera.valid = true;
    boxes->setCamera(camera);
    EXPECT_TRUE(boxes->getCamera() == camera);
    EXPECT_EQ(boxes->getGeneration(), generation);
}

TEST(SceneDrawBoxes, AHugeInstancersBoundAndFacesComeFromEveryChunkOfItsInstances)
{
    const UsdStageRefPtr stage = openCountScene();
    const UsdGeomPointInstancer instancer(stage->GetPrimAtPath(SdfPath("/World/Instancer")));
    ASSERT_TRUE(bool(instancer));
    const int count = 200000;
    VtIntArray protoIndices(count, 0);
    VtVec3fArray positions(count);
    for (int index = 0; index < count; ++index) {
        positions[index] = GfVec3f(float(index), 0.f, 0.f);
    }
    instancer.GetProtoIndicesAttr().Set(protoIndices);
    instancer.GetPositionsAttr().Set(positions);
    instancer.CreateInvisibleIdsAttr().Set(VtInt64Array { 7, count - 1 });
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    const SceneDrawBoxes::Unit* unit = unitOf(units, "/World/Instancer");
    ASSERT_NE(unit, nullptr);
    EXPECT_EQ(unit->faces, 6u * U64(count - 2));
    EXPECT_TRUE(unit->bounded);
    EXPECT_EQ(unit->min, GfVec3f(-1, -1, -1));
    EXPECT_EQ(unit->max, GfVec3f(float(count - 2) + 1.f, 1, 1));
}

namespace {
SceneDrawBoxes::Camera
budgetCamera()
{
    SceneDrawBoxes::Camera camera;
    camera.eye = GfVec3d(0, 0, 10);
    camera.viewProjection = viewProjection();
    camera.valid = true;

    return camera;
}
} // anon namespace

TEST(SceneDrawBoxes, ARequestedBudgetIsSolvedOnTheWorkerAgainstTheUnitsAndStoppingDropsIt)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);
    SceneViewBudget::Settings settings;
    settings.limit = 10;
    settings.countWholeScene = true;

    const U64 serial = boxes->requestBudget(budgetCamera(), settings);

    ASSERT_TRUE(boxes->waitForBudget(serial, kWait));
    const SceneDrawBoxes::BudgetPtr budget = boxes->getBudget();
    ASSERT_NE(budget, nullptr);
    EXPECT_GE(budget->serial, serial);
    EXPECT_TRUE(budget->result.valid);
    EXPECT_EQ(budget->result.limit, 10u);
    EXPECT_GT(budget->result.counted, 10u);
    EXPECT_GT(budget->result.demotedCount, 0u);
    EXPECT_FALSE(budget->filter.empty());
    ASSERT_NE(budget->units, nullptr);
    EXPECT_NE(unitOf(budget->units, "/World/Cube"), nullptr);

    boxes->stopBudget();

    EXPECT_EQ(boxes->getBudget(), nullptr);
}

TEST(SceneDrawBoxes, ALiveBudgetIsSolvedAgainWhenTheUnitsChangeAndACancelledOneIsNot)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);
    SceneViewBudget::Settings settings;
    settings.countWholeScene = true;

    const U64 serial = boxes->requestBudget(budgetCamera(), settings);
    ASSERT_TRUE(boxes->waitForBudget(serial, kWait));
    const SceneDrawBoxes::BudgetPtr first = boxes->getBudget();
    EXPECT_EQ(first->result.demotedCount, 0u);

    boxes->setRules(rules({ { "/World/Cube", SceneDrawFilter::eRuleHide } }));
    ASSERT_TRUE(boxes->waitForBudget(first->serial + 1, kWait));
    const SceneDrawBoxes::BudgetPtr again = boxes->getBudget();
    EXPECT_EQ(unitOf(again->units, "/World/Cube"), nullptr);

    boxes->cancelBudget();
    boxes->setRules(SceneDrawFilter::Rules());
    latestUnits(*boxes);

    EXPECT_FALSE(boxes->waitForBudget(again->serial + 1, std::chrono::milliseconds(200)));
    EXPECT_EQ(boxes->getBudget(), again);
}

TEST(SceneDrawBoxes, ForcingARowSolvesTheBudgetAgainOverTheSameUnits)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);
    SceneViewBudget::Settings settings;
    settings.limit = 1;
    settings.countWholeScene = true;

    const U64 serial = boxes->requestBudget(budgetCamera(), settings);
    ASSERT_TRUE(boxes->waitForBudget(serial, kWait));
    const SceneDrawBoxes::BudgetPtr first = boxes->getBudget();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->result.exemptCount, 0u);
    EXPECT_TRUE(first->result.isDemoted(SdfPath("/World/Cube")));
    const U64 generation = boxes->getGeneration();

    boxes->setForcedRows(std::make_shared<const SceneDrawStates::ForcedRows>(SceneDrawStates::ForcedRows {
        { "/World", true },
        { "/World/Cloud", false },
    }));
    ASSERT_TRUE(boxes->waitForBudget(first->serial + 1, kWait));
    const SceneDrawBoxes::BudgetPtr forced = boxes->getBudget();
    EXPECT_EQ(forced->units, first->units);
    EXPECT_EQ(boxes->getGeneration(), generation);
    EXPECT_GT(forced->result.exemptCount, 0u);
    EXPECT_FALSE(forced->result.isDemoted(SdfPath("/World/Cube")));
    EXPECT_TRUE(forced->result.isDemoted(SdfPath("/World/Cloud")));

    boxes->setForcedRows(std::make_shared<const SceneDrawStates::ForcedRows>());
    ASSERT_TRUE(boxes->waitForBudget(forced->serial + 1, kWait));
    const SceneDrawBoxes::BudgetPtr unforced = boxes->getBudget();
    EXPECT_EQ(unforced->units, first->units);
    EXPECT_EQ(unforced->result.exemptCount, 0u);
    EXPECT_EQ(unforced->result.demoted, first->result.demoted);
}

namespace {
// A Cube beside a payload holding another, unloaded.
struct PayloadScene {
    SdfLayerRefPtr asset;
    UsdStageRefPtr stage;
};

PayloadScene
openPayloadScene()
{
    PayloadScene scene;
    scene.asset = SdfLayer::CreateAnonymous(".usda");
    EXPECT_TRUE(scene.asset->ImportFromString(R"(#usda 1.0
(
    defaultPrim = "Asset"
)
def Xform "Asset"
{
    def Cube "Cube"
    {
        float3[] extent = [(-1, -1, -1), (1, 1, 1)]
    }
}
)"));
    SdfLayerRefPtr root = SdfLayer::CreateAnonymous(".usda");
    const std::string payload = "@" + scene.asset->GetIdentifier() + "@";
    EXPECT_TRUE(root->ImportFromString(std::string("#usda 1.0\n") + "def Xform \"City\" (\n    kind = \"group\"\n)\n{\n"
                                                                    "    def Cube \"Other\"\n    {\n"
                                                                    "        float3[] extent = [(-1, -1, -1), (1, 1, 1)]\n    }\n"
                                                                    "    def Xform \"Hinted\" (\n        kind = \"component\"\n        payload = "
                                       + payload + "\n    )\n    {\n"
                                                   "        float3[] extentsHint = [(0, 0, 0), (2, 2, 2)]\n    }\n"
                                                   "}\n"));
    scene.stage = UsdStage::Open(root, UsdStage::LoadNone);

    return scene;
}
} // anon namespace

TEST(SceneDrawBoxes, ALoadReadsOnlyTheUnitsItChangedAndDropsNoCount)
{
    const PayloadScene scene = openPayloadScene();
    ASSERT_TRUE(scene.stage);
    std::atomic<U64> version { 0 };
    std::atomic<U64> loadVersion { 0 };
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(scene.stage, &version, &loadVersion);

    boxes->setCounting(true);
    SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(unitOf(units, "/City/Other"), nullptr);
    ASSERT_NE(unitOf(units, "/City/Hinted"), nullptr);
    const U64 computed = boxes->getUnitsComputed();
    const U64 discarded = boxes->getCountsDiscarded();

    scene.stage->Load(SdfPath("/City/Hinted"));
    loadVersion = 1;
    boxes->setStageVersion(0, 1);
    units = latestUnits(*boxes);
    const SceneDrawBoxes::Unit* cube = unitOf(units, "/City/Hinted/Cube");
    ASSERT_NE(cube, nullptr);
    EXPECT_EQ(cube->faces, 6u);
    EXPECT_NE(unitOf(units, "/City/Other"), nullptr);
    EXPECT_EQ(unitOf(units, "/City/Hinted"), nullptr);
    EXPECT_EQ(boxes->getUnitsComputed(), computed + 1);
    EXPECT_EQ(boxes->getCountsDiscarded(), discarded);
    EXPECT_EQ(units->contentGeneration, boxes->getContentGeneration());

    // Unloaded again, the payload is the unit it was before the load.
    scene.stage->Unload(SdfPath("/City/Hinted"));
    loadVersion = 2;
    boxes->setStageVersion(0, 2);
    units = latestUnits(*boxes);
    const SceneDrawBoxes::Unit* hinted = unitOf(units, "/City/Hinted");
    ASSERT_NE(hinted, nullptr);
    EXPECT_EQ(hinted->state, SceneViewBudget::eStateUnloaded);
    EXPECT_EQ(hinted->faces, 0u);
    EXPECT_EQ(unitOf(units, "/City/Hinted/Cube"), nullptr);
    EXPECT_EQ(boxes->getUnitsComputed(), computed + 1);

    // An edit reads everything again.
    version = 1;
    boxes->setStageVersion(1, 2);
    units = latestUnits(*boxes);
    EXPECT_NE(unitOf(units, "/City/Other"), nullptr);
    EXPECT_EQ(boxes->getUnitsComputed(), computed + 3);
}

// While a pass counts what a load brought, a budget asked for is solved at once against the units
// from before the load, and again with the load's units once the pass publishes them; loads during
// the pass make it walk again rather than drop it.
TEST(SceneDrawBoxes, ABudgetIsSolvedDuringAPassThatFollowsALoad)
{
    const PayloadScene scene = openPayloadScene();
    ASSERT_TRUE(scene.stage);
    std::atomic<U64> loadVersion { 0 };
    std::atomic<bool> stall { false };
    std::atomic<U64> stalledReads { 0 };
    const std::unique_ptr<SceneDrawBoxes> boxes(new SceneDrawBoxes(
        [&](const SceneDrawBoxes::StageRead& read) {
            if (stall) {
                ++stalledReads;
            }
            read(scene.stage, 0, loadVersion.load());
        },
        [&]() { return stall.load(); },
        std::function<void()>()));

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr before = latestUnits(*boxes);
    ASSERT_NE(before, nullptr);
    const U64 discarded = boxes->getCountsDiscarded();

    stall = true;
    scene.stage->Load(SdfPath("/City/Hinted"));
    loadVersion = 1;
    boxes->setStageVersion(0, 1);
    const std::chrono::steady_clock::time_point waitStart = std::chrono::steady_clock::now();
    while ((stalledReads == 0) && (std::chrono::steady_clock::now() - waitStart < kWait)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_GT(stalledReads.load(), 0u);

    SceneViewBudget::Settings settings;
    settings.countWholeScene = true;
    const U64 serial = boxes->requestBudget(budgetCamera(), settings);
    ASSERT_TRUE(boxes->waitForBudget(serial, kWait));
    const SceneDrawBoxes::BudgetPtr first = boxes->getBudget();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->units, before);
    EXPECT_EQ(boxes->getUnits(), before);
    EXPECT_TRUE(first->requestedAt <= first->solveStartedAt);

    // Another load before the pass ends.
    loadVersion = 2;
    boxes->setStageVersion(0, 2);
    stall = false;

    ASSERT_TRUE(boxes->waitForBudget(first->serial + 1, kWait));
    const SceneDrawBoxes::BudgetPtr again = boxes->getBudget();
    ASSERT_NE(again, nullptr);
    ASSERT_NE(again->units, nullptr);
    EXPECT_NE(unitOf(again->units, "/City/Hinted/Cube"), nullptr);
    EXPECT_EQ(boxes->getCountsDiscarded(), discarded);
    EXPECT_TRUE(boxes->waitForUnits(boxes->getGeneration(), kWait));
    EXPECT_EQ(boxes->getUnits()->contentGeneration, boxes->getContentGeneration());
}

TEST(SceneDrawBoxes, DemotedInstancesTooSmallToSeeApartShareABudgetBox)
{
    std::shared_ptr<SceneDrawBoxes::Instances> instances = std::make_shared<SceneDrawBoxes::Instances>();
    SceneDrawBoxes::Prototype prototype;
    prototype.path = SdfPath("/World/Instancer/Prototypes/Box");
    prototype.min = GfVec3f(-1, -1, -1);
    prototype.max = GfVec3f(1, 1, 1);
    prototype.bounded = true;
    prototype.faces = 6;
    instances->prototypes.push_back(prototype);
    // One in front of the eye, then a hundred three thousand units away within a unit of each other.
    instances->protoIndices.push_back(0);
    instances->positions.push_back(GfVec3f(0, 0, 0));
    for (int i = 0; i < 100; ++i) {
        instances->protoIndices.push_back(0);
        instances->positions.push_back(GfVec3f(0.01f * float(i), 0, -3000));
    }
    SceneDrawBoxes::Unit unit;
    unit.path = SdfPath("/World/Instancer");
    unit.bounded = true;
    unit.faces = 6 * 101;
    unit.instances = instances;
    const std::vector<SceneDrawBoxes::Unit> units { unit };
    SceneViewBudget::Result result;
    result.valid = true;
    SceneViewBudget::InstancerResult& record = result.instancers[unit.path];
    record.demoted.assign(101, true);
    record.demotedCount = 101;

    SceneDrawBoxes::BudgetBoxSet set;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), []() { return false; }, &set));
    EXPECT_EQ(set.instanceCount, 101u);
    ASSERT_EQ(set.groups.size(), 1u);
    ASSERT_EQ(set.groups[0].indices.size(), 1u);
    EXPECT_EQ(set.groups[0].indices[0], 0u);
    ASSERT_FALSE(set.clusters.empty());
    EXPECT_LE(set.clusters.size(), 2u);
    std::size_t clustered = 0;
    for (const SceneDrawBoxes::BudgetBoxCluster& cluster : set.clusters) {
        clustered += cluster.count;
        EXPECT_EQ(cluster.instancer, unit.path);
        EXPECT_EQ(cluster.prototype, prototype.path);
    }
    EXPECT_EQ(clustered, 100u);
    EXPECT_EQ(set.rows.size(), 12u * (set.clusters.size() + 1u));
    std::size_t drawn = 0;
    for (const SceneDrawBoxes::BudgetBoxRange& range : set.ranges) {
        drawn += range.count;
    }
    EXPECT_EQ(drawn, set.clusters.size() + 1u);

    // A click on the near instance's box picks it.
    SceneDrawBoxes::BudgetBoxHit hit;
    ASSERT_TRUE(SceneDrawBoxes::pickBudgetBox(set, viewProjection(), 100, 100, GfVec2d(50, 50), 4., false, &hit));
    EXPECT_TRUE(hit.isInstance);
    EXPECT_EQ(hit.instancer, unit.path);
    EXPECT_EQ(hit.instance, 0u);
}

// One draw takes every range, so each maps the unit cube: an instance's rows carry its
// prototype's box, a flat one keeping a sliver of thickness for picking.
TEST(SceneDrawBoxes, BudgetBoxRowsFoldThePrototypeBoxSoEveryRangeIsTheUnitCube)
{
    std::shared_ptr<SceneDrawBoxes::Instances> instances = std::make_shared<SceneDrawBoxes::Instances>();
    SceneDrawBoxes::Prototype flat;
    flat.path = SdfPath("/World/Instancer/Prototypes/Card");
    flat.min = GfVec3f(-2, -1, 0);
    flat.max = GfVec3f(2, 3, 0);
    flat.bounded = true;
    flat.faces = 2;
    SceneDrawBoxes::Prototype offset;
    offset.path = SdfPath("/World/Instancer/Prototypes/Crate");
    offset.min = GfVec3f(0, 0, 0);
    offset.max = GfVec3f(1, 2, 3);
    offset.bounded = true;
    offset.faces = 6;
    instances->prototypes.push_back(flat);
    instances->prototypes.push_back(offset);
    instances->protoIndices.push_back(0);
    instances->positions.push_back(GfVec3f(0, 0, -1));
    instances->scales.push_back(GfVec3f(2, 2, 2));
    instances->protoIndices.push_back(1);
    instances->positions.push_back(GfVec3f(5, 0, -2));
    instances->scales.push_back(GfVec3f(1, 1, 1));
    SceneDrawBoxes::Unit unit;
    unit.path = SdfPath("/World/Instancer");
    unit.bounded = true;
    unit.faces = 8;
    unit.instances = instances;
    const std::vector<SceneDrawBoxes::Unit> units { unit };
    SceneViewBudget::Result result;
    result.valid = true;
    SceneViewBudget::InstancerResult& record = result.instancers[unit.path];
    record.demoted.assign(2, true);
    record.demotedCount = 2;

    SceneDrawBoxes::BudgetBoxSet set;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), []() { return false; }, &set));
    ASSERT_TRUE(set.clusters.empty());
    ASSERT_EQ(set.groups.size(), 2u);
    std::size_t groupRanges = 0;
    for (const SceneDrawBoxes::BudgetBoxRange& range : set.ranges) {
        EXPECT_TRUE(range.bounded);
        EXPECT_EQ(range.min, GfVec3f(0.f));
        EXPECT_EQ(range.max, GfVec3f(1.f));
        if (range.kind != SceneDrawBoxes::eBudgetBoxRangeGroup) {
            continue;
        }
        ++groupRanges;
        ASSERT_EQ(range.count, 1u);
        const float* r = &set.rows[range.first * 12];
        const GfVec3d low(r[9], r[10], r[11]);
        const GfVec3d high = low + GfVec3d(r[0], r[1], r[2]) + GfVec3d(r[3], r[4], r[5]) + GfVec3d(r[6], r[7], r[8]);
        const SceneDrawBoxes::BudgetBoxGroup& group = set.groups[range.at];
        if (group.prototype == flat.path) {
            EXPECT_TRUE(GfIsClose(low, GfVec3d(-4, -2, -1), 1e-4)) << low;
            EXPECT_TRUE(GfIsClose(high, GfVec3d(4, 6, -1), 1e-4)) << high;
            EXPECT_GT(GfVec3d(r[6], r[7], r[8]).GetLength(), 0.);
        } else {
            EXPECT_EQ(group.prototype, offset.path);
            EXPECT_TRUE(GfIsClose(low, GfVec3d(5, 0, -2), 1e-5)) << low;
            EXPECT_TRUE(GfIsClose(high, GfVec3d(6, 2, 1), 1e-5)) << high;
        }
    }
    EXPECT_EQ(groupRanges, 2u);

    // The flat box still picks, where it lies.
    SceneDrawBoxes::BudgetBoxHit hit;
    ASSERT_TRUE(SceneDrawBoxes::pickBudgetBox(set, viewProjection(), 100, 100, GfVec2d(50, 50), 4., false, &hit));
    EXPECT_TRUE(hit.isInstance);
    EXPECT_EQ(hit.path, flat.path);
    EXPECT_EQ(hit.instance, 0u);
    EXPECT_NEAR(hit.point[2], -1., 1e-3);
}

// A bounded prototype of no extent stays a box, as zero rows would make it a marker.
TEST(SceneDrawBoxes, ABudgetBoxFlatOnEveryAxisKeepsRowsThatAreNoMarker)
{
    std::shared_ptr<SceneDrawBoxes::Instances> instances = std::make_shared<SceneDrawBoxes::Instances>();
    SceneDrawBoxes::Prototype point;
    point.path = SdfPath("/World/Instancer/Prototypes/Point");
    point.min = GfVec3f(1, 2, 3);
    point.max = GfVec3f(1, 2, 3);
    point.bounded = true;
    point.faces = 1;
    instances->prototypes.push_back(point);
    instances->protoIndices.push_back(0);
    instances->positions.push_back(GfVec3f(0, 0, -1));
    instances->scales.push_back(GfVec3f(1, 1, 1));
    SceneDrawBoxes::Unit unit;
    unit.path = SdfPath("/World/Instancer");
    unit.bounded = true;
    unit.faces = 1;
    unit.instances = instances;
    const std::vector<SceneDrawBoxes::Unit> units { unit };
    SceneViewBudget::Result result;
    result.valid = true;
    SceneViewBudget::InstancerResult& record = result.instancers[unit.path];
    record.demoted.assign(1, true);
    record.demotedCount = 1;

    // Without a camera nothing clusters, which a box of no extent otherwise always would.
    SceneDrawBoxes::Camera camera;
    SceneDrawBoxes::BudgetBoxSet set;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, camera, []() { return false; }, &set));
    ASSERT_TRUE(set.clusters.empty());
    ASSERT_EQ(set.groups.size(), 1u);
    std::size_t groupRanges = 0;
    for (const SceneDrawBoxes::BudgetBoxRange& range : set.ranges) {
        if (range.kind != SceneDrawBoxes::eBudgetBoxRangeGroup) {
            continue;
        }
        ++groupRanges;
        EXPECT_TRUE(range.bounded);
        ASSERT_EQ(range.count, 1u);
        const float* r = &set.rows[range.first * 12];
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT_GT(GfVec3d(r[axis * 3], r[axis * 3 + 1], r[axis * 3 + 2]).GetLength(), 0.) << axis;
        }
        EXPECT_TRUE(GfIsClose(GfVec3d(r[9], r[10], r[11]), GfVec3d(1, 2, 2), 1e-4));
    }
    EXPECT_EQ(groupRanges, 1u);
}

TEST(SceneDrawBoxes, TheOrderPutsWhatCoversMoreOfTheViewFirstAndTheNearerOfTwoThatCoverNothing)
{
    SceneDrawBoxes::List list;
    list.boxes.push_back(makeBox("/Small", GfVec3f(-0.5f, -0.5f, -10), GfVec3f(0.5f, 0.5f, -9)));
    list.boxes.push_back(makeBox("/Behind", GfVec3f(-1, -1, 20), GfVec3f(1, 1, 22)));
    list.boxes.push_back(makeBox("/Big", GfVec3f(-3, -3, -2), GfVec3f(3, 3, 0)));
    list.boxes.push_back(makeBox("/FarAside", GfVec3f(200, 0, -60), GfVec3f(201, 1, -59)));
    list.boxes.push_back(makeBox("/NearAside", GfVec3f(50, 0, 0), GfVec3f(51, 1, 1)));
    list.boxes.push_back(makeBox("/Around", GfVec3f(-50, -50, -50), GfVec3f(50, 50, 50)));
    list.boxes.push_back(makeBox("/Marker", GfVec3f(0, 0, 5), GfVec3f(0, 0, 5), SceneDrawBoxes::eKindMarker));

    EXPECT_DOUBLE_EQ(SceneDrawBoxes::screenArea(list.boxes[5], viewProjection(), 100, 100), 10000.);
    EXPECT_GT(SceneDrawBoxes::screenArea(list.boxes[2], viewProjection(), 100, 100), SceneDrawBoxes::screenArea(list.boxes[0], viewProjection(), 100, 100));
    EXPECT_EQ(SceneDrawBoxes::screenArea(list.boxes[1], viewProjection(), 100, 100), 0.);
    EXPECT_EQ(SceneDrawBoxes::screenArea(list.boxes[4], viewProjection(), 100, 100), 0.);

    const std::vector<SdfPath> order = SceneDrawBoxes::nearFirst(list, viewProjection(), 100, 100);
    const std::vector<SdfPath> expected = { SdfPath("/Around"), SdfPath("/Big"), SdfPath("/Small"), SdfPath("/Marker"), SdfPath("/NearAside"), SdfPath("/FarAside"), SdfPath("/Behind") };
    EXPECT_EQ(order, expected);
}

TEST(SceneDrawBoxes, TheBoxesOfAFillLeaveOutWhatIsAdmitted)
{
    SceneDrawBoxes::List list;
    list.generation = 3;
    list.boxes.push_back(makeBox("/A", GfVec3f(-1, -1, -1), GfVec3f(1, 1, 1)));
    list.boxes.push_back(makeBox("/B", GfVec3f(2, 2, 2), GfVec3f(3, 3, 3)));
    list.boxes.push_back(makeBox("/C", GfVec3f(-3, -1, -1), GfVec3f(-2, 1, 1)));

    const SceneDrawBoxes::List left = SceneDrawBoxes::unadmitted(list, [](const SdfPath& path) { return path != SdfPath("/A"); });

    EXPECT_EQ(left.generation, 3u);
    ASSERT_EQ(left.boxes.size(), 2u);
    EXPECT_EQ(left.boxes[0].path, SdfPath("/B"));
    EXPECT_EQ(left.boxes[1].path, SdfPath("/C"));
    // A prim not yet admitted is picked through its box.
    EXPECT_EQ(pickAt(list, 50, 50), 0);
    EXPECT_EQ(pickAt(left, 50, 50), -1);
}

TEST(SceneDrawBoxes, TheWorkerOrdersItsListForTheViewItIsGivenAndAgainForANewList)
{
    const UsdStageRefPtr stage = openScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide }, { "/World/B", SceneDrawFilter::eRuleHide } }));
    ASSERT_NE(latest(*boxes), nullptr);
    EXPECT_EQ(boxes->getOrder(), nullptr);

    // From x = 10 looking down -Z, /World/A is right ahead and /World/B is off to the left.
    GfFrustum frustum;
    frustum.SetPosition(GfVec3d(10, 0, 10));
    frustum.SetPerspective(60., 1., 1., 100.);
    boxes->setOrderView(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix(), 100, 100);
    ASSERT_TRUE(boxes->waitForOrder(kWait));
    SceneDrawFilter::Order order = boxes->getOrder();
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(*order, (std::vector<SdfPath> { SdfPath("/World/A"), SdfPath("/World/B") }));

    boxes->setOrderView(viewProjection(), 100, 100);
    ASSERT_TRUE(boxes->waitForOrder(kWait));
    order = boxes->getOrder();
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(*order, (std::vector<SdfPath> { SdfPath("/World/B"), SdfPath("/World/A") }));

    boxes->setRules(rules({ { "/World/A", SceneDrawFilter::eRuleHide } }));
    ASSERT_NE(latest(*boxes), nullptr);
    ASSERT_TRUE(boxes->waitForOrder(kWait));
    order = boxes->getOrder();
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(*order, (std::vector<SdfPath> { SdfPath("/World/A") }));
}

namespace {
// /geo/a: two quads, x 0..1 and 2..3; /geo/b: a polyline of three segments along x 5..8.
std::shared_ptr<const GeoUsdConvert>
nativeConvert()
{
    GeoDetailBuilder b;
    for (double x : { 0., 2. }) {
        const GeoOffset first = b.appendPoints(4);
        b.setPointPosition(first, x, 0., 0.);
        b.setPointPosition(first + 1, x + 1., 0., 0.);
        b.setPointPosition(first + 2, x + 1., 1., 0.);
        b.setPointPosition(first + 3, x, 1., 0.);
        const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
        b.appendPrimitive(eGeoPrimitivePolygon, corners);
    }
    const GeoOffset first = b.appendPoints(4);
    for (GeoOffset i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, 5. + double(i), 0., 0.);
    }
    const GeoOffset line[4] = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitive(eGeoPrimitivePolyline, line);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, "/geo/a");
    path.setString(2, "/geo/b");

    return std::make_shared<const GeoUsdConvert>(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
}
} // anon namespace

TEST(SceneDrawBoxes, NativeUnitsArePartitionsUnderThePrefixWithTheirBoundsAndFaces)
{
    const std::shared_ptr<const GeoUsdConvert> convert = nativeConvert();
    std::vector<SceneDrawBoxes::Unit> units;

    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), std::function<bool()>(), &units));
    ASSERT_EQ(units.size(), 2u);
    const SceneDrawBoxes::Unit* mesh = nullptr;
    const SceneDrawBoxes::Unit* curves = nullptr;
    for (const SceneDrawBoxes::Unit& unit : units) {
        if (unit.path == SdfPath("/Native/geo/a")) {
            mesh = &unit;
        } else if (unit.path == SdfPath("/Native/geo/b")) {
            curves = &unit;
        }
    }
    ASSERT_NE(mesh, nullptr);
    ASSERT_NE(curves, nullptr);
    EXPECT_EQ(mesh->faces, 2u);
    EXPECT_TRUE(mesh->mesh);
    EXPECT_TRUE(mesh->bounded);
    EXPECT_EQ(mesh->state, SceneViewBudget::eStateDrawn);
    EXPECT_EQ(mesh->min, GfVec3f(0, 0, 0));
    EXPECT_EQ(mesh->max, GfVec3f(3, 1, 0));
    EXPECT_EQ(curves->faces, 3u);
    EXPECT_FALSE(curves->mesh);
    float curvesPadding = 0.f;
    for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
        if (convert->partitionPath(partition) == SdfPath("/geo/b")) {
            curvesPadding = convert->partitionWidthPadding(partition);
        }
    }
    ASSERT_GT(curvesPadding, 0.f);
    EXPECT_NEAR(curves->min[0], 5.f - curvesPadding, 1e-6);
    EXPECT_NEAR(curves->min[1], -curvesPadding, 1e-6);
    EXPECT_NEAR(curves->min[2], -curvesPadding, 1e-6);
    EXPECT_NEAR(curves->max[0], 8.f + curvesPadding, 1e-6);
    EXPECT_NEAR(curves->max[1], curvesPadding, 1e-6);
    EXPECT_NEAR(curves->max[2], curvesPadding, 1e-6);

    SceneDrawFilter::Rules rules;
    rules[SdfPath("/Native/geo/b")] = SceneDrawFilter::eRuleHide;
    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), rules, std::function<bool()>(), &units));
    ASSERT_EQ(units.size(), 1u);
    EXPECT_EQ(units[0].path, SdfPath("/Native/geo/a"));

    rules.clear();
    rules[SdfPath("/Native/geo")] = SceneDrawFilter::eRulePassThrough;
    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), rules, std::function<bool()>(), &units));
    EXPECT_TRUE(units.empty());

    EXPECT_FALSE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), []() { return true; }, &units));
}

namespace {
// Four packed copies of one quad (x 0..1, y 0..1), the copy i moved to x = 2i: a point instancer
// at /geo/instancer_0.
std::shared_ptr<GeoUsdConvert>
packedCopiesConvert(const std::vector<std::string>& lods = std::vector<std::string>())
{
    GeoDetailBuilder quad;
    const GeoOffset first = quad.appendPoints(4);
    quad.setPointPosition(first, 0., 0., 0.);
    quad.setPointPosition(first + 1, 1., 0., 0.);
    quad.setPointPosition(first + 2, 1., 1., 0.);
    quad.setPointPosition(first + 3, 0., 1., 0.);
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };
    quad.appendPrimitive(eGeoPrimitivePolygon, corners);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(quad.finish());

    GeoDetailBuilder b;
    std::vector<GeoOffset> copies;
    for (int i = 0; i < 4; ++i) {
        const double x = 2. * double(i);
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, x, 0., 0.);
        GeoMatrix4 moved = geoMatrixIdentity();
        moved[3] = x;
        copies.push_back(geoAppendPackedGeometry(b, pivot, contained, moved));
    }
    if (!lods.empty()) {
        GeoAttributeDesc lodDesc;
        lodDesc.name = "viewportlod";
        lodDesc.storage = eGeoStorageString;
        GeoAttribute& lod = b.addAttribute(eGeoAttribClassPrimitive, lodDesc);
        for (std::size_t i = 0; (i < lods.size()) && (i < copies.size()); ++i) {
            lod.setString(std::size_t(copies[i]), lods[i]);
        }
    }

    return std::make_shared<GeoUsdConvert>(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
}

const SceneDrawBoxes::Unit*
unitAt(const std::vector<SceneDrawBoxes::Unit>& units,
       const char* path)
{
    for (const SceneDrawBoxes::Unit& unit : units) {
        if (unit.path == SdfPath(path)) {
            return &unit;
        }
    }

    return nullptr;
}
} // anon namespace

TEST(SceneDrawBoxes, ANativeInstancerIsOneUnitCarryingEachCopyWithItsBoundsAndFaces)
{
    const std::shared_ptr<GeoUsdConvert> convert = packedCopiesConvert();
    std::vector<SceneDrawBoxes::Unit> units;

    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), std::function<bool()>(), &units));
    EXPECT_EQ(units.size(), 1u);
    const SceneDrawBoxes::Unit* unit = unitAt(units, "/Native/geo/instancer_0");
    ASSERT_NE(unit, nullptr);
    ASSERT_NE(unit->instances, nullptr);
    const SceneDrawBoxes::Instances& instances = *unit->instances;
    ASSERT_EQ(instances.size(), 4u);
    ASSERT_EQ(instances.prototypes.size(), 1u);
    EXPECT_EQ(instances.prototypes[0].path, SdfPath("/Native/geo/instancer_0/Prototypes/proto_0"));
    EXPECT_EQ(instances.prototypes[0].faces, 1u);
    EXPECT_TRUE(instances.prototypes[0].bounded);
    EXPECT_EQ(instances.prototypes[0].min, GfVec3f(0, 0, 0));
    EXPECT_EQ(instances.prototypes[0].max, GfVec3f(1, 1, 0));
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_TRUE(instances.draws(i));
        EXPECT_EQ(instances.protoIndices[i], 0);
        const GfVec3d at = instances.instanceTransform(i).ExtractTranslation();
        EXPECT_NEAR(at[0], 2. * double(i), 1e-6);
        EXPECT_NEAR(at[1], 0., 1e-6);
        EXPECT_NEAR(at[2], 0., 1e-6);
    }
    EXPECT_EQ(unit->faces, 4u);
    EXPECT_FALSE(unit->mesh);
    EXPECT_TRUE(unit->bounded);
    EXPECT_NEAR(unit->min[0], 0.f, 1e-5f);
    EXPECT_NEAR(unit->min[1], 0.f, 1e-5f);
    EXPECT_NEAR(unit->max[0], 7.f, 1e-5f);
    EXPECT_NEAR(unit->max[1], 1.f, 1e-5f);

    EXPECT_FALSE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), []() { return true; }, &units));
}

TEST(SceneDrawBoxes, ANativeInstancerCountsEachCopyAtTheViewportLodItIsServedAt)
{
    const std::shared_ptr<GeoUsdConvert> convert = packedCopiesConvert({ "full", "hidden", "box", "points" });
    std::vector<SceneDrawBoxes::Unit> units;

    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), std::function<bool()>(), &units));
    const SceneDrawBoxes::Unit* unit = unitAt(units, "/Native/geo/instancer_0");
    ASSERT_NE(unit, nullptr);
    ASSERT_NE(unit->instances, nullptr);
    const SceneDrawBoxes::Instances& instances = *unit->instances;
    ASSERT_EQ(instances.size(), 4u);
    EXPECT_TRUE(instances.draws(0));
    EXPECT_FALSE(instances.draws(1));
    EXPECT_TRUE(instances.draws(2));
    EXPECT_TRUE(instances.draws(3));
    ASSERT_EQ(instances.prototypes.size(), 3u);
    const SdfPath root("/Native/geo/instancer_0/Prototypes/proto_0");
    EXPECT_EQ(instances.protoIndices[0], 0);
    const SceneViewBudget::Prototype& box = instances.prototypes[std::size_t(instances.protoIndices[2])];
    const SceneViewBudget::Prototype& points = instances.prototypes[std::size_t(instances.protoIndices[3])];
    EXPECT_EQ(instances.prototypes[0].faces, 1u);
    EXPECT_EQ(box.faces, 12u);
    EXPECT_EQ(points.faces, 4u);
    for (const SceneViewBudget::Prototype& prototype : instances.prototypes) {
        EXPECT_EQ(prototype.path, root);
        EXPECT_TRUE(prototype.bounded);
        EXPECT_EQ(prototype.max, GfVec3f(1, 1, 0));
    }
    EXPECT_EQ(unit->faces, 1u + 12u + 4u);
    EXPECT_NEAR(unit->max[0], 7.f, 1e-5f);

    SceneViewBudget::Camera camera;
    camera.eye = GfVec3d(-10, 0, 0);
    camera.valid = true;
    SceneViewBudget::Settings settings;
    settings.countWholeScene = true;
    const SceneViewBudget::Result result = SceneViewBudget::solve(units, camera, settings, SceneViewBudget::Result());
    EXPECT_EQ(result.counted, 1u + 12u + 4u);
}

TEST(SceneDrawBoxes, ABudgetBelowANativeInstancersFacesKeepsTheNearCopiesAndMasksTheRestInTheServedInstancer)
{
    const std::shared_ptr<GeoUsdConvert> convert = packedCopiesConvert();
    std::vector<SceneDrawBoxes::Unit> units;
    ASSERT_TRUE(SceneDrawBoxes::nativeUnits(*convert, SdfPath("/Native"), SceneDrawFilter::Rules(), std::function<bool()>(), &units));

    SceneViewBudget::Camera camera;
    camera.eye = GfVec3d(-10, 0, 0);
    camera.valid = true;
    SceneViewBudget::Settings settings;
    settings.countWholeScene = true;
    settings.limit = 2;
    const SceneViewBudget::Result result = SceneViewBudget::solve(units, camera, settings, SceneViewBudget::Result());
    EXPECT_EQ(result.counted, 4u);
    EXPECT_EQ(result.drawn, 2u);
    EXPECT_TRUE(result.aloneOverLimit.IsEmpty());
    const SdfPath instancer("/Native/geo/instancer_0");
    EXPECT_FALSE(result.isInstanceDemoted(instancer, 0));
    EXPECT_FALSE(result.isInstanceDemoted(instancer, 1));
    EXPECT_TRUE(result.isInstanceDemoted(instancer, 2));
    EXPECT_TRUE(result.isInstanceDemoted(instancer, 3));

    const SceneDrawFilter::Budget budget = SceneDrawFilter::budgetFrom(result, units);
    ASSERT_EQ(budget.instances.count(instancer), 1u);
    EXPECT_EQ(budget.instances.at(instancer), (std::vector<bool> { false, false, true, true }));

    const GeoSceneIndexRefPtr served = GeoSceneIndex::New(SdfPath("/Native"));
    served->update(convert);
    const TfRefPtr<SceneDrawFilter> filter = SceneDrawFilter::New(served);
    filter->setBudgetBound(true);
    filter->applyBudget(budget);

    const HdSceneIndexPrim prim = filter->GetPrim(instancer);
    EXPECT_EQ(prim.primType, HdPrimTypeTokens->instancer);
    const HdBoolArrayDataSourceHandle mask = HdInstancerTopologySchema::GetFromParent(prim.dataSource).GetMask();
    ASSERT_TRUE(mask != nullptr);
    const VtArray<bool> values = mask->GetTypedValue(0.f);
    EXPECT_EQ(std::vector<bool>(values.cbegin(), values.cend()), (std::vector<bool> { true, true, false, false }));
    EXPECT_EQ(filter->getBudgetMaskedInstanceCount(), 2u);

    filter->clearBudget();
    const HdBoolArrayDataSourceHandle cleared = HdInstancerTopologySchema::GetFromParent(filter->GetPrim(instancer).dataSource).GetMask();
    EXPECT_TRUE(cleared == nullptr);
}

TEST(SceneDrawBoxes, TheUnitsCountTheNativeGeometryAfterTheStage)
{
    const UsdStageRefPtr stage = openCountScene();
    const std::shared_ptr<const GeoUsdConvert> convert = nativeConvert();
    const std::unique_ptr<SceneDrawBoxes> boxes(new SceneDrawBoxes(
        [stage](const SceneDrawBoxes::StageRead& read) { read(stage, 0, 0); },
        std::function<bool()>(),
        std::function<void()>(),
        SceneDrawBoxes::RowLister(),
        [convert]() {
            SceneDrawBoxes::NativeGeometry native;
            native.convert = convert;
            native.prefix = SdfPath::AbsoluteRootPath();

            return native;
        }));

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    EXPECT_EQ(units->nativeCount, 2u);
    ASSERT_GE(units->units.size(), 2u);
    EXPECT_NE(unitOf(units, "/World/Cube"), nullptr);
    const SceneDrawBoxes::Unit* mesh = unitOf(units, "/geo/a");
    ASSERT_NE(mesh, nullptr);
    EXPECT_EQ(mesh->faces, 2u);
    EXPECT_NE(unitOf(units, "/geo/b"), nullptr);
    EXPECT_EQ(units->units[units->units.size() - 2].path.GetParentPath(), SdfPath("/geo"));
    EXPECT_EQ(units->units.back().path.GetParentPath(), SdfPath("/geo"));
}

TEST(SceneDrawBoxes, TheUnitsCountTheNativeGeometryWithoutAStage)
{
    const std::shared_ptr<const GeoUsdConvert> convert = nativeConvert();
    const std::unique_ptr<SceneDrawBoxes> boxes(new SceneDrawBoxes(
        [](const SceneDrawBoxes::StageRead& read) { read(UsdStageRefPtr(), 0, 0); },
        std::function<bool()>(),
        std::function<void()>(),
        SceneDrawBoxes::RowLister(),
        [convert]() {
            SceneDrawBoxes::NativeGeometry native;
            native.convert = convert;
            native.prefix = SdfPath::AbsoluteRootPath();

            return native;
        }));

    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);
    EXPECT_EQ(units->nativeCount, 2u);
    EXPECT_EQ(units->units.size(), 2u);
    EXPECT_NE(unitOf(units, "/geo/a"), nullptr);
    EXPECT_NE(unitOf(units, "/geo/b"), nullptr);
}

namespace {
// count instancers of perInstancer instances, from just in front of the eye out past where an
// instance is too small to draw apart, each with two prototypes.
std::vector<SceneDrawBoxes::Unit>
budgetCrowd(int count,
            int perInstancer)
{
    std::vector<SceneDrawBoxes::Unit> units;
    for (int at = 0; at < count; ++at) {
        std::shared_ptr<SceneDrawBoxes::Instances> instances = std::make_shared<SceneDrawBoxes::Instances>();
        for (int kind = 0; kind < 2; ++kind) {
            SceneDrawBoxes::Prototype prototype;
            prototype.path = SdfPath("/World/I" + std::to_string(at) + "/Prototypes/P" + std::to_string(kind));
            prototype.min = GfVec3f(-0.1f);
            prototype.max = GfVec3f(0.1f);
            prototype.bounded = (kind == 0);
            prototype.faces = 6;
            instances->prototypes.push_back(prototype);
        }
        const float depth = 95.f * float(at) / float(count);
        for (int index = 0; index < perInstancer; ++index) {
            instances->protoIndices.push_back(index % 3 == 0 ? 1 : 0);
            instances->positions.push_back(GfVec3f(float(index % 40) * 0.3f - 6.f, float(index / 40 % 20) * 0.3f - 3.f, -depth));
        }
        SceneDrawBoxes::Unit unit;
        unit.path = SdfPath("/World/I" + std::to_string(at));
        unit.bounded = true;
        unit.faces = 6 * U64(perInstancer);
        unit.instances = instances;
        units.push_back(unit);
        if (at % 7 == 0) {
            SceneDrawBoxes::Unit gprim;
            gprim.path = SdfPath("/World/G" + std::to_string(at));
            gprim.min = GfVec3f(0.f, 0.f, -depth);
            gprim.max = GfVec3f(1.f, 1.f, 1.f - depth);
            gprim.bounded = true;
            gprim.faces = 12;
            gprim.mesh = true;
            units.push_back(gprim);
        }
    }

    return units;
}

// Every instance and gprim demoted.
SceneViewBudget::Result
allDemoted(const std::vector<SceneDrawBoxes::Unit>& units)
{
    SceneViewBudget::Result result;
    result.valid = true;
    for (const SceneDrawBoxes::Unit& unit : units) {
        if (!unit.instances) {
            result.demoted.insert(unit.path);
            continue;
        }
        SceneViewBudget::InstancerResult& record = result.instancers[unit.path];
        record.demoted.assign(unit.instances->size(), true);
        record.demotedCount = unit.instances->size();
    }

    return result;
}

void
expectSameBoxes(const SceneDrawBoxes::BudgetBoxSet& a,
                const SceneDrawBoxes::BudgetBoxSet& b,
                const std::string& build)
{
    EXPECT_EQ(a.instanceCount, b.instanceCount) << build;
    ASSERT_EQ(a.boxes.size(), b.boxes.size()) << build;
    for (std::size_t at = 0; at < a.boxes.size(); ++at) {
        EXPECT_EQ(a.boxes[at].path, b.boxes[at].path) << build;
        EXPECT_EQ(a.boxes[at].min, b.boxes[at].min) << build;
        EXPECT_EQ(a.boxes[at].max, b.boxes[at].max) << build;
        EXPECT_EQ(a.boxes[at].kind, b.boxes[at].kind) << build;
    }
    ASSERT_EQ(a.groups.size(), b.groups.size()) << build;
    for (std::size_t at = 0; at < a.groups.size(); ++at) {
        EXPECT_EQ(a.groups[at].instancer, b.groups[at].instancer) << build;
        EXPECT_EQ(a.groups[at].prototype, b.groups[at].prototype) << build;
        EXPECT_EQ(a.groups[at].indices, b.groups[at].indices) << build << " group " << at;
    }
    ASSERT_EQ(a.clusters.size(), b.clusters.size()) << build;
    for (std::size_t at = 0; at < a.clusters.size(); ++at) {
        EXPECT_EQ(a.clusters[at].instancer, b.clusters[at].instancer) << build;
        EXPECT_EQ(a.clusters[at].prototype, b.clusters[at].prototype) << build;
        EXPECT_EQ(a.clusters[at].instance, b.clusters[at].instance) << build;
        EXPECT_EQ(a.clusters[at].count, b.clusters[at].count) << build;
        EXPECT_EQ(a.clusters[at].row, b.clusters[at].row) << build;
    }
    ASSERT_EQ(a.ranges.size(), b.ranges.size()) << build;
    for (std::size_t at = 0; at < a.ranges.size(); ++at) {
        EXPECT_EQ(a.ranges[at].kind, b.ranges[at].kind) << build;
        EXPECT_EQ(a.ranges[at].first, b.ranges[at].first) << build;
        EXPECT_EQ(a.ranges[at].count, b.ranges[at].count) << build;
        EXPECT_EQ(a.ranges[at].min, b.ranges[at].min) << build;
        EXPECT_EQ(a.ranges[at].max, b.ranges[at].max) << build;
        EXPECT_EQ(a.ranges[at].bounded, b.ranges[at].bounded) << build;
        EXPECT_EQ(a.ranges[at].at, b.ranges[at].at) << build;
    }
    EXPECT_TRUE(a.rows == b.rows) << build;
}
} // anon namespace

TEST(SceneDrawBoxes, BudgetBoxesFromTheCacheAreThoseOfAFullBuildOverASequenceOfStops)
{
    std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(30, 800);
    SceneViewBudget::Settings settings;
    settings.limit = 40000;
    settings.cullDistance = 90.;
    settings.fractionDistance = 30.;
    settings.fractionPercent = 50.;
    SceneDrawBoxes::Camera moved = budgetCamera();
    GfFrustum frustum;
    frustum.SetPosition(GfVec3d(1, 0.5, 12));
    frustum.SetPerspective(60., 1., 1., 100.);
    moved.eye = GfVec3d(1, 0.5, 12);
    moved.viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    const std::vector<SceneDrawBoxes::Camera> cameras { budgetCamera(), budgetCamera(), budgetCamera(), moved, moved, budgetCamera() };
    const auto never = []() { return false; };
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet last;
    SceneViewBudget::Result solved;
    bool clustered = false;
    for (std::size_t stop = 0; stop < cameras.size(); ++stop) {
        if (stop == 2) {
            units[4] = budgetCrowd(30, 500)[4];
        }
        solved = SceneViewBudget::solve(units, cameras[stop], settings, solved);
        ASSERT_TRUE(solved.valid);
        SceneDrawBoxes::BudgetBoxSet full;
        ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(solved, units, cameras[stop], never, &full));
        SceneDrawBoxes::BudgetBoxSet next;
        ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(solved, units, cameras[stop], never, &next, &cache, &last));
        expectSameBoxes(full, next, "stop " + std::to_string(stop));
        EXPECT_FALSE(next.groups.empty()) << stop;
        clustered = clustered || !next.clusters.empty();
        if (stop == 1) {
            EXPECT_EQ(cache.evaluated(), 0u);
        }
        last = std::move(next);
    }
    EXPECT_TRUE(clustered);
}

TEST(SceneDrawBoxes, ABuildWithOnePercentOfTheInstancesChangedPlacesOnlyThose)
{
    std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(100, 1000);
    const auto never = []() { return false; };
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet first;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(allDemoted(units), units, budgetCamera(), never, &first, &cache, nullptr));
    EXPECT_EQ(cache.evaluated(), 100000u);
    EXPECT_EQ(cache.reused(), 0u);
    EXPECT_EQ(first.instanceCount, 100000u);

    units[37] = budgetCrowd(100, 1000)[37];
    const SceneViewBudget::Result result = allDemoted(units);
    SceneDrawBoxes::BudgetBoxSet second;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), never, &second, &cache, &first));
    EXPECT_EQ(cache.evaluated(), 1000u);
    EXPECT_EQ(cache.reused(), 99000u);
    SceneDrawBoxes::BudgetBoxSet full;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), never, &full));
    expectSameBoxes(full, second, "second");

    // Against a set the cache was not made for, everything is placed again.
    SceneDrawBoxes::BudgetBoxSet third;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), never, &third, &cache, &first));
    EXPECT_EQ(cache.evaluated(), 100000u);
    expectSameBoxes(full, third, "third");
}

TEST(SceneDrawBoxes, TheRowsOfReusedInstancersAreCopiesOfThePreviousSetsRows)
{
    std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(100, 1000);
    const auto never = []() { return false; };
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet first;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(allDemoted(units), units, budgetCamera(), never, &first, &cache, nullptr));
    EXPECT_TRUE(first.rowCopies.empty());
    EXPECT_EQ(first.copiedFrom, 0u);

    units[37] = budgetCrowd(100, 1000)[37];
    SceneDrawBoxes::BudgetBoxSet second;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(allDemoted(units), units, budgetCamera(), never, &second, &cache, &first));
    EXPECT_EQ(second.copiedFrom, first.build);
    ASSERT_FALSE(second.rowCopies.empty());
    const std::size_t rowFloats = 12;
    const std::size_t firstRows = first.rows.size() / rowFloats;
    const std::size_t secondRows = second.rows.size() / rowFloats;
    std::size_t copied = 0;
    std::size_t lastEnd = 0;
    for (const SceneDrawBoxes::BudgetBoxRowCopy& copy : second.rowCopies) {
        EXPECT_GE(copy.to, lastEnd);
        ASSERT_LE(copy.from + copy.count, firstRows);
        ASSERT_LE(copy.to + copy.count, secondRows);
        EXPECT_TRUE(std::equal(first.rows.begin() + copy.from * rowFloats, first.rows.begin() + (copy.from + copy.count) * rowFloats,
                               second.rows.begin() + copy.to * rowFloats));
        lastEnd = copy.to + copy.count;
        copied += copy.count;
    }
    // Every group row but those of the one instancer changed is a copy.
    std::size_t reusedGroupRows = 0;
    for (const SceneDrawBoxes::BudgetBoxRange& range : second.ranges) {
        if ((range.kind == SceneDrawBoxes::eBudgetBoxRangeGroup) && (second.groups[range.at].instancer != units[37].path)) {
            reusedGroupRows += range.count;
        }
    }
    EXPECT_GT(reusedGroupRows, 0u);
    EXPECT_GE(copied, reusedGroupRows);
    // The instancer placed again has the same instances, so its rows have twins too.
    EXPECT_EQ(copied, secondRows);
    // Reused instancers next to one another in both sets take one copy between them.
    EXPECT_LE(second.rowCopies.size(), 2u);
}

TEST(SceneDrawBoxes, AStaleBuildStopsAndLeavesTheCacheToTheSetItWasMadeFor)
{
    const std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(20, 1000);
    const SceneViewBudget::Result result = allDemoted(units);
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet first;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), []() { return false; }, &first, &cache, nullptr));
    std::atomic<int> asked { 0 };
    SceneDrawBoxes::BudgetBoxSet stale;
    EXPECT_FALSE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), [&asked]() { return ++asked > 2; }, &stale, &cache, &first));

    SceneDrawBoxes::BudgetBoxSet next;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCamera(), []() { return false; }, &next, &cache, &first));
    expectSameBoxes(first, next, "after a stale build");
    EXPECT_GT(cache.reused(), 0u);
}

namespace {
SceneDrawBoxes::Camera
budgetCameraAt(const GfVec3d& eye)
{
    GfFrustum frustum;
    frustum.SetPosition(eye);
    frustum.SetPerspective(60., 1., 1., 200.);
    SceneDrawBoxes::Camera camera;
    camera.eye = eye;
    camera.viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    camera.valid = true;

    return camera;
}
} // anon namespace

TEST(SceneDrawBoxes, AMovedCameraReusesTheInstancersItClustersAlikeAndMatchesAFullBuild)
{
    const std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(30, 800);
    const SceneViewBudget::Result result = allDemoted(units);
    const auto never = []() { return false; };
    const std::size_t instancers = 30;
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet first;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, budgetCameraAt(GfVec3d(0, 0, 10)), never, &first, &cache, nullptr));
    EXPECT_EQ(cache.unitsEvaluated(), instancers);
    EXPECT_EQ(cache.unitsReused(), 0u);
    EXPECT_FALSE(first.clusters.empty());

    // A small move leaves each prototype of the farther instancers clustered as it was, the bounded
    // ones apart and the unbounded ones at one level; the nearest spans two levels and is placed again.
    const SceneDrawBoxes::Camera nudged = budgetCameraAt(GfVec3d(0.05, 0, 10));
    SceneDrawBoxes::BudgetBoxSet second;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, nudged, never, &second, &cache, &first));
    EXPECT_EQ(cache.unitsEvaluated() + cache.unitsReused(), instancers);
    EXPECT_GT(cache.unitsReused(), 0u);
    EXPECT_GT(cache.unitsEvaluated(), 0u);
    SceneDrawBoxes::BudgetBoxSet full;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, nudged, never, &full));
    expectSameBoxes(full, second, "nudged");

    // Twice as far, the far instancers' cells are a level up and are placed again.
    const SceneDrawBoxes::Camera away = budgetCameraAt(GfVec3d(0, 0, 100));
    SceneDrawBoxes::BudgetBoxSet third;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, away, never, &third, &cache, &second));
    EXPECT_GT(cache.unitsEvaluated(), 0u);
    EXPECT_EQ(cache.unitsEvaluated() + cache.unitsReused(), instancers);
    SceneDrawBoxes::BudgetBoxSet fullAway;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, away, never, &fullAway));
    expectSameBoxes(fullAway, third, "away");
}

namespace {
typedef std::array<std::uint32_t, 12> BudgetRowBits;

BudgetRowBits
budgetRowBits(const std::vector<float>& rows,
              std::size_t row)
{
    BudgetRowBits bits;
    std::memcpy(bits.data(), rows.data() + row * 12, sizeof(bits));

    return bits;
}

// Fills a buffer as the viewport's upload does, set's row copies taken from drawn's rows and the
// rest from set's, and checks it ends up as set's rows: the rows uploaded.
std::size_t
uploadAsTheViewportDoes(const SceneDrawBoxes::BudgetBoxSet& set,
                        const SceneDrawBoxes::BudgetBoxSet& drawn,
                        const std::string& stop)
{
    const std::size_t rowFloats = 12;
    const std::size_t rows = set.rows.size() / rowFloats;
    std::vector<float> buffer(set.rows.size(), -1.f);
    const bool copies = SceneDrawBoxes::rowCopiesFrom(set, &drawn);
    if (copies) {
        for (const SceneDrawBoxes::BudgetBoxRowCopy& copy : set.rowCopies) {
            std::copy(drawn.rows.begin() + copy.from * rowFloats, drawn.rows.begin() + (copy.from + copy.count) * rowFloats,
                      buffer.begin() + copy.to * rowFloats);
        }
    }
    const std::vector<SceneDrawBoxes::BudgetBoxRowCopy> none;
    std::size_t uploaded = 0;
    std::size_t row = 0;
    for (;;) {
        std::size_t first = 0, end = 0;
        SceneDrawBoxes::nextRowsToUpload(copies ? set.rowCopies : none, row, rows, &first, &end);
        if (first >= rows) {
            break;
        }
        EXPECT_GT(end, first) << stop;
        if (end <= first) {
            break;
        }
        std::copy(set.rows.begin() + first * rowFloats, set.rows.begin() + end * rowFloats, buffer.begin() + first * rowFloats);
        uploaded += end - first;
        row = end;
    }
    EXPECT_TRUE(buffer == set.rows) << stop;

    return uploaded;
}

// The rows of set with no twin, bit for bit, among drawn's.
std::size_t
rowsWithoutTwins(const SceneDrawBoxes::BudgetBoxSet& set,
                 const SceneDrawBoxes::BudgetBoxSet& drawn)
{
    std::set<BudgetRowBits> known;
    for (std::size_t row = 0; row < drawn.rows.size() / 12; ++row) {
        known.insert(budgetRowBits(drawn.rows, row));
    }
    std::size_t without = 0;
    for (std::size_t row = 0; row < set.rows.size() / 12; ++row) {
        without += known.count(budgetRowBits(set.rows, row)) ? 0 : 1;
    }

    return without;
}

std::size_t
clusterRows(const SceneDrawBoxes::BudgetBoxSet& set)
{
    std::size_t rows = 0;
    for (const SceneDrawBoxes::BudgetBoxRange& range : set.ranges) {
        rows += (range.kind == SceneDrawBoxes::eBudgetBoxRangeClusters) ? range.count : 0;
    }

    return rows;
}
} // anon namespace

// Each stop builds against the set of the stop before it with the one cache, as the worker does,
// and uploads against the set drawn, as the viewport does.
TEST(SceneDrawBoxes, AStopUploadsOnlyTheRowsWithoutATwinInTheDrawnSetClustersIncluded)
{
    std::vector<SceneDrawBoxes::Unit> units = budgetCrowd(30, 800);
    const auto never = []() { return false; };
    SceneDrawBoxes::BudgetBoxCache cache;
    SceneDrawBoxes::BudgetBoxSet drawn;
    ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(allDemoted(units), units, budgetCameraAt(GfVec3d(0, 0, 10)), never, &drawn, &cache, nullptr));
    ASSERT_GT(clusterRows(drawn), 0u);
    EXPECT_TRUE(drawn.rowCopies.empty());
    EXPECT_EQ(uploadAsTheViewportDoes(drawn, SceneDrawBoxes::BudgetBoxSet(), "first"), drawn.rows.size() / 12);

    struct Stop {
        GfVec3d eye;
        int changed;
    };
    const std::vector<Stop> stops { { GfVec3d(0.05, 0, 10), -1 }, { GfVec3d(0.05, 0, 10), 3 }, { GfVec3d(0.05, 0, 10), -1 }, { GfVec3d(0.1, 0, 10), -1 } };
    for (std::size_t at = 0; at < stops.size(); ++at) {
        const std::string name = "stop " + std::to_string(at + 1);
        if (stops[at].changed >= 0) {
            // A depth no other instancer of the crowd has (20 would land on one), so that none of its rows has a twin.
            units[stops[at].changed] = budgetCrowd(23, 800)[stops[at].changed];
        }
        const SceneViewBudget::Result result = allDemoted(units);
        const SceneDrawBoxes::Camera camera = budgetCameraAt(stops[at].eye);
        SceneDrawBoxes::BudgetBoxSet next;
        ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, camera, never, &next, &cache, &drawn));
        SceneDrawBoxes::BudgetBoxSet full;
        ASSERT_TRUE(SceneDrawBoxes::buildBudgetBoxes(result, units, camera, never, &full));
        expectSameBoxes(full, next, name);
        ASSERT_GT(clusterRows(next), 0u) << name;
        EXPECT_EQ(next.copiedFrom, drawn.build) << name;
        EXPECT_TRUE(SceneDrawBoxes::rowCopiesFrom(next, &drawn)) << name;
        // A set other than the one drawn is no source.
        EXPECT_FALSE(SceneDrawBoxes::rowCopiesFrom(next, &full)) << name;
        const std::size_t total = next.rows.size() / 12;
        const std::size_t uploaded = uploadAsTheViewportDoes(next, drawn, name);
        EXPECT_EQ(uploaded, rowsWithoutTwins(next, drawn)) << name;
        EXPECT_LT(uploaded, total) << name;
        if (at == 0) {
            EXPECT_GT(cache.unitsReused(), 0u) << name;
        }
        if (at == 1) {
            EXPECT_NE(next.rows, drawn.rows) << name;
            EXPECT_GT(uploaded, 0u) << name;
        }
        if (at == 2) {
            // Nothing changed since the set drawn.
            EXPECT_EQ(uploaded, 0u) << name;
        }
        std::size_t clusterCopied = 0;
        for (const SceneDrawBoxes::BudgetBoxRange& range : next.ranges) {
            if (range.kind != SceneDrawBoxes::eBudgetBoxRangeClusters) {
                continue;
            }
            for (const SceneDrawBoxes::BudgetBoxRowCopy& copy : next.rowCopies) {
                const std::size_t low = (std::max)(copy.to, range.first);
                const std::size_t high = (std::min)(copy.to + copy.count, range.first + range.count);
                clusterCopied += (high > low) ? high - low : 0;
            }
        }
        EXPECT_GT(clusterCopied, 0u) << name;
        drawn = std::move(next);
    }
}

namespace {
// A box from min to min + size, as BudgetBoxSet::rows has it.
std::vector<float>
budgetRow(const GfVec3f& min,
          float size)
{
    return { size, 0.f, 0.f, 0.f, size, 0.f, 0.f, 0.f, size, min[0], min[1], min[2] };
}

SceneDrawBoxes::BudgetRowShowEnum
rowShow(const std::vector<float>& row,
        bool asMarker = false)
{
    return SceneDrawBoxes::budgetRowShow(row.data(), viewProjection(), 100, 100, 6., asMarker);
}
} // anon namespace

TEST(SceneDrawBoxes, ABudgetRowOutOfTheViewIsNotDrawnAndOneUnderAPixelOrTwoIsADot)
{
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(-1.f), 2.f)), SceneDrawBoxes::eBudgetRowWhole);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(100.f, 0.f, 0.f), 1.f)), SceneDrawBoxes::eBudgetRowOffView);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f, -100.f, 0.f), 1.f)), SceneDrawBoxes::eBudgetRowOffView);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f, 0.f, 20.f), 1.f)), SceneDrawBoxes::eBudgetRowOffView);
    // The view's right plane is at x = 5.77 at z = 0: a box across it is drawn.
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(5.5f, 0.f, -1.f), 2.f)), SceneDrawBoxes::eBudgetRowWhole);

    // At 10 from the eye, a pixel of the 100-pixel view is about 0.115 across.
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f), 0.1f)), SceneDrawBoxes::eBudgetRowDot);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f), 0.001f)), SceneDrawBoxes::eBudgetRowDot);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f), 0.2f)), SceneDrawBoxes::eBudgetRowWhole);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(0.f), 0.001f), true), SceneDrawBoxes::eBudgetRowWhole);
    EXPECT_EQ(rowShow(budgetRow(GfVec3f(100.f, 0.f, 0.f), 0.001f)), SceneDrawBoxes::eBudgetRowOffView);

    // A marker's arms reach 6 pixels, about 0.69 at z = 0, past the right plane.
    const std::vector<float> nearEdge { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 6.f, 0.f, 0.f };
    const std::vector<float> beyond { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 8.f, 0.f, 0.f };
    EXPECT_EQ(rowShow(nearEdge), SceneDrawBoxes::eBudgetRowWhole);
    EXPECT_EQ(rowShow(beyond), SceneDrawBoxes::eBudgetRowOffView);
}

TEST(SceneDrawBoxes, ARequestedBudgetIsSolvedOffTheCallingThreadAndOnlyTheLatestIsPublished)
{
    const UsdStageRefPtr stage = openCountScene();
    const UsdGeomPointInstancer instancer(stage->GetPrimAtPath(SdfPath("/World/Instancer")));
    ASSERT_TRUE(bool(instancer));
    const int count = 100000;
    VtIntArray protoIndices(count, 0);
    VtVec3fArray positions(count);
    for (int index = 0; index < count; ++index) {
        positions[index] = GfVec3f(float(index % 300) * 0.1f - 15.f, float(index / 300 % 300) * 0.1f - 15.f, -float(index / 90000) * 5.f);
    }
    instancer.GetProtoIndicesAttr().Set(protoIndices);
    instancer.GetPositionsAttr().Set(positions);
    std::mutex publishedMutex;
    std::condition_variable publishedChanged;
    std::vector<U64> published;
    std::vector<std::thread::id> publishers;
    SceneDrawBoxes* self = nullptr;
    const std::unique_ptr<SceneDrawBoxes> boxes(new SceneDrawBoxes(
        [stage](const SceneDrawBoxes::StageRead& read) { read(stage, 0, 0); },
        std::function<bool()>(),
        [&]() {
            const SceneDrawBoxes::BudgetPtr budget = self->getBudget();
            {
                std::lock_guard<std::mutex> lock(publishedMutex);
                publishers.push_back(std::this_thread::get_id());
                // Units and lists publish too, with the budget unchanged.
                if (budget && (published.empty() || (published.back() != budget->serial))) {
                    published.push_back(budget->serial);
                }
            }
            publishedChanged.notify_all();
        }));
    self = boxes.get();
    boxes->setCounting(true);
    latestUnits(*boxes);
    SceneViewBudget::Settings settings;
    settings.limit = 100000;
    settings.countWholeScene = true;

    const U64 first = boxes->requestBudget(budgetCamera(), settings);
    ASSERT_TRUE(boxes->waitForBudget(first, kWait));
    ASSERT_GT(boxes->getBudget()->result.demotedCount, 0u);

    // Each request moves the camera, superseding the one before it.
    const int requests = 20;
    U64 serial = 0;
    for (int at = 0; at < requests; ++at) {
        SceneDrawBoxes::Camera camera = budgetCamera();
        GfFrustum frustum;
        frustum.SetPosition(GfVec3d(0.01 * at, 0, 10));
        frustum.SetPerspective(60., 1., 1., 100.);
        camera.eye = frustum.GetPosition();
        camera.viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
        serial = boxes->requestBudget(camera, settings);
        EXPECT_NE(boxes->getBudget(), nullptr);
    }
    ASSERT_TRUE(boxes->waitForBudget(serial, kWait));
    EXPECT_EQ(boxes->getBudget()->serial, serial);
    // The callback runs after the budget becomes visible to waitForBudget, so wait for it as well.
    std::unique_lock<std::mutex> lock(publishedMutex);
    ASSERT_TRUE(publishedChanged.wait_for(lock, kWait, [&]() { return !published.empty() && (published.back() >= serial); }));
    EXPECT_EQ(published.back(), serial);
    EXPECT_LT(published.size(), std::size_t(requests) + 1u);
    // Every solve publishes from the thread that ran it.
    ASSERT_FALSE(publishers.empty());
    for (const std::thread::id& publisher : publishers) {
        EXPECT_NE(publisher, std::this_thread::get_id());
    }
    for (std::size_t at = 1; at < published.size(); ++at) {
        EXPECT_LT(published[at - 1], published[at]);
    }
}

namespace {
// A mesh of faces triangles spanning size either side of its origin in X and Y, with purpose
// authored unless it is empty.
std::string
purposeMesh(const std::string& name,
            const std::string& purpose,
            int faces,
            float size)
{
    std::string counts;
    std::string indices;

    for (int face = 0; face < faces; ++face) {
        counts += (face ? ", 3" : "3");
        indices += (face ? ", 0, 1, 2" : "0, 1, 2");
    }
    const std::string s = std::to_string(size);
    std::string text = "def Mesh \"" + name + "\"\n{\n";
    if (!purpose.empty()) {
        text += "    uniform token purpose = \"" + purpose + "\"\n";
    }
    text += "    int[] faceVertexCounts = [" + counts + "]\n";
    text += "    int[] faceVertexIndices = [" + indices + "]\n";
    text += "    point3f[] points = [(-" + s + ", -" + s + ", 0), (" + s + ", -" + s + ", 0), (0, " + s + ", 0)]\n";
    text += "    float3[] extent = [(-" + s + ", -" + s + ", 0), (" + s + ", " + s + ", 0)]\n";
    text += "}\n";

    return text;
}

UsdStageRefPtr
openText(const std::string& text)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

    EXPECT_TRUE(layer->ImportFromString(text));

    return UsdStage::Open(layer);
}

// One mesh of each purpose under /World, each with its own face count, and under a render group
// one mesh inheriting render and one authoring default.
UsdStageRefPtr
openPurposeScene()
{
    return openText("#usda 1.0\ndef Xform \"World\"\n{\n"
                    + purposeMesh("Geo", "", 1, 1.f)
                    + purposeMesh("Proxy", "proxy", 2, 1.f)
                    + purposeMesh("Render", "render", 3, 1.f)
                    + purposeMesh("Guide", "guide", 4, 1.f)
                    + "def Xform \"RenderGroup\"\n{\n    uniform token purpose = \"render\"\n"
                    + purposeMesh("Inherits", "", 5, 1.f)
                    + purposeMesh("OwnDefault", "default", 6, 1.f)
                    + "}\n}\n");
}

SceneDrawBoxes::Purposes
purposesOf(int bits)
{
    SceneDrawBoxes::Purposes purposes;

    purposes.proxy = (bits & 1) != 0;
    purposes.render = (bits & 2) != 0;
    purposes.guide = (bits & 4) != 0;

    return purposes;
}

void
expectUnitFaces(const SceneDrawBoxes::UnitsPtr& units,
                const std::string& path,
                bool shown,
                U64 faces)
{
    const SceneDrawBoxes::Unit* unit = unitOf(units, path);

    if (!shown) {
        EXPECT_EQ(unit, nullptr) << path;

        return;
    }
    ASSERT_NE(unit, nullptr) << path;
    EXPECT_EQ(unit->faces, faces) << path;
}

class SceneDrawBoxesPurposes
    : public ::testing::TestWithParam<int> {
};
} // anon namespace

TEST_P(SceneDrawBoxesPurposes, EachMeshIsAUnitOnlyWhileItsPurposeIsShown)
{
    const SceneDrawBoxes::Purposes purposes = purposesOf(GetParam());
    const UsdStageRefPtr stage = openPurposeScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setPurposes(purposes);
    boxes->setCounting(true);
    const SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    ASSERT_NE(units, nullptr);

    expectUnitFaces(units, "/World/Geo", true, 1u);
    expectUnitFaces(units, "/World/Proxy", purposes.proxy, 2u);
    expectUnitFaces(units, "/World/Render", purposes.render, 3u);
    expectUnitFaces(units, "/World/Guide", purposes.guide, 4u);
    expectUnitFaces(units, "/World/RenderGroup/Inherits", purposes.render, 5u);
    // Its own purpose wins over its parent's.
    expectUnitFaces(units, "/World/RenderGroup/OwnDefault", true, 6u);
}

INSTANTIATE_TEST_CASE_P(EveryToggle, SceneDrawBoxesPurposes, ::testing::Range(0, 8));

TEST(SceneDrawBoxes, AStandaloneRenderMeshIsAUnitOnlyWhileRenderIsShown)
{
    const UsdStageRefPtr stage = openPurposeScene();
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setCounting(true);
    SceneDrawBoxes::UnitsPtr units = latestUnits(*boxes);
    EXPECT_NE(unitOf(units, "/World/Render"), nullptr);

    const U64 content = boxes->getContentGeneration();
    SceneDrawBoxes::Purposes purposes;
    purposes.render = false;
    boxes->setPurposes(purposes);
    EXPECT_GT(boxes->getContentGeneration(), content);
    units = latestUnits(*boxes);
    EXPECT_EQ(unitOf(units, "/World/Render"), nullptr);
    EXPECT_EQ(unitOf(units, "/World/RenderGroup/Inherits"), nullptr);
    EXPECT_NE(unitOf(units, "/World/RenderGroup/OwnDefault"), nullptr);

    // The same purposes again change nothing.
    const U64 unchanged = boxes->getContentGeneration();
    boxes->setPurposes(purposes);
    EXPECT_EQ(boxes->getContentGeneration(), unchanged);

    purposes.render = true;
    boxes->setPurposes(purposes);
    units = latestUnits(*boxes);
    expectUnitFaces(units, "/World/Render", true, 3u);
}

// Two trees, each a render group of 10-face branches and 20-face leaves pointing at a 3-face proxy.
TEST(SceneDrawBoxes, AForestCountsItsProxyAndItsRenderGeometryWhileBothAreShown)
{
    const UsdStageRefPtr stage = openText(std::string("#usda 1.0\ndef Xform \"World\"\n{\n")
                                          + "def PointInstancer \"Forest\"\n{\n"
                                          + "    rel prototypes = [</World/Forest/Prototypes/Tree>]\n"
                                          + "    int[] protoIndices = [0, 0]\n"
                                          + "    point3f[] positions = [(0, 0, 0), (100, 0, 0)]\n"
                                          + "def Scope \"Prototypes\"\n{\ndef Xform \"Tree\"\n{\n"
                                          + "def Xform \"Render\"\n{\n    uniform token purpose = \"render\"\n"
                                          + "    rel proxyPrim = </World/Forest/Prototypes/Tree/Proxy>\n"
                                          + purposeMesh("Branches", "", 10, 1.f)
                                          + purposeMesh("Leaves", "", 20, 1.f)
                                          + "}\n"
                                          + purposeMesh("Proxy", "proxy", 3, 1.f)
                                          + "}\n}\n}\n}\n");
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    const struct {
        bool proxy;
        bool render;
        U64 perTree;
    } cases[] = {
        { true, true, 33u },
        { true, false, 3u },
        { false, true, 30u },
        { false, false, 0u },
    };
    boxes->setCounting(true);
    for (const auto& at : cases) {
        SceneDrawBoxes::Purposes purposes;
        purposes.proxy = at.proxy;
        purposes.render = at.render;
        boxes->setPurposes(purposes);
        const SceneDrawBoxes::Unit* forest = unitOf(latestUnits(*boxes), "/World/Forest");
        ASSERT_NE(forest, nullptr) << at.proxy << at.render;
        EXPECT_EQ(forest->faces, 2u * at.perTree) << at.proxy << at.render;
        ASSERT_NE(forest->instances, nullptr);
        ASSERT_EQ(forest->instances->prototypes.size(), 1u);
        EXPECT_EQ(forest->instances->prototypes[0].faces, at.perTree) << at.proxy << at.render;
    }
}

TEST(SceneDrawBoxes, ARenderMeshBiggerThanItsProxyWidensTheRowBoxOnlyWhileRenderIsShown)
{
    const UsdStageRefPtr stage = openText("#usda 1.0\ndef Xform \"Asset\"\n{\n"
                                          + purposeMesh("Proxy", "proxy", 1, 1.f)
                                          + purposeMesh("Render", "render", 1, 5.f)
                                          + "}\n");
    const std::unique_ptr<SceneDrawBoxes> boxes = boxesOver(stage);

    boxes->setRules(rules({ { "/Asset", SceneDrawFilter::eRuleHide } }));
    expectBox(latest(*boxes), "/Asset", GfVec3f(-5, -5, 0), GfVec3f(5, 5, 0));

    SceneDrawBoxes::Purposes purposes;
    purposes.render = false;
    boxes->setPurposes(purposes);
    expectBox(latest(*boxes), "/Asset", GfVec3f(-1, -1, 0), GfVec3f(1, 1, 0));

    purposes.render = true;
    boxes->setPurposes(purposes);
    expectBox(latest(*boxes), "/Asset", GfVec3f(-5, -5, 0), GfVec3f(5, 5, 0));
}
