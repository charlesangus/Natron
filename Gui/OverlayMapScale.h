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

#include <algorithm>
#include <cmath>
#include <utility>

NATRON_NAMESPACE_ENTER

/**
 * @brief The canonical units per screen pixel of an overlay drawn under modelview, a column-major
 * 4x4 matrix, in a viewport whose own scale is pixelScale. Both axes are divided by the largest
 * stretch the modelview applies in any direction, so a 2x scale-up halves them and a rotated
 * non-uniform scale is sized by its finer direction. A projective modelview is linearised at the
 * canonical origin, the only point known without the overlay's geometry. A modelview that
 * collapses or flips the plane to infinity leaves pixelScale unchanged.
 **/
inline std::pair<double, double>
overlayEffectivePixelScale(const std::pair<double, double>& pixelScale,
                           const double* modelview)
{
    const double w = modelview[15];
    if (!std::isfinite(w) || (w == 0.)) {
        return pixelScale;
    }
    // Jacobian of (A p + t) / (g p + w) at p = 0.
    const double w2 = w * w;
    const double a = (modelview[0] * w - modelview[12] * modelview[3]) / w2;
    const double b = (modelview[4] * w - modelview[12] * modelview[7]) / w2;
    const double c = (modelview[1] * w - modelview[13] * modelview[3]) / w2;
    const double d = (modelview[5] * w - modelview[13] * modelview[7]) / w2;
    const double sum = a * a + b * b + c * c + d * d;
    const double det = a * d - b * c;
    const double disc = std::max(0., sum * sum - 4. * det * det);
    const double largest = std::sqrt((sum + std::sqrt(disc)) / 2.);
    if (!std::isfinite(largest) || (largest <= 0.)) {
        return pixelScale;
    }

    return std::make_pair(pixelScale.first / largest, pixelScale.second / largest);
}

NATRON_NAMESPACE_EXIT

#endif // Gui_OverlayMapScale_h
