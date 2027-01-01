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

#ifndef Gui_OverlayMapScale_h
#define Gui_OverlayMapScale_h

#include "Global/Macros.h"

#include <cmath>
#include <utility>

NATRON_NAMESPACE_ENTER

/**
 * @brief The canonical units per screen pixel of an overlay drawn under modelview, a column-major
 * 4x4 matrix, in a viewport whose own scale is pixelScale. Each axis is divided by the length the
 * modelview gives that axis's unit vector, so a 2x scale-up halves it. A modelview that collapses
 * an axis leaves that axis at pixelScale.
 **/
inline std::pair<double, double>
overlayEffectivePixelScale(const std::pair<double, double>& pixelScale,
                           const double* modelview)
{
    const double sx = std::hypot(modelview[0], modelview[1]);
    const double sy = std::hypot(modelview[4], modelview[5]);
    std::pair<double, double> scale = pixelScale;
    if (std::isfinite(sx) && (sx > 0.)) {
        scale.first /= sx;
    }
    if (std::isfinite(sy) && (sy > 0.)) {
        scale.second /= sy;
    }

    return scale;
}

NATRON_NAMESPACE_EXIT

#endif // Gui_OverlayMapScale_h
