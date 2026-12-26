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
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/usdGeom/bboxCache.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xform.h>

#include "BaseTest.h"

#include "Engine/Nodes/Scene/SceneDrop.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

const double kTolerance = 1e-5;
const double kTilt = 20. * M_PI / 180.;

void
defineMesh(const UsdStageRefPtr& stage,
           const std::string& path,
           const VtVec3fArray& points)
{
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath(path));
    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(VtIntArray { 4 });
    mesh.CreateFaceVertexIndicesAttr().Set(VtIntArray { 0, 1, 2, 3 });
    VtVec3fArray extent;
    UsdGeomPointBased::ComputeExtent(points, &extent);
    mesh.CreateExtentAttr().Set(extent);
}

// A 20 by 20 quad through the origin, turned by tilt about Z and fronting up.
void
defineSlope(const UsdStageRefPtr& stage,
            double tilt)
{
    const float c = float(10. * std::cos(tilt));
    const float s = float(10. * std::sin(tilt));
    defineMesh(stage, "/World/Ground",
               VtVec3fArray { GfVec3f(-c, -s, -10.f), GfVec3f(-c, -s, 10.f), GfVec3f(c, s, 10.f), GfVec3f(c, s, -10.f) });
}

GfVec3d
slopeNormal(double tilt)
{
    return GfVec3d(-std::sin(tilt), std::cos(tilt), 0.);
}

SceneDrop::Target
unitCubeAt(const GfVec3d& position)
{
    SceneDrop::Target target;
    target.world.SetTranslate(position);
    target.bounds = GfRange3d(GfVec3d(-0.5), GfVec3d(0.5));

    return target;
}

// The least signed distance of the cube's corners above the plane through the origin.
double
clearance(const GfMatrix4d& world,
          const GfRange3d& bounds,
          const GfVec3d& normal)
{
    double least = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < 8; ++i) {
        least = std::min(least, GfDot(world.Transform(bounds.GetCorner(i)), normal));
    }

    return least;
}

double
angleBetween(const GfVec3d& a,
             const GfVec3d& b)
{
    return std::acos(std::max(-1., std::min(1., GfDot(a.GetNormalized(), b.GetNormalized()))));
}

std::shared_ptr<const SceneRayCaster>
casterOf(const UsdStageRefPtr& stage)
{
    return SceneRayCaster::get(stage, UsdTimeCode::Default(), eSceneCollisionPurposeDefault);
}

// A flat square of half-width half at height y, centred on (x, z).
void
definePad(const UsdStageRefPtr& stage,
          const std::string& path,
          float x,
          float y,
          float half)
{
    defineMesh(stage, path,
               VtVec3fArray { GfVec3f(x - half, y, -half), GfVec3f(x - half, y, half), GfVec3f(x + half, y, half), GfVec3f(x + half, y, -half) });
}

// A group at height 5 holding a unit cube at x = -5 and one at x = 5.
UsdPrim
defineTwoPieceGroup(const UsdStageRefPtr& stage)
{
    UsdGeomXform group = UsdGeomXform::Define(stage, SdfPath("/World/Group"));
    group.AddTranslateOp().Set(GfVec3d(0., 5., 0.));
    const double xs[2] = { -5., 5. };
    const char* names[2] = { "/World/Group/Left", "/World/Group/Right" };
    for (int i = 0; i < 2; ++i) {
        UsdGeomCube cube = UsdGeomCube::Define(stage, SdfPath(names[i]));
        cube.CreateSizeAttr().Set(1.);
        cube.CreateExtentAttr().Set(VtVec3fArray { GfVec3f(-0.5f), GfVec3f(0.5f) });
        cube.AddTranslateOp().Set(GfVec3d(xs[i], 0., 0.));
    }

    return group.GetPrim();
}

} // anonymous namespace

TEST(SceneDrop, ACubeAboveATiltedPlaneLandsBoundsBottomOnIt)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, kTilt);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Target target = unitCubeAt(GfVec3d(0., 5., 0.));
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, SceneDrop::Options());
    ASSERT_TRUE(result.hit);

    const GfVec3d position = result.world.ExtractTranslation();
    EXPECT_NEAR(0., position[0], kTolerance);
    EXPECT_NEAR(0.5 + 0.5 * std::tan(kTilt), position[1], kTolerance);
    EXPECT_NEAR(0., position[2], kTolerance);
    EXPECT_NEAR(0., clearance(result.world, target.bounds, slopeNormal(kTilt)), kTolerance);
    EXPECT_TRUE(GfIsClose(result.normal, slopeNormal(kTilt), kTolerance));

    SceneDrop::Options pivot;
    pivot.contact = SceneDrop::eContactPivot;
    const SceneDrop::Result pivotResult = SceneDrop::drop(*caster, target, pivot);
    ASSERT_TRUE(pivotResult.hit);
    EXPECT_NEAR(0., pivotResult.world.ExtractTranslation()[1], kTolerance);

    SceneDrop::Target empty = target;
    empty.bounds = GfRange3d();
    const SceneDrop::Result emptyResult = SceneDrop::drop(*caster, empty, SceneDrop::Options());
    ASSERT_TRUE(emptyResult.hit);
    EXPECT_NEAR(0., emptyResult.world.ExtractTranslation()[1], kTolerance);
}

TEST(SceneDrop, AlignToNormalTiltsTheCubeOntoThePlane)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, kTilt);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Target target = unitCubeAt(GfVec3d(0., 5., 0.));
    SceneDrop::Options options;
    options.alignToNormal = true;
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, options);
    ASSERT_TRUE(result.hit);

    const GfVec3d up = result.world.TransformDir(GfVec3d(0., 1., 0.));
    EXPECT_NEAR(0., angleBetween(up, slopeNormal(kTilt)), kTolerance);
    EXPECT_NEAR(0., clearance(result.world, target.bounds, slopeNormal(kTilt)), kTolerance);
    EXPECT_NEAR(1., up.GetLength(), kTolerance);

    options.offset = 0.25;
    const SceneDrop::Result lifted = SceneDrop::drop(*caster, target, options);
    ASSERT_TRUE(lifted.hit);
    EXPECT_NEAR(0.25, clearance(lifted.world, target.bounds, slopeNormal(kTilt)), kTolerance);
}

TEST(SceneDrop, AlignAmountHalfTurnsTheCubeHalfway)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, kTilt);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Target target = unitCubeAt(GfVec3d(0., 5., 0.));
    SceneDrop::Options options;
    options.alignToNormal = true;
    options.alignAmount = 0.5;
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, options);
    ASSERT_TRUE(result.hit);

    const GfVec3d up = result.world.TransformDir(GfVec3d(0., 1., 0.));
    EXPECT_NEAR(kTilt / 2., angleBetween(up, GfVec3d(0., 1., 0.)), kTolerance);
    EXPECT_NEAR(kTilt / 2., angleBetween(up, slopeNormal(kTilt)), kTolerance);
    EXPECT_NEAR(0., clearance(result.world, target.bounds, slopeNormal(kTilt)), kTolerance);
}

TEST(SceneDrop, AMissBeyondMaxDistanceLeavesTheCubeUnchanged)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, 0.);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Target target = unitCubeAt(GfVec3d(0., 5., 0.));
    SceneDrop::Options options;
    options.maxDistance = 2.;
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, options);
    EXPECT_FALSE(result.hit);
    EXPECT_TRUE(GfIsClose(result.world, target.world, kTolerance));

    options.maxDistance = 4.6;
    const SceneDrop::Result reached = SceneDrop::drop(*caster, target, options);
    ASSERT_TRUE(reached.hit);
    EXPECT_NEAR(0.5, reached.world.ExtractTranslation()[1], kTolerance);

    const SceneDrop::Target outside = unitCubeAt(GfVec3d(30., 5., 0.));
    EXPECT_FALSE(SceneDrop::drop(*caster, outside, SceneDrop::Options()).hit);
}

TEST(SceneDrop, ASunkCubeSearchedFromAboveRisesToTheSurface)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, 0.);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Target target = unitCubeAt(GfVec3d(0., -0.2, 0.));
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, SceneDrop::Options());
    ASSERT_TRUE(result.hit);
    EXPECT_NEAR(0.5, result.world.ExtractTranslation()[1], kTolerance);

    SceneDrop::Options fromBottom;
    fromBottom.searchFromAbove = false;
    EXPECT_FALSE(SceneDrop::drop(*caster, target, fromBottom).hit);
}

TEST(SceneDrop, DirectionsFollowTheOptions)
{
    SceneDrop::Options options;
    GfMatrix4d world(1.);
    world.SetRotate(GfRotation(GfVec3d(1., 0., 0.), 90.));
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(0., -1., 0.), kTolerance));
    options.direction = SceneDrop::eDirectionNegativeZWorld;
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(0., 0., -1.), kTolerance));
    options.direction = SceneDrop::eDirectionNegativeXWorld;
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(-1., 0., 0.), kTolerance));
    options.direction = SceneDrop::eDirectionDownLocalAxis;
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(0., 0., -1.), kTolerance));
    options.direction = SceneDrop::eDirectionCustom;
    options.customDirection = GfVec3d(0., 0., 3.);
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(0., 0., 1.), kTolerance));
    options.customDirection = GfVec3d(0.);
    EXPECT_TRUE(GfIsClose(SceneDrop::getDirection(options, world), GfVec3d(0.), kTolerance));
}

TEST(SceneDrop, MeasureGivesTheWholeBoundsAndOnePartPerGprim)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const UsdPrim group = defineTwoPieceGroup(stage);
    UsdGeomBBoxCache cache(UsdTimeCode::Default(), { UsdGeomTokens->default_ });

    const SceneDrop::Shape shape = SceneDrop::measure(group, cache, cache);
    EXPECT_TRUE(GfIsClose(shape.bounds.GetMin(), GfVec3d(-5.5, -0.5, -0.5), kTolerance));
    EXPECT_TRUE(GfIsClose(shape.bounds.GetMax(), GfVec3d(5.5, 0.5, 0.5), kTolerance));
    ASSERT_EQ(2u, shape.parts.size());
    std::vector<double> middles;
    for (const GfBBox3d& part : shape.parts) {
        middles.push_back(part.ComputeCentroid()[0]);
    }
    std::sort(middles.begin(), middles.end());
    EXPECT_NEAR(-5., middles[0], kTolerance);
    EXPECT_NEAR(5., middles[1], kTolerance);
}

// Only the rays under each piece's middle reach the narrow pads; every ray of the group's overall
// box passes them by.
TEST(SceneDrop, AGroupDropsByItsPiecesOntoSteppedGround)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    definePad(stage, "/World/LowPad", -5.f, 0.f, 0.2f);
    definePad(stage, "/World/HighPad", 5.f, 1.f, 0.2f);
    const UsdPrim group = defineTwoPieceGroup(stage);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    UsdGeomBBoxCache cache(UsdTimeCode::Default(), { UsdGeomTokens->default_ });
    const SceneDrop::Shape shape = SceneDrop::measure(group, cache, cache);
    SceneDrop::Target target;
    target.world = UsdGeomXformable(group).ComputeLocalToWorldTransform(UsdTimeCode::Default());
    target.bounds = shape.bounds;
    EXPECT_FALSE(SceneDrop::drop(*caster, target, SceneDrop::Options()).hit);

    target.parts = &shape.parts;
    const SceneDrop::Result result = SceneDrop::drop(*caster, target, SceneDrop::Options());
    ASSERT_TRUE(result.hit);
    EXPECT_NEAR(1.5, result.world.ExtractTranslation()[1], kTolerance);
    EXPECT_NEAR(0., result.world.ExtractTranslation()[0], kTolerance);
    EXPECT_NEAR(1., result.point[1], kTolerance);
}

TEST(SceneDrop, AnAlignedBoxCastsOneRayPerColumn)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, 0.);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const SceneDrop::Result result = SceneDrop::drop(*caster, unitCubeAt(GfVec3d(0., 5., 0.)), SceneDrop::Options());
    ASSERT_TRUE(result.hit);
    EXPECT_NEAR(0.5, result.world.ExtractTranslation()[1], kTolerance);
    EXPECT_EQ(5u, result.rays);
}

TEST(SceneDrop, DropEachMatchesDropAndStopsWhenAborted)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, kTilt);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    const std::size_t count = 5000;
    std::vector<SceneDrop::Target> targets;
    for (std::size_t i = 0; i < count; ++i) {
        targets.push_back(unitCubeAt(GfVec3d(-9. + 18. * double(i) / double(count), 5., -9. + double(i % 19))));
    }
    std::vector<SceneDrop::Result> results(count);
    std::vector<char> taken(count, 0);
    const bool complete = SceneDrop::dropEach(*caster, count, SceneDrop::Options(), [&](std::size_t i, SceneDrop::Target* target) {
                                                  if (i % 7 == 3) {
                                                      return false;
                                                  }
                                                  *target = targets[i];

                                                  return true; }, [&](std::size_t i, const SceneDrop::Result& result) {
                                                  results[i] = result;
                                                  taken[i] = 1; }, []() { return false; });
    EXPECT_TRUE(complete);
    for (std::size_t i = 0; i < count; ++i) {
        if (i % 7 == 3) {
            EXPECT_EQ(0, taken[i]);
            continue;
        }
        ASSERT_EQ(1, taken[i]);
        const SceneDrop::Result alone = SceneDrop::drop(*caster, targets[i], SceneDrop::Options());
        EXPECT_EQ(alone.hit, results[i].hit);
        EXPECT_TRUE(GfIsClose(alone.world, results[i].world, kTolerance));
    }

    std::size_t calls = 0;
    const bool stopped = !SceneDrop::dropEach(*caster, count, SceneDrop::Options(), [&](std::size_t i, SceneDrop::Target* target) {
                                                  *target = targets[i];

                                                  return true; }, [&](std::size_t, const SceneDrop::Result&) { ++calls; }, []() { return true; });
    EXPECT_TRUE(stopped);
    EXPECT_EQ(0u, calls);
}

// Between two abort checks, targets of many pieces run fewer at a time than single boxes, so that
// a batch takes about as long whatever the targets hold.
TEST(SceneDrop, DropEachSizesItsBatchesByRays)
{
    SceneRayCaster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineSlope(stage, kTilt);
    const std::shared_ptr<const SceneRayCaster> caster = casterOf(stage);
    ASSERT_TRUE(bool(caster));

    std::vector<GfBBox3d> pieces;
    for (int i = 0; i < 64; ++i) {
        const double x = -0.5 + double(i % 8) / 8.;
        const double z = -0.5 + double(i / 8) / 8.;
        pieces.push_back(GfBBox3d(GfRange3d(GfVec3d(x, -0.5, z), GfVec3d(x + 0.1, 0.5, z + 0.1))));
    }
    const std::size_t count = 100000;
    // How many targets the first two batches dropped, and how many rays they cast.
    const auto firstTwoBatches = [&](bool pieced, std::size_t* rays) {
        std::atomic<std::size_t> dropped { 0 };
        std::atomic<std::size_t> cast { 0 };
        int checks = 0;
        SceneDrop::dropEach(*caster, count, SceneDrop::Options(), [&](std::size_t i, SceneDrop::Target* target) {
                                *target = unitCubeAt(GfVec3d(-9. + 18. * double(i % 1000) / 1000., 5., -9. + double(i % 19)));
                                if (pieced) {
                                    target->parts = &pieces;
                                }

                                return true; }, [&](std::size_t, const SceneDrop::Result& result) {
                                ++dropped;
                                cast += result.rays; }, [&]() { return ++checks > 2; });
        *rays = cast.load();

        return dropped.load();
    };
    std::size_t plainRays = 0;
    std::size_t piecedRays = 0;
    const std::size_t plain = firstTwoBatches(false, &plainRays);
    const std::size_t pieced = firstTwoBatches(true, &piecedRays);
    EXPECT_LT(pieced, plain);
    EXPECT_LT(plain, count);
    // The second batch holds about as many rays either way.
    EXPECT_LT(piecedRays, 4 * plainRays);
    EXPECT_LT(plainRays, 4 * piecedRays);
}
