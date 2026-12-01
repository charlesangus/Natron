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
        const Id first = Id(_halfEdges.size());
        for (GeoOffset k = 0; k < range.count; ++k) {
            HalfEdge h;
            h.vertex = range.start + k;
            h.primitive = offset;
            h.source = detail.vertexPoint(h.vertex);
            h.target = detail.vertexPoint(range.start + (k + 1) % range.count);
            h.next = first + Id((k + 1) % range.count);
            h.prev = first + Id((k + range.count - 1) % range.count);
            _halfEdges.push_back(h);
        }
    });

    const std::size_t count = _halfEdges.size();
    std::vector<Id> order(count);
    for (std::size_t i = 0; i < count; ++i) {
        order[i] = Id(i);
    }
    auto lowKey = [&](Id id) {
        const HalfEdge& h = _halfEdges[std::size_t(id)];
        return std::min(h.source, h.target);
    };
    auto highKey = [&](Id id) {
        const HalfEdge& h = _halfEdges[std::size_t(id)];
        return std::max(h.source, h.target);
    };
    std::sort(order.begin(), order.end(), [&](Id a, Id b) {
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
        const Id edge = Id(_edgeCount++);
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
    std::vector<Id> cursor(_outgoingStart.begin(), _outgoingStart.end() - 1);
    for (std::size_t i = 0; i < count; ++i) {
        _outgoing[std::size_t(cursor[std::size_t(_halfEdges[i].source)]++)] = Id(i);
    }

    _vertexToHalfEdge.assign(std::size_t(detail.vertexMap().offsetSize()), kNone);
    for (std::size_t i = 0; i < count; ++i) {
        _vertexToHalfEdge[std::size_t(_halfEdges[i].vertex)] = Id(i);
    }

    // The half-edges leaving a point are joined into fans through twin(prev(h)), which leaves the
    // same point; more than one fan means the polygons around the point meet only at the point.
    // Every parent is at or below its own slot, so each root search only moves down.
    _nonManifoldPoint.assign(pointSlots, 0);
    std::vector<std::size_t> parent(count);
    for (std::size_t i = 0; i < count; ++i) {
        parent[i] = i;
    }
    auto root = [&parent](std::size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    std::vector<std::size_t> slotOf(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        slotOf[std::size_t(_outgoing[i])] = i;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Id t = _halfEdges[std::size_t(_halfEdges[i].prev)].twin;
        if (t == kNone) {
            continue;
        }
        const std::size_t a = root(slotOf[i]);
        const std::size_t b = root(slotOf[std::size_t(t)]);
        if (a != b) {
            parent[std::max(a, b)] = std::min(a, b);
        }
    }
    for (std::size_t p = 0; p < pointSlots; ++p) {
        const std::size_t from = std::size_t(_outgoingStart[p]);
        const std::size_t to = std::size_t(_outgoingStart[p + 1]);
        bool nonManifold = false;
        for (std::size_t i = from; i < to && !nonManifold; ++i) {
            const HalfEdge& h = _halfEdges[std::size_t(_outgoing[i])];
            nonManifold = h.isNonManifold() || _halfEdges[std::size_t(h.prev)].isNonManifold() || root(i) != root(from);
        }
        if (nonManifold) {
            _nonManifoldPoint[p] = 1;
            ++_nonManifoldPointCount;
        }
    }
}

std::shared_ptr<const GeoHalfEdge>
GeoHalfEdge::forDetail(const GeoDetail& detail)
{
    return detail.halfEdges();
}

std::span<const GeoHalfEdge::Id>
GeoHalfEdge::outgoing(GeoOffset pointOffset) const
{
    if (pointOffset < 0 || std::size_t(pointOffset) + 1 >= _outgoingStart.size()) {
        return {};
    }
    const std::size_t from = std::size_t(_outgoingStart[std::size_t(pointOffset)]);
    const std::size_t to = std::size_t(_outgoingStart[std::size_t(pointOffset) + 1]);
    return std::span<const Id>(_outgoing).subspan(from, to - from);
}

GeoHalfEdge::Id
GeoHalfEdge::halfEdgeOfVertex(GeoOffset vertexOffset) const
{
    if (vertexOffset < 0 || std::size_t(vertexOffset) >= _vertexToHalfEdge.size()) {
        return kNone;
    }
    return _vertexToHalfEdge[std::size_t(vertexOffset)];
}

NATRON_NAMESPACE_EXIT
