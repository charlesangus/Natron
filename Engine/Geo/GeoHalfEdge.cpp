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

#include "GeoHalfEdge.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

GeoHalfEdge::GeoHalfEdge(const GeoDetail& detail)
{
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        if (detail.primitiveType(offset) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(offset);
        if (range.count < 3) {
            return;
        }
        const std::int32_t first = std::int32_t(_halfEdges.size());
        for (GeoOffset k = 0; k < range.count; ++k) {
            HalfEdge h;
            h.vertex = range.start + k;
            h.primitive = offset;
            h.source = detail.vertexPoint(h.vertex);
            h.target = detail.vertexPoint(range.start + (k + 1) % range.count);
            h.next = first + std::int32_t((k + 1) % range.count);
            h.prev = first + std::int32_t((k + range.count - 1) % range.count);
            _halfEdges.push_back(h);
        }
    });
    if (_halfEdges.size() > std::size_t(std::numeric_limits<std::int32_t>::max())) {
        throw std::runtime_error("GeoHalfEdge: too many half-edges");
    }

    const std::size_t count = _halfEdges.size();
    std::vector<std::int32_t> order(count);
    for (std::size_t i = 0; i < count; ++i) {
        order[i] = std::int32_t(i);
    }
    auto lowKey = [&](std::int32_t id) {
        const HalfEdge& h = _halfEdges[std::size_t(id)];
        return std::min(h.source, h.target);
    };
    auto highKey = [&](std::int32_t id) {
        const HalfEdge& h = _halfEdges[std::size_t(id)];
        return std::max(h.source, h.target);
    };
    std::sort(order.begin(), order.end(), [&](std::int32_t a, std::int32_t b) {
        const GeoOffset la = lowKey(a);
        const GeoOffset lb = lowKey(b);
        if (la != lb) {
            return la < lb;
        }
        const GeoOffset ha = highKey(a);
        const GeoOffset hb = highKey(b);
        if (ha != hb) {
            return ha < hb;
        }
        return a < b;
    });

    std::size_t begin = 0;
    while (begin < count) {
        std::size_t end = begin + 1;
        while (end < count && lowKey(order[end]) == lowKey(order[begin]) && highKey(order[end]) == highKey(order[begin])) {
            ++end;
        }
        const std::int32_t edge = std::int32_t(_edgeCount++);
        for (std::size_t i = begin; i < end; ++i) {
            _halfEdges[std::size_t(order[i])].edge = edge;
        }
        const std::size_t uses = end - begin;
        if (uses == 1) {
            _halfEdges[std::size_t(order[begin])].flags |= eBoundary;
        } else {
            HalfEdge& a = _halfEdges[std::size_t(order[begin])];
            HalfEdge& b = _halfEdges[std::size_t(order[begin + 1])];
            if (uses == 2 && a.source == b.target && a.target == b.source && a.source != a.target) {
                a.twin = order[begin + 1];
                b.twin = order[begin];
            } else {
                for (std::size_t i = begin; i < end; ++i) {
                    _halfEdges[std::size_t(order[i])].flags |= eNonManifold;
                }
                _nonManifoldCount += uses;
            }
        }
        begin = end;
    }

    const std::size_t pointSlots = std::size_t(detail.pointMap().offsetSize());
    _outgoingStart.assign(pointSlots + 1, 0);
    for (const HalfEdge& h : _halfEdges) {
        ++_outgoingStart[std::size_t(h.source) + 1];
    }
    for (std::size_t i = 0; i < pointSlots; ++i) {
        _outgoingStart[i + 1] += _outgoingStart[i];
    }
    _outgoing.resize(count);
    std::vector<std::int32_t> cursor(_outgoingStart.begin(), _outgoingStart.end() - 1);
    for (std::size_t i = 0; i < count; ++i) {
        _outgoing[std::size_t(cursor[std::size_t(_halfEdges[i].source)]++)] = std::int32_t(i);
    }

    _vertexToHalfEdge.assign(std::size_t(detail.vertexMap().offsetSize()), kNone);
    for (std::size_t i = 0; i < count; ++i) {
        _vertexToHalfEdge[std::size_t(_halfEdges[i].vertex)] = std::int32_t(i);
    }
}

std::shared_ptr<const GeoHalfEdge>
GeoHalfEdge::forDetail(const GeoDetail& detail)
{
    return detail.halfEdges();
}

std::span<const std::int32_t>
GeoHalfEdge::outgoing(GeoOffset pointOffset) const
{
    if (pointOffset < 0 || std::size_t(pointOffset) + 1 >= _outgoingStart.size()) {
        return {};
    }
    const std::size_t from = std::size_t(_outgoingStart[std::size_t(pointOffset)]);
    const std::size_t to = std::size_t(_outgoingStart[std::size_t(pointOffset) + 1]);
    return std::span<const std::int32_t>(_outgoing).subspan(from, to - from);
}

std::int32_t
GeoHalfEdge::halfEdgeOfVertex(GeoOffset vertexOffset) const
{
    if (vertexOffset < 0 || std::size_t(vertexOffset) >= _vertexToHalfEdge.size()) {
        return kNone;
    }
    return _vertexToHalfEdge[std::size_t(vertexOffset)];
}

NATRON_NAMESPACE_EXIT
