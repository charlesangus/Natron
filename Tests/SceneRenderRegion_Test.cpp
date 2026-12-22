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

TEST(SceneRenderRegionTest, EdgeDragClampsToBounds)
{
    const Point start = pixelOf({ 0.75, 0.5 });
    Point end = start;
    end.x += 400.;
    Rect r = drag(testFrame(), testRegion(), eHandleRight, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(1., r.xmax);
    EXPECT_DOUBLE_EQ(0.25, r.xmin);

    r = drag(testFrame(), testRegion(), eHandleRight, start, end, 0.01, overscanBounds());
    EXPECT_DOUBLE_EQ(1.5, r.xmax);
}

TEST(SceneRenderRegionTest, CornerDragClampsToBounds)
{
    const Point start = pixelOf({ 0.25, 0.25 });
    Point end = start;
    end.x -= 4000.;
    end.y -= 4000.;
    const Rect r = drag(testFrame(), testRegion(), eHandleBottomLeft, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(0., r.xmin);
    EXPECT_DOUBLE_EQ(0., r.ymin);
    EXPECT_DOUBLE_EQ(0.75, r.xmax);
    EXPECT_DOUBLE_EQ(0.75, r.ymax);
}

TEST(SceneRenderRegionTest, EdgeDragKeepsAnOverscanStart)
{
    const Rect wide = { 0.25, 0.25, 1.25, 0.75 };
    const Point start = pixelOf({ 1.25, 0.5 });
    Point end = start;
    end.x += 400.;
    Rect r = drag(testFrame(), wide, eHandleRight, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(1.25, r.xmax);

    end = start;
    end.x -= 40.;
    r = drag(testFrame(), wide, eHandleRight, start, end, 0.01, Rect { 0., 0., 1., 1. });
    EXPECT_DOUBLE_EQ(1.15, r.xmax);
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

namespace {
// A 36 x 24 camera conformed to a 3:2 image, shown in a viewport that keeps its vertical aperture.
FrameRect
cameraFrameIn(int viewportWidth,
              int viewportHeight)
{
    const double viewVertical = 24.;
    const double viewHorizontal = viewVertical * viewportWidth / viewportHeight;

    return frameInViewport(viewportWidth, viewportHeight, 36., 24., viewHorizontal, viewVertical);
}

void
expectPixels(const PixelRect& expected,
             const PixelRect& actual)
{
    EXPECT_EQ(expected.x0, actual.x0);
    EXPECT_EQ(expected.y0, actual.y0);
    EXPECT_EQ(expected.x1, actual.x1);
    EXPECT_EQ(expected.y1, actual.y1);
}
} // namespace

TEST(SceneRenderRegionTest, ViewWindowIsTheRegionsPixelsInTheViewport)
{
    const FrameRect frame = cameraFrameIn(800, 400);
    ViewWindow window;
    ASSERT_TRUE(viewWindow(800, 400, frame, testRegion(), &window));
    EXPECT_EQ(800, window.viewWidth);
    EXPECT_EQ(400, window.viewHeight);
    expectPixels({ 250, 100, 550, 300 }, window.pixels);
}

TEST(SceneRenderRegionTest, ViewWindowKeepsDataWindowCoordinatesOnResize)
{
    const int sizes[][2] = { { 800, 400 }, { 1200, 400 }, { 800, 800 }, { 1921, 1079 } };
    for (const int* size : sizes) {
        const FrameRect frame = cameraFrameIn(size[0], size[1]);
        ViewWindow window;
        ASSERT_TRUE(viewWindow(size[0], size[1], frame, testRegion(), &window));
        // The window encloses the region's pixels by less than one pixel on each side.
        const Rect exact = ndcToPixelRect(frame, testRegion());
        EXPECT_LE(window.pixels.x0, exact.xmin);
        EXPECT_GT(window.pixels.x0, exact.xmin - 1.);
        EXPECT_LE(window.pixels.y0, exact.ymin);
        EXPECT_GT(window.pixels.y0, exact.ymin - 1.);
        EXPECT_GE(window.pixels.x1, exact.xmax);
        EXPECT_LT(window.pixels.x1, exact.xmax + 1.);
        EXPECT_GE(window.pixels.y1, exact.ymax);
        EXPECT_LT(window.pixels.y1, exact.ymax + 1.);
    }
    const FrameRect wide = cameraFrameIn(1200, 400);
    ViewWindow window;
    ASSERT_TRUE(viewWindow(1200, 400, wide, testRegion(), &window));
    expectPixels({ 450, 100, 750, 300 }, window.pixels);
    const FrameRect tall = cameraFrameIn(800, 800);
    ASSERT_TRUE(viewWindow(800, 800, tall, testRegion(), &window));
    expectPixels({ 100, 200, 700, 600 }, window.pixels);
}

TEST(SceneRenderRegionTest, ViewWindowRendersOverscanPastTheFrame)
{
    const FrameRect frame = cameraFrameIn(800, 400);
    const Rect overscan { -0.125, 0., 1.125, 1. };
    ViewWindow window;
    ASSERT_TRUE(viewWindow(800, 400, frame, overscan, &window));
    expectPixels({ 25, 0, 775, 400 }, window.pixels);
    EXPECT_LT(window.pixels.x0, frame.x);
    EXPECT_GT(window.pixels.x1, frame.x + frame.width);
}

TEST(SceneRenderRegionTest, ViewWindowClipsToTheViewport)
{
    const FrameRect frame = cameraFrameIn(800, 400);
    const Rect partly { -0.5, -0.25, 0.5, 0.5 };
    ViewWindow window;
    ASSERT_TRUE(viewWindow(800, 400, frame, partly, &window));
    expectPixels({ 0, 0, 400, 200 }, window.pixels);

    const Rect outside { 1.5, 0., 2., 1. };
    EXPECT_FALSE(viewWindow(800, 400, frame, outside, &window));
    EXPECT_FALSE(window.isSet());

    EXPECT_FALSE(viewWindow(0, 400, frame, testRegion(), &window));
    EXPECT_FALSE(window.isSet());
}

TEST(SceneRenderRegionTest, CompositeRectPlacesTheRender)
{
    expectPixels({ 0, 0, 800, 400 }, compositeRect(ViewWindow(), 800, 400));

    ViewWindow window;
    window.viewWidth = 800;
    window.viewHeight = 400;
    window.pixels = { 250, 100, 550, 300 };
    expectPixels({ 250, 100, 550, 300 }, compositeRect(window, 800, 400));
    // A render from before the viewport doubled is stretched with it until the next one lands.
    expectPixels({ 500, 200, 1100, 600 }, compositeRect(window, 1600, 800));
}
