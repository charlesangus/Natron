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
const double kWidth = 80.;
const double kHeight = 34.;
const double kSpacing = 18.;
const double kPortRadius = 5.;
const double kInset = 6. + kPortRadius;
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

    EXPECT_GT(iconTop - g.inputPoints[0].y(), kPortRadius);
    EXPECT_GT(g.outputPoints[0].y() - (iconTop + kIconSize), kPortRadius);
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
