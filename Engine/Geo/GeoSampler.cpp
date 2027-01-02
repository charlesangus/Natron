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

#include "GeoSampler.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

NATRON_NAMESPACE_ENTER

namespace {
GeoSampleVec3
sub(const GeoSampleVec3& a,
    const GeoSampleVec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

GeoSampleVec3
cross(const GeoSampleVec3& a,
      const GeoSampleVec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
length(const GeoSampleVec3& a)
{
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

std::vector<double>
weighted(const std::vector<double>& measures,
         std::span<const double> weights)
{
    if (weights.size() != measures.size()) {
        throw std::invalid_argument("GeoSampler: one weight per element is needed");
    }
    std::vector<double> out(measures.size());
    for (std::size_t i = 0; i < measures.size(); ++i) {
        out[i] = measures[i] * weights[i];
    }

    return out;
}
} // anonymous namespace

void
GeoWeightedPick::assign(std::span<const double> weights)
{
    _cumulative.clear();
    _cumulative.reserve(weights.size());
    _total = 0.;
    for (double w : weights) {
        if (w > 0.) {
            _total += w;
        }
        _cumulative.push_back(_total);
    }
}

std::size_t
GeoWeightedPick::find(double pick) const
{
    if (_cumulative.empty()) {
        return 0;
    }
    std::size_t i = (std::size_t)(std::upper_bound(_cumulative.begin(), _cumulative.end(), pick) - _cumulative.begin());
    if (i < _cumulative.size()) {
        return i;
    }
    // Past the end: the last element of any weight, not a trailing one of none.
    i = _cumulative.size() - 1;
    while ((i > 0) && (_cumulative[i - 1] == _cumulative[i])) {
        --i;
    }

    return i;
}

std::vector<std::array<std::size_t, 3>>
geoPolygonTriangles(std::span<const GeoSampleVec3> corners)
{
    const std::size_t n = corners.size();
    std::vector<std::array<std::size_t, 3>> out;
    const auto fan = [&]() {
        for (std::size_t k = 1; k + 1 < n; ++k) {
            out.push_back({ 0, k, k + 1 });
        }
    };
    if (n <= 3) {
        fan();

        return out;
    }
    GeoSampleVec3 normal { 0., 0., 0. };
    for (std::size_t i = 0; i < n; ++i) {
        const GeoSampleVec3& a = corners[i];
        const GeoSampleVec3& b = corners[(i + 1) % n];
        normal[0] += (a[1] - b[1]) * (a[2] + b[2]);
        normal[1] += (a[2] - b[2]) * (a[0] + b[0]);
        normal[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    int drop = 0;
    for (int c = 1; c < 3; ++c) {
        if (std::abs(normal[c]) > std::abs(normal[drop])) {
            drop = c;
        }
    }
    if (!(normal[drop] != 0.)) {
        fan();

        return out;
    }
    // Cyclic axes keep the projection right-handed about the dropped axis, so it keeps the
    // polygon's turning.
    const int ax = (drop + 1) % 3;
    const int ay = (drop + 2) % 3;
    const double sign = normal[drop] < 0. ? -1. : 1.;
    std::vector<std::array<double, 2>> q(n);
    double extent = 0.;
    for (std::size_t i = 0; i < n; ++i) {
        q[i] = { corners[i][ax], corners[i][ay] };
        for (std::size_t k = 0; k < 2; ++k) {
            extent = std::max(extent, std::abs(q[i][k] - q[0][k]));
        }
    }
    const double eps = 1e-12 * extent * extent;
    bool convex = true;
    for (std::size_t i = 0; convex && i < n; ++i) {
        const std::array<double, 2>& a = q[(i + n - 1) % n];
        const std::array<double, 2>& b = q[i];
        const std::array<double, 2>& c = q[(i + 1) % n];
        const double ux = b[0] - a[0], uy = b[1] - a[1];
        const double vx = c[0] - b[0], vy = c[1] - b[1];
        const double turn = sign * (ux * vy - uy * vx);
        // A corner that doubles back, as at the ends of a zero-width bridge, turns by nothing yet
        // is as concave as a corner can be.
        convex = (turn > eps) || ((turn >= -eps) && (ux * vx + uy * vy >= 0.));
    }
    if (convex) {
        fan();

        return out;
    }

    return geoEarClip(q);
}

GeoSurfaceSampler::GeoSurfaceSampler(const GeoDetail& detail,
                                     const GeoElementMask* selected)
{
    std::vector<GeoSampleVec3> corners;
    detail.primitiveMap().forEachLive([&](GeoIndex index,
                                          GeoOffset primitive) {
        if ((selected && !(*selected)[std::size_t(primitive)]) || (detail.primitiveType(primitive) != eGeoPrimitivePolygon)) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        corners.resize(range.count > 0 ? (std::size_t)range.count : 0u);
        for (std::size_t c = 0; c < corners.size(); ++c) {
            corners[c] = detail.pointPosition(detail.vertexPoint(range.start + (GeoOffset)c));
        }
        const std::vector<std::array<std::size_t, 3>> triangles = geoPolygonTriangles(corners);
        for (std::size_t k = 0; k < triangles.size(); ++k) {
            GeoSampleTriangle t;
            t.primitive = primitive;
            t.primitiveIndex = index;
            t.triangleIndex = (int)k;
            for (int c = 0; c < 3; ++c) {
                t.vertices[c] = range.start + (GeoOffset)triangles[k][(std::size_t)c];
                t.points[c] = detail.vertexPoint(t.vertices[c]);
                t.p[c] = corners[triangles[k][(std::size_t)c]];
            }
            const double area = 0.5 * length(cross(sub(t.p[1], t.p[0]), sub(t.p[2], t.p[0])));
            if (!(area > 0.)) {
                continue;
            }
            _triangles.push_back(t);
            _areas.push_back(area);
        }
    });
    _pick.assign(_areas);
}

void
GeoSurfaceSampler::setWeights(std::span<const double> weights)
{
    _pick.assign(weighted(_areas, weights));
}

std::array<double, 3>
GeoSurfaceSampler::uniformBarycentric(double u,
                                      double v)
{
    const double s = std::sqrt(u);

    return { 1. - s, s * (1. - v), s * v };
}

GeoSampleVec3
GeoSurfaceSampler::position(const GeoSampleTriangle& t,
                            const std::array<double, 3>& w)
{
    GeoSampleVec3 out;
    for (int c = 0; c < 3; ++c) {
        out[c] = w[0] * t.p[0][c] + w[1] * t.p[1][c] + w[2] * t.p[2][c];
    }

    return out;
}

GeoCurveSampler::GeoCurveSampler(const GeoDetail& detail,
                                 const GeoElementMask* selected)
{
    detail.primitiveMap().forEachLive([&](GeoIndex index,
                                          GeoOffset primitive) {
        if ((selected && !(*selected)[std::size_t(primitive)]) || (detail.primitiveType(primitive) != eGeoPrimitivePolyline)) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        for (GeoOffset k = 0; k + 1 < range.count; ++k) {
            GeoSampleSegment s;
            s.primitive = primitive;
            s.primitiveIndex = index;
            s.segmentIndex = (int)k;
            s.vertices = { range.start + k, range.start + k + 1 };
            for (int c = 0; c < 2; ++c) {
                s.points[c] = detail.vertexPoint(s.vertices[c]);
                s.p[c] = detail.pointPosition(s.points[c]);
            }
            const double l = length(sub(s.p[1], s.p[0]));
            if (!(l > 0.)) {
                continue;
            }
            _segments.push_back(s);
            _lengths.push_back(l);
        }
    });
    _pick.assign(_lengths);
}

void
GeoCurveSampler::setWeights(std::span<const double> weights)
{
    _pick.assign(weighted(_lengths, weights));
}

GeoSampleVec3
GeoCurveSampler::position(const GeoSampleSegment& s,
                          double t)
{
    GeoSampleVec3 out;
    for (int c = 0; c < 3; ++c) {
        out[c] = (1. - t) * s.p[0][c] + t * s.p[1][c];
    }

    return out;
}

NATRON_NAMESPACE_EXIT
