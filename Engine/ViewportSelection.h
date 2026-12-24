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

#ifndef Engine_ViewportSelection_h
#define Engine_ViewportSelection_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>

#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A selection rectangle drawn in a viewer, as an overlay tests its own points against it.
 * The rectangle is in the viewed node's canonical space; an overlay drawn through a matrix, a
 * warp chain or a surface has its points elsewhere, so each point goes through toViewer, the
 * map its overlay is drawn with, before the test. A point toViewer cannot place is outside.
 **/
class ViewportSelection {
public:
    typedef std::function<bool(double x, double y, double* viewerX, double* viewerY)> ToViewerFn;

    explicit ViewportSelection(const RectD& viewerRect,
                               const ToViewerFn& toViewer = ToViewerFn())
        : _viewerRect(viewerRect)
        , _toViewer(toViewer)
    {
    }

    const RectD& viewerRect() const
    {
        return _viewerRect;
    }

    // Whether the overlay maps its points into the viewer other than as they are.
    bool isMapped() const
    {
        return bool(_toViewer);
    }

    // Whether the point (x, y) of the overlay's own space is drawn inside the rectangle.
    bool contains(double x,
                  double y) const
    {
        double vx = x, vy = y;
        if (_toViewer && !_toViewer(x, y, &vx, &vy)) {
            return false;
        }

        return (vx >= _viewerRect.x1) && (vx <= _viewerRect.x2) && (vy >= _viewerRect.y1) && (vy <= _viewerRect.y2);
    }

private:
    RectD _viewerRect;
    ToViewerFn _toViewer;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_ViewportSelection_h
