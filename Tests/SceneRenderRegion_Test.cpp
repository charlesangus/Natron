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

#include "Global/Macros.h"

#include <gtest/gtest.h>

#include "Gui/SceneRenderRegion.h"

NATRON_NAMESPACE_USING

namespace {
using namespace SceneRenderRegion;

FrameRect
testFrame()
{
    FrameRect f;
    f.x = 100.;
    f.y = 50.;
    f.width = 400.;
    f.height = 200.;
    return f;
}

Rect
testRegion()
{
    return { 0.25, 0.25, 0.75, 0.75 };
}

Rect
overscanBounds()
{
    return { -0.5, -0.5, 1.5, 1.5 };
}

Point
pixelOf(const Point& ndc)
{
    return ndcToPixel(testFrame(), ndc);
}
} // namespace

TEST(SceneRenderRegionTest, HitTestsEveryHandle)
{
    const Rect region = testRegion();
    const HandleEnum handles[] = { eHandleLeft, eHandleRight, eHandleBottom, eHandleTop,
                                   eHandleBottomLeft, eHandleBottomRight, eHandleTopLeft, eHandleTopRight };
    for (const HandleEnum handle : handles) {
        Point at = pixelOf(handlePosition(region, handle));
        at.x += 2.;
        at.y -= 2.;
        EXPECT_EQ(handle, hitTest(testFrame(), region, at, 6.));
    }
}

TEST(SceneRenderRegionTest, HitTestBodyAndMiss)
{
    const Rect region = testRegion();
    EXPECT_EQ(eHandleBody, hitTest(testFrame(), region, pixelOf({ 0.5, 0.5 }), 6.));
    EXPECT_EQ(eHandleNone, hitTest(testFrame(), region, pixelOf({ 0.1, 0.1 }), 6.));
    EXPECT_EQ(eHandleNone, hitTest(testFrame(), region, pixelOf({ 0.9, 0.5 }), 6.));
}

TEST(SceneRenderRegionTest, HandleBeyondToleranceFallsToBody)
{
    const Rect region = testRegion();
    Point at = pixelOf(handlePosition(region, eHandleLeft));
    at.x += 20.;
    EXPECT_EQ(eHandleBody, hitTest(testFrame(), region, at, 6.));
}

TEST(SceneRenderRegionTest, CornerDragMovesTwoEdges)
{
    const Point start = pixelOf({ 0.75, 0.75 });
    Point end = start;
    end.x += 40.;
    end.y -= 20.;
    const Rect r = drag(testFrame(), testRegion(), eHandleTopRight, start, end, 0.01, overscanBounds());
    EXPECT_DOUBLE_EQ(0.25, r.xmin);
    EXPECT_DOUBLE_EQ(0.25, r.ymin);
    EXPECT_DOUBLE_EQ(0.85, r.xmax);
    EXPECT_DOUBLE_EQ(0.65, r.ymax);
}

TEST(SceneRenderRegionTest, EdgeDragMovesOneEdge)
{
    const Point start = pixelOf({ 0.25, 0.5 });
    Point end = start;
    end.x -= 40.;
    end.y += 30.;
    const Rect r = drag(testFrame(), testRegion(), eHandleLeft, start, end, 0.01, overscanBounds());
    EXPECT_DOUBLE_EQ(0.15, r.xmin);
    EXPECT_DOUBLE_EQ(0.25, r.ymin);
    EXPECT_DOUBLE_EQ(0.75, r.xmax);
    EXPECT_DOUBLE_EQ(0.75, r.ymax);
}

TEST(SceneRenderRegionTest, EdgeDragMayEnterOverscan)
{
    const Point start = pixelOf({ 0.75, 0.5 });
    Point end = start;
    end.x += 400.;
    const Rect r = drag(testFrame(), testRegion(), eHandleRight, start, end, 0.01, overscanBounds());
    EXPECT_DOUBLE_EQ(1.75, r.xmax);
}

TEST(SceneRenderRegionTest, BodyDragTranslates)
{
    const Point start = pixelOf({ 0.5, 0.5 });
    Point end = start;
    end.x += 40.;
    end.y += 20.;
    const Rect r = drag(testFrame(), testRegion(), eHandleBody, start, end, 0.01, overscanBounds());
    EXPECT_DOUBLE_EQ(0.35, r.xmin);
    EXPECT_DOUBLE_EQ(0.35, r.ymin);
    EXPECT_DOUBLE_EQ(0.85, r.xmax);
    EXPECT_DOUBLE_EQ(0.85, r.ymax);
}

TEST(SceneRenderRegionTest, BodyDragClampsToBounds)
{
    const Point start = pixelOf({ 0.5, 0.5 });
    Point end = start;
    end.x += 4000.;
    end.y -= 4000.;
    const Rect r = drag(testFrame(), testRegion(), eHandleBody, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(0.5, r.xmin);
    EXPECT_DOUBLE_EQ(1., r.xmax);
    EXPECT_DOUBLE_EQ(0., r.ymin);
    EXPECT_DOUBLE_EQ(0.5, r.ymax);
}

TEST(SceneRenderRegionTest, BodyDragHoldsWhenRegionExceedsBounds)
{
    const Rect big = { -0.5, -0.5, 1.5, 1.5 };
    const Point start = pixelOf({ 0.5, 0.5 });
    Point end = start;
    end.x += 100.;
    const Rect r = drag(testFrame(), big, eHandleBody, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(big.xmin, r.xmin);
    EXPECT_DOUBLE_EQ(big.xmax, r.xmax);
}

TEST(SceneRenderRegionTest, MinimumSizeHoldsPastTheOppositeEdge)
{
    const double minSize = 0.05;
    Point start = pixelOf({ 0.25, 0.25 });
    Point end = pixelOf({ 0.9, 0.9 });
    Rect r = drag(testFrame(), testRegion(), eHandleBottomLeft, start, end, minSize, overscanBounds());
    EXPECT_DOUBLE_EQ(0.75 - minSize, r.xmin);
    EXPECT_DOUBLE_EQ(0.75 - minSize, r.ymin);

    start = pixelOf({ 0.75, 0.75 });
    end = pixelOf({ -0.4, -0.4 });
    r = drag(testFrame(), testRegion(), eHandleTopRight, start, end, minSize, overscanBounds());
    EXPECT_DOUBLE_EQ(0.25 + minSize, r.xmax);
    EXPECT_DOUBLE_EQ(0.25 + minSize, r.ymax);
}

TEST(SceneRenderRegionTest, PixelRectRoundsOutward)
{
    FrameRect f;
    f.x = 0.;
    f.y = 0.;
    f.width = 100.;
    f.height = 100.;
    const PixelRect p = pixelRect(f, Rect { 0.104, 0.206, 0.501, 0.899 });
    EXPECT_EQ(10, p.x0);
    EXPECT_EQ(20, p.y0);
    EXPECT_EQ(51, p.x1);
    EXPECT_EQ(90, p.y1);
}

TEST(SceneRenderRegionTest, PixelRectKeepsExactEdges)
{
    const PixelRect p = pixelRect(testFrame(), Rect { 0., 0., 1., 1. });
    EXPECT_EQ(100, p.x0);
    EXPECT_EQ(50, p.y0);
    EXPECT_EQ(500, p.x1);
    EXPECT_EQ(250, p.y1);
}

TEST(SceneRenderRegionTest, NdcPixelRoundTrip)
{
    const Rect region = { -0.2, 0.1, 1.3, 0.9 };
    const Rect back = pixelToNdcRect(testFrame(), ndcToPixelRect(testFrame(), region));
    EXPECT_NEAR(region.xmin, back.xmin, 1e-12);
    EXPECT_NEAR(region.ymin, back.ymin, 1e-12);
    EXPECT_NEAR(region.xmax, back.xmax, 1e-12);
    EXPECT_NEAR(region.ymax, back.ymax, 1e-12);
}

TEST(SceneRenderRegionTest, FrameInViewportCentresTheConformedFrame)
{
    // A frame half as wide as the view and as tall.
    const FrameRect f = frameInViewport(800., 400., 18., 24., 36., 24.);
    EXPECT_DOUBLE_EQ(200., f.x);
    EXPECT_DOUBLE_EQ(0., f.y);
    EXPECT_DOUBLE_EQ(400., f.width);
    EXPECT_DOUBLE_EQ(400., f.height);

    const FrameRect same = frameInViewport(800., 400., 36., 24., 36., 24.);
    EXPECT_DOUBLE_EQ(0., same.x);
    EXPECT_DOUBLE_EQ(0., same.y);
    EXPECT_DOUBLE_EQ(800., same.width);
    EXPECT_DOUBLE_EQ(400., same.height);

    // An empty view window fills the viewport rather than dividing by zero.
    const FrameRect empty = frameInViewport(800., 400., 18., 24., 0., 24.);
    EXPECT_DOUBLE_EQ(800., empty.width);
    EXPECT_DOUBLE_EQ(400., empty.height);
}
