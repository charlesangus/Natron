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

#ifndef Engine_Geo_GeoBezier_h
#define Engine_Geo_GeoBezier_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

typedef std::array<double, 3> GeoBezierPoint;

/** @brief Position at @p t in [0, 1] of the Bezier curve of @p order whose control points are @p controls, by de Casteljau. */
GeoBezierPoint geoBezierEvaluate(std::span<const GeoBezierPoint> controls, std::int32_t order, double t);

/** @brief Derivative with respect to @p t; not normalized. */
GeoBezierPoint geoBezierDerivative(std::span<const GeoBezierPoint> controls, std::int32_t order, double t);

/** @brief Length of the curve between @p t0 and @p t1, by adaptive Gauss-Legendre quadrature. */
double geoBezierLength(std::span<const GeoBezierPoint> controls, std::int32_t order, double t0, double t1);

/**
 * @brief The control points of one Bezier curve primitive, read out of a detail, with span-wise
 * evaluation. Consecutive spans share an end control point, and a closed curve's last span ends
 * on the first control point. The global parameter u runs over [0, spanCount()]: span
 * floor(u), local parameter u - floor(u).
 *
 * Throws std::invalid_argument when the primitive is not a live Bezier curve.
 **/
class GeoBezierCurve {
public:
    GeoBezierCurve(const GeoDetail& detail, GeoOffset primitive);

    std::int32_t order() const
    {
        return _order;
    }

    bool closed() const
    {
        return _closed;
    }

    std::int32_t spanCount() const
    {
        return _spans;
    }

    /** @brief Control points in vertex order, without the repeat of the first one that closes the curve. */
    std::span<const GeoBezierPoint> controlPoints() const
    {
        return _controls;
    }

    GeoBezierPoint position(double u) const;

    /** @brief Derivative with respect to u; not normalized. */
    GeoBezierPoint tangent(double u) const;

    double spanLength(std::int32_t span) const;

    /** @brief Arc length from u = 0 to @p u. */
    double lengthTo(double u) const;

    double length() const
    {
        return lengthTo(double(_spans));
    }

private:
    void spanControls(std::int32_t span, std::array<GeoBezierPoint, kGeoBezierMaxOrder>& out) const;
    void locate(double u, std::int32_t* span, double* t) const;

    std::vector<GeoBezierPoint> _controls;
    std::int32_t _order = kGeoBezierDefaultOrder;
    bool _closed = false;
    std::int32_t _spans = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoBezier_h
