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

#include "GeoExtrudeSpine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

// Dense enough that the arc length table, and the row positions found through it, are far
// below any modelling tolerance; the curve itself is still evaluated exactly.
constexpr int kHermiteSegments = 256;

constexpr double kTiny = 1e-12;

Vec3
add(const Vec3& a,
    const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
mul(const Vec3& a,
    double s)
{
    return { a[0] * s, a[1] * s, a[2] * s };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
norm(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

Vec3
normalized(const Vec3& a)
{
    const double length = norm(a);

    return length > kTiny ? mul(a, 1. / length) : Vec3 { 0., 0., 0. };
}

Vec3
lerp(const Vec3& a,
     const Vec3& b,
     double t)
{
    return add(a, mul(sub(b, a), t));
}

Vec3
rotateAbout(const Vec3& v,
            const Vec3& axis,
            double radians)
{
    const double c = std::cos(radians);
    const double s = std::sin(radians);

    return add(add(mul(v, c), mul(cross(axis, v), s)), mul(axis, dot(axis, v) * (1. - c)));
}

/** @brief The smallest angle between two directions, in radians. */
double
angleBetween(const Vec3& a,
             const Vec3& b)
{
    return std::atan2(norm(cross(a, b)), dot(a, b));
}

Vec3
hermitePosition(const std::array<Vec3, 4>& c,
                double u)
{
    const double u2 = u * u;
    const double u3 = u2 * u;

    return add(add(mul(c[0], 2. * u3 - 3. * u2 + 1.), mul(c[1], u3 - 2. * u2 + u)), add(mul(c[2], -2. * u3 + 3. * u2), mul(c[3], u3 - u2)));
}

Vec3
hermiteDerivative(const std::array<Vec3, 4>& c,
                  double u)
{
    const double u2 = u * u;

    return add(add(mul(c[0], 6. * u2 - 6. * u), mul(c[1], 3. * u2 - 4. * u + 1.)), add(mul(c[2], -6. * u2 + 6. * u), mul(c[3], 3. * u2 - 2. * u)));
}

GeoExtrudeAxes
orthonormalized(const GeoExtrudeAxes& axes)
{
    const Vec3 z = normalized(axes[2]);
    Vec3 x = normalized(sub(axes[0], mul(z, dot(axes[0], z))));
    if (dot(x, x) == 0.) {
        return axes;
    }

    return { x, cross(z, x), z };
}
} // anonymous namespace

GeoExtrudeSpine
GeoExtrudeSpine::hermite(const Vec3& p0,
                         const Vec3& t0,
                         const Vec3& p1,
                         const Vec3& t1)
{
    GeoExtrudeSpine spine;
    spine._hermite = true;
    spine._hermiteControls = { p0, t0, p1, t1 };
    spine._points.reserve(kHermiteSegments + 1);
    spine._tangents.reserve(kHermiteSegments + 1);
    spine._arc.reserve(kHermiteSegments + 1);
    spine._parameter.reserve(kHermiteSegments + 1);
    for (int j = 0; j <= kHermiteSegments; ++j) {
        const double u = double(j) / double(kHermiteSegments);
        const Vec3 p = hermitePosition(spine._hermiteControls, u);
        spine._arc.push_back(j == 0 ? 0. : spine._arc.back() + norm(sub(p, spine._points.back())));
        spine._points.push_back(p);
        spine._tangents.push_back(normalized(hermiteDerivative(spine._hermiteControls, u)));
        spine._parameter.push_back(u);
    }
    spine._length = spine._arc.back();

    return spine;
}

GeoExtrudeSpine
GeoExtrudeSpine::polyline(const std::vector<Vec3>& points,
                          const std::vector<std::vector<double>>& channels)
{
    GeoExtrudeSpine spine;
    spine._channels.assign(channels.size(), std::vector<double>());
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (!spine._points.empty() && norm(sub(points[i], spine._points.back())) <= kTiny) {
            continue;
        }
        spine._arc.push_back(spine._points.empty() ? 0. : spine._arc.back() + norm(sub(points[i], spine._points.back())));
        spine._points.push_back(points[i]);
        spine._parameter.push_back(0.);
        for (std::size_t c = 0; c < channels.size(); ++c) {
            spine._channels[c].push_back(i < channels[c].size() ? channels[c][i] : 0.);
        }
    }
    spine._length = spine._arc.empty() ? 0. : spine._arc.back();

    const std::size_t n = spine._points.size();
    std::vector<Vec3> segments;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        segments.push_back(normalized(sub(spine._points[i + 1], spine._points[i])));
    }
    spine._tangents.assign(n, Vec3 { 0., 0., 0. });
    if (segments.empty()) {
        return spine;
    }
    for (std::size_t i = 1; i + 1 < n; ++i) {
        const Vec3 average = normalized(add(segments[i - 1], segments[i]));
        spine._tangents[i] = dot(average, average) > 0. ? average : segments[i];
    }
    // Extrapolating from the last two segments puts the end directions where a smooth curve
    // sampled into the polyline points, instead of half a segment's turn short of it.
    const auto end = [](const Vec3& outer, const Vec3& inner) {
        if (dot(outer, inner) < 0.5) {
            return outer;
        }
        const Vec3 extrapolated = normalized(sub(mul(outer, 1.5), mul(inner, 0.5)));

        return dot(extrapolated, extrapolated) > 0. ? extrapolated : outer;
    };
    const std::size_t last = segments.size() - 1;
    spine._tangents[0] = segments.size() > 1 ? end(segments[0], segments[1]) : segments[0];
    spine._tangents[n - 1] = segments.size() > 1 ? end(segments[last], segments[last - 1]) : segments[last];

    return spine;
}

bool
GeoExtrudeSpine::isDegenerate() const
{
    return _points.size() < 2 || _length <= kTiny;
}

std::pair<std::size_t, double>
GeoExtrudeSpine::locate(double fraction) const
{
    const double target = std::clamp(fraction, 0., 1.) * _length;
    const std::size_t segments = _points.size() - 1;
    std::size_t j = std::size_t(std::upper_bound(_arc.begin(), _arc.end(), target) - _arc.begin());
    j = std::clamp<std::size_t>(j == 0 ? 0 : j - 1, 0, segments - 1);
    const double span = _arc[j + 1] - _arc[j];

    return { j, span > 0. ? std::clamp((target - _arc[j]) / span, 0., 1.) : 0. };
}

GeoExtrudeSpine::Vec3
GeoExtrudeSpine::position(double fraction) const
{
    if (_points.empty()) {
        return { 0., 0., 0. };
    }
    if (_points.size() == 1) {
        return _points.front();
    }
    const auto [j, w] = locate(fraction);
    if (_hermite) {
        return hermitePosition(_hermiteControls, _parameter[j] + (_parameter[j + 1] - _parameter[j]) * w);
    }

    return lerp(_points[j], _points[j + 1], w);
}

GeoExtrudeSpine::Vec3
GeoExtrudeSpine::tangent(double fraction) const
{
    if (_points.size() < 2) {
        return { 0., 0., 0. };
    }
    const auto [j, w] = locate(fraction);
    Vec3 t = _hermite ? normalized(hermiteDerivative(_hermiteControls, _parameter[j] + (_parameter[j + 1] - _parameter[j]) * w))
                      : normalized(lerp(_tangents[j], _tangents[j + 1], w));
    if (dot(t, t) == 0.) {
        t = normalized(sub(_points[j + 1], _points[j]));
    }

    return t;
}

double
GeoExtrudeSpine::channel(std::size_t channel,
                         double fraction) const
{
    if (channel >= _channels.size() || _channels[channel].size() != _points.size() || _points.empty()) {
        return 0.;
    }
    if (_points.size() == 1) {
        return _channels[channel].front();
    }
    const auto [j, w] = locate(fraction);

    return _channels[channel][j] + (_channels[channel][j + 1] - _channels[channel][j]) * w;
}

std::vector<double>
GeoExtrudeSpine::rowFractions(int divisions,
                              bool curvatureSensitive) const
{
    const int rows = std::max(1, divisions);
    std::vector<double> fractions;
    fractions.reserve(std::size_t(rows) + 1);
    if (!curvatureSensitive || isDegenerate()) {
        for (int k = 0; k <= rows; ++k) {
            fractions.push_back(double(k) / double(rows));
        }

        return fractions;
    }

    // Each step weighs its length plus its turn scaled by the whole length, so a path that
    // turns evenly keeps even rows and the weighting does not depend on the scene's units.
    std::vector<double> weight(_points.size(), 0.);
    for (std::size_t j = 0; j + 1 < _points.size(); ++j) {
        weight[j + 1] = weight[j] + (_arc[j + 1] - _arc[j]) + _length * angleBetween(_tangents[j], _tangents[j + 1]);
    }
    const double total = weight.back();
    std::size_t j = 0;
    for (int k = 0; k <= rows; ++k) {
        const double target = total * double(k) / double(rows);
        while (j + 2 < _points.size() && weight[j + 1] < target) {
            ++j;
        }
        const double span = weight[j + 1] - weight[j];
        const double w = span > 0. ? std::clamp((target - weight[j]) / span, 0., 1.) : 0.;
        fractions.push_back(std::clamp((_arc[j] + (_arc[j + 1] - _arc[j]) * w) / _length, 0., 1.));
    }
    fractions.front() = 0.;
    fractions.back() = 1.;

    return fractions;
}

GeoExtrudeAxes
geoExtrudeAlign(const GeoExtrudeAxes& axes,
                const Vec3& from,
                const Vec3& to)
{
    const Vec3 a = normalized(from);
    const Vec3 b = normalized(to);
    if (dot(a, a) == 0. || dot(b, b) == 0.) {
        return axes;
    }
    Vec3 axis = cross(a, b);
    const double s = norm(axis);
    const double c = dot(a, b);
    if (s <= kTiny) {
        if (c > 0.) {
            return axes;
        }
        const std::size_t least = (std::abs(a[0]) <= std::abs(a[1]) && std::abs(a[0]) <= std::abs(a[2])) ? 0 : (std::abs(a[1]) <= std::abs(a[2]) ? 1 : 2);
        Vec3 other = { 0., 0., 0. };
        other[least] = 1.;
        axis = normalized(cross(a, other));
    } else {
        axis = mul(axis, 1. / s);
    }
    const double angle = std::atan2(s, c);
    GeoExtrudeAxes turned;
    for (std::size_t k = 0; k < 3; ++k) {
        turned[k] = rotateAbout(axes[k], axis, angle);
    }

    return orthonormalized(turned);
}

std::vector<GeoExtrudeAxes>
geoExtrudeTransportAxes(const std::function<Vec3(double)>& direction,
                        const GeoExtrudeAxes& start,
                        const Vec3& startDirection,
                        const std::vector<double>& fractions,
                        int substeps)
{
    std::vector<GeoExtrudeAxes> result;
    if (fractions.empty()) {
        return result;
    }
    const int steps = std::max(1, substeps);
    Vec3 previous = direction(fractions.front());
    GeoExtrudeAxes axes = geoExtrudeAlign(start, startDirection, previous);
    result.push_back(axes);
    for (std::size_t k = 1; k < fractions.size(); ++k) {
        const double from = fractions[k - 1];
        const double to = fractions[k];
        for (int s = 1; s <= steps; ++s) {
            const Vec3 next = direction(from + (to - from) * double(s) / double(steps));
            axes = geoExtrudeAlign(axes, previous, next);
            if (dot(next, next) > 0.) {
                previous = next;
            }
        }
        result.push_back(axes);
    }

    return result;
}

bool
geoExtrudeNumericValue(const GeoAttribute& attribute,
                       std::size_t offset,
                       int component,
                       double* value)
{
    if (attribute.isArray() || component < 0 || component >= attribute.tupleSize() || offset >= attribute.size()) {
        return false;
    }
    switch (attribute.storage()) {
    case eGeoStorageFloat32:
        *value = attribute.get<float>(offset, component);
        break;
    case eGeoStorageFloat64:
        *value = attribute.get<double>(offset, component);
        break;
    case eGeoStorageInt32:
        *value = attribute.get<std::int32_t>(offset, component);
        break;
    case eGeoStorageInt64:
        *value = double(attribute.get<std::int64_t>(offset, component));
        break;
    case eGeoStorageString:
    case eGeoStorageDict:
        return false;
    }

    return true;
}

bool
geoExtrudeSpineFromCurve(const GeoDetail& detail,
                         bool reverse,
                         const std::vector<std::string>& channelNames,
                         std::vector<Vec3>* points,
                         std::vector<std::vector<double>>* channels,
                         std::vector<bool>* found)
{
    points->clear();
    channels->assign(channelNames.size(), std::vector<double>());
    found->assign(channelNames.size(), false);

    GeoOffset curve = GeoIndexMap::kInvalidOffset;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (curve != GeoIndexMap::kInvalidOffset) {
            return;
        }
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if ((type == eGeoPrimitivePolyline || type == eGeoPrimitivePolygon) && detail.primitiveVertices(prim).count >= 2) {
            curve = prim;
        }
    });
    if (curve == GeoIndexMap::kInvalidOffset) {
        return false;
    }

    std::vector<GeoOffset> curvePoints;
    const GeoVertexRange range = detail.primitiveVertices(curve);
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        curvePoints.push_back(detail.vertexPoint(v));
    }
    if (reverse) {
        std::reverse(curvePoints.begin(), curvePoints.end());
    }
    for (const GeoOffset p : curvePoints) {
        points->push_back(detail.pointPosition(p));
    }

    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, channelNames[c]);
        if (!attribute) {
            continue;
        }
        std::vector<double> values;
        values.reserve(curvePoints.size());
        bool numeric = true;
        for (const GeoOffset p : curvePoints) {
            double value = 0.;
            if (!geoExtrudeNumericValue(*attribute, std::size_t(p), 0, &value)) {
                numeric = false;
                break;
            }
            values.push_back(value);
        }
        if (numeric) {
            (*channels)[c] = std::move(values);
            (*found)[c] = true;
        }
    }

    for (const Vec3& p : *points) {
        if (norm(sub(p, points->front())) > kTiny) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_EXIT
