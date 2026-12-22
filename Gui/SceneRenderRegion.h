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

#ifndef NATRON_GUI_SCENERENDERREGION_H
#define NATRON_GUI_SCENERENDERREGION_H

#include "Global/Macros.h"

// The scene viewer's render region, free of GL, USD and Qt: a rectangle in the render camera's
// Data Window NDC (origin lower-left, y up, 0..1 spanning the conformed frame, values outside it are
// overscan) with eight handles and a body, hit testing in viewport pixels and dragging. Viewport
// pixels here are bottom-up (y up, like GL window coordinates); the caller flips Qt's top-down y.

NATRON_NAMESPACE_ENTER

namespace SceneRenderRegion {
struct Rect {
    double xmin = 0.;
    double ymin = 0.;
    double xmax = 1.;
    double ymax = 1.;
};

struct Point {
    double x = 0.;
    double y = 0.;
};

// Where NDC 0..1 lands in the viewport, in bottom-up viewport pixels.
struct FrameRect {
    double x = 0.;
    double y = 0.;
    double width = 1.;
    double height = 1.;
};

struct PixelRect {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
};

enum HandleEnum {
    eHandleNone = 0,
    eHandleBody,
    eHandleLeft,
    eHandleRight,
    eHandleBottom,
    eHandleTop,
    eHandleBottomLeft,
    eHandleBottomRight,
    eHandleTopLeft,
    eHandleTopRight
};

/**
 * @brief Where the frame lands in a viewport of viewportWidth x viewportHeight pixels, when the
 * frame's screen window is frameWidth x frameHeight and the viewport shows a window of viewWidth x
 * viewHeight in the same units, both centred alike: two conformed windows of one camera keep its
 * aperture offset as their centre. A frame of the same size as the view fills the viewport.
 **/
FrameRect frameInViewport(double viewportWidth,
                          double viewportHeight,
                          double frameWidth,
                          double frameHeight,
                          double viewWidth,
                          double viewHeight);

Point ndcToPixel(const FrameRect& frame, const Point& ndc);
Point pixelToNdc(const FrameRect& frame, const Point& pixel);

Rect ndcToPixelRect(const FrameRect& frame, const Rect& region);
Rect pixelToNdcRect(const FrameRect& frame, const Rect& pixels);

// The smallest whole-pixel rectangle that contains the region; x1 and y1 are exclusive.
PixelRect pixelRect(const FrameRect& frame, const Rect& region);

// The part of a viewWidth x viewHeight viewport a render covers, in its bottom-up pixels; x1 and y1
// are exclusive. With no viewport size it covers the whole viewport.
struct ViewWindow {
    int viewWidth = 0;
    int viewHeight = 0;
    PixelRect pixels;

    bool isSet() const { return (viewWidth > 0) && (viewHeight > 0); }
};

/**
 * @brief The window of a viewportWidth x viewportHeight viewport a render of region shows, frame
 * placing region's NDC: region's enclosing pixels, clipped to the viewport, since the pixels past
 * its edges are never seen. False, with *window unset, when none of them are in the viewport.
 **/
bool viewWindow(int viewportWidth, int viewportHeight, const FrameRect& frame, const Rect& region, ViewWindow* window);

/**
 * @brief Where a render of window lands in a viewWidth x viewHeight viewport: its pixels, or the
 * whole viewport when window is unset. A window of a viewport of another size, one rendered
 * before a resize, is scaled with the viewport, as a whole-viewport render is stretched over it.
 **/
PixelRect compositeRect(const ViewWindow& window, int viewWidth, int viewHeight);

// The handle's position in NDC; the body's is the region's centre.
Point handlePosition(const Rect& region, HandleEnum handle);

// The handle whose point is nearest the pixel and within tolerancePixels, else the body when the
// pixel is inside the region, else eHandleNone.
HandleEnum hitTest(const FrameRect& frame, const Rect& region, const Point& pixel, double tolerancePixels);

// The region after dragging handle from startPixel to currentPixel, with startRegion the region
// when the drag began. An edge or corner stops minSize (NDC) short of the opposite edge so the
// region never goes empty, and goes no further out than bounds (or than its start, when that is
// already past them); the body moves freely until it meets bounds.
Rect drag(const FrameRect& frame,
          const Rect& startRegion,
          HandleEnum handle,
          const Point& startPixel,
          const Point& currentPixel,
          double minSize,
          const Rect& bounds);
} // namespace SceneRenderRegion

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENERENDERREGION_H
