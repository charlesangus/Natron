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

#include "GeoExtrudeFronts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <numeric>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {

std::size_t
findRoot(std::vector<std::size_t>& parent,
         std::size_t i)
{
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }

    return i;
}

bool
isExtrudable(const GeoDetail& detail,
             GeoOffset prim)
{
    return detail.primitiveType(prim) == eGeoPrimitivePolygon && detail.primitiveVertices(prim).count >= 3;
}
} // anonymous namespace

std::array<double, 3>
geoExtrudeNewellNormal(const GeoDetail& detail,
                       GeoOffset primitive)
{
    std::array<double, 3> n = { 0., 0., 0. };
    if (!isExtrudable(detail, primitive)) {
        return n;
    }
    const GeoVertexRange range = detail.primitiveVertices(primitive);
    for (GeoOffset i = 0; i < range.count; ++i) {
        const std::array<double, 3> a = detail.pointPosition(detail.vertexPoint(range.start + i));
        const std::array<double, 3> b = detail.pointPosition(detail.vertexPoint(range.start + (i + 1) % range.count));
        n[0] += (a[1] - b[1]) * (a[2] + b[2]);
        n[1] += (a[2] - b[2]) * (a[0] + b[0]);
        n[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }

    return n;
}

std::vector<GeoExtrudeFront>
geoExtrudeFronts(const GeoDetail& detail,
                 const GeoElementMask& primitives,
                 const std::set<GeoEdge>& splitEdges,
                 GeoExtrudeDivideEnum divide)
{
    std::vector<GeoOffset> faces;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (std::size_t(prim) < primitives.size() && primitives[std::size_t(prim)] && isExtrudable(detail, prim)) {
            faces.push_back(prim);
        }
    });

    std::vector<std::size_t> parent(faces.size());
    std::iota(parent.begin(), parent.end(), std::size_t(0));
    if (divide == eGeoExtrudeDivideConnectedComponents) {
        std::map<GeoEdge, std::size_t> firstFace;
        for (std::size_t f = 0; f < faces.size(); ++f) {
            geoForEachPrimitiveEdge(detail, faces[f], [&](const GeoEdge& edge) {
                if (splitEdges.count(edge)) {
                    return;
                }
                const auto inserted = firstFace.try_emplace(edge, f);
                if (!inserted.second) {
                    const std::size_t a = findRoot(parent, inserted.first->second);
                    const std::size_t b = findRoot(parent, f);
                    if (a != b) {
                        parent[std::max(a, b)] = std::min(a, b);
                    }
                }
            });
        }
    }

    std::vector<GeoExtrudeFront> fronts;
    std::vector<std::size_t> frontOfRoot(faces.size(), std::size_t(-1));
    for (std::size_t f = 0; f < faces.size(); ++f) {
        const std::size_t root = findRoot(parent, f);
        if (frontOfRoot[root] == std::size_t(-1)) {
            frontOfRoot[root] = fronts.size();
            fronts.emplace_back();
        }
        fronts[frontOfRoot[root]].primitives.push_back(faces[f]);
    }

    for (GeoExtrudeFront& front : fronts) {
        std::map<GeoOffset, std::size_t> seen;
        std::map<GeoEdge, int> uses;
        std::array<double, 3> normalSum = { 0., 0., 0. };
        for (const GeoOffset prim : front.primitives) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            for (GeoOffset i = 0; i < range.count; ++i) {
                const GeoOffset a = detail.vertexPoint(range.start + i);
                const GeoOffset b = detail.vertexPoint(range.start + (i + 1) % range.count);
                if (seen.try_emplace(a, front.points.size()).second) {
                    front.points.push_back(a);
                }
                if (a != b) {
                    ++uses[GeoEdge(a, b)];
                }
            }
            const std::array<double, 3> n = geoExtrudeNewellNormal(detail, prim);
            const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length > 0.) {
                for (int c = 0; c < 3; ++c) {
                    normalSum[c] += n[c] / length;
                }
            }
        }
        for (const GeoOffset prim : front.primitives) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            for (GeoOffset i = 0; i < range.count; ++i) {
                const GeoOffset va = range.start + i;
                const GeoOffset vb = range.start + (i + 1) % range.count;
                const GeoOffset a = detail.vertexPoint(va);
                const GeoOffset b = detail.vertexPoint(vb);
                if (a != b && uses[GeoEdge(a, b)] == 1) {
                    front.boundary.push_back({ prim, a, b, va, vb });
                }
            }
        }
        const double length = std::sqrt(normalSum[0] * normalSum[0] + normalSum[1] * normalSum[1] + normalSum[2] * normalSum[2]);
        if (length > 1e-12) {
            for (int c = 0; c < 3; ++c) {
                front.normal[c] = normalSum[c] / length;
            }
        }
        for (const GeoOffset p : front.points) {
            const std::array<double, 3> pos = detail.pointPosition(p);
            for (int c = 0; c < 3; ++c) {
                front.centre[c] += pos[c];
            }
        }
        if (!front.points.empty()) {
            for (int c = 0; c < 3; ++c) {
                front.centre[c] /= double(front.points.size());
            }
        }
    }

    return fronts;
}

NATRON_NAMESPACE_EXIT
