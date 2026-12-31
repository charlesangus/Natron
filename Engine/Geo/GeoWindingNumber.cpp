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

#include "GeoWindingNumber.h"

#include <cstddef>

NATRON_NAMESPACE_ENTER

double
geoWindingNumber(std::span<const std::array<double, 3>> points,
                 std::span<const std::array<std::int32_t, 3>> triangles,
                 const std::array<double, 3>& q)
{
    double sum = 0.;
    for (const std::array<std::int32_t, 3>& tri : triangles) {
        std::array<std::array<double, 3>, 3> r;
        for (std::size_t k = 0; k < 3; ++k) {
            const std::array<double, 3>& p = points[std::size_t(tri[k])];
            r[k] = { p[0] - q[0], p[1] - q[1], p[2] - q[2] };
        }
        sum += geoTriangleSolidAngleTerm(r[0], r[1], r[2]);
    }

    return sum / (4. * M_PI);
}

NATRON_NAMESPACE_EXIT
