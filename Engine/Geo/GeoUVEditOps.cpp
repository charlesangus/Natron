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
#include <map>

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
        if (it != selectedByPoint.end()) {
            out.push_back(geoUVCornerValues(picker, it->second));
        } else {
            const GeoIndex p = point;
            out.push_back(geoUVCornerValues(picker, picker.verticesOfPoints(std::span<const GeoIndex>(&p, 1))));
        }
    }

    return out;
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

NATRON_NAMESPACE_EXIT
