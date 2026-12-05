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

#ifndef Engine_Geo_GeoHalfEdge_h
#define Engine_Geo_GeoHalfEdge_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A read-only half-edge view of a detail's live polygons (polylines, Bezier curves, packed
 * primitives and polygons of fewer than three vertices are left out). Each polygon vertex gives one
 * half-edge running from its point to the next vertex's point.
 *
 * Half-edges are numbered in dense primitive order, then vertex order, so the numbering is
 * deterministic. Points are referred to by offset and primitives and vertices by offset, which
 * stay valid across tombstones. Edges are numbered by their sorted point pair.
 *
 * An edge is a boundary edge when exactly one half-edge uses it. It is non-manifold when more than
 * two half-edges use it, or two use it in the same direction (inconsistent winding). Non-manifold
 * half-edges are flagged, never rejected, and have no twin. A point is non-manifold when the
 * polygons around it form more than one fan (they meet only at the point, as in a bow-tie), or
 * when it touches a non-manifold edge. Immutable once built and safe to query from many threads.
 **/
class GeoHalfEdge {
public:
    typedef std::int64_t Id;

    static constexpr Id kNone = -1;

    enum Flags : std::uint8_t {
        eBoundary = 1,
        eNonManifold = 2
    };

    struct HalfEdge {
        GeoOffset source = -1;
        GeoOffset target = -1;
        GeoOffset primitive = -1;
        GeoOffset vertex = -1;
        Id next = kNone;
        Id prev = kNone;
        Id twin = kNone;
        Id edge = kNone;
        std::uint8_t flags = 0;

        bool isBoundary() const
        {
            return (flags & eBoundary) != 0;
        }

        bool isNonManifold() const
        {
            return (flags & eNonManifold) != 0;
        }
    };

    explicit GeoHalfEdge(const GeoDetail& detail);

    /** @brief The view detail holds, see GeoDetail::halfEdges(). */
    static std::shared_ptr<const GeoHalfEdge> forDetail(const GeoDetail& detail);

    std::size_t halfEdgeCount() const
    {
        return _halfEdges.size();
    }

    /** @brief Number of distinct undirected edges. */
    std::size_t edgeCount() const
    {
        return _edgeCount;
    }

    const HalfEdge& halfEdge(Id id) const
    {
        return _halfEdges[std::size_t(id)];
    }

    std::span<const HalfEdge> halfEdges() const
    {
        return _halfEdges;
    }

    /** @brief Ids of the half-edges leaving the point at @p pointOffset, in ascending order. */
    std::span<const Id> outgoing(GeoOffset pointOffset) const;

    /** @brief The half-edge for the vertex at @p vertexOffset, or kNone if it is not in a polygon. */
    Id halfEdgeOfVertex(GeoOffset vertexOffset) const;

    /** @brief True if the point at @p pointOffset is non-manifold, see the class description. */
    bool isNonManifoldPoint(GeoOffset pointOffset) const
    {
        return pointOffset >= 0 && std::size_t(pointOffset) < _nonManifoldPoint.size() && _nonManifoldPoint[std::size_t(pointOffset)] != 0;
    }

    std::size_t nonManifoldPointCount() const
    {
        return _nonManifoldPointCount;
    }

    /** @brief True if any half-edge is flagged non-manifold or any point is non-manifold. */
    bool hasNonManifold() const
    {
        return _nonManifoldCount != 0 || _nonManifoldPointCount != 0;
    }

private:
    std::vector<HalfEdge> _halfEdges;
    std::vector<Id> _outgoingStart;
    std::vector<Id> _outgoing;
    std::vector<Id> _vertexToHalfEdge;
    std::vector<std::uint8_t> _nonManifoldPoint;
    std::size_t _edgeCount = 0;
    std::size_t _nonManifoldCount = 0;
    std::size_t _nonManifoldPointCount = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoHalfEdge_h
