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

#include "Gui/PaintThroughHandles.h"

NATRON_NAMESPACE_USING

namespace {
PaintThroughHandles::View
makeView()
{
    PaintThroughHandles::View view;

    view.inputAspect = 1.5;
    view.width = 1000.;
    view.height = 500.;

    return view;
}

PaintThroughHandles::HandlePosition
find(const PaintThrough::Placement& placement,
     PaintThroughHandles::HandleEnum handle)
{
    const std::vector<PaintThroughHandles::HandlePosition> all = PaintThroughHandles::computeHandles(placement, makeView());

    for (const PaintThroughHandles::HandlePosition& position : all) {
        if (position.handle == handle) {
            return position;
        }
    }

    return PaintThroughHandles::HandlePosition();
}
} // namespace

TEST(PaintThroughHandlesTest, EveryHandleHitTestsAtItsCentre)
{
    PaintThrough::Placement placement;

    placement.translate[0] = 0.05;
    placement.rotateDegrees = 20.;
    placement.scale[0] = 0.6;
    placement.scale[1] = 0.8;
    const PaintThroughHandles::View view = makeView();
    const std::vector<PaintThroughHandles::HandlePosition> all = PaintThroughHandles::computeHandles(placement, view);

    ASSERT_EQ((size_t)PaintThroughHandles::eHandleCount, all.size());
    for (const PaintThroughHandles::HandlePosition& position : all) {
        EXPECT_EQ(position.handle, PaintThroughHandles::hitTest(placement, view, position.x, position.y));
    }
}

TEST(PaintThroughHandlesTest, HandlesSitAtTheDrawnImageEdges)
{
    const PaintThrough::Placement placement;

    // 1.5 wide by 1 high in view heights, centred in a 1000x500 view.
    const PaintThroughHandles::HandlePosition centre = find(placement, PaintThroughHandles::eHandleTranslate);
    const PaintThroughHandles::HandlePosition topRight = find(placement, PaintThroughHandles::eHandleCornerTopRight);
    const PaintThroughHandles::HandlePosition lever = find(placement, PaintThroughHandles::eHandleRotate);

    EXPECT_NEAR(500., centre.x, 1e-6);
    EXPECT_NEAR(250., centre.y, 1e-6);
    EXPECT_NEAR(875., topRight.x, 1e-6);
    EXPECT_NEAR(0., topRight.y, 1e-6);
    EXPECT_NEAR(500., lever.x, 1e-6);
    EXPECT_NEAR(-PaintThroughHandles::kLeverLengthPixels, lever.y, 1e-6);
}

TEST(PaintThroughHandlesTest, TheInteriorAndTheOutsideAreNotHandles)
{
    const PaintThrough::Placement placement;
    const PaintThroughHandles::View view = makeView();

    EXPECT_EQ(PaintThroughHandles::eHandleNone, PaintThroughHandles::hitTest(placement, view, 600., 300.));
    EXPECT_EQ(PaintThroughHandles::eHandleNone, PaintThroughHandles::hitTest(placement, view, 300., 100.));
    EXPECT_EQ(PaintThroughHandles::eHandleNone, PaintThroughHandles::hitTest(placement, view, 20., 480.));
}

TEST(PaintThroughHandlesTest, TranslateDragMovesByViewHeights)
{
    const PaintThrough::Placement press;
    const PaintThroughHandles::View view = makeView();
    const PaintThrough::Placement result = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleTranslate, press, view, 500., 250., 600., 300.);

    EXPECT_NEAR(0.2, result.translate[0], 1e-9);
    EXPECT_NEAR(-0.1, result.translate[1], 1e-9);
    EXPECT_DOUBLE_EQ(1., result.scale[0]);
    EXPECT_DOUBLE_EQ(0., result.rotateDegrees);
}

TEST(PaintThroughHandlesTest, CornerDragScalesUniformlyAboutTheCentre)
{
    const PaintThrough::Placement press;
    const PaintThroughHandles::View view = makeView();
    const PaintThroughHandles::HandlePosition corner = find(press, PaintThroughHandles::eHandleCornerTopRight);
    const PaintThrough::Placement result = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleCornerTopRight, press, view,
                                                                       corner.x, corner.y,
                                                                       500. + 2. * (corner.x - 500.), 250. + 2. * (corner.y - 250.));

    EXPECT_NEAR(2., result.scale[0], 1e-9);
    EXPECT_NEAR(2., result.scale[1], 1e-9);
    EXPECT_NEAR(0., result.translate[0], 1e-12);
}

TEST(PaintThroughHandlesTest, EdgeDragScalesOneAxis)
{
    const PaintThrough::Placement press;
    const PaintThroughHandles::View view = makeView();
    const PaintThroughHandles::HandlePosition right = find(press, PaintThroughHandles::eHandleEdgeRight);
    const PaintThrough::Placement wider = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleEdgeRight, press, view,
                                                                      right.x, right.y, 500. + 0.5 * (right.x - 500.), right.y + 40.);

    EXPECT_NEAR(0.5, wider.scale[0], 1e-9);
    EXPECT_DOUBLE_EQ(1., wider.scale[1]);

    const PaintThroughHandles::HandlePosition top = find(press, PaintThroughHandles::eHandleEdgeTop);
    const PaintThrough::Placement taller = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleEdgeTop, press, view,
                                                                       top.x, top.y, top.x + 30., 250. + 1.5 * (top.y - 250.));

    EXPECT_DOUBLE_EQ(1., taller.scale[0]);
    EXPECT_NEAR(1.5, taller.scale[1], 1e-9);
}

TEST(PaintThroughHandlesTest, EdgeDragFollowsTheRotatedAxis)
{
    PaintThrough::Placement press;

    press.rotateDegrees = 90.;
    const PaintThroughHandles::View view = makeView();
    const PaintThroughHandles::HandlePosition right = find(press, PaintThroughHandles::eHandleEdgeRight);
    // Rotated a quarter turn counter-clockwise, the right edge points up the screen.
    const PaintThrough::Placement result = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleEdgeRight, press, view,
                                                                       right.x, right.y, right.x, 250. + 2. * (right.y - 250.));

    EXPECT_NEAR(2., result.scale[0], 1e-9);
    EXPECT_NEAR(1., result.scale[1], 1e-9);
}

TEST(PaintThroughHandlesTest, LeverDragRotatesCounterClockwise)
{
    const PaintThrough::Placement press;
    const PaintThroughHandles::View view = makeView();
    const PaintThroughHandles::HandlePosition lever = find(press, PaintThroughHandles::eHandleRotate);
    const double radius = 250. - lever.y;
    const PaintThrough::Placement clockwise = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleRotate, press, view,
                                                                          lever.x, lever.y, 500. + radius, 250.);
    const PaintThrough::Placement counter = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleRotate, press, view,
                                                                        lever.x, lever.y, 500. - radius, 250.);

    EXPECT_NEAR(-90., clockwise.rotateDegrees, 1e-9);
    EXPECT_NEAR(90., counter.rotateDegrees, 1e-9);
}

TEST(PaintThroughHandlesTest, NoHandleLeavesThePlacementAlone)
{
    PaintThrough::Placement press;

    press.translate[1] = 0.3;
    const PaintThrough::Placement result = PaintThroughHandles::dragTo(PaintThroughHandles::eHandleNone, press, makeView(), 10., 10., 90., 90.);

    EXPECT_DOUBLE_EQ(0.3, result.translate[1]);
    EXPECT_DOUBLE_EQ(1., result.scale[0]);
}
