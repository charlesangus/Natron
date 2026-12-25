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
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/EditModeRuler.h"
#include "Engine/EditModeStroke.h"

NATRON_NAMESPACE_USING

namespace {

const double kEps = 1e-9;
const double kWidth = 440.;
const double kAllGears[4] = { 0.01, 0.1, 1.0, 4.0 };

EditModeValueStrokeSpec
spec(EditModeKindEnum kind,
     double increment,
     bool isInt = false)
{
    EditModeValueStrokeSpec s;

    s.kind = kind;
    s.increments = { increment };
    s.isInt = isInt;

    return s;
}

EditModeRulerInput
input(const EditModeValueStrokeSpec& s,
      double start,
      double travel,
      double gear,
      double width = kWidth)
{
    EditModeRulerInput in = makeEditModeRulerInput(s, EditModeValueRates(), 0, start, travel, gear);

    in.width = width;

    return in;
}

std::vector<EditModeRulerTick>
labelled(const EditModeRulerLayout& layout)
{
    std::vector<EditModeRulerTick> out;

    for (const EditModeRulerTick& t : layout.ticks) {
        if (!t.label.empty()) {
            out.push_back(t);
        }
    }

    return out;
}

const EditModeRulerTick*
tickWithValue(const EditModeRulerLayout& layout,
              double value)
{
    for (const EditModeRulerTick& t : layout.ticks) {
        if (std::abs(t.value - value) <= 1e-9 * std::max(1., std::abs(value))) {
            return &t;
        }
    }

    return 0;
}

double
smallestGap(const EditModeRulerLayout& layout)
{
    double gap = 1e300;

    for (std::size_t i = 1; i < layout.ticks.size(); ++i) {
        gap = std::min(gap, layout.ticks[i].x - layout.ticks[i - 1].x);
    }

    return gap;
}

double
largestGap(const EditModeRulerLayout& layout)
{
    double gap = 0.;

    for (std::size_t i = 1; i < layout.ticks.size(); ++i) {
        gap = std::max(gap, layout.ticks[i].x - layout.ticks[i - 1].x);
    }

    return gap;
}

bool
isOneTwoFive(double step)
{
    const double mantissa = step / std::pow(10., std::floor(std::log10(step) + 1e-9));

    return (std::abs(mantissa - 1.) < 1e-6) || (std::abs(mantissa - 2.) < 1e-6) || (std::abs(mantissa - 5.) < 1e-6);
}

} // namespace

TEST(EditModeRuler, RulerKindsAreSizeScaleGenericAndRotate)
{
    EXPECT_TRUE(editModeKindUsesRuler(eEditModeKindSize));
    EXPECT_TRUE(editModeKindUsesRuler(eEditModeKindScale));
    EXPECT_TRUE(editModeKindUsesRuler(eEditModeKindGeneric));
    EXPECT_TRUE(editModeKindUsesRuler(eEditModeKindRotate));
    EXPECT_FALSE(editModeKindUsesRuler(eEditModeKindTranslate));
    EXPECT_FALSE(editModeKindUsesRuler(eEditModeKindSkew));
    EXPECT_FALSE(editModeKindUsesRuler(eEditModeKindGenericSpatial2D));
    EXPECT_FALSE(editModeKindUsesRuler(eEditModeKindColor));
}

TEST(EditModeRuler, GearIndexMatchesTheFourGears)
{
    for (int i = 0; i < kEditModeGearCount; ++i) {
        EXPECT_EQ(i, editModeGearIndex(editModeGearValue(i)));
    }
    EXPECT_EQ(2, editModeGearIndex(1.2));
    EXPECT_EQ(3, editModeGearIndex(3.));
}

TEST(EditModeRuler, LinearTapeLabelsOneTwoFiveStepsAroundAZeroStart)
{
    const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(eEditModeKindGeneric, 0.01), 0., 0., 1.));
    const std::vector<EditModeRulerTick> labels = labelled(layout);

    ASSERT_GE(labels.size(), 3u);
    EXPECT_FALSE(layout.logarithmic);
    EXPECT_FALSE(layout.reversed);

    const EditModeRulerTick* zero = tickWithValue(layout, 0.);
    ASSERT_TRUE(zero != 0);
    EXPECT_NEAR(0., zero->x, kEps);
    EXPECT_EQ(eEditModeRulerTickMajor, zero->level);
    EXPECT_EQ(std::string("0"), zero->label);

    const double step = labels[1].value - labels[0].value;
    EXPECT_TRUE(isOneTwoFive(step));
    EXPECT_GE(labels[1].x - labels[0].x, 80. - kEps);
    EXPECT_NEAR((labels[1].value - labels[0].value) / 0.01, labels[1].x - labels[0].x, 1e-6);
    EXPECT_NEAR(0., layout.startX, kEps);
    EXPECT_EQ(0, layout.startOffTape);
}

TEST(EditModeRuler, NegativeLabelsUseTheMinusSign)
{
    const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(eEditModeKindGeneric, 1.), -1000., 0., 1.));
    const std::vector<EditModeRulerTick> labels = labelled(layout);

    ASSERT_FALSE(labels.empty());
    for (const EditModeRulerTick& t : labels) {
        EXPECT_LT(t.value, 0.);
        EXPECT_EQ(0u, t.label.find("\xE2\x88\x92"));
    }
}

TEST(EditModeRuler, TapeFillsTheWholeWidthOnBothSidesAtEveryGear)
{
    const EditModeValueStrokeSpec specs[4] = {
        spec(eEditModeKindSize, 1.), spec(eEditModeKindScale, 0.01), spec(eEditModeKindGeneric, 0.01), spec(eEditModeKindRotate, 0.1)
    };
    const double starts[4] = { 64., 1., 0.5, 0. };

    for (int k = 0; k < 4; ++k) {
        for (double gear : kAllGears) {
            for (bool compact : { false, true }) {
                EditModeRulerInput in = input(specs[k], starts[k], 40. * gear, gear, compact ? 176. : kWidth);
                in.compact = compact;

                const EditModeRulerLayout layout = layoutEditModeRuler(in);
                ASSERT_FALSE(layout.ticks.empty()) << "kind " << k << " gear " << gear;
                EXPECT_LE(layout.ticks.front().x, -0.5 * in.width) << "kind " << k << " gear " << gear;
                EXPECT_GE(layout.ticks.back().x, 0.5 * in.width) << "kind " << k << " gear " << gear;
                EXPECT_LE(largestGap(layout), 0.5 * in.width) << "kind " << k << " gear " << gear;
                EXPECT_FALSE(labelled(layout).empty()) << "kind " << k << " gear " << gear;
            }
        }
    }
}

TEST(EditModeRuler, FinerGearsZoomInWithExtraMinorTicksAndShiftZoomsOut)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindSize, 1.);
    const double minMinor[4] = { 3.0, 4.5, 6.5, 10. };
    double previousStep = 0.;

    for (int i = 0; i < 4; ++i) {
        const double gear = kAllGears[i];
        const EditModeRulerInput in = input(s, 64., 0., gear);
        const EditModeRulerLayout layout = layoutEditModeRuler(in);
        const std::vector<EditModeRulerTick> labels = labelled(layout);

        EXPECT_NEAR(gear, in.valuePerPixel, kEps);
        ASSERT_GE(labels.size(), 2u);

        const double step = labels[1].value - labels[0].value;
        EXPECT_GE(smallestGap(layout), minMinor[i] - 1e-6) << "gear " << gear;
        if (i > 0) {
            EXPECT_GT(step, previousStep) << "gear " << gear;
        }
        previousStep = step;
    }

    const EditModeRulerLayout fine = layoutEditModeRuler(input(s, 64., 0., 0.1));
    const EditModeRulerLayout normal = layoutEditModeRuler(input(s, 64., 0., 1.));
    const std::vector<EditModeRulerTick> fineLabels = labelled(fine);
    const std::vector<EditModeRulerTick> normalLabels = labelled(normal);
    const std::size_t fineMinorsPerLabel = fine.ticks.size() / fineLabels.size();
    const std::size_t normalMinorsPerLabel = normal.ticks.size() / normalLabels.size();

    EXPECT_GE(fineMinorsPerLabel, normalMinorsPerLabel);
}

TEST(EditModeRuler, TapeMovesOnePixelPerPointerPixelAtEveryGear)
{
    const EditModeValueStrokeSpec specs[4] = {
        spec(eEditModeKindSize, 1.), spec(eEditModeKindScale, 0.01), spec(eEditModeKindGeneric, 0.01), spec(eEditModeKindRotate, 0.1)
    };
    const double starts[4] = { 64., 1., 0.5, 10. };

    for (int k = 0; k < 4; ++k) {
        for (double gear : kAllGears) {
            const EditModeRulerInput before = input(specs[k], starts[k], 0., gear);
            const EditModeRulerInput after = input(specs[k], starts[k], 12. * gear, gear);
            const EditModeRulerLayout layout = layoutEditModeRuler(before);

            for (const EditModeRulerTick& t : layout.ticks) {
                if (std::abs(t.x) < 150.) {
                    EXPECT_NEAR(t.x - 12., editModeRulerOffset(after, t.value), 1e-6) << "kind " << k << " gear " << gear;
                }
            }
        }
    }
}

TEST(EditModeRuler, GearChangeMidStrokeRescalesAboutTheNeedleWithoutAJump)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindGeneric, 0.01);
    EditModeValueStroke stroke;

    stroke.begin({ 0.5 });
    stroke.addMove(30., 0., 1.);

    const double travel = stroke.getTotalDx() - stroke.getTotalDy();
    const EditModeRulerInput normal = input(s, 0.5, travel, 1.);
    const EditModeRulerInput fine = input(s, 0.5, travel, 0.1);

    EXPECT_NEAR(stroke.evaluate(s, EditModeValueRates())[0], normal.current, kEps);
    EXPECT_NEAR(normal.current, fine.current, kEps);
    EXPECT_NEAR(0., editModeRulerOffset(fine, fine.current), kEps);
    EXPECT_NEAR(-30., layoutEditModeRuler(normal).startX, 1e-6);
    EXPECT_NEAR(-0.5 * kWidth + 6., layoutEditModeRuler(fine).startX, 1e-6);
    EXPECT_EQ(-1, layoutEditModeRuler(fine).startOffTape);

    stroke.addMove(10., 0., 0.1);

    const EditModeRulerInput moved = input(s, 0.5, stroke.getTotalDx() - stroke.getTotalDy(), 0.1);
    EXPECT_NEAR(stroke.evaluate(s, EditModeValueRates())[0], moved.current, kEps);
    EXPECT_NEAR(fine.current + 10. * 0.1 * 0.01, moved.current, kEps);
    EXPECT_NEAR(-10., editModeRulerOffset(moved, fine.current), 1e-6);
}

TEST(EditModeRuler, IntTicksLandOnWholeUnitsAtEveryGear)
{
    for (double gear : kAllGears) {
        const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(eEditModeKindSize, 1., true), 7., 3.3 * gear, gear));

        ASSERT_FALSE(layout.ticks.empty()) << "gear " << gear;
        for (const EditModeRulerTick& t : layout.ticks) {
            EXPECT_NEAR(std::round(t.value), t.value, 1e-9) << "gear " << gear;
            if (!t.label.empty()) {
                EXPECT_EQ(std::string::npos, t.label.find('.')) << t.label;
            }
        }
    }
}

TEST(EditModeRuler, ScaleTapeIsLogarithmic)
{
    const EditModeRulerInput in = input(spec(eEditModeKindScale, 0.01), 1., 0., 4.);
    const EditModeRulerLayout layout = layoutEditModeRuler(in);
    const double perPixel = 4. * std::log(1.005);

    EXPECT_TRUE(layout.logarithmic);
    EXPECT_NEAR(perPixel, in.logPerPixel, kEps);

    const EditModeRulerTick* one = tickWithValue(layout, 1.);
    const EditModeRulerTick* two = tickWithValue(layout, 2.);
    ASSERT_TRUE(one != 0);
    ASSERT_TRUE(two != 0);
    EXPECT_NEAR(0., one->x, kEps);
    EXPECT_NEAR(std::log(2.) / perPixel, two->x, 1e-6);
    EXPECT_EQ(std::string("1"), one->label);
    EXPECT_EQ(std::string("2"), two->label);
    EXPECT_NEAR(-std::log(2.) / perPixel, editModeRulerOffset(in, 0.5), 1e-6);
}

TEST(EditModeRuler, NegativeScaleKeepsItsSign)
{
    const EditModeRulerInput in = input(spec(eEditModeKindScale, 0.01), -1., 50., 1.);
    const EditModeRulerLayout layout = layoutEditModeRuler(in);

    EXPECT_LT(in.current, -1.);
    EXPECT_TRUE(layout.logarithmic);
    ASSERT_FALSE(layout.ticks.empty());
    for (const EditModeRulerTick& t : layout.ticks) {
        EXPECT_LT(t.value, 0.);
    }
    EXPECT_LT(layout.startX, 0.);
}

TEST(EditModeRuler, ScaleFromZeroStaysPut)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindScale, 0.01);
    const EditModeRulerInput idle = input(s, 0., 0., 1.);
    const EditModeRulerInput dragged = input(s, 0., 200., 1.);
    const EditModeRulerLayout a = layoutEditModeRuler(idle);
    const EditModeRulerLayout b = layoutEditModeRuler(dragged);

    EXPECT_EQ(0., dragged.current);
    EXPECT_TRUE(b.frozen);
    EXPECT_FALSE(b.logarithmic);
    ASSERT_FALSE(b.ticks.empty());
    ASSERT_EQ(a.ticks.size(), b.ticks.size());
    for (std::size_t i = 0; i < a.ticks.size(); ++i) {
        EXPECT_NEAR(a.ticks[i].x, b.ticks[i].x, kEps);
    }
    EXPECT_NEAR(0., b.startX, kEps);
}

TEST(EditModeRuler, HugeAndTinyIncrementsStayBounded)
{
    for (double increment : { 1e9, 1e-9 }) {
        for (double gear : kAllGears) {
            const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(eEditModeKindGeneric, increment), 3. * increment, 17. * gear, gear));

            EXPECT_FALSE(layout.ticks.empty()) << increment << " gear " << gear;
            EXPECT_LT(layout.ticks.size(), 400u) << increment << " gear " << gear;
            EXPECT_FALSE(labelled(layout).empty()) << increment << " gear " << gear;
        }
    }
}

TEST(EditModeRuler, HugeValuesWithATinyStepEndAndKeepTicksDistinct)
{
    const double huge[][2] = { { 1e8, 1e-9 }, { 1e14, 0.01 }, { -1e14, 0.01 }, { 1e300, 1e-9 }, { 1.7e308, 1. } };

    for (const auto& c : huge) {
        for (EditModeKindEnum kind : { eEditModeKindGeneric, eEditModeKindSize, eEditModeKindRotate, eEditModeKindScale }) {
            for (double gear : kAllGears) {
                const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(kind, c[1]), c[0], 5. * gear, gear));

                EXPECT_LT(layout.ticks.size(), 4000u) << c[0] << " step " << c[1] << " gear " << gear;
                for (std::size_t i = 1; i < layout.ticks.size(); ++i) {
                    EXPECT_LT(layout.ticks[i - 1].x, layout.ticks[i].x) << c[0] << " step " << c[1] << " gear " << gear;
                }
            }
        }
    }
}

TEST(EditModeRuler, StartMarkIsClampedToTheTape)
{
    const EditModeValueStrokeSpec s = spec(eEditModeKindSize, 1.);

    EXPECT_NEAR(-0.5 * kWidth + 6., layoutEditModeRuler(input(s, 0., 1000., 1.)).startX, kEps);
    EXPECT_EQ(-1, layoutEditModeRuler(input(s, 0., 1000., 1.)).startOffTape);
    EXPECT_NEAR(0.5 * kWidth - 6., layoutEditModeRuler(input(s, 0., -1000., 1.)).startX, kEps);
    EXPECT_EQ(1, layoutEditModeRuler(input(s, 0., -1000., 1.)).startOffTape);
    EXPECT_NEAR(-100., layoutEditModeRuler(input(s, 0., 100., 1.)).startX, kEps);
    EXPECT_EQ(0, layoutEditModeRuler(input(s, 0., 100., 1.)).startOffTape);
}

TEST(EditModeRuler, ClockwiseRotateTapeFallsToTheRight)
{
    EditModeValueStrokeSpec s = spec(eEditModeKindRotate, 0.1);
    const EditModeRulerInput clockwise = input(s, 0., 0., 1.);
    const EditModeRulerLayout layout = layoutEditModeRuler(clockwise);

    EXPECT_NEAR(-0.25, clockwise.valuePerPixel, kEps);
    EXPECT_TRUE(layout.reversed);
    ASSERT_GE(labelled(layout).size(), 2u);
    for (const EditModeRulerTick& t : labelled(layout)) {
        EXPECT_EQ(t.x > 0., t.value < 0.) << t.label;
        EXPECT_NE(std::string::npos, t.label.find("\xC2\xB0")) << t.label;
    }
    EXPECT_NEAR(-2.5, input(s, 0., 10., 1.).current, kEps);

    s.turnClockwise = false;

    const EditModeRulerInput ccw = input(s, 0., 0., 1.);
    EXPECT_NEAR(0.25, ccw.valuePerPixel, kEps);
    EXPECT_FALSE(layoutEditModeRuler(ccw).reversed);
    EXPECT_NEAR(2.5, input(s, 0., 10., 1.).current, kEps);
}

TEST(EditModeRuler, RotateLabelsUseAngleSteps)
{
    const EditModeRulerLayout layout = layoutEditModeRuler(input(spec(eEditModeKindRotate, 0.1), 0., 0., 4.));
    const std::vector<EditModeRulerTick> labels = labelled(layout);

    ASSERT_GE(labels.size(), 2u);

    const double step = std::abs(labels[1].value - labels[0].value);
    EXPECT_TRUE((std::abs(step - 15.) < 1e-9) || (std::abs(step - 30.) < 1e-9) || (std::abs(step - 45.) < 1e-9) || (std::abs(step - 90.) < 1e-9)) << step;
}

TEST(EditModeRuler, RulerFollowsTheLockedOrFirstWritableDimension)
{
    EXPECT_EQ(1, editModeRulerDimension(1, { true, true }));
    EXPECT_EQ(0, editModeRulerDimension(kEditModeLockAll, { true, true }));
    EXPECT_EQ(1, editModeRulerDimension(kEditModeLockAll, { false, true }));
    EXPECT_EQ(0, editModeRulerDimension(kEditModeLockAll, { false, false }));
    EXPECT_EQ(0, editModeRulerDimension(5, { true, true }));
}
