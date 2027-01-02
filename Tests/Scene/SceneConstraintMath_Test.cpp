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

#include <cmath>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/SceneConstraintMath.h"

NATRON_NAMESPACE_USING

using namespace SceneConstraintMath;
using PXR_NS::GfMatrix4d;
using PXR_NS::GfRotation;
using PXR_NS::GfVec3d;

namespace {
void
expectMatrixNear(const GfMatrix4d& expected,
                 const GfMatrix4d& actual,
                 double tolerance = 1e-9)
{
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            EXPECT_NEAR(expected[row][column], actual[row][column], tolerance) << row << "," << column;
        }
    }
}

void
expectVecNear(const GfVec3d& expected,
              const GfVec3d& actual)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-9) << i;
    }
}

GfMatrix4d
rotate(const GfVec3d& axis,
       double degrees)
{
    return GfMatrix4d(1.).SetRotate(GfRotation(axis, degrees));
}

GfMatrix4d
translate(double x,
          double y,
          double z)
{
    return GfMatrix4d(1.).SetTranslate(GfVec3d(x, y, z));
}

GfMatrix4d
scale(double x,
      double y,
      double z)
{
    return GfMatrix4d(1.).SetScale(GfVec3d(x, y, z));
}

GfMatrix4d
sourceMatrix()
{
    return scale(2., 3., 4.) * rotate(GfVec3d(0., 1., 0.), 30.) * translate(1., 2., 3.);
}

GfMatrix4d
targetMatrix()
{
    return rotate(GfVec3d(1., 0., 0.), 50.) * translate(-4., 5., 6.);
}

const ParentComponents kAll;
}

TEST(SceneConstraintMath, DecomposeComposeRoundTrips)
{
    GfMatrix4d shear(1.);
    shear[0][1] = 0.3;
    const GfMatrix4d matrix = scale(2., 3., 4.) * shear * rotate(GfVec3d(0., 0., 1.), 40.) * translate(1., -2., 3.);
    Components parts;

    ASSERT_TRUE(decompose(matrix, &parts));
    expectVecNear(GfVec3d(1., -2., 3.), parts.translate);
    expectMatrixNear(matrix, compose(parts), 1e-7);
}

TEST(SceneConstraintMath, ParentWithAllComponentsIsOffsetTimesTarget)
{
    const GfMatrix4d offset = rotate(GfVec3d(0., 0., 1.), 20.) * translate(0.5, 0., 0.);
    const GfMatrix4d result = parentWorld(sourceMatrix(), targetMatrix(), kAll, offset, GfVec3d(0.));

    expectMatrixNear(offset * targetMatrix(), result);
}

TEST(SceneConstraintMath, TargetOffsetIsInTargetObjectSpace)
{
    const GfMatrix4d result = parentWorld(sourceMatrix(), targetMatrix(), kAll, GfMatrix4d(1.), GfVec3d(1., 0., 0.));

    expectMatrixNear(translate(1., 0., 0.) * targetMatrix(), result);
}

TEST(SceneConstraintMath, PositionOnlyKeepsSourceRotationAndScale)
{
    ParentComponents positionOnly;
    positionOnly.rotation = positionOnly.scale = positionOnly.shear = false;
    const GfMatrix4d result = parentWorld(sourceMatrix(), targetMatrix(), positionOnly, GfMatrix4d(1.), GfVec3d(0.));
    Components expected, actual;

    decompose(sourceMatrix(), &expected);
    ASSERT_TRUE(decompose(result, &actual));
    expectVecNear(targetMatrix().ExtractTranslation(), actual.translate);
    expectMatrixNear(expected.rotate, actual.rotate, 1e-7);
    expectVecNear(expected.scale, actual.scale);
}

TEST(SceneConstraintMath, MaintainOffsetReproducesSourceAtReferenceFrame)
{
    const GfVec3d targetOffset(0.5, 1., 0.);
    const GfMatrix4d offset = maintainOffset(sourceMatrix(), targetMatrix(), targetOffset);

    expectMatrixNear(sourceMatrix(), parentWorld(sourceMatrix(), targetMatrix(), kAll, offset, targetOffset), 1e-7);

    const GfMatrix4d moved = rotate(GfVec3d(0., 1., 0.), 90.) * translate(10., 0., 0.);

    expectMatrixNear(offset * translate(0.5, 1., 0.) * moved, parentWorld(sourceMatrix(), moved, kAll, offset, targetOffset), 1e-7);
}

TEST(SceneConstraintMath, AimMinusZPlusYAtTargetOnPlusX)
{
    bool degenerate = true;
    const GfMatrix4d source = translate(1., 2., 3.);
    const GfMatrix4d result = aimWorld(source, GfVec3d(11., 2., 3.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 0., GfMatrix4d(1.), &degenerate);

    EXPECT_FALSE(degenerate);
    expectVecNear(GfVec3d(1., 0., 0.), result.TransformDir(GfVec3d(0., 0., -1.)));
    expectVecNear(GfVec3d(0., 1., 0.), result.TransformDir(GfVec3d(0., 1., 0.)));
    expectVecNear(GfVec3d(1., 2., 3.), result.ExtractTranslation());
}

TEST(SceneConstraintMath, AimKeepsSourceTranslateAndScale)
{
    bool degenerate = false;
    const GfMatrix4d source = scale(2., 3., 4.) * translate(1., 2., 3.);
    const GfMatrix4d result = aimWorld(source, GfVec3d(1., 12., 3.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 0., 1.), 0., GfMatrix4d(1.), &degenerate);
    Components parts;

    EXPECT_FALSE(degenerate);
    ASSERT_TRUE(decompose(result, &parts));
    expectVecNear(GfVec3d(2., 3., 4.), parts.scale);
    expectVecNear(GfVec3d(1., 2., 3.), parts.translate);
    expectVecNear(GfVec3d(0., 1., 0.), parts.rotate.TransformDir(GfVec3d(0., 0., -1.)));
    expectVecNear(GfVec3d(0., 0., 1.), parts.rotate.TransformDir(GfVec3d(0., 1., 0.)));
}

TEST(SceneConstraintMath, TwistRollsAboutTheAim)
{
    bool degenerate = false;
    const GfMatrix4d result = aimWorld(GfMatrix4d(1.), GfVec3d(10., 0., 0.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 90., GfMatrix4d(1.), &degenerate);
    const GfVec3d up = result.TransformDir(GfVec3d(0., 1., 0.));

    EXPECT_FALSE(degenerate);
    expectVecNear(GfVec3d(1., 0., 0.), result.TransformDir(GfVec3d(0., 0., -1.)));
    EXPECT_NEAR(0., up[0], 1e-9);
    EXPECT_NEAR(1., std::fabs(up[1]) + std::fabs(up[2]), 1e-9);
    EXPECT_NEAR(0., std::fabs(up[1]), 1e-9);
}

TEST(SceneConstraintMath, DegenerateKeepsPreviousRotation)
{
    const GfMatrix4d previous = rotate(GfVec3d(0., 1., 0.), 33.);
    bool degenerate = false;
    GfMatrix4d used(1.);

    aimWorld(translate(1., 2., 3.), GfVec3d(1., 2., 3.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 0., previous, &degenerate, &used);
    EXPECT_TRUE(degenerate);
    expectMatrixNear(previous, used);

    degenerate = false;
    used = GfMatrix4d(1.);
    aimWorld(GfMatrix4d(1.), GfVec3d(0., 5., 0.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 0., previous, &degenerate, &used);
    EXPECT_TRUE(degenerate);
    expectMatrixNear(previous, used);
}

TEST(SceneConstraintMath, AMirroredSourceStillAimsAtTheTarget)
{
    bool degenerate = true;
    const GfMatrix4d source = scale(-2., 3., 4.) * rotate(GfVec3d(0., 1., 0.), 20.) * translate(1., 2., 3.);
    const GfMatrix4d result = aimWorld(source, GfVec3d(11., 2., 3.), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 0., GfMatrix4d(1.), &degenerate);

    EXPECT_FALSE(degenerate);
    EXPECT_LT(result.GetDeterminant3(), 0.);
    expectVecNear(GfVec3d(1., 0., 0.), result.TransformDir(GfVec3d(0., 0., -1.)).GetNormalized());
    expectVecNear(GfVec3d(0., 1., 0.), result.TransformDir(GfVec3d(0., 1., 0.)).GetNormalized());
    expectVecNear(GfVec3d(1., 2., 3.), result.ExtractTranslation());
}

TEST(SceneConstraintMath, TheSeedRotationReproducesTheSource)
{
    const GfMatrix4d sources[2] = { sourceMatrix(), scale(-2., 3., 4.) * rotate(GfVec3d(1., 1., 0.), 35.) * translate(1., 2., 3.) };

    for (const GfMatrix4d& source : sources) {
        const GfMatrix4d seed = aimSeedRotation(source, eAxisNegativeZ, eAxisPositiveY);
        bool degenerate = false;
        const GfMatrix4d result = aimWorld(source, source.ExtractTranslation(), eAxisNegativeZ, eAxisPositiveY, GfVec3d(0., 1., 0.), 0., seed, &degenerate);

        EXPECT_TRUE(degenerate);
        EXPECT_NEAR(1., seed.GetDeterminant3(), 1e-9);
        expectMatrixNear(source, result, 1e-7);
    }
}

TEST(SceneConstraintMath, ASmallTargetStillHasAnOffset)
{
    const GfMatrix4d target = scale(0.0005, 0.0005, 0.0005) * translate(1., 0., 0.);
    const GfMatrix4d offset = maintainOffset(sourceMatrix(), target, GfVec3d(0.));

    expectMatrixNear(sourceMatrix(), parentWorld(sourceMatrix(), target, kAll, offset, GfVec3d(0.)), 1e-6);
}

TEST(SceneConstraintMath, ASingularTargetKeepsTheSourceForSomeComponents)
{
    ParentComponents positionOnly;
    positionOnly.rotation = false;
    positionOnly.scale = false;
    positionOnly.shear = false;
    bool unsplittable = false;
    const GfMatrix4d result = parentWorld(sourceMatrix(), scale(0., 1., 1.) * translate(5., 0., 0.), positionOnly, GfMatrix4d(1.), GfVec3d(0.), &unsplittable);

    EXPECT_TRUE(unsplittable);
    expectMatrixNear(sourceMatrix(), result);

    parentWorld(sourceMatrix(), targetMatrix(), positionOnly, GfMatrix4d(1.), GfVec3d(0.), &unsplittable);
    EXPECT_FALSE(unsplittable);
}

TEST(SceneConstraintMath, AxisHelpers)
{
    expectVecNear(GfVec3d(0., -1., 0.), axisVector(eAxisNegativeY));
    EXPECT_TRUE(axesParallel(eAxisPositiveZ, eAxisNegativeZ));
    EXPECT_TRUE(axesParallel(eAxisPositiveX, eAxisPositiveX));
    EXPECT_FALSE(axesParallel(eAxisPositiveX, eAxisNegativeY));
}
