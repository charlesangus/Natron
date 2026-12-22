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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/VerticalLayout.h"

NATRON_NAMESPACE_USING

namespace {
const double kWidth = VerticalMetrics::bodyWidth;
const double kHeight = VerticalMetrics::bodyHeight;
const double kSpacing = VerticalMetrics::connectorSpacing;
const double kPortRadius = VerticalMetrics::connectorRadius;
const double kHitRadius = VerticalMetrics::connectorHitRadius;
const double kInset = VerticalMetrics::cornerRadius + kPortRadius;
const double kIconSize = 20.;

VerticalGeometryParams
params(int inputCount)
{
    VerticalGeometryParams p;
    p.bodyWidth = kWidth;
    p.bodyHeight = kHeight;
    p.spacing = kSpacing;
    p.inset = kInset;
    p.masks.assign(inputCount, false);

    return p;
}

// The width or height a side needs for count connectors.
double
sideFor(int count)
{
    return 2. * kInset + (count - 1) * kSpacing;
}

void
expectSpacedAndInset(const std::vector<double>& centres,
                     double length)
{
    ASSERT_FALSE(centres.empty());
    EXPECT_GE(centres.front(), kInset - 1e-9);
    EXPECT_LE(centres.back(), length - kInset + 1e-9);
    EXPECT_NEAR(centres.front(), length - centres.back(), 1e-9);
    for (std::size_t i = 1; i < centres.size(); ++i) {
        EXPECT_GE(centres[i] - centres[i - 1], kSpacing - 1e-9) << "connector " << i;
        EXPECT_NEAR(centres[1] - centres[0], centres[i] - centres[i - 1], 1e-9) << "connector " << i;
    }
}

void
expectTopRowSpread(const VerticalGeometry& g,
                   int count)
{
    ASSERT_EQ(count, (int)g.inputPoints.size());
    ASSERT_EQ(count, (int)g.inputTangents.size());
    std::vector<double> centres;
    for (int i = 0; i < count; ++i) {
        centres.push_back(g.inputPoints[i].x());
        EXPECT_DOUBLE_EQ(0., g.inputPoints[i].y()) << "input " << i;
        EXPECT_EQ(QPointF(0., -1.), g.inputTangents[i]) << "input " << i;
    }
    expectSpacedAndInset(centres, g.bodyWidth);
}
} // namespace

TEST(VerticalLayoutMetrics, ConnectorsAreLargeAndEasyToHit)
{
    EXPECT_DOUBLE_EQ(7., kPortRadius);
    EXPECT_DOUBLE_EQ(12., kHitRadius);
    EXPECT_DOUBLE_EQ(24., kSpacing);
    EXPECT_DOUBLE_EQ(38., kHeight);
    EXPECT_GE(kHitRadius, 1.5 * kPortRadius);
    // Neither neighbouring dots nor their hit areas overlap.
    EXPECT_GE(kSpacing, 2. * kHitRadius);
    EXPECT_GT(kSpacing, 2. * 1.2 * kPortRadius);
}

TEST(VerticalLayoutGeometry, OneInputSitsMidTop)
{
    const VerticalGeometry g = computeVerticalGeometry(params(1));

    EXPECT_DOUBLE_EQ(kWidth, g.bodyWidth);
    EXPECT_DOUBLE_EQ(kHeight, g.bodyHeight);
    expectTopRowSpread(g, 1);
    EXPECT_DOUBLE_EQ(kWidth / 2., g.inputPoints[0].x());
    EXPECT_FALSE(g.hasSpare);
}

TEST(VerticalLayoutGeometry, TwoInputsKeepTheDefaultWidth)
{
    const VerticalGeometry g = computeVerticalGeometry(params(2));

    EXPECT_DOUBLE_EQ(kWidth, g.bodyWidth);
    expectTopRowSpread(g, 2);
    EXPECT_NEAR(kWidth / 4., g.inputPoints[0].x(), 1e-9);
}

TEST(VerticalLayoutGeometry, EveryRowKeepsOffTheCorners)
{
    for (int count = 1; count <= 24; ++count) {
        SCOPED_TRACE(count);
        VerticalGeometryParams p = params(count);
        p.outputNames.assign(count, "out");
        const VerticalGeometry g = computeVerticalGeometry(p);
        expectTopRowSpread(g, count);
        std::vector<double> outputs;
        for (const QPointF& point : g.outputPoints) {
            outputs.push_back(point.x());
        }
        expectSpacedAndInset(outputs, g.bodyWidth);

        p.masks.assign(count, true);
        const VerticalGeometry sides = computeVerticalGeometry(p);
        std::vector<double> masks;
        for (const QPointF& point : sides.inputPoints) {
            masks.push_back(point.y());
        }
        expectSpacedAndInset(masks, sides.bodyHeight);
    }
}

TEST(VerticalLayoutGeometry, PortsStayClearOfTheIcon)
{
    const VerticalGeometry g = computeVerticalGeometry(params(1));
    const double iconTop = (g.bodyHeight - kIconSize) / 2.;

    EXPECT_GT(iconTop - g.inputPoints[0].y(), 1.2 * kPortRadius);
    EXPECT_GT(g.outputPoints[0].y() - (iconTop + kIconSize), 1.2 * kPortRadius);
}

TEST(VerticalLayoutGeometry, TenInputsWidenTheBody)
{
    const VerticalGeometry g = computeVerticalGeometry(params(10));

    EXPECT_GT(g.bodyWidth, kWidth);
    EXPECT_DOUBLE_EQ(sideFor(10), g.bodyWidth);
    EXPECT_DOUBLE_EQ(kHeight, g.bodyHeight);
    expectTopRowSpread(g, 10);
}

TEST(VerticalLayoutGeometry, OutputLeavesFromTheBottomCentre)
{
    const VerticalGeometry g = computeVerticalGeometry(params(3));

    ASSERT_EQ(1u, g.outputPoints.size());
    EXPECT_DOUBLE_EQ(kWidth / 2., g.outputPoints[0].x());
    EXPECT_DOUBLE_EQ(kHeight, g.outputPoints[0].y());
    EXPECT_EQ(QPointF(0., 1.), g.outputTangents[0]);
}

TEST(VerticalLayoutGeometry, NamedOutputsSpreadAcrossTheBottom)
{
    VerticalGeometryParams p = params(1);
    p.outputNames = { "a", "b", "c", "d", "e", "f" };
    const VerticalGeometry g = computeVerticalGeometry(p);

    ASSERT_EQ(6u, g.outputPoints.size());
    EXPECT_DOUBLE_EQ(sideFor(6), g.bodyWidth);
    for (std::size_t i = 0; i < g.outputPoints.size(); ++i) {
        EXPECT_DOUBLE_EQ(g.bodyHeight, g.outputPoints[i].y()) << "output " << i;
    }
}

TEST(VerticalLayoutGeometry, MaskEntersFromTheRight)
{
    VerticalGeometryParams p = params(2);
    p.masks[1] = true;
    const VerticalGeometry g = computeVerticalGeometry(p);

    ASSERT_EQ(2u, g.inputPoints.size());
    EXPECT_DOUBLE_EQ(kWidth / 2., g.inputPoints[0].x());
    EXPECT_DOUBLE_EQ(0., g.inputPoints[0].y());
    EXPECT_DOUBLE_EQ(g.bodyWidth, g.inputPoints[1].x());
    EXPECT_DOUBLE_EQ(g.bodyHeight / 2., g.inputPoints[1].y());
    EXPECT_EQ(QPointF(1., 0.), g.inputTangents[1]);
}

TEST(VerticalLayoutGeometry, ManyMasksGrowTheBodyTaller)
{
    VerticalGeometryParams p = params(3);
    p.masks.assign(3, true);
    const VerticalGeometry g = computeVerticalGeometry(p);

    EXPECT_DOUBLE_EQ(sideFor(3), g.bodyHeight);
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(g.bodyWidth, g.inputPoints[i].x()) << "mask " << i;
    }
}

TEST(VerticalLayoutGeometry, VariadicAddsOneSpareAfterTheInputs)
{
    VerticalGeometryParams p = params(2);
    const VerticalGeometry plain = computeVerticalGeometry(p);
    p.variadic = true;
    const VerticalGeometry g = computeVerticalGeometry(p);

    EXPECT_FALSE(plain.hasSpare);
    ASSERT_TRUE(g.hasSpare);
    EXPECT_EQ(2u, g.inputPoints.size());
    EXPECT_NEAR(g.bodyWidth * 2.5 / 3., g.sparePoint.x(), 1e-9);
    EXPECT_DOUBLE_EQ(0., g.sparePoint.y());
    EXPECT_EQ(QPointF(0., -1.), g.spareTangent);
    EXPECT_GT(g.sparePoint.x(), g.inputPoints[1].x());
}

TEST(VerticalLayoutGeometry, VariadicSpareCountsTowardsTheWidth)
{
    VerticalGeometryParams p = params(9);
    p.variadic = true;
    const VerticalGeometry g = computeVerticalGeometry(p);

    EXPECT_DOUBLE_EQ(sideFor(10), g.bodyWidth);
}

TEST(VerticalLayoutHitTest, FindsTheNearestConnectorInReach)
{
    const std::vector<QPointF> points = { QPointF(0., 0.), QPointF(10., 0.), QPointF(20., 0.) };
    const std::vector<double> radii(3, 6.);
    double d2 = -1.;

    EXPECT_EQ(1, nearestConnectorPoint(points, radii, QPointF(8., 1.), &d2));
    EXPECT_DOUBLE_EQ(5., d2);
    EXPECT_EQ(2, nearestConnectorPoint(points, radii, QPointF(16., 0.)));
    EXPECT_EQ(0, nearestConnectorPoint(points, radii, QPointF(-3., -3.)));
}

TEST(VerticalLayoutHitTest, MissesOutsideEveryRadius)
{
    const std::vector<QPointF> points = { QPointF(0., 0.), QPointF(10., 0.) };
    const std::vector<double> radii(2, 4.);
    double d2 = -1.;

    EXPECT_EQ(-1, nearestConnectorPoint(points, radii, QPointF(5., 0.), &d2));
    EXPECT_DOUBLE_EQ(-1., d2);
    EXPECT_EQ(-1, nearestConnectorPoint(points, radii, QPointF(0., 4.5)));
    EXPECT_EQ(-1, nearestConnectorPoint(std::vector<QPointF>(), std::vector<double>(), QPointF()));
}

TEST(VerticalLayoutHitTest, EachConnectorHasItsOwnReach)
{
    const std::vector<QPointF> points = { QPointF(0., 0.), QPointF(10., 0.) };
    const std::vector<double> radii = { 2., 12. };

    EXPECT_EQ(1, nearestConnectorPoint(points, radii, QPointF(3., 0.)));
    EXPECT_EQ(0, nearestConnectorPoint(points, radii, QPointF(1., 0.)));
}

TEST(VerticalLayoutHitTest, APressJustOutsideTheDotTakesIt)
{
    VerticalGeometryParams p = params(3);
    p.variadic = true;
    const VerticalGeometry g = computeVerticalGeometry(p);
    std::vector<QPointF> points = g.inputPoints;
    points.push_back(g.sparePoint);
    points.push_back(g.outputPoints[0]);
    const std::vector<double> radii(points.size(), kHitRadius);
    const double outside = kPortRadius + 0.5 * (kHitRadius - kPortRadius);

    for (std::size_t i = 0; i < points.size(); ++i) {
        SCOPED_TRACE(i);
        const QPointF diagonal(outside / std::sqrt(2.), -outside / std::sqrt(2.));
        EXPECT_EQ((int)i, nearestConnectorPoint(points, radii, points[i] + diagonal));
        EXPECT_EQ((int)i, nearestConnectorPoint(points, radii, points[i] + QPointF(0., outside)));
        EXPECT_EQ(-1, nearestConnectorPoint(points, radii, points[i] + QPointF(0., -(kHitRadius + 0.5))));
    }
}

namespace {
std::vector<VerticalInputState>
tenInputs(const std::vector<int>& connected)
{
    std::vector<VerticalInputState> inputs(10);
    for (int i : connected) {
        inputs[i].connected = true;
    }

    return inputs;
}

std::vector<int>
inputsShownAs(const std::vector<VerticalInputShownEnum>& shown,
              VerticalInputShownEnum kind)
{
    std::vector<int> found;
    for (int i = 0; i < (int)shown.size(); ++i) {
        if (shown[i] == kind) {
            found.push_back(i);
        }
    }

    return found;
}
} // anon namespace

TEST(VerticalLayoutFold, TenInputsFoldButFewDoNot)
{
    EXPECT_TRUE(verticalInputsFold(10, false));
    EXPECT_TRUE(verticalInputsFold(VerticalMetrics::foldInputCount, false));
    EXPECT_FALSE(verticalInputsFold(VerticalMetrics::foldInputCount - 1, false));
    EXPECT_TRUE(verticalInputsFold(1, true));
}

TEST(VerticalLayoutFold, NothingConnectedShowsOnlyTheFirstAsSpare)
{
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({}), VariadicRun(), true);
    EXPECT_EQ(std::vector<int>(), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 0 }), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, OneConnectedShowsItAndTheNext)
{
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({ 0 }), VariadicRun(), true);
    EXPECT_EQ(std::vector<int>({ 0 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 1 }), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, ThreeConnectedShowThemAndTheNext)
{
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({ 0, 1, 2 }), VariadicRun(), true);
    EXPECT_EQ(std::vector<int>({ 0, 1, 2 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 3 }), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, AGapBeforeTheLastConnectedStaysShown)
{
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({ 0, 2, 5 }), VariadicRun(), true);
    EXPECT_EQ(std::vector<int>({ 0, 1, 2, 3, 4, 5 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 6 }), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, EveryInputConnectedLeavesNoSpare)
{
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }), VariadicRun(), true);
    EXPECT_EQ(10u, inputsShownAs(shown, eVerticalInputShown).size());
    EXPECT_EQ(std::vector<int>(), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, MasksAndUnfoldedNodesShowEveryListedInput)
{
    std::vector<VerticalInputState> inputs = tenInputs({ 1 });
    inputs[9].mask = true;
    inputs[4].listed = false;
    std::vector<VerticalInputShownEnum> shown = verticalShownInputs(inputs, VariadicRun(), true);
    EXPECT_EQ(std::vector<int>({ 0, 1, 9 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 2 }), inputsShownAs(shown, eVerticalInputSpare));

    shown = verticalShownInputs(inputs, VariadicRun(), false);
    EXPECT_EQ(std::vector<int>({ 0, 1, 2, 3, 5, 6, 7, 8, 9 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>(), inputsShownAs(shown, eVerticalInputSpare));
}

TEST(VerticalLayoutFold, TheBodyWidensWithTheShownConnectors)
{
    std::vector<double> widths;
    for (const std::vector<int>& connected : { std::vector<int>(), std::vector<int>({ 0, 1, 2 }), std::vector<int>({ 0, 1, 2, 3, 4, 5, 6 }) }) {
        const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs(connected), VariadicRun(), true);
        VerticalGeometryParams p = params(0);
        for (VerticalInputShownEnum s : shown) {
            if (s == eVerticalInputShown) {
                p.masks.push_back(false);
            } else if (s == eVerticalInputSpare) {
                p.variadic = true;
            }
        }
        widths.push_back(computeVerticalGeometry(p).bodyWidth);
    }
    EXPECT_DOUBLE_EQ(kWidth, widths[0]);
    EXPECT_LE(widths[0], widths[1]);
    EXPECT_LT(widths[1], widths[2]);
}

TEST(VerticalLayoutFold, AVariadicRunKeepsItsOwnSpare)
{
    VariadicRun run;
    run.first = 1;
    run.last = 9;
    run.lastConnected = 2;
    run.spare = 3;
    const std::vector<VerticalInputShownEnum> shown = verticalShownInputs(tenInputs({ 0, 2 }), run, true);
    EXPECT_EQ(std::vector<int>({ 0, 1, 2 }), inputsShownAs(shown, eVerticalInputShown));
    EXPECT_EQ(std::vector<int>({ 3 }), inputsShownAs(shown, eVerticalInputSpare));
}
