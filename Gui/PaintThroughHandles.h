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

#ifndef NATRON_GUI_PAINTTHROUGHHANDLES_H
#define NATRON_GUI_PAINTTHROUGHHANDLES_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/Nodes/Scene/PaintThrough.h"

// The geometry of the handles that place a Viewport paint-through input on the paint view, free of
// GL: where each handle sits in view pixels, which handle a pixel is on, and the placement a drag
// from one pixel to another gives. Pixels are counted from the view's top left.

NATRON_NAMESPACE_ENTER

namespace PaintThroughHandles {
enum HandleEnum {
    eHandleNone = -1,
    eHandleTranslate = 0, // the square at the input's centre
    eHandleCornerBottomLeft, // the corner boxes scale uniformly
    eHandleCornerBottomRight,
    eHandleCornerTopRight,
    eHandleCornerTopLeft,
    eHandleEdgeBottom, // the edge midpoints scale along one of the input's own axes
    eHandleEdgeRight,
    eHandleEdgeTop,
    eHandleEdgeLeft,
    eHandleRotate, // the lever above the top edge
    eHandleCount
};

// Half the side of every handle's square, and how far the rotate lever reaches past the top edge.
const double kHandleHalfSizePixels = 6.;
const double kLeverLengthPixels = 36.;

// The smallest factor a drag scales an axis by, so a drag across the centre cannot flip or collapse it.
const double kMinScaleFactor = 0.01;

struct View {
    double inputAspect = 1.; // the input's width over height
    double width = 1.; // pixels
    double height = 1.; // pixels
};

struct HandlePosition {
    HandleEnum handle = eHandleNone;
    double x = 0.;
    double y = 0.;
};

/**
 * @brief The handles' centres in view pixels, for the placement drawn in view. The rotate handle
 * is the last; the input's top edge midpoint, where the lever starts, is returned in leverBase.
 **/
std::vector<HandlePosition> computeHandles(const PaintThrough::Placement& placement,
                                           const View& view,
                                           double* leverBaseX = nullptr,
                                           double* leverBaseY = nullptr) WARN_UNUSED_RETURN;

/**
 * @brief The handle under pixel (x, y), or eHandleNone. The input's interior away from the
 * handles is not a handle, so a drag there paints.
 **/
HandleEnum hitTest(const PaintThrough::Placement& placement,
                   const View& view,
                   double x,
                   double y) WARN_UNUSED_RETURN;

/**
 * @brief The placement after dragging handle from pixel (pressX, pressY) to (x, y), where
 * pressPlacement was the placement at the press. A handle of eHandleNone gives pressPlacement.
 **/
PaintThrough::Placement dragTo(HandleEnum handle,
                               const PaintThrough::Placement& pressPlacement,
                               const View& view,
                               double pressX,
                               double pressY,
                               double x,
                               double y) WARN_UNUSED_RETURN;
} // namespace PaintThroughHandles

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_PAINTTHROUGHHANDLES_H
