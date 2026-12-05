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

#ifndef Engine_Geo_GeoQuadric_h
#define Engine_Geo_GeoQuadric_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A quadric error over 3D positions, the sum of weighted squared distances to planes
 * and points: E(p) = pᵀAp + 2b·p + c with A symmetric. Sums of quadrics are quadrics.
 **/
class GeoQuadric {
public:
    typedef std::array<double, 3> Vec3;

    GeoQuadric() = default;

    /** @brief weight · (n·p + d)², @p normal of unit length. */
    static GeoQuadric fromPlane(const Vec3& normal,
                                double d,
                                double weight);

    /** @brief weight · |p − point|². */
    static GeoQuadric fromPoint(const Vec3& point,
                                double weight);

    GeoQuadric& operator+=(const GeoQuadric& other);

    double evaluate(const Vec3& p) const;

    /** @brief The position of least error; false when A is too close to singular to invert. */
    bool minimize(Vec3* p) const;

    /** @brief The parameter t in [0, 1] of least error along a + t(b − a). */
    double minimizeOnSegment(const Vec3& a,
                             const Vec3& b) const;

private:
    double _a00 = 0., _a01 = 0., _a02 = 0., _a11 = 0., _a12 = 0., _a22 = 0.;
    double _b0 = 0., _b1 = 0., _b2 = 0.;
    double _c = 0.;
};

/**
 * @brief The error of one attribute component carried over a surface: for each triangle, the
 * component's linear gradient g and offset d over the triangle's plane, so that a value a at
 * position p costs weight · (g·p + d − a)². Accumulated over triangles as a symmetric 4×4 form
 * over (p, 1), a 4-vector and a scalar.
 **/
class GeoAttributeQuadric {
public:
    typedef std::array<double, 3> Vec3;

    GeoAttributeQuadric() = default;

    /**
     * @brief The component's gradient over triangle (p0, p1, p2) with corner values a0, a1, a2.
     * A degenerate triangle gives the zero quadric.
     **/
    static GeoAttributeQuadric fromTriangle(const Vec3& p0,
                                            const Vec3& p1,
                                            const Vec3& p2,
                                            double a0,
                                            double a1,
                                            double a2,
                                            double weight);

    GeoAttributeQuadric& operator+=(const GeoAttributeQuadric& other);

    double evaluate(const Vec3& p,
                    double a) const;

private:
    std::array<double, 10> _m {};
    std::array<double, 4> _b {};
    double _c = 0.;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoQuadric_h
