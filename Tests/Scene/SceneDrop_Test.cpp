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
#include <cmath>
#include <limits>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/usdGeom/mesh.h>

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
