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

#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"

NATRON_NAMESPACE_USING

namespace {
constexpr double kTolerance = 1e-6;

struct Point {
    double x;
    double y;
};

Point
map(const PaintThrough::Placement& placement,
    double inputAspect,
    double sessionAspect,
    double u,
    double v)
{
    const PaintThrough::Matrix3 m = PaintThrough::placementToPaintSpace(placement, inputAspect, sessionAspect);
    Point p;
    PaintThrough::applyMatrix(m, u, v, &p.x, &p.y);

    return p;
}

const double kAspects[] = { 1., 16. / 9., 9. / 16. };
} // namespace

TEST(PaintThroughTest, IdentityMapsCentreToPaintSpaceCentre)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const Point p = map(PaintThrough::Placement(), 16. / 9., aspect, 0.5, 0.5);
        EXPECT_NEAR((bounds.x1 + bounds.x2) / 2., p.x, kTolerance);
        EXPECT_NEAR((bounds.y1 + bounds.y2) / 2., p.y, kTolerance);
    }
}

TEST(PaintThroughTest, IdentityFitsInputToViewHeight)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const Point low = map(PaintThrough::Placement(), 2., aspect, 0., 0.);
        const Point high = map(PaintThrough::Placement(), 2., aspect, 1., 1.);
        EXPECT_NEAR(bounds.y1, low.y, kTolerance);
        EXPECT_NEAR(bounds.y2, high.y, kTolerance);
        EXPECT_NEAR(2. * bounds.height(), high.x - low.x, kTolerance);
    }
}

TEST(PaintThroughTest, RotateNinetyDegreesTurnsCornersCounterClockwise)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double cx = (bounds.x1 + bounds.x2) / 2.;
        const double cy = (bounds.y1 + bounds.y2) / 2.;
        const double h = bounds.height();
        PaintThrough::Placement placement;
        placement.rotateDegrees = 90.;
        // The bottom-right corner, (+h, -h/2) from the centre, turns to (+h/2, +w/2).
        const Point p = map(placement, 2., aspect, 1., 0.);
        EXPECT_NEAR(cx + h / 2., p.x, kTolerance);
        EXPECT_NEAR(cy + h, p.y, kTolerance);
    }
}

TEST(PaintThroughTest, ScaleByTwoDoublesDistanceFromCentre)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double cx = (bounds.x1 + bounds.x2) / 2.;
        const double cy = (bounds.y1 + bounds.y2) / 2.;
        const double h = bounds.height();
        PaintThrough::Placement placement;
        placement.scale[0] = 2.;
        placement.scale[1] = 2.;
        const Point p = map(placement, 1., aspect, 1., 1.);
        EXPECT_NEAR(cx + h, p.x, kTolerance);
        EXPECT_NEAR(cy + h, p.y, kTolerance);
    }
}

TEST(PaintThroughTest, TranslateIsInViewHeights)
{
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        PaintThrough::Placement placement;
        placement.translate[0] = 0.25;
        placement.translate[1] = -0.5;
        const Point p = map(placement, 1., aspect, 0.5, 0.5);
        EXPECT_NEAR((bounds.x1 + bounds.x2) / 2. + 0.25 * bounds.height(), p.x, kTolerance);
        EXPECT_NEAR((bounds.y1 + bounds.y2) / 2. - 0.5 * bounds.height(), p.y, kTolerance);
    }
}

TEST(PaintThroughTest, RotatedAndScaledPlacementAgreesAcrossAspects)
{
    PaintThrough::Placement placement;
    placement.rotateDegrees = 90.;
    placement.scale[0] = 2.;
    placement.scale[1] = 2.;
    placement.translate[0] = 0.1;
    placement.translate[1] = -0.2;
    for (double aspect : kAspects) {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(aspect);
        const double h = bounds.height();
        const Point p = map(placement, 1., aspect, 1., 0.);
        // Relative to the view's centre and in view heights, the corner lands at the same place:
        // (+h/2, -h/2) scaled by 2 and turned 90 degrees is (+h, +h), then moved.
        EXPECT_NEAR(1. + 0.1, (p.x - (bounds.x1 + bounds.x2) / 2.) / h, 1e-3);
        EXPECT_NEAR(1. - 0.2, (p.y - (bounds.y1 + bounds.y2) / 2.) / h, 1e-3);
    }
}
