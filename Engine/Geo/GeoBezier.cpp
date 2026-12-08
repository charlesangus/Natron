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

#include "GeoBezier.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kMaxQuadratureDepth = 24;
constexpr double kRelativeLengthTolerance = 1e-12;

// 5-point Gauss-Legendre on [-1, 1].
constexpr double kGaussNodes[5] = { 0., 0.5384693101056831, -0.5384693101056831, 0.9061798459386640, -0.9061798459386640 };
constexpr double kGaussWeights[5] = { 0.5688888888888889, 0.4786286704993665, 0.4786286704993665, 0.2369268850561891, 0.2369268850561891 };

GeoBezierPoint
lerp(const GeoBezierPoint& a,
     const GeoBezierPoint& b,
     double t)
{
    return { a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t };
}

GeoBezierPoint
deCasteljau(std::span<const GeoBezierPoint> controls,
            double t)
{
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> work;
    const std::size_t n = controls.size();
    std::copy(controls.begin(), controls.end(), work.begin());
    for (std::size_t level = 1; level < n; ++level) {
        for (std::size_t i = 0; i + level < n; ++i) {
            work[i] = lerp(work[i], work[i + 1], t);
        }
    }

    return work[0];
}

void
checkControls(std::span<const GeoBezierPoint> controls,
              std::int32_t order)
{
    if (order < kGeoBezierMinOrder || order > kGeoBezierMaxOrder || controls.size() != std::size_t(order)) {
        throw std::invalid_argument("a Bezier span needs exactly order control points, with order in range");
    }
}

double
speed(std::span<const GeoBezierPoint> controls,
      std::int32_t order,
      double t)
{
    const GeoBezierPoint d = geoBezierDerivative(controls, order, t);

    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

double
gauss(std::span<const GeoBezierPoint> controls,
      std::int32_t order,
      double a,
      double b)
{
    const double half = 0.5 * (b - a);
    const double mid = 0.5 * (a + b);
    double sum = 0.;
    for (int i = 0; i < 5; ++i) {
        sum += kGaussWeights[i] * speed(controls, order, mid + half * kGaussNodes[i]);
    }

    return sum * half;
}

double
adaptive(std::span<const GeoBezierPoint> controls,
         std::int32_t order,
         double a,
         double b,
         double whole,
         double tolerance,
         int depth)
{
    const double mid = 0.5 * (a + b);
    const double left = gauss(controls, order, a, mid);
    const double right = gauss(controls, order, mid, b);
    if (depth >= kMaxQuadratureDepth || std::abs(left + right - whole) <= tolerance) {
        return left + right;
    }

    return adaptive(controls, order, a, mid, left, 0.5 * tolerance, depth + 1)
        + adaptive(controls, order, mid, b, right, 0.5 * tolerance, depth + 1);
}

} // namespace

GeoBezierPoint
geoBezierEvaluate(std::span<const GeoBezierPoint> controls,
                  std::int32_t order,
                  double t)
{
    checkControls(controls, order);

    return deCasteljau(controls, t);
}

GeoBezierPoint
geoBezierDerivative(std::span<const GeoBezierPoint> controls,
                    std::int32_t order,
                    double t)
{
    checkControls(controls, order);
    std::array<GeoBezierPoint, kGeoBezierMaxOrder - 1> diffs;
    const double degree = double(order - 1);
    for (std::size_t i = 0; i + 1 < controls.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            diffs[i][c] = degree * (controls[i + 1][c] - controls[i][c]);
        }
    }

    return deCasteljau(std::span<const GeoBezierPoint>(diffs.data(), controls.size() - 1), t);
}

double
geoBezierLength(std::span<const GeoBezierPoint> controls,
                std::int32_t order,
                double t0,
                double t1)
{
    checkControls(controls, order);
    if (t0 == t1) {
        return 0.;
    }
    const double sign = t1 < t0 ? -1. : 1.;
    const double a = std::min(t0, t1);
    const double b = std::max(t0, t1);
    const double whole = gauss(controls, order, a, b);
    const double tolerance = kRelativeLengthTolerance * std::max(whole, 1e-300);

    return sign * adaptive(controls, order, a, b, whole, tolerance, 0);
}

GeoBezierCurve::GeoBezierCurve(const GeoDetail& detail,
                               GeoOffset primitive)
{
    if (primitive < 0 || primitive >= detail.primitiveMap().offsetSize() || !detail.primitiveMap().isLive(primitive)
        || detail.primitiveType(primitive) != eGeoPrimitiveBezierCurve) {
        throw std::invalid_argument("not a live Bezier curve primitive");
    }
    const GeoAttribute* orders = detail.findAttribute(eGeoAttribClassPrimitive, kGeoBezierOrderAttr);
    const GeoAttribute* closeds = detail.findAttribute(eGeoAttribClassPrimitive, kGeoBezierClosedAttr);
    if (orders) {
        _order = orders->get<std::int32_t>(std::size_t(primitive));
    }
    _closed = closeds && closeds->get<std::int32_t>(std::size_t(primitive)) != 0;

    const GeoVertexRange range = detail.primitiveVertices(primitive);
    if (!geoBezierVertexCountValid(_order, _closed, range.count)) {
        throw std::invalid_argument("a Bezier curve's vertex count does not fit its order");
    }
    _controls.reserve(std::size_t(range.count));
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        _controls.push_back(detail.pointPosition(detail.vertexPoint(v)));
    }
    _spans = _closed ? std::int32_t(range.count) / (_order - 1) : (std::int32_t(range.count) - _order) / (_order - 1) + 1;
}

void
GeoBezierCurve::spanControls(std::int32_t span,
                             std::array<GeoBezierPoint, kGeoBezierMaxOrder>& out) const
{
    const std::size_t first = std::size_t(span) * std::size_t(_order - 1);
    for (std::int32_t j = 0; j < _order; ++j) {
        out[std::size_t(j)] = _controls[(first + std::size_t(j)) % _controls.size()];
    }
}

void
GeoBezierCurve::locate(double u,
                       std::int32_t* span,
                       double* t) const
{
    u = std::clamp(u, 0., double(_spans));
    std::int32_t s = std::int32_t(std::floor(u));
    if (s >= _spans) {
        s = _spans - 1;
    }
    *span = s;
    *t = u - double(s);
}

GeoBezierPoint
GeoBezierCurve::position(double u) const
{
    std::int32_t span;
    double t;
    locate(u, &span, &t);
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);

    return geoBezierEvaluate(std::span<const GeoBezierPoint>(cp.data(), std::size_t(_order)), _order, t);
}

GeoBezierPoint
GeoBezierCurve::tangent(double u) const
{
    std::int32_t span;
    double t;
    locate(u, &span, &t);
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);

    return geoBezierDerivative(std::span<const GeoBezierPoint>(cp.data(), std::size_t(_order)), _order, t);
}

double
GeoBezierCurve::spanLength(std::int32_t span) const
{
    if (span < 0 || span >= _spans) {
        throw std::out_of_range("Bezier span out of range");
    }
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);

    return geoBezierLength(std::span<const GeoBezierPoint>(cp.data(), std::size_t(_order)), _order, 0., 1.);
}

double
GeoBezierCurve::lengthTo(double u) const
{
    std::int32_t span;
    double t;
    locate(u, &span, &t);
    double total = 0.;
    for (std::int32_t s = 0; s < span; ++s) {
        total += spanLength(s);
    }
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);

    return total + geoBezierLength(std::span<const GeoBezierPoint>(cp.data(), std::size_t(_order)), _order, 0., t);
}

NATRON_NAMESPACE_EXIT
