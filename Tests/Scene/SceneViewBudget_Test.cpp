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
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneViewBudget.h"

#ifdef emit
#undef emit
#endif
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/rotation.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
using Budget = SceneViewBudget;

// From eye down -Z, 60 degrees across, out to 1000.
Budget::Camera
cameraAt(const GfVec3d& eye)
{
    GfFrustum frustum;

    frustum.SetPosition(eye);
    frustum.SetPerspective(60., 1., 0.1, 1000.);
    Budget::Camera camera;
    camera.eye = eye;
    camera.viewProjection = frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix();
    camera.valid = true;

    return camera;
}

// A 0.2-unit box centred on centre.
Budget::Unit
gprim(const std::string& path,
      const GfVec3f& centre,
      U64 faces,
      Budget::StateEnum state = Budget::eStateDrawn)
{
    Budget::Unit unit;

    unit.path = SdfPath(path);
    unit.min = centre - GfVec3f(0.1f);
    unit.max = centre + GfVec3f(0.1f);
    unit.bounded = true;
    unit.faces = faces;
    unit.state = state;
    unit.mesh = true;

    return unit;
}

// One prototype of protoFaces faces, a 0.2-unit box at its origin, at each position.
Budget::Unit
instancer(const std::string& path,
          const std::vector<GfVec3f>& positions,
          U64 protoFaces)
{
    std::shared_ptr<Budget::Instances> instances = std::make_shared<Budget::Instances>();
    Budget::Prototype prototype;

    prototype.min = GfVec3f(-0.1f);
    prototype.max = GfVec3f(0.1f);
    prototype.bounded = true;
    prototype.faces = protoFaces;
    instances->prototypes.push_back(prototype);
    for (const GfVec3f& position : positions) {
        instances->protoIndices.push_back(0);
        instances->positions.push_back(position);
    }
    Budget::Unit unit;
    unit.path = SdfPath(path);
    unit.bounded = true;
    unit.faces = protoFaces * positions.size();
    unit.instances = instances;
    if (!positions.empty()) {
        unit.min = positions.front();
        unit.max = positions.front();
        for (const GfVec3f& position : positions) {
            for (int axis = 0; axis < 3; ++axis) {
                unit.min[axis] = std::min(unit.min[axis], position[axis] - 0.1f);
                unit.max[axis] = std::max(unit.max[axis], position[axis] + 0.1f);
            }
        }
    }

    return unit;
}

Budget::Settings
limitOf(U64 limit)
{
    Budget::Settings settings;

    settings.limit = limit;

    return settings;
}

const GfVec3d kEye(0, 0, 10);
} // anon namespace

TEST(SceneViewBudget, AnInvalidCameraChangesNothing)
{
    const std::vector<Budget::Unit> units { gprim("/A", GfVec3f(0, 0, 0), 1000) };

    const Budget::Result result = Budget::solve(units, Budget::Camera(), limitOf(10), Budget::Result());
    EXPECT_FALSE(result.valid);
    EXPECT_TRUE(result.demoted.empty());
}

TEST(SceneViewBudget, TheFarthestUnitsAreDemotedFirstUntilTheCountFits)
{
    const std::vector<Budget::Unit> units {
        gprim("/Far", GfVec3f(0, 0, -30), 100),
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Farther", GfVec3f(0, 0, -20), 100),
        gprim("/Middle", GfVec3f(0, 0, -10), 100),
    };

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(250), Budget::Result());
    ASSERT_TRUE(result.valid);
    EXPECT_EQ(result.counted, 400u);
    EXPECT_EQ(result.drawn, 200u);
    EXPECT_EQ(result.demotedCount, 2u);
    EXPECT_TRUE(result.isDemoted(SdfPath("/Far")));
    EXPECT_TRUE(result.isDemoted(SdfPath("/Farther")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Middle")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Near")));
    EXPECT_TRUE(result.aloneOverLimit.IsEmpty());

    const Budget::Result roomy = Budget::solve(units, cameraAt(kEye), limitOf(400), Budget::Result());
    EXPECT_TRUE(roomy.demoted.empty());
    EXPECT_EQ(roomy.drawn, 400u);
    EXPECT_TRUE(std::isinf(roomy.demoteDistance));
}

TEST(SceneViewBudget, InstancesAreUnitsOfTheirOwn)
{
    const std::vector<Budget::Unit> units { instancer("/Instancer", { GfVec3f(0, 0, -30), GfVec3f(0, 0, 0), GfVec3f(0, 0, -20), GfVec3f(0, 0, -10) }, 100) };

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(250), Budget::Result());
    EXPECT_EQ(result.counted, 400u);
    EXPECT_EQ(result.drawn, 200u);
    EXPECT_EQ(result.demotedCount, 2u);
    EXPECT_TRUE(result.isInstanceDemoted(SdfPath("/Instancer"), 0));
    EXPECT_FALSE(result.isInstanceDemoted(SdfPath("/Instancer"), 1));
    EXPECT_TRUE(result.isInstanceDemoted(SdfPath("/Instancer"), 2));
    EXPECT_FALSE(result.isInstanceDemoted(SdfPath("/Instancer"), 3));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Instancer")));
}

TEST(SceneViewBudget, OnlyUnitsInTheFrustumCountUnlessTheWholeSceneDoes)
{
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Middle", GfVec3f(0, 0, -10), 100),
        // Behind the eye.
        gprim("/Behind", GfVec3f(0, 0, 40), 100),
    };

    Budget::Settings settings = limitOf(250);
    const Budget::Result framed = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_EQ(framed.counted, 200u);
    // Out of view, it gets the 50 faces the view leaves, which it does not fit in.
    EXPECT_EQ(framed.demotedCount, 1u);
    EXPECT_TRUE(framed.isDemoted(SdfPath("/Behind")));
    EXPECT_EQ(framed.drawn, 200u);

    settings.countWholeScene = true;
    const Budget::Result whole = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_EQ(whole.counted, 300u);
    EXPECT_EQ(whole.demotedCount, 1u);
    EXPECT_TRUE(whole.isDemoted(SdfPath("/Behind")));

    // Turning to face it changes nothing while the distances stay.
    GfFrustum backwards;
    backwards.SetPosition(kEye);
    backwards.SetRotation(GfRotation(GfVec3d(0, 1, 0), 180.));
    backwards.SetPerspective(60., 1., 0.1, 1000.);
    Budget::Camera turned = cameraAt(kEye);
    turned.viewProjection = backwards.ComputeViewMatrix() * backwards.ComputeProjectionMatrix();
    const Budget::Result turnedWhole = Budget::solve(units, turned, settings, Budget::Result());
    EXPECT_EQ(turnedWhole.demoted, whole.demoted);
}

TEST(SceneViewBudget, UnitsBeyondTheCullDistanceAreCulledAndNotCounted)
{
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Far", GfVec3f(0, 0, -20), 100),
        instancer("/Instancer", { GfVec3f(1, 0, 0), GfVec3f(1, 0, -20) }, 10),
    };

    Budget::Settings settings = limitOf(1000);
    settings.cullDistance = 15.;
    const Budget::Result result = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_TRUE(result.isCulled(SdfPath("/Far")));
    EXPECT_FALSE(result.isCulled(SdfPath("/Near")));
    EXPECT_FALSE(result.isInstanceCulled(SdfPath("/Instancer"), 0));
    EXPECT_TRUE(result.isInstanceCulled(SdfPath("/Instancer"), 1));
    EXPECT_EQ(result.culledCount, 2u);
    EXPECT_EQ(result.counted, 110u);
    EXPECT_TRUE(result.demoted.empty());
}

TEST(SceneViewBudget, AFractionKeepsTheSameHashedSubsetFromAnyCamera)
{
    std::vector<GfVec3f> positions;
    for (int index = 0; index < 1000; ++index) {
        positions.push_back(GfVec3f(float(index % 40) - 20.f, float(index / 40) - 12.f, -200.f));
    }
    std::vector<Budget::Unit> units { instancer("/Instancer", positions, 10), gprim("/Mesh", GfVec3f(0, 0, -200), 1000) };

    Budget::Settings settings = limitOf(1000000);
    settings.fractionDistance = 50.;
    settings.fractionPercent = 25.;
    const Budget::Result first = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    const Budget::Result second = Budget::solve(units, cameraAt(GfVec3d(15, -5, 30)), settings, Budget::Result());

    std::size_t kept = 0;
    for (std::size_t index = 0; index < positions.size(); ++index) {
        const bool keeps = first.isInstanceKept(SdfPath("/Instancer"), index);
        EXPECT_EQ(keeps, second.isInstanceKept(SdfPath("/Instancer"), index)) << index;
        EXPECT_EQ(keeps, Budget::keepsInstance(SdfPath("/Instancer"), index, 25.)) << index;
        kept += keeps ? 1 : 0;
    }
    EXPECT_GT(kept, 180u);
    EXPECT_LT(kept, 320u);
    ASSERT_EQ(first.keptFaceFraction.count(SdfPath("/Mesh")), 1u);
    EXPECT_DOUBLE_EQ(first.keptFaceFraction.at(SdfPath("/Mesh")), 0.25);
    // Fractioned-out instances are budget boxes, which count nothing; the mesh counts its share.
    EXPECT_EQ(first.counted, kept * 10 + 250u);

    // Nearer than the fraction distance everything draws.
    settings.fractionDistance = 500.;
    const Budget::Result near = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_TRUE(near.keptFaceFraction.empty());
    EXPECT_TRUE(near.instancers.empty());
}

TEST(SceneViewBudget, ASmallCameraMoveKeepsThePreviousResult)
{
    // /A and /B sit at about the same distance, and which is farther flips as the eye moves 0.5
    // across, under 1% of their distance.
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/A", GfVec3f(-1, 0, -50), 100),
        gprim("/B", GfVec3f(1, 0, -50.01f), 100),
    };
    const Budget::Settings settings = limitOf(250);

    const Budget::Result before = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    ASSERT_EQ(before.demotedCount, 1u);
    EXPECT_TRUE(before.isDemoted(SdfPath("/B")));

    const Budget::Camera moved = cameraAt(GfVec3d(0.5, 0, 10));
    const Budget::Result fresh = Budget::solve(units, moved, settings, Budget::Result());
    ASSERT_EQ(fresh.demotedCount, 1u);
    EXPECT_TRUE(fresh.isDemoted(SdfPath("/A")));

    const Budget::Result after = Budget::solve(units, moved, settings, before);
    EXPECT_EQ(after.demoted, before.demoted);
    EXPECT_EQ(after.drawn, before.drawn);
}

TEST(SceneViewBudget, NothingStaysDemotedOnceEverythingFits)
{
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Middle", GfVec3f(0, 0, -20), 95),
        gprim("/Far", GfVec3f(0, 0, -50), 5),
    };

    const Budget::Result before = Budget::solve(units, cameraAt(kEye), limitOf(195), Budget::Result());
    ASSERT_EQ(before.demotedCount, 1u);
    ASSERT_TRUE(before.isDemoted(SdfPath("/Far")));

    // The previous demotion distance leaves 195 drawn, within the band of 200, but all 200 fit.
    const Budget::Result after = Budget::solve(units, cameraAt(kEye), limitOf(200), before);
    EXPECT_EQ(after.demotedCount, 0u);
    EXPECT_EQ(after.drawn, 200u);
    EXPECT_TRUE(std::isinf(after.demoteDistance));
}

TEST(SceneViewBudget, ASmallCameraMoveKeepsThePreviousCullAndFraction)
{
    std::vector<GfVec3f> positions;
    for (int index = 0; index < 200; ++index) {
        positions.push_back(GfVec3f(float(index % 20) - 10.f, float(index / 20) - 5.f, -40.f));
    }
    const std::vector<Budget::Unit> units { instancer("/Instancer", positions, 10), gprim("/Edge", GfVec3f(0, 0, -40), 10) };
    Budget::Settings settings = limitOf(1000000);
    settings.cullDistance = 49.7;
    settings.fractionDistance = 49.;

    const Budget::Result before = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    const Budget::Result after = Budget::solve(units, cameraAt(GfVec3d(0, 0, 10.5)), settings, before);
    EXPECT_EQ(after.isCulled(SdfPath("/Edge")), before.isCulled(SdfPath("/Edge")));
    EXPECT_EQ(after.keptFaceFraction.size(), before.keptFaceFraction.size());
    for (std::size_t index = 0; index < positions.size(); ++index) {
        EXPECT_EQ(after.isInstanceCulled(SdfPath("/Instancer"), index), before.isInstanceCulled(SdfPath("/Instancer"), index)) << index;
        EXPECT_EQ(after.isInstanceKept(SdfPath("/Instancer"), index), before.isInstanceKept(SdfPath("/Instancer"), index)) << index;
    }
}

TEST(SceneViewBudget, AUnitOverTheLimitAloneIsDemotedAndNamed)
{
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Huge", GfVec3f(0, 0, -10), 1000),
        gprim("/Far", GfVec3f(0, 0, -20), 100),
    };

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(500), Budget::Result());
    EXPECT_TRUE(result.isDemoted(SdfPath("/Huge")));
    // Farther than it, so demoted before it.
    EXPECT_TRUE(result.isDemoted(SdfPath("/Far")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Near")));
    EXPECT_EQ(result.aloneOverLimit, SdfPath("/Huge"));
    EXPECT_FALSE(result.aloneOverLimitIsInstance);
    EXPECT_EQ(result.drawn, 100u);

    // The previous result never holds it back.
    const Budget::Result held = Budget::solve(units, cameraAt(kEye), limitOf(990), Budget::Result());
    const Budget::Result again = Budget::solve(units, cameraAt(kEye), limitOf(990), held);
    EXPECT_TRUE(again.isDemoted(SdfPath("/Huge")));
}

TEST(SceneViewBudget, BoxedHiddenAndUnloadedUnitsAreNeverChangedOrCounted)
{
    const std::vector<Budget::Unit> units {
        gprim("/Boxed", GfVec3f(0, 0, 0), 1000, Budget::eStateBoxed),
        gprim("/Hidden", GfVec3f(0, 0, -1), 1000, Budget::eStateHidden),
        gprim("/Unloaded", GfVec3f(0, 0, -30), 0, Budget::eStateUnloaded),
        gprim("/Drawn", GfVec3f(0, 0, -2), 100),
    };

    Budget::Settings settings = limitOf(50);
    settings.cullDistance = 5.;
    settings.fractionDistance = 1.;
    const Budget::Result result = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_EQ(result.counted, 0u);
    for (const char* path : { "/Boxed", "/Hidden", "/Unloaded" }) {
        EXPECT_FALSE(result.isDemoted(SdfPath(path))) << path;
        EXPECT_FALSE(result.isCulled(SdfPath(path))) << path;
        EXPECT_EQ(result.keptFaceFraction.count(SdfPath(path)), 0u) << path;
    }
    EXPECT_TRUE(result.isCulled(SdfPath("/Drawn")));
    EXPECT_EQ(result.culledCount, 1u);
}

TEST(SceneViewBudget, UnitsOutOfViewAreBudgetBoxesUnlessTheViewLeavesThemFaces)
{
    const std::vector<Budget::Unit> units {
        gprim("/InView", GfVec3f(0, 0, 0), 100),
        gprim("/BehindNear", GfVec3f(0, 0, 15), 100),
        gprim("/BehindFar", GfVec3f(0, 0, 40), 100),
        instancer("/Instancer", { GfVec3f(0, 0, -5), GfVec3f(0, 0, 22) }, 50),
    };

    // In view: /InView and instance 0, 150 faces; 100 left go to the nearest out of view.
    const Budget::Result tight = Budget::solve(units, cameraAt(kEye), limitOf(250), Budget::Result());
    EXPECT_EQ(tight.counted, 150u);
    EXPECT_FALSE(tight.isDemoted(SdfPath("/InView")));
    EXPECT_FALSE(tight.isInstanceDemoted(SdfPath("/Instancer"), 0));
    EXPECT_FALSE(tight.isDemoted(SdfPath("/BehindNear")));
    EXPECT_TRUE(tight.isInstanceDemoted(SdfPath("/Instancer"), 1));
    EXPECT_TRUE(tight.isDemoted(SdfPath("/BehindFar")));
    EXPECT_EQ(tight.drawn, 250u);

    // A view over the limit leaves nothing: everything out of view is a budget box.
    const Budget::Result over = Budget::solve(units, cameraAt(kEye), limitOf(120), Budget::Result());
    EXPECT_TRUE(over.isDemoted(SdfPath("/BehindNear")));
    EXPECT_TRUE(over.isDemoted(SdfPath("/BehindFar")));
    EXPECT_TRUE(over.isInstanceDemoted(SdfPath("/Instancer"), 1));
    EXPECT_LE(over.drawn, 120u);

    // Everything fits: nothing is a budget box, in view or not.
    const Budget::Result roomy = Budget::solve(units, cameraAt(kEye), limitOf(1000), Budget::Result());
    EXPECT_TRUE(roomy.demoted.empty());
    EXPECT_EQ(roomy.demotedCount, 0u);
    EXPECT_EQ(roomy.drawn, 400u);

    // Counting the whole scene ignores the view: the farthest go, wherever they are.
    Budget::Settings whole = limitOf(220);
    whole.countWholeScene = true;
    const Budget::Result wholeResult = Budget::solve(units, cameraAt(kEye), whole, Budget::Result());
    EXPECT_EQ(wholeResult.counted, 400u);
    EXPECT_FALSE(wholeResult.isDemoted(SdfPath("/BehindNear")));
    EXPECT_FALSE(wholeResult.isDemoted(SdfPath("/InView")));
    EXPECT_TRUE(wholeResult.isInstanceDemoted(SdfPath("/Instancer"), 1));
    EXPECT_TRUE(wholeResult.isInstanceDemoted(SdfPath("/Instancer"), 0));
    EXPECT_TRUE(wholeResult.isDemoted(SdfPath("/BehindFar")));
}

TEST(SceneViewBudget, AUnitComingIntoViewGetsDetailOnlyFromTheNextSolve)
{
    const std::vector<Budget::Unit> units {
        gprim("/Here", GfVec3f(0, 0, 0), 100),
        // Well to the side of the first view, past its margin.
        gprim("/There", GfVec3f(60, 0, 0), 100),
    };

    const Budget::Result before = Budget::solve(units, cameraAt(kEye), limitOf(150), Budget::Result());
    EXPECT_FALSE(before.isDemoted(SdfPath("/Here")));
    EXPECT_TRUE(before.isDemoted(SdfPath("/There")));

    // Panned onto /There, which until this solve stays a box; this solve gives it the detail and
    // boxes /Here, now out of view.
    const Budget::Result after = Budget::solve(units, cameraAt(GfVec3d(60, 0, 10)), limitOf(150), before);
    EXPECT_EQ(after.counted, 100u);
    EXPECT_FALSE(after.isDemoted(SdfPath("/There")));
    EXPECT_TRUE(after.isDemoted(SdfPath("/Here")));
}

TEST(SceneViewBudget, AUnitJustPastTheViewsSideStillCountsAsInView)
{
    // The view is 60 degrees across: at 10 units away its side is at x = 10 tan 30 = 5.77; the
    // margin takes it to 6.35.
    const std::vector<Budget::Unit> units {
        gprim("/Edge", GfVec3f(6.f, 0, 0), 100),
        gprim("/Beyond", GfVec3f(9.f, 0, 0), 100),
    };

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(150), Budget::Result());
    EXPECT_EQ(result.counted, 100u);
    EXPECT_FALSE(result.isDemoted(SdfPath("/Edge")));
    EXPECT_TRUE(result.isDemoted(SdfPath("/Beyond")));
}

TEST(SceneViewBudget, AnExemptHeavyMeshStaysWholeWhileTheOthersDemote)
{
    std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Forced", GfVec3f(0, 0, -40), 5000),
        gprim("/Middle", GfVec3f(0, 0, -10), 100),
        gprim("/Far", GfVec3f(0, 0, -20), 100),
    };
    units[1].exempt = true;

    Budget::Settings settings = limitOf(250);
    // Only the forced mesh is past it.
    settings.fractionDistance = 45.;
    settings.fractionPercent = 25.;
    const Budget::Result result = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    ASSERT_TRUE(result.valid);
    EXPECT_FALSE(result.isDemoted(SdfPath("/Forced")));
    EXPECT_FALSE(result.isCulled(SdfPath("/Forced")));
    EXPECT_EQ(result.keptFaceFraction.count(SdfPath("/Forced")), 0u);
    EXPECT_TRUE(result.aloneOverLimit.IsEmpty());
    // Its faces count toward nothing, so the others demote exactly as they would without it.
    EXPECT_TRUE(result.isDemoted(SdfPath("/Far")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Middle")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Near")));
    EXPECT_EQ(result.demotedCount, 1u);
    EXPECT_EQ(result.counted, 300u);
    EXPECT_EQ(result.drawn, 200u);
    EXPECT_EQ(result.exemptCount, 1u);
    EXPECT_EQ(result.exemptFaces, 5000u);

    std::vector<Budget::Unit> without(units);
    without.erase(without.begin() + 1);
    const Budget::Result unforced = Budget::solve(without, cameraAt(kEye), settings, Budget::Result());
    EXPECT_EQ(unforced.demoted, result.demoted);
    EXPECT_EQ(unforced.drawn, result.drawn);
    EXPECT_EQ(unforced.exemptCount, 0u);
}

TEST(SceneViewBudget, AnExemptUnitBeyondTheCullDistanceStaysDrawn)
{
    std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Forced", GfVec3f(0, 0, -20), 100),
        gprim("/Far", GfVec3f(0, 0, -20), 100),
        instancer("/Instancer", { GfVec3f(1, 0, 0), GfVec3f(1, 0, -20) }, 10),
    };
    units[1].exempt = true;
    units[3].exempt = true;

    Budget::Settings settings = limitOf(1000);
    settings.cullDistance = 15.;
    const Budget::Result result = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_FALSE(result.isCulled(SdfPath("/Forced")));
    EXPECT_FALSE(result.isInstanceCulled(SdfPath("/Instancer"), 1));
    EXPECT_TRUE(result.isCulled(SdfPath("/Far")));
    EXPECT_EQ(result.culledCount, 1u);
    EXPECT_EQ(result.counted, 100u);
    EXPECT_EQ(result.exemptCount, 3u);
    EXPECT_EQ(result.exemptFaces, 120u);
}

TEST(SceneViewBudget, AnExemptInstancerPastTheFractionDistanceKeepsEveryInstance)
{
    std::vector<GfVec3f> positions;
    for (int index = 0; index < 40; ++index) {
        positions.push_back(GfVec3f(float(index % 8) - 4.f, float(index / 8) - 2.f, -40.f));
    }
    std::vector<Budget::Unit> units { instancer("/Forced", positions, 10), instancer("/Other", positions, 10) };
    units[0].exempt = true;

    Budget::Settings settings = limitOf(1000000);
    settings.fractionDistance = 1.;
    settings.fractionPercent = 25.;
    const Budget::Result result = Budget::solve(units, cameraAt(kEye), settings, Budget::Result());
    EXPECT_EQ(result.instancers.count(SdfPath("/Forced")), 0u);
    for (std::size_t index = 0; index < positions.size(); ++index) {
        EXPECT_TRUE(result.isInstanceKept(SdfPath("/Forced"), index)) << index;
    }
    ASSERT_EQ(result.instancers.count(SdfPath("/Other")), 1u);
    EXPECT_GT(result.instancers.at(SdfPath("/Other")).fractionedCount, 0u);
    EXPECT_EQ(result.exemptCount, positions.size());
    EXPECT_EQ(result.exemptFaces, U64(positions.size()) * 10u);
}

TEST(SceneViewBudget, AGprimSharingAnExemptNativeInstanceIsExemptToo)
{
    std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        gprim("/Instance/Body", GfVec3f(0, 0, -30), 100),
        gprim("/Instance/Wheel", GfVec3f(0, 0, -30), 100),
    };
    units[1].nativeInstance = SdfPath("/Instance");
    units[2].nativeInstance = SdfPath("/Instance");
    units[1].exempt = true;

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(50), Budget::Result());
    EXPECT_FALSE(result.isDemoted(SdfPath("/Instance/Body")));
    EXPECT_FALSE(result.isDemoted(SdfPath("/Instance/Wheel")));
    EXPECT_EQ(result.exemptCount, 2u);
}

namespace {
// count instancers of perInstancer instances each, in rows down -Z in front of kEye, with a few
// gprims among them.
std::vector<Budget::Unit>
crowd(int count,
      int perInstancer)
{
    std::vector<Budget::Unit> units;
    for (int at = 0; at < count; ++at) {
        std::vector<GfVec3f> positions;
        for (int index = 0; index < perInstancer; ++index) {
            positions.push_back(GfVec3f(float(index % 50) * 0.5f - 12.f, float(at % 10) - 5.f, -float(at) - 0.02f * float(index)));
        }
        units.push_back(instancer("/I" + std::to_string(at), positions, 100));
        if (at % 10 == 0) {
            units.push_back(gprim("/G" + std::to_string(at), GfVec3f(0, 0, -float(at)), 5000));
        }
    }

    return units;
}

void
expectSameResult(const Budget::Result& a,
                 const Budget::Result& b,
                 const std::string& stop)
{
    EXPECT_EQ(a.valid, b.valid) << stop;
    EXPECT_EQ(a.demoted, b.demoted) << stop;
    EXPECT_EQ(a.culled, b.culled) << stop;
    EXPECT_EQ(a.keptFaceFraction, b.keptFaceFraction) << stop;
    EXPECT_EQ(a.counted, b.counted) << stop;
    EXPECT_EQ(a.drawn, b.drawn) << stop;
    EXPECT_EQ(a.demotedCount, b.demotedCount) << stop;
    EXPECT_EQ(a.culledCount, b.culledCount) << stop;
    EXPECT_EQ(a.demoteDistance, b.demoteDistance) << stop;
    EXPECT_EQ(a.aloneOverLimit, b.aloneOverLimit) << stop;
    EXPECT_EQ(a.aloneOverLimitInstance, b.aloneOverLimitInstance) << stop;
    EXPECT_EQ(a.aloneOverLimitIsInstance, b.aloneOverLimitIsInstance) << stop;
    ASSERT_EQ(a.instancers.size(), b.instancers.size()) << stop;
    for (const auto& entry : a.instancers) {
        const auto other = b.instancers.find(entry.first);
        ASSERT_NE(other, b.instancers.end()) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.demoted, other->second.demoted) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.culled, other->second.culled) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.kept, other->second.kept) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.demotedCount, other->second.demotedCount) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.culledCount, other->second.culledCount) << stop << " " << entry.first;
        EXPECT_EQ(entry.second.fractionedCount, other->second.fractionedCount) << stop << " " << entry.first;
    }
}
} // anon namespace

TEST(SceneViewBudget, ASolveFromItsCacheDecidesAsAFullSolveOverASequenceOfStops)
{
    std::vector<Budget::Unit> units = crowd(40, 500);
    Budget::Settings settings = limitOf(400000);
    settings.cullDistance = 35.;
    settings.fractionDistance = 20.;
    settings.fractionPercent = 50.;
    const std::vector<GfVec3d> eyes { kEye, kEye, GfVec3d(0.5, 0, 9), GfVec3d(0.5, 0, 9), kEye, GfVec3d(0, 1, 12), kEye };
    Budget::Cache cache;
    Budget::Result full;
    Budget::Result cached;
    for (std::size_t stop = 0; stop < eyes.size(); ++stop) {
        if (stop == 3) {
            // One instancer's instances change while the camera holds.
            std::vector<GfVec3f> moved;
            for (int index = 0; index < 500; ++index) {
                moved.push_back(GfVec3f(float(index % 50) * 0.5f - 12.f, 2.f, -3.f - 0.01f * float(index)));
            }
            units[5] = instancer(units[5].path.GetString(), moved, 100);
        }
        if (stop == 6) {
            settings.limit = 250000;
        }
        const Budget::Result fullNext = Budget::solve(units, cameraAt(eyes[stop]), settings, full);
        const Budget::Result cachedNext = Budget::solve(units, cameraAt(eyes[stop]), settings, cached, &cache);
        expectSameResult(fullNext, cachedNext, "stop " + std::to_string(stop));
        EXPECT_GT(fullNext.demotedCount + fullNext.culledCount, 0u) << stop;
        full = fullNext;
        cached = cachedNext;
    }
}

TEST(SceneViewBudget, ASecondStopWithOnePercentOfTheInstancesChangedEvaluatesOnlyThose)
{
    std::vector<Budget::Unit> units = crowd(100, 1000);
    const Budget::Settings settings = limitOf(3000000);
    Budget::Cache cache;
    const Budget::Result first = Budget::solve(units, cameraAt(kEye), settings, Budget::Result(), &cache);
    ASSERT_TRUE(first.valid);
    EXPECT_EQ(cache.evaluated(), 100000u);
    EXPECT_EQ(cache.reused(), 0u);

    // The same stop again reuses every instancer.
    const Budget::Result again = Budget::solve(units, cameraAt(kEye), settings, first, &cache);
    EXPECT_EQ(cache.evaluated(), 0u);
    EXPECT_EQ(cache.reused(), 100000u);
    expectSameResult(again, Budget::solve(units, cameraAt(kEye), settings, first), "again");

    std::vector<GfVec3f> moved;
    for (int index = 0; index < 1000; ++index) {
        moved.push_back(GfVec3f(float(index % 50) * 0.5f - 12.f, 0.f, -1.f - 0.01f * float(index)));
    }
    units[50] = instancer(units[50].path.GetString(), moved, 100);
    const Budget::Result second = Budget::solve(units, cameraAt(kEye), settings, again, &cache);
    EXPECT_EQ(cache.evaluated(), 1000u);
    EXPECT_EQ(cache.reused(), 99000u);
    expectSameResult(second, Budget::solve(units, cameraAt(kEye), settings, again), "second");
}

TEST(SceneViewBudget, ACancelledSolveIsInvalidAndLeavesTheCacheToTheNextSolve)
{
    const std::vector<Budget::Unit> units = crowd(20, 1000);
    const Budget::Settings settings = limitOf(300000);
    Budget::Cache cache;
    std::atomic<int> asked { 0 };
    const Budget::Result cancelled = Budget::solve(units, cameraAt(kEye), settings, Budget::Result(), &cache, [&asked]() {
        return ++asked > 3;
    });
    EXPECT_FALSE(cancelled.valid);
    EXPECT_GT(asked.load(), 3);

    const Budget::Result next = Budget::solve(units, cameraAt(kEye), settings, Budget::Result(), &cache);
    expectSameResult(next, Budget::solve(units, cameraAt(kEye), settings, Budget::Result()), "after a cancel");
    EXPECT_EQ(cache.evaluated() + cache.reused(), 20000u);
}

TEST(SceneViewBudget, OfEqualUnitsOverTheLimitAloneTheFirstIsNamed)
{
    const std::vector<Budget::Unit> units {
        gprim("/Near", GfVec3f(0, 0, 0), 100),
        instancer("/A", { GfVec3f(0, 0, -10) }, 1000),
        instancer("/B", { GfVec3f(0, 0, -10) }, 1000),
    };

    const Budget::Result result = Budget::solve(units, cameraAt(kEye), limitOf(500), Budget::Result());
    EXPECT_EQ(result.aloneOverLimit, SdfPath("/A"));
    EXPECT_TRUE(result.aloneOverLimitIsInstance);
    EXPECT_EQ(result.aloneOverLimitInstance, 0u);

    const std::vector<Budget::Unit> reversed { units[0], units[2], units[1] };
    const Budget::Result other = Budget::solve(reversed, cameraAt(kEye), limitOf(500), Budget::Result());
    EXPECT_EQ(other.aloneOverLimit, SdfPath("/B"));
}

TEST(SceneViewBudget, ASolveCancelledAfterACameraMoveLeavesTheCacheToTheNextSolve)
{
    const std::vector<Budget::Unit> units = crowd(200, 300);
    const Budget::Settings settings = limitOf(1500000);
    Budget::Cache cache;
    const Budget::Result first = Budget::solve(units, cameraAt(kEye), settings, Budget::Result(), &cache);
    ASSERT_TRUE(first.valid);

    const GfVec3d moved(0.5, 0, 9);
    std::atomic<int> asked { 0 };
    const Budget::Result cancelled = Budget::solve(units, cameraAt(moved), settings, first, &cache, [&asked]() {
        return ++asked > 2;
    });
    EXPECT_FALSE(cancelled.valid);

    const Budget::Result next = Budget::solve(units, cameraAt(moved), settings, first, &cache);
    expectSameResult(next, Budget::solve(units, cameraAt(moved), settings, first), "after a cancel");
    const Budget::Result back = Budget::solve(units, cameraAt(kEye), settings, next, &cache);
    expectSameResult(back, Budget::solve(units, cameraAt(kEye), settings, next), "back");
}
