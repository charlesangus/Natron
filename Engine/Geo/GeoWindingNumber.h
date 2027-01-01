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

#ifndef Engine_Geo_GeoWindingNumber_h
#define Engine_Geo_GeoWindingNumber_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

NATRON_NAMESPACE_ENTER

/**
 * @brief Twice the signed solid angle that the triangle a, b, c subtends at the origin, with a,
 * b and c given relative to the query point. Positive when the origin lies behind the triangle,
 * opposite the normal its counter-clockwise winding gives.
 **/
inline double
geoTriangleSolidAngleTerm(const std::array<double, 3>& a,
                          const std::array<double, 3>& b,
                          const std::array<double, 3>& c)
{
    const auto dot = [](const std::array<double, 3>& x, const std::array<double, 3>& y) {
        return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    };
    const std::array<double, 3> bc = { b[1] * c[2] - b[2] * c[1], b[2] * c[0] - b[0] * c[2], b[0] * c[1] - b[1] * c[0] };
    const double la = std::sqrt(dot(a, a));
    const double lb = std::sqrt(dot(b, b));
    const double lc = std::sqrt(dot(c, c));
    const double numerator = dot(a, bc);
    const double denominator = la * lb * lc + dot(a, b) * lc + dot(a, c) * lb + dot(b, c) * la;

    return 2. * std::atan2(numerator, denominator);
}

/**
 * @brief The generalized winding number of the triangles at @p q: the sum of the signed solid
 * angles they subtend there, over 4 pi. About 1 inside a closed outward-facing mesh, 0 outside,
 * and fractional near holes. Each triangle indexes three entries of @p points.
 **/
double geoWindingNumber(std::span<const std::array<double, 3>> points,
                        std::span<const std::array<std::int32_t, 3>> triangles,
                        const std::array<double, 3>& q);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoWindingNumber_h
