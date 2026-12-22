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

#include "Gui/SceneRenderRegion.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace SceneRenderRegion {
namespace {
    bool
    frameIsUsable(const FrameRect& frame)
    {
        return frame.width > 0. && frame.height > 0.;
    }

    double
    clampDelta(double delta, double lowest, double highest)
    {
        // A region wider than the bounds has no room to move on that axis.
        if (lowest > highest) {
            return 0.;
        }
        return std::min(std::max(delta, lowest), highest);
    }
} // namespace

FrameRect
frameInViewport(double viewportWidth,
                double viewportHeight,
                double frameWidth,
                double frameHeight,
                double viewWidth,
                double viewHeight)
{
    FrameRect f;
    if (!(viewWidth > 0.) || !(viewHeight > 0.)) {
        f.x = 0.;
        f.y = 0.;
        f.width = viewportWidth;
        f.height = viewportHeight;
        return f;
    }
    f.width = viewportWidth * frameWidth / viewWidth;
    f.height = viewportHeight * frameHeight / viewHeight;
    f.x = (viewportWidth - f.width) * 0.5;
    f.y = (viewportHeight - f.height) * 0.5;
    return f;
}

Point
ndcToPixel(const FrameRect& frame, const Point& ndc)
{
    Point p;
    p.x = frame.x + ndc.x * frame.width;
    p.y = frame.y + ndc.y * frame.height;
    return p;
}

Point
pixelToNdc(const FrameRect& frame, const Point& pixel)
{
    Point p;
    if (!frameIsUsable(frame)) {
        return p;
    }
    p.x = (pixel.x - frame.x) / frame.width;
    p.y = (pixel.y - frame.y) / frame.height;
    return p;
}

Rect
ndcToPixelRect(const FrameRect& frame, const Rect& region)
{
    const Point lo = ndcToPixel(frame, { region.xmin, region.ymin });
    const Point hi = ndcToPixel(frame, { region.xmax, region.ymax });
    return { lo.x, lo.y, hi.x, hi.y };
}

Rect
pixelToNdcRect(const FrameRect& frame, const Rect& pixels)
{
    const Point lo = pixelToNdc(frame, { pixels.xmin, pixels.ymin });
    const Point hi = pixelToNdc(frame, { pixels.xmax, pixels.ymax });
    return { lo.x, lo.y, hi.x, hi.y };
}

PixelRect
pixelRect(const FrameRect& frame, const Rect& region)
{
    const Rect px = ndcToPixelRect(frame, region);
    PixelRect out;
    out.x0 = static_cast<int>(std::floor(px.xmin));
    out.y0 = static_cast<int>(std::floor(px.ymin));
    out.x1 = static_cast<int>(std::ceil(px.xmax));
    out.y1 = static_cast<int>(std::ceil(px.ymax));
    return out;
}

bool
viewWindow(int viewportWidth, int viewportHeight, const FrameRect& frame, const Rect& region, ViewWindow* window)
{
    *window = ViewWindow();
    if ((viewportWidth <= 0) || (viewportHeight <= 0)) {
        return false;
    }
    const PixelRect enclosing = pixelRect(frame, region);
    PixelRect clipped;
    clipped.x0 = std::max(enclosing.x0, 0);
    clipped.y0 = std::max(enclosing.y0, 0);
    clipped.x1 = std::min(enclosing.x1, viewportWidth);
    clipped.y1 = std::min(enclosing.y1, viewportHeight);
    if ((clipped.x1 <= clipped.x0) || (clipped.y1 <= clipped.y0)) {
        return false;
    }
    window->viewWidth = viewportWidth;
    window->viewHeight = viewportHeight;
    window->pixels = clipped;
    return true;
}

PixelRect
compositeRect(const ViewWindow& window, int viewWidth, int viewHeight)
{
    PixelRect out;
    if (!window.isSet()) {
        out.x1 = viewWidth;
        out.y1 = viewHeight;
        return out;
    }
    if ((window.viewWidth == viewWidth) && (window.viewHeight == viewHeight)) {
        return window.pixels;
    }
    const double sx = static_cast<double>(viewWidth) / window.viewWidth;
    const double sy = static_cast<double>(viewHeight) / window.viewHeight;
    out.x0 = static_cast<int>(std::lround(window.pixels.x0 * sx));
    out.y0 = static_cast<int>(std::lround(window.pixels.y0 * sy));
    out.x1 = static_cast<int>(std::lround(window.pixels.x1 * sx));
    out.y1 = static_cast<int>(std::lround(window.pixels.y1 * sy));
    return out;
}

Point
handlePosition(const Rect& region, HandleEnum handle)
{
    const double cx = 0.5 * (region.xmin + region.xmax);
    const double cy = 0.5 * (region.ymin + region.ymax);
    switch (handle) {
    case eHandleLeft:
        return { region.xmin, cy };
    case eHandleRight:
        return { region.xmax, cy };
    case eHandleBottom:
        return { cx, region.ymin };
    case eHandleTop:
        return { cx, region.ymax };
    case eHandleBottomLeft:
        return { region.xmin, region.ymin };
    case eHandleBottomRight:
        return { region.xmax, region.ymin };
    case eHandleTopLeft:
        return { region.xmin, region.ymax };
    case eHandleTopRight:
        return { region.xmax, region.ymax };
    case eHandleBody:
    case eHandleNone:
        break;
    }
    return { cx, cy };
}

HandleEnum
hitTest(const FrameRect& frame, const Rect& region, const Point& pixel, double tolerancePixels)
{
    static const HandleEnum kHandles[] = { eHandleBottomLeft, eHandleBottomRight, eHandleTopLeft, eHandleTopRight,
                                           eHandleLeft, eHandleRight, eHandleBottom, eHandleTop };
    HandleEnum best = eHandleNone;
    double bestDistance = tolerancePixels * tolerancePixels;
    for (const HandleEnum handle : kHandles) {
        const Point at = ndcToPixel(frame, handlePosition(region, handle));
        const double dx = pixel.x - at.x;
        const double dy = pixel.y - at.y;
        const double distance = dx * dx + dy * dy;
        if (distance <= bestDistance) {
            bestDistance = distance;
            best = handle;
        }
    }
    if (best != eHandleNone) {
        return best;
    }
    const Rect px = ndcToPixelRect(frame, region);
    if (pixel.x >= px.xmin && pixel.x <= px.xmax && pixel.y >= px.ymin && pixel.y <= px.ymax) {
        return eHandleBody;
    }
    return eHandleNone;
}

Rect
drag(const FrameRect& frame,
     const Rect& startRegion,
     HandleEnum handle,
     const Point& startPixel,
     const Point& currentPixel,
     double minSize,
     const Rect& bounds)
{
    if (!frameIsUsable(frame) || handle == eHandleNone) {
        return startRegion;
    }
    const double dx = (currentPixel.x - startPixel.x) / frame.width;
    const double dy = (currentPixel.y - startPixel.y) / frame.height;
    Rect r = startRegion;

    if (handle == eHandleBody) {
        const double mx = clampDelta(dx, bounds.xmin - r.xmin, bounds.xmax - r.xmax);
        const double my = clampDelta(dy, bounds.ymin - r.ymin, bounds.ymax - r.ymax);
        r.xmin += mx;
        r.xmax += mx;
        r.ymin += my;
        r.ymax += my;
        return r;
    }

    const bool movesLeft = handle == eHandleLeft || handle == eHandleBottomLeft || handle == eHandleTopLeft;
    const bool movesRight = handle == eHandleRight || handle == eHandleBottomRight || handle == eHandleTopRight;
    const bool movesBottom = handle == eHandleBottom || handle == eHandleBottomLeft || handle == eHandleBottomRight;
    const bool movesTop = handle == eHandleTop || handle == eHandleTopLeft || handle == eHandleTopRight;
    // An edge already past bounds may stay there; it is only kept from going further out.
    const double lowX = std::min(bounds.xmin, startRegion.xmin);
    const double highX = std::max(bounds.xmax, startRegion.xmax);
    const double lowY = std::min(bounds.ymin, startRegion.ymin);
    const double highY = std::max(bounds.ymax, startRegion.ymax);
    if (movesLeft) {
        r.xmin = std::min(std::max(startRegion.xmin + dx, lowX), startRegion.xmax - minSize);
    }
    if (movesRight) {
        r.xmax = std::max(std::min(startRegion.xmax + dx, highX), startRegion.xmin + minSize);
    }
    if (movesBottom) {
        r.ymin = std::min(std::max(startRegion.ymin + dy, lowY), startRegion.ymax - minSize);
    }
    if (movesTop) {
        r.ymax = std::max(std::min(startRegion.ymax + dy, highY), startRegion.ymin + minSize);
    }
    return r;
}
} // namespace SceneRenderRegion

NATRON_NAMESPACE_EXIT
