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

#include "Global/Macros.h"

#include "Engine/Geo/GeoUVEditOps.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

NATRON_NAMESPACE_ENTER

std::vector<GeoUVCornerValue>
geoUVCornerValues(const GeoUVPicker& picker,
                  std::span<const GeoIndex> vertices)
{
    std::vector<GeoUVCornerValue> out;
    for (GeoIndex vertex : picker.withCoincidentCorners(vertices)) {
        const GeoUVPicker::Corner* corner = picker.cornerOfVertex(vertex);
        if (corner) {
            out.push_back({ vertex, corner->u, corner->v });
        }
    }

    return out;
}

std::vector<GeoUVCornerValue>
geoAlignUV(std::span<const GeoUVCornerValue> corners,
           GeoUVAxisEnum axis,
           GeoUVAlignEnum mode)
{
    std::vector<GeoUVCornerValue> out(corners.begin(), corners.end());
    if (out.empty()) {
        return out;
    }
    auto coordinate = [axis](GeoUVCornerValue& c) -> double& {
        return axis == eGeoUVAxisU ? c.u : c.v;
    };
    double lo = coordinate(out.front());
    double hi = lo;
    for (GeoUVCornerValue& c : out) {
        lo = std::min(lo, coordinate(c));
        hi = std::max(hi, coordinate(c));
    }
    const double target = mode == eGeoUVAlignMin ? lo : (mode == eGeoUVAlignMax ? hi : 0.5 * (lo + hi));
    for (GeoUVCornerValue& c : out) {
        coordinate(c) = target;
    }

    return out;
}

std::vector<GeoUVCornerValue>
geoAlignUVGroups(std::span<const GeoUVCornerValue> corners,
                 std::span<const int> groups,
                 GeoUVAxisEnum axis,
                 GeoUVAlignEnum mode)
{
    std::vector<GeoUVCornerValue> out(corners.begin(), corners.end());
    if (out.empty() || (groups.size() != out.size())) {
        return out;
    }
    const auto pick = [mode](double lo, double hi) {
        return mode == eGeoUVAlignMin ? lo : (mode == eGeoUVAlignMax ? hi : 0.5 * (lo + hi));
    };
    const auto coordinate = [axis](GeoUVCornerValue& c) -> double& {
        return axis == eGeoUVAxisU ? c.u : c.v;
    };
    struct Range {
        double lo = std::numeric_limits<double>::max();
        double hi = std::numeric_limits<double>::lowest();
    };
    std::map<int, Range> byGroup;
    Range all;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double x = coordinate(out[i]);
        Range& r = byGroup[groups[i]];
        r.lo = std::min(r.lo, x);
        r.hi = std::max(r.hi, x);
        all.lo = std::min(all.lo, x);
        all.hi = std::max(all.hi, x);
    }
    const double target = pick(all.lo, all.hi);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const Range& r = byGroup[groups[i]];
        coordinate(out[i]) += target - pick(r.lo, r.hi);
    }

    return out;
}

bool
geoOrderEdgeChain(std::span<const GeoEdge> edges,
                  GeoUVEdgeChain& chain)
{
    chain = GeoUVEdgeChain();
    std::map<GeoIndex, std::vector<GeoIndex>> next;
    for (const GeoEdge& e : edges) {
        if (e.p0 == e.p1) {
            return false;
        }
        std::vector<GeoIndex>& a = next[e.p0];
        if (std::find(a.begin(), a.end(), e.p1) != a.end()) {
            continue;
        }
        a.push_back(e.p1);
        next[e.p1].push_back(e.p0);
    }
    if (next.empty()) {
        return false;
    }
    std::size_t endCount = 0;
    GeoIndex start = next.begin()->first;
    for (const auto& [point, neighbours] : next) {
        if (neighbours.size() > 2) {
            return false;
        }
        if (neighbours.size() == 1) {
            if (endCount == 0) {
                start = point;
            }
            ++endCount;
        }
    }
    if (endCount != 0 && endCount != 2) {
        return false;
    }

    GeoUVEdgeChain result;
    result.closed = endCount == 0;
    GeoIndex previous = -1;
    GeoIndex current = start;
    for (;;) {
        result.points.push_back(current);
        const std::vector<GeoIndex>& n = next[current];
        GeoIndex step = -1;
        for (GeoIndex c : n) {
            if (c != previous) {
                step = c;
                break;
            }
        }
        if (step < 0 || step == start) {
            break;
        }
        previous = current;
        current = step;
    }
    if (result.points.size() != next.size()) {
        return false;
    }
    chain = std::move(result);

    return true;
}

std::vector<GeoIndex>
geoUVChainEdgeVertices(const GeoUVPicker& picker,
                       const GeoUVEdgeChain& chain)
{
    std::set<GeoEdge> links;
    for (std::size_t i = 1; i < chain.points.size(); ++i) {
        links.insert(GeoEdge(chain.points[i - 1], chain.points[i]));
    }
    if (chain.closed && (chain.points.size() > 2)) {
        links.insert(GeoEdge(chain.points.back(), chain.points.front()));
    }
    std::vector<GeoIndex> out;
    const std::vector<GeoUVPicker::Corner>& corners = picker.corners();
    for (const GeoUVPicker::Face& face : picker.faces()) {
        for (std::size_t i = 0; i < face.count; ++i) {
            const GeoUVPicker::Corner& a = corners[face.first + i];
            const GeoUVPicker::Corner& b = corners[face.first + (i + 1) % face.count];
            if (links.count(GeoEdge(a.point, b.point))) {
                out.push_back(a.vertex);
                out.push_back(b.vertex);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());

    return out;
}

std::vector<std::vector<GeoUVCornerValue>>
geoUVChainCorners(const GeoUVPicker& picker,
                  const GeoUVEdgeChain& chain,
                  std::span<const GeoIndex> vertices)
{
    std::map<GeoIndex, std::vector<GeoIndex>> selectedByPoint;
    for (GeoIndex vertex : vertices) {
        const GeoUVPicker::Corner* corner = picker.cornerOfVertex(vertex);
        if (corner) {
            selectedByPoint[corner->point].push_back(vertex);
        }
    }
    std::vector<std::vector<GeoUVCornerValue>> out;
    out.reserve(chain.points.size());
    for (GeoIndex point : chain.points) {
        const auto it = selectedByPoint.find(point);
        out.push_back((it != selectedByPoint.end()) ? geoUVCornerValues(picker, it->second) : std::vector<GeoUVCornerValue>());
    }

    return out;
}

bool
geoUVChainCornersSplit(std::span<const std::vector<GeoUVCornerValue>> chainCorners)
{
    // The spot tolerance GeoUVPicker::withCoincidentCorners welds corners within.
    constexpr double kSameSpot = 1e-6;
    for (const std::vector<GeoUVCornerValue>& point : chainCorners) {
        for (const GeoUVCornerValue& c : point) {
            if ((std::abs(c.u - point.front().u) > kSameSpot) || (std::abs(c.v - point.front().v) > kSameSpot)) {
                return true;
            }
        }
    }

    return false;
}

std::vector<GeoUVCornerValue>
geoStraightenUV(std::span<const std::vector<GeoUVCornerValue>> chainCorners,
                bool distributeEvenly)
{
    std::vector<GeoUVCornerValue> out;
    std::vector<std::size_t> nodes;
    for (std::size_t i = 0; i < chainCorners.size(); ++i) {
        if (!chainCorners[i].empty()) {
            nodes.push_back(i);
        }
    }
    const std::size_t n = nodes.size();
    if (n < 2) {
        return out;
    }
    auto position = [&](std::size_t k, double& u, double& v) {
        const GeoUVCornerValue& c = chainCorners[nodes[k]].front();
        u = c.u;
        v = c.v;
    };

    double cu = 0.;
    double cv = 0.;
    for (std::size_t k = 0; k < n; ++k) {
        double u, v;
        position(k, u, v);
        cu += u;
        cv += v;
    }
    cu /= (double)n;
    cv /= (double)n;
    double suu = 0.;
    double svv = 0.;
    double suv = 0.;
    for (std::size_t k = 0; k < n; ++k) {
        double u, v;
        position(k, u, v);
        suu += (u - cu) * (u - cu);
        svv += (v - cv) * (v - cv);
        suv += (u - cu) * (v - cv);
    }
    // Principal axis of the 2x2 covariance: the line minimising squared perpendicular distance.
    const double angle = 0.5 * std::atan2(2. * suv, suu - svv);
    double du = std::cos(angle);
    double dv = std::sin(angle);
    double fu, fv, lu, lv;
    position(0, fu, fv);
    position(n - 1, lu, lv);
    const double spread = std::max(suu, svv);
    if (!(spread > 0.)) {
        return out;
    }
    if (du * (lu - fu) + dv * (lv - fv) < 0.) {
        du = -du;
        dv = -dv;
    }

    std::vector<double> t(n);
    for (std::size_t k = 0; k < n; ++k) {
        double u, v;
        position(k, u, v);
        t[k] = (u - cu) * du + (v - cv) * dv;
    }
    if (distributeEvenly) {
        const double t0 = t.front();
        const double t1 = t.back();
        for (std::size_t k = 0; k < n; ++k) {
            t[k] = t0 + (t1 - t0) * (double)k / (double)(n - 1);
        }
    } else {
        std::vector<double> along(n, 0.);
        for (std::size_t k = 1; k < n; ++k) {
            double pu, pv, u, v;
            position(k - 1, pu, pv);
            position(k, u, v);
            along[k] = along[k - 1] + std::hypot(u - pu, v - pv);
        }
        // The offset that minimises the squared shift along the line from each point's projection.
        double offset = 0.;
        for (std::size_t k = 0; k < n; ++k) {
            offset += t[k] - along[k];
        }
        offset /= (double)n;
        for (std::size_t k = 0; k < n; ++k) {
            t[k] = offset + along[k];
        }
    }
    for (std::size_t k = 0; k < n; ++k) {
        const double u = cu + t[k] * du;
        const double v = cv + t[k] * dv;
        for (const GeoUVCornerValue& c : chainCorners[nodes[k]]) {
            out.push_back({ c.vertex, u, v });
        }
    }

    return out;
}

GeoUVSnapPoints::GeoUVSnapPoints(std::vector<std::array<double, 2>> points,
                                 double cellSize)
    : _points(std::move(points))
{
    if (_points.size() > std::numeric_limits<std::uint32_t>::max()) {
        _points.resize(std::numeric_limits<std::uint32_t>::max());
    }
    if (!(cellSize > 0.)) {
        double extent = 0.;
        if (!_points.empty()) {
            double lo[2] = { _points[0][0], _points[0][1] };
            double hi[2] = { lo[0], lo[1] };
            for (const std::array<double, 2>& p : _points) {
                for (int a = 0; a < 2; ++a) {
                    lo[a] = std::min(lo[a], p[a]);
                    hi[a] = std::max(hi[a], p[a]);
                }
            }
            extent = std::max(hi[0] - lo[0], hi[1] - lo[1]);
        }
        cellSize = (extent > 0.) ? extent / std::sqrt(double(_points.size())) : 1.;
    }
    _cellSize = cellSize;
    _cells.reserve(_points.size());
    for (std::size_t i = 0; i < _points.size(); ++i) {
        _cells.emplace_back(cellKey(cellOf(_points[i][0]), cellOf(_points[i][1])), std::uint32_t(i));
    }
    std::sort(_cells.begin(), _cells.end());
}

std::int64_t
GeoUVSnapPoints::cellOf(double coordinate) const
{
    const double cell = std::floor(coordinate / _cellSize);
    const double limit = double(std::numeric_limits<std::int32_t>::max());

    return std::isfinite(cell) ? std::int64_t(std::clamp(cell, -limit, limit)) : 0;
}

std::uint64_t
GeoUVSnapPoints::cellKey(std::int64_t x,
                         std::int64_t y) const
{
    return (std::uint64_t(std::uint32_t(std::int32_t(x))) << 32) | std::uint64_t(std::uint32_t(std::int32_t(y)));
}

bool
GeoUVSnapPoints::nearest(const std::array<double, 2>& uv,
                         double maxDistance,
                         std::array<double, 2>* found) const
{
    if (_points.empty() || !(maxDistance >= 0.)) {
        return false;
    }
    double best = maxDistance * maxDistance;
    bool any = false;
    const auto consider = [&](const std::array<double, 2>& p) {
        const double du = p[0] - uv[0];
        const double dv = p[1] - uv[1];
        const double d2 = du * du + dv * dv;
        if (d2 <= best) {
            best = d2;
            *found = p;
            any = true;
        }
    };
    const double reach = std::ceil(maxDistance / _cellSize);
    const double span = 2. * reach + 1.;
    // Past as many cells as points, reading every point is the cheaper walk.
    if (!std::isfinite(span) || (span * span >= double(_points.size()))) {
        for (const std::array<double, 2>& p : _points) {
            consider(p);
        }

        return any;
    }
    const std::int64_t r = std::int64_t(reach);
    const std::int64_t cu = cellOf(uv[0]);
    const std::int64_t cv = cellOf(uv[1]);
    for (std::int64_t x = cu - r; x <= cu + r; ++x) {
        for (std::int64_t y = cv - r; y <= cv + r; ++y) {
            const std::uint64_t key = cellKey(x, y);
            auto it = std::lower_bound(_cells.begin(), _cells.end(), std::make_pair(key, std::uint32_t(0)));
            for (; (it != _cells.end()) && (it->first == key); ++it) {
                consider(_points[it->second]);
            }
        }
    }

    return any;
}

GeoUVSnapResult
geoSnapUV(const std::array<double, 2>& uv,
          const GeoUVSnapSettings& settings,
          const GeoUVSnapPoints* points,
          bool snapU,
          bool snapV)
{
    GeoUVSnapResult result;
    result.uv = uv;
    const bool snaps[2] = { snapU, snapV };
    std::array<double, 2> found { 0., 0. };
    if (settings.point && points && (settings.tolerance > 0.) && points->nearest(uv, settings.tolerance, &found)) {
        for (int a = 0; a < 2; ++a) {
            if (snaps[a]) {
                result.uv[a] = found[a];
                result.targets[a] = eGeoUVSnapPoint;
            }
        }

        return result;
    }
    const bool hasResolution = (settings.pixelWidth > 0) && (settings.pixelHeight > 0);
    const bool grid = (settings.grid || (settings.pixel && !hasResolution)) && (settings.gridSpacing > 0.);
    const bool pixel = settings.pixel && hasResolution;
    for (int a = 0; a < 2; ++a) {
        if (!snaps[a]) {
            continue;
        }
        const double x = uv[a];
        double bestDistance = std::numeric_limits<double>::infinity();
        const auto consider = [&](double candidate, GeoUVSnapTargetEnum target) {
            const double distance = std::abs(candidate - x);
            if (std::isfinite(candidate) && (distance < bestDistance)) {
                bestDistance = distance;
                result.uv[a] = candidate;
                result.targets[a] = target;
            }
        };
        if (settings.tileEdge && (settings.tolerance > 0.)) {
            const double edge = std::round(x);
            if (std::abs(edge - x) <= settings.tolerance) {
                consider(edge, eGeoUVSnapTileEdge);
            }
        }
        if (pixel) {
            const double count = double((a == 0) ? settings.pixelWidth : settings.pixelHeight);
            consider(std::round(x * count) / count, eGeoUVSnapPixel);
        }
        if (grid) {
            consider(std::round(x / settings.gridSpacing) * settings.gridSpacing, eGeoUVSnapGrid);
        }
    }

    return result;
} // geoSnapUV

NATRON_NAMESPACE_EXIT
