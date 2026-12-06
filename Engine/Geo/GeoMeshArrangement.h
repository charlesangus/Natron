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

#ifndef Engine_Geo_GeoMeshArrangement_h
#define Engine_Geo_GeoMeshArrangement_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Triangles to arrange: positions plus triangles that each remember the operand, the
 * primitive and the detail vertex of every corner they came from.
 **/
struct GeoMeshArrangementInput {
    struct Triangle {
        std::array<std::int32_t, 3> points = { 0, 0, 0 };
        std::int32_t operand = 0;
        GeoOffset primitive = GeoIndexMap::kInvalidOffset;
        std::array<GeoOffset, 3> vertices = { GeoIndexMap::kInvalidOffset, GeoIndexMap::kInvalidOffset, GeoIndexMap::kInvalidOffset };
    };

    std::vector<std::array<double, 3>> positions;
    std::vector<Triangle> triangles;
};

/**
 * @brief Triangulates the live polygons of @p detail. Each primitive's operand is read from the
 * int primitive attribute @p operandAttribute (0 for operand A, 1 for operand B); without that
 * attribute every primitive is operand 0. Polylines and packed primitives are skipped.
 **/
GeoMeshArrangementInput geoMeshArrangementInput(const GeoDetail& detail,
                                                std::string_view operandAttribute = "operand");

struct GeoMeshArrangementOptions {
    // Output points closer than this are merged; zero or less picks relativeSnapTolerance times
    // the diagonal of the input bounds.
    double snapTolerance = 0.;
    double relativeSnapTolerance = 1e-10;
    // Zero or less uses the global thread pool's size. The result does not depend on it.
    int maxThreads = 0;
    // Tests every triangle pair instead of querying the bounding volume hierarchy.
    bool bruteForcePairs = false;
};

/**
 * @brief The arrangement of a triangle soup: every input triangle split along its intersections
 * with the others, so that no two output triangles cross and triangles meet only along whole
 * shared edges. Coplanar overlaps are cut along both triangles' boundaries in their shared plane,
 * so the overlap is triangulated in each of them over the same boundary.
 *
 * Intersections are decided with exact orientation predicates on the input coordinates and
 * identified symbolically (an edge through a plane, two crossing edges, three planes), so a point
 * that several triangles share is one output point. Coordinates are evaluated in double once per
 * point; points closer than the snap tolerance are merged and the merges recorded in snaps.
 *
 * Every output triangle keeps the orientation of its source triangle, which is what winding
 * numbers are counted against. Output triangles are grouped into patches: maximal sets of one
 * operand connected across non-seam edges that exactly two triangles share. A patch never crosses
 * another surface, so a winding label is constant over it.
 **/
struct GeoMeshArrangement {
    enum PointKindEnum : std::int8_t {
        // ids[0]: input position.
        ePointKindInput = 0,
        // ids[0], ids[1]: an input edge's two positions; ids[2]: a triangle in the plane it crosses.
        ePointKindEdgePlane,
        // ids[0], ids[1] and ids[2], ids[3]: the positions of two crossing input edges.
        ePointKindEdgeEdge,
        // ids[0..2]: one triangle in each of three planes.
        ePointKindThreePlanes,
        // ids[0]: the source triangle whose triangulation had to add the point.
        ePointKindSteiner,
    };

    struct PointSource {
        PointKindEnum kind = ePointKindInput;
        std::array<std::int32_t, 4> ids = { -1, -1, -1, -1 };
    };

    struct Snap {
        PointSource merged;
        std::int32_t into = -1;
        double distance = 0.;
    };

    struct Triangle {
        std::array<std::int32_t, 3> points = { 0, 0, 0 };
        std::int32_t sourceTriangle = -1;
        std::int32_t operand = 0;
        GeoOffset primitive = GeoIndexMap::kInvalidOffset;
        // weights[c] are corner c's barycentric weights over the source triangle's corners.
        std::array<std::array<double, 3>, 3> weights = {};
    };

    struct Edge {
        std::array<std::int32_t, 2> points = { 0, 0 };
        // Range of edgeTriangles holding the triangles that use this edge, in increasing order.
        std::int32_t firstTriangle = 0;
        std::int32_t triangleCount = 0;
        // Lies on an intersection between two input triangles.
        bool seam = false;
    };

    std::vector<std::array<double, 3>> points;
    std::vector<PointSource> pointSources;
    std::vector<Snap> snaps;

    std::vector<GeoMeshArrangementInput::Triangle> sourceTriangles;
    std::vector<Triangle> triangles;

    // Sorted by point pair.
    std::vector<Edge> edges;
    std::vector<std::int32_t> edgeTriangles;
    // triangleEdges[t][c] is the edge from corner c to corner c + 1.
    std::vector<std::array<std::int32_t, 3>> triangleEdges;

    std::vector<std::int32_t> patches;
    std::int32_t patchCount = 0;

    double snapTolerance = 0.;
    // Source triangles with collinear corners, left out of the output.
    std::int32_t degenerateTriangles = 0;
    // Source triangles whose constrained triangulation failed and were output unsplit.
    std::int32_t failedTriangles = 0;

    std::array<double, 3> triangleNormal(std::int32_t triangle) const;
    double triangleArea(std::int32_t triangle) const;

    /** @brief The triangles for which @p keep returns true, in increasing order. */
    template <typename Predicate>
    std::vector<std::int32_t> selectTriangles(Predicate keep) const
    {
        std::vector<std::int32_t> out;
        for (std::size_t t = 0; t < triangles.size(); ++t) {
            if (keep(std::int32_t(t))) {
                out.push_back(std::int32_t(t));
            }
        }

        return out;
    }
};

GeoMeshArrangement geoMeshArrangement(const GeoMeshArrangementInput& input,
                                      const GeoMeshArrangementOptions& options = GeoMeshArrangementOptions());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoMeshArrangement_h
