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
#include <vector>

#include <gtest/gtest.h>

#include <QtCore/qnamespace.h>

#include "Engine/ColorWheelMath.h"
#include "Engine/EditModeStroke.h"

NATRON_NAMESPACE_USING

namespace {

const double kEps = 1e-9;

EditModeValueStrokeSpec
spec(EditModeKindEnum kind,
     std::vector<double> increments,
     bool isInt = false,
     int lock = kEditModeLockAll)
{
    EditModeValueStrokeSpec s;

    s.kind = kind;
    s.increments = increments;
    s.isInt = isInt;
    s.lockDimension = lock;

    return s;
}

std::vector<double>
strokeOnce(const std::vector<double>& start,
           const EditModeValueStrokeSpec& s,
           double dx,
           double dy,
           double gearFactor = 1.)
{
    EditModeValueStroke stroke;

    stroke.begin(start);
    stroke.addMove(dx, dy, gearFactor);

    return stroke.evaluate(s, EditModeValueRates());
}

} // namespace

TEST(EditModeStroke, TranslateMapsXAndUpToOneUnitPerPixel)
{
    const std::vector<double> v = strokeOnce({ 10., 20. }, spec(eEditModeKindTranslate, { 0.1, 0.1 }), 5., -3.);

    ASSERT_EQ(2u, v.size());
    EXPECT_NEAR(15., v[0], kEps);
    EXPECT_NEAR(23., v[1], kEps);
}

TEST(EditModeStroke, GenericSpatial2DDragsAsTranslate)
{
    const std::vector<double> v = strokeOnce({ 0., 0. }, spec(eEditModeKindGenericSpatial2D, { 1., 1. }), -4., 6.);

    EXPECT_NEAR(-4., v[0], kEps);
    EXPECT_NEAR(-6., v[1], kEps);
}

TEST(EditModeStroke, RotateRightOrUpTurnsClockwiseByDefault)
{
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, spec(eEditModeKindRotate, { 0.1 }), 10., 0.)[0], kEps);
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, spec(eEditModeKindRotate, { 0.1 }), 0., -10.)[0], kEps);
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, spec(eEditModeKindRotate, { 0.1 }), -10., 0.)[0], kEps);
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, spec(eEditModeKindRotate, { 0.1 }), 0., 10.)[0], kEps);
}

TEST(EditModeStroke, RotateCounterClockwiseWhenTurnClockwiseIsOff)
{
    EditModeValueStrokeSpec ccw = spec(eEditModeKindRotate, { 0.1 });

    ccw.turnClockwise = false;
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, ccw, 10., 0.)[0], kEps);
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, ccw, 0., -10.)[0], kEps);
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, ccw, -10., 0.)[0], kEps);
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, ccw, 0., 10.)[0], kEps);
}

TEST(EditModeStroke, ClockwisePositiveRotateTurnsTheSameWayOnScreen)
{
    EditModeValueStrokeSpec clockwise = spec(eEditModeKindRotate, { 0.1 });

    clockwise.clockwisePositive = true;
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, clockwise, 10., 0.)[0], kEps);
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, clockwise, 0., -10.)[0], kEps);
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, clockwise, -10., 0.)[0], kEps);

    clockwise.turnClockwise = false;
    EXPECT_NEAR(-2.5, strokeOnce({ 0. }, clockwise, 10., 0.)[0], kEps);
    EXPECT_NEAR(2.5, strokeOnce({ 0. }, clockwise, -10., 0.)[0], kEps);
}

TEST(EditModeStroke, ScaleIsUniformAndMultiplicative)
{
    const std::vector<double> grown = strokeOnce({ 2., 2. }, spec(eEditModeKindScale, { 0.01, 0.01 }), 100., 0.);
    const double factor = std::pow(1.005, 100.);

    EXPECT_NEAR(2. * factor, grown[0], kEps);
    EXPECT_EQ(grown[0], grown[1]);

    EditModeValueStroke stroke;
    stroke.begin({ 2., 2. });
    stroke.addMove(100., 0., 1.);
    stroke.addMove(-100., 0., 1.);
    const std::vector<double> back = stroke.evaluate(spec(eEditModeKindScale, { 0.01, 0.01 }), EditModeValueRates());
    EXPECT_NEAR(2., back[0], kEps);

    const std::vector<double> shrunk = strokeOnce({ 2., 2. }, spec(eEditModeKindScale, { 0.01, 0.01 }), -100., 0.);
    EXPECT_NEAR(2. / factor, shrunk[0], kEps);
    EXPECT_GT(shrunk[0], 0.);
}

TEST(EditModeStroke, SizeIsUniformAndAddsTheIncrementPerPixel)
{
    const std::vector<double> v = strokeOnce({ 3., 3. }, spec(eEditModeKindSize, { 0.1, 0.1 }), 4., -6.);

    EXPECT_NEAR(4., v[0], kEps);
    EXPECT_NEAR(4., v[1], kEps);
}

TEST(EditModeStroke, SkewMapsXToSkewXAndUpToSkewY)
{
    const std::vector<double> v = strokeOnce({ 0., 0. }, spec(eEditModeKindSkew, { 0.01, 0.02 }), 10., -5.);

    EXPECT_NEAR(0.1, v[0], kEps);
    EXPECT_NEAR(0.1, v[1], kEps);
}

TEST(EditModeStroke, GenericMovesEveryDimensionWithEitherAxis)
{
    const std::vector<double> v = strokeOnce({ 1., 2., 3. }, spec(eEditModeKindGeneric, { 0.5, 0.5, 0.5 }), 2., -2.);

    EXPECT_NEAR(3., v[0], kEps);
    EXPECT_NEAR(4., v[1], kEps);
    EXPECT_NEAR(5., v[2], kEps);
}

TEST(EditModeStroke, ColourAndIneligibleLeaveTheStart)
{
    EXPECT_EQ(std::vector<double>({ 1., 2. }), strokeOnce({ 1., 2. }, spec(eEditModeKindColor, { 1., 1. }), 50., 50.));
    EXPECT_EQ(std::vector<double>({ 1., 2. }), strokeOnce({ 1., 2. }, spec(eEditModeKindIneligible, { 1., 1. }), 50., 50.));
}

TEST(EditModeStroke, GearScalesEachMoveAsItHappens)
{
    EditModeValueStroke stroke;

    stroke.begin({ 0. });
    stroke.addMove(10., 0., gear(false, false));
    stroke.addMove(10., 0., gear(true, false));
    stroke.addMove(10., 0., gear(false, true));
    stroke.addMove(100., 0., gear(true, true));

    EXPECT_NEAR(10. + 1. + 40. + 1., stroke.getTotalDx(), kEps);
    EXPECT_NEAR(52., stroke.evaluate(spec(eEditModeKindTranslate, { 1. }), EditModeValueRates())[0], kEps);
}

TEST(EditModeStroke, LockMovesOnlyThatDimension)
{
    const std::vector<double> x = strokeOnce({ 0., 0. }, spec(eEditModeKindTranslate, { 1., 1. }, false, 0), 5., -7.);
    EXPECT_NEAR(5., x[0], kEps);
    EXPECT_NEAR(0., x[1], kEps);

    const std::vector<double> y = strokeOnce({ 0., 0. }, spec(eEditModeKindTranslate, { 1., 1. }, false, 1), 5., -7.);
    EXPECT_NEAR(0., y[0], kEps);
    EXPECT_NEAR(7., y[1], kEps);

    const std::vector<double> size = strokeOnce({ 1., 1. }, spec(eEditModeKindSize, { 1., 1. }, false, 1), 3., 0.);
    EXPECT_NEAR(1., size[0], kEps);
    EXPECT_NEAR(4., size[1], kEps);

    const std::vector<double> skewY = strokeOnce({ 0., 0. }, spec(eEditModeKindSkew, { 0.01, 0.01 }, false, 1), 10., -10.);
    EXPECT_NEAR(0., skewY[0], kEps);
    EXPECT_NEAR(0.1, skewY[1], kEps);
}

TEST(EditModeStroke, LockBeyondTheDimensionCountMovesEveryDimension)
{
    const std::vector<double> v = strokeOnce({ 1., 1. }, spec(eEditModeKindSize, { 1., 1. }, false, 2), 3., 0.);

    EXPECT_NEAR(4., v[0], kEps);
    EXPECT_NEAR(4., v[1], kEps);
}

TEST(EditModeStroke, IntKnobsAccumulateTravelAndStepByWholeUnits)
{
    EditModeValueStroke stroke;
    const EditModeValueStrokeSpec intSize = spec(eEditModeKindSize, { 1. }, true);

    stroke.begin({ 5. });
    stroke.addMove(0.4, 0., 1.);
    EXPECT_EQ(5., stroke.evaluate(intSize, EditModeValueRates())[0]);
    stroke.addMove(0.4, 0., 1.);
    EXPECT_EQ(5., stroke.evaluate(intSize, EditModeValueRates())[0]);
    stroke.addMove(0.4, 0., 1.);
    EXPECT_EQ(6., stroke.evaluate(intSize, EditModeValueRates())[0]);
    stroke.addMove(-2.4, 0., 1.);
    EXPECT_EQ(4., stroke.evaluate(intSize, EditModeValueRates())[0]);

    const std::vector<double> scaled = strokeOnce({ 10. }, spec(eEditModeKindScale, { 1. }, true), 100., 0.);
    EXPECT_EQ(std::round(10. * std::pow(1.005, 100.)), scaled[0]);
}

TEST(EditModeStroke, LoneKnobKeysLockDimensions)
{
    EditModeValueKeyAction a = classifyEditModeValueKey(Qt::Key_Q, false, 2);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(0, a.dimension);

    a = classifyEditModeValueKey(Qt::Key_W, false, 2);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(1, a.dimension);

    a = classifyEditModeValueKey(Qt::Key_E, false, 3);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(2, a.dimension);

    a = classifyEditModeValueKey(Qt::Key_R, false, 4);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(3, a.dimension);

    EXPECT_EQ(eEditModeValueKeyLockAll, classifyEditModeValueKey(Qt::Key_A, false, 2).action);

    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_E, false, 2).action);
    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_W, false, 1).action);
    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_T, false, 4).action);
    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_1, false, 4).action);
}

TEST(EditModeStroke, TransformGroupKeysSwitchMembersAndLockAxes)
{
    const struct {
        int key;
        EditModeGroupMemberEnum member;
    } switches[] = {
        { Qt::Key_Q, eEditModeGroupMemberTranslate },
        { Qt::Key_W, eEditModeGroupMemberRotate },
        { Qt::Key_E, eEditModeGroupMemberScale },
        { Qt::Key_R, eEditModeGroupMemberSkew },
        { Qt::Key_T, eEditModeGroupMemberCenter },
    };
    for (const auto& s : switches) {
        const EditModeValueKeyAction a = classifyEditModeValueKey(s.key, true, 1);
        EXPECT_EQ(eEditModeValueKeySwitchMember, a.action);
        EXPECT_EQ(s.member, a.member);
    }

    EditModeValueKeyAction a = classifyEditModeValueKey(Qt::Key_1, true, 2);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(0, a.dimension);

    a = classifyEditModeValueKey(Qt::Key_2, true, 2);
    EXPECT_EQ(eEditModeValueKeyLockDimension, a.action);
    EXPECT_EQ(1, a.dimension);

    EXPECT_EQ(eEditModeValueKeyLockAll, classifyEditModeValueKey(Qt::Key_A, true, 2).action);

    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_2, true, 1).action);
    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_3, true, 3).action);
    EXPECT_EQ(eEditModeValueKeyNone, classifyEditModeValueKey(Qt::Key_Y, true, 2).action);
}

TEST(EditModeStroke, AxisLockKeepsTheLongerAxisAndDropsTheOther)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindTranslate, { 1., 1. });
    EditModeValueStroke stroke;

    stroke.begin({ 0., 0. });
    stroke.addMove(10., -4., 1.);
    stroke.setAxisLock(true);

    std::vector<double> v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(10., v[0], kEps);
    EXPECT_NEAR(0., v[1], kEps);

    stroke.addMove(3., -50., 1.);
    v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(13., v[0], kEps);
    EXPECT_NEAR(0., v[1], kEps);
}

TEST(EditModeStroke, AxisLockOnMostlyVerticalTravelKeepsY)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindTranslate, { 1., 1. });
    EditModeValueStroke stroke;

    stroke.begin({ 5., 5. });
    stroke.addMove(2., -9., 1.);
    stroke.setAxisLock(true);
    stroke.addMove(40., -1., 1.);

    const std::vector<double> v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(5., v[0], kEps);
    EXPECT_NEAR(15., v[1], kEps);
}

TEST(EditModeStroke, AxisLockBeforeAnyTravelLetsTheFirstMovePick)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindTranslate, { 1., 1. });
    EditModeValueStroke stroke;

    stroke.begin({ 0., 0. });
    stroke.setAxisLock(true);
    stroke.addMove(1., -6., 1.);
    stroke.addMove(20., -1., 1.);

    const std::vector<double> v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(0., v[0], kEps);
    EXPECT_NEAR(7., v[1], kEps);
}

TEST(EditModeStroke, ReleasingTheAxisLockMovesBothAxesAgain)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindTranslate, { 1., 1. });
    EditModeValueStroke stroke;

    stroke.begin({ 0., 0. });
    stroke.addMove(10., -4., 1.);
    stroke.setAxisLock(true);
    stroke.setAxisLock(false);
    stroke.addMove(1., -2., 1.);

    const std::vector<double> v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(11., v[0], kEps);
    EXPECT_NEAR(2., v[1], kEps);
}

TEST(EditModeStroke, AxisLockPicksTheAxisByPointerTravelNotGearedValue)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindTranslate, { 1., 1. });
    EditModeValueStroke stroke;

    stroke.begin({ 0., 0. });
    stroke.addMove(100., 0., 0.1);
    stroke.addMove(0., -20., 1.);
    stroke.setAxisLock(true);

    const std::vector<double> v = stroke.evaluate(s, EditModeValueRates());
    EXPECT_NEAR(10., v[0], kEps);
    EXPECT_NEAR(0., v[1], kEps);
}

TEST(EditModeStroke, AxisLockAppliesOnlyToStrokesUsingBothAxes)
{
    EXPECT_TRUE(editModeStrokeUsesBothAxes(spec(eEditModeKindTranslate, { 1., 1. }), 2));
    EXPECT_TRUE(editModeStrokeUsesBothAxes(spec(eEditModeKindSkew, { 1., 1. }), 2));
    EXPECT_TRUE(editModeStrokeUsesBothAxes(spec(eEditModeKindGenericSpatial2D, { 1., 1. }), 2));
    EXPECT_FALSE(editModeStrokeUsesBothAxes(spec(eEditModeKindTranslate, { 1. }), 1));
    EXPECT_FALSE(editModeStrokeUsesBothAxes(spec(eEditModeKindTranslate, { 1., 1. }, false, 1), 2));
    EXPECT_TRUE(editModeStrokeUsesBothAxes(spec(eEditModeKindTranslate, { 1., 1. }, false, 2), 2));
    EXPECT_FALSE(editModeStrokeUsesBothAxes(spec(eEditModeKindRotate, { 1. }), 1));
    EXPECT_FALSE(editModeStrokeUsesBothAxes(spec(eEditModeKindScale, { 1., 1. }), 2));
    EXPECT_FALSE(editModeStrokeUsesBothAxes(spec(eEditModeKindGeneric, { 1., 1., 1. }), 3));
}
