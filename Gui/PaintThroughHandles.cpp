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

#include "Gui/PaintThroughHandles.h"

#include <algorithm>
#include <cmath>

#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace PaintThroughHandles {
namespace {
    const double kPi = 3.14159265358979323846;

    struct Frame {
        PaintThrough::Matrix3 matrix;
        double pixelsPerPaintX;
        double pixelsPerPaintY;
        double height;
    };

    Frame
    makeFrame(const PaintThrough::Placement& placement,
              const View& view)
    {
        const double width = std::max(view.width, 1.);
        const double height = std::max(view.height, 1.);
        const double sessionAspect = width / height;
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(sessionAspect);
        Frame frame;

        frame.matrix = PaintThrough::placementToPaintSpace(placement, view.inputAspect, sessionAspect);
        frame.pixelsPerPaintX = width / bounds.width();
        frame.pixelsPerPaintY = height / bounds.height();
        frame.height = height;

        return frame;
    }

    void
    toPixel(const Frame& frame,
            double u,
            double v,
            double* x,
            double* y)
    {
        double paintX, paintY;

        PaintThrough::applyMatrix(frame.matrix, u, v, &paintX, &paintY);
        *x = paintX * frame.pixelsPerPaintX;
        *y = frame.height - paintY * frame.pixelsPerPaintY;
    }

    struct Anchor {
        HandleEnum handle;
        double u;
        double v;
    };

    const Anchor kAnchors[] = {
        { eHandleTranslate, 0.5, 0.5 },
        { eHandleCornerBottomLeft, 0., 0. },
        { eHandleCornerBottomRight, 1., 0. },
        { eHandleCornerTopRight, 1., 1. },
        { eHandleCornerTopLeft, 0., 1. },
        { eHandleEdgeBottom, 0.5, 0. },
        { eHandleEdgeRight, 1., 0.5 },
        { eHandleEdgeTop, 0.5, 1. },
        { eHandleEdgeLeft, 0., 0.5 }
    };

    // The unit vector, in pixels with y down, from (fromU, fromV) to (toU, toV) of the input.
    void
    direction(const Frame& frame,
              double fromU,
              double fromV,
              double toU,
              double toV,
              double* dx,
              double* dy)
    {
        double x0, y0, x1, y1;

        toPixel(frame, fromU, fromV, &x0, &y0);
        toPixel(frame, toU, toV, &x1, &y1);
        const double length = std::hypot(x1 - x0, y1 - y0);

        if (length > 0.) {
            *dx = (x1 - x0) / length;
            *dy = (y1 - y0) / length;
        } else {
            *dx = 0.;
            *dy = 0.;
        }
    }
} // anonymous namespace

std::vector<HandlePosition>
computeHandles(const PaintThrough::Placement& placement,
               const View& view,
               double* leverBaseX,
               double* leverBaseY)
{
    const Frame frame = makeFrame(placement, view);
    std::vector<HandlePosition> handles;

    handles.reserve(eHandleCount);
    for (const Anchor& anchor : kAnchors) {
        HandlePosition position;
        position.handle = anchor.handle;
        toPixel(frame, anchor.u, anchor.v, &position.x, &position.y);
        handles.push_back(position);
    }

    double baseX, baseY, upX, upY;
    toPixel(frame, 0.5, 1., &baseX, &baseY);
    direction(frame, 0.5, 0.5, 0.5, 1., &upX, &upY);

    HandlePosition lever;
    lever.handle = eHandleRotate;
    lever.x = baseX + upX * kLeverLengthPixels;
    lever.y = baseY + upY * kLeverLengthPixels;
    handles.push_back(lever);

    if (leverBaseX) {
        *leverBaseX = baseX;
    }
    if (leverBaseY) {
        *leverBaseY = baseY;
    }

    return handles;
}

HandleEnum
hitTest(const PaintThrough::Placement& placement,
        const View& view,
        double x,
        double y)
{
    const std::vector<HandlePosition> handles = computeHandles(placement, view);
    HandleEnum best = eHandleNone;
    double bestDistance = 0.;

    // Squares can overlap in a small input; the one whose centre is nearest wins.
    for (const HandlePosition& position : handles) {
        const double dx = std::abs(x - position.x);
        const double dy = std::abs(y - position.y);

        if ((dx > kHandleHalfSizePixels) || (dy > kHandleHalfSizePixels)) {
            continue;
        }
        const double distance = std::hypot(dx, dy);
        if ((best == eHandleNone) || (distance < bestDistance)) {
            best = position.handle;
            bestDistance = distance;
        }
    }

    return best;
}

PaintThrough::Placement
dragTo(HandleEnum handle,
       const PaintThrough::Placement& pressPlacement,
       const View& view,
       double pressX,
       double pressY,
       double x,
       double y)
{
    PaintThrough::Placement result = pressPlacement;
    const Frame frame = makeFrame(pressPlacement, view);
    double centreX, centreY;

    toPixel(frame, 0.5, 0.5, &centreX, &centreY);

    switch (handle) {
    case eHandleTranslate:
        result.translate[0] += (x - pressX) / frame.height;
        result.translate[1] -= (y - pressY) / frame.height;
        break;
    case eHandleCornerBottomLeft:
    case eHandleCornerBottomRight:
    case eHandleCornerTopRight:
    case eHandleCornerTopLeft: {
        const double pressDistance = std::hypot(pressX - centreX, pressY - centreY);
        if (pressDistance > 0.) {
            const double factor = std::max(std::hypot(x - centreX, y - centreY) / pressDistance, kMinScaleFactor);
            result.scale[0] *= factor;
            result.scale[1] *= factor;
        }
        break;
    }
    case eHandleEdgeBottom:
    case eHandleEdgeRight:
    case eHandleEdgeTop:
    case eHandleEdgeLeft: {
        const bool horizontal = (handle == eHandleEdgeRight) || (handle == eHandleEdgeLeft);
        double axisX, axisY;

        if (horizontal) {
            direction(frame, 0., 0.5, 1., 0.5, &axisX, &axisY);
        } else {
            direction(frame, 0.5, 0., 0.5, 1., &axisX, &axisY);
        }
        const double pressAlong = (pressX - centreX) * axisX + (pressY - centreY) * axisY;
        const double along = (x - centreX) * axisX + (y - centreY) * axisY;

        // A drag that crosses the centre has the opposite sign and clamps to the smallest scale.
        if (std::abs(pressAlong) > 0.) {
            const double factor = std::max(along / pressAlong, kMinScaleFactor);
            result.scale[horizontal ? 0 : 1] *= factor;
        }
        break;
    }
    case eHandleRotate: {
        // y is flipped so the angle is counter-clockwise on screen, as the placement's rotation is.
        const double pressAngle = std::atan2(-(pressY - centreY), pressX - centreX);
        const double angle = std::atan2(-(y - centreY), x - centreX);
        double delta = (angle - pressAngle) * 180. / kPi;

        while (delta > 180.) {
            delta -= 360.;
        }
        while (delta < -180.) {
            delta += 360.;
        }
        result.rotateDegrees += delta;
        break;
    }
    default:
        break;
    }

    return result;
}
} // namespace PaintThroughHandles

NATRON_NAMESPACE_EXIT
