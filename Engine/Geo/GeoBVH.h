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

#ifndef Engine_Geo_GeoBVH_h
#define Engine_Geo_GeoBVH_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

class GeoElementGroup;

/**
 * @brief Splits a polygon into n - 2 triangles of corner numbers by ear clipping in the plane of
 * its Newell normal. A corner the clipping cannot classify (a degenerate or self-intersecting
 * outline) is clipped anyway so every polygon yields n - 2 triangles. GeoBVH triangulates with it,
 * so operators that sample through a GeoBVH see the same triangles. @p remaining is scratch.
 **/
void geoTriangulatePolygon(const std::vector<std::array<double, 3>>& points,
                           std::vector<std::uint32_t>& remaining,
                           std::vector<std::array<std::uint32_t, 3>>& out);

/**
 * @brief A bounding volume hierarchy over the triangles of a detail's live polygons, answering by
 * dense primitive number. Each polygon of n >= 3 vertices is split into n - 2 triangles (ear
 * clipping in the polygon's plane, so concave polygons stay inside their outline).
 *
 * A primitive's parametric uv places its vertices in the unit square: a triangle's at (0, 0),
 * (1, 0), (0, 1); a quad's at the square's corners in vertex order; a larger polygon's evenly
 * round the circle inscribed in the square. The uv of a point on the polygon interpolates those
 * places over the triangle the point lies in, so position() and vertexWeights() invert the uv
 * the queries return exactly.
 *
 * Distances are computed in double from the stored positions. Equal distances resolve to the
 * lower primitive number. Triangles with a NaN coordinate are left out. Immutable once built
 * and safe to query from many threads.
 **/
class GeoBVH {
public:
    explicit GeoBVH(const GeoDetail& detail);

    /** @brief The BVH detail holds, see GeoDetail::bvh(). */
    static std::shared_ptr<const GeoBVH> forDetail(const GeoDetail& detail);

    struct Hit {
        // -1 for a miss, and then the other members are unset.
        GeoIndex primitive = -1;
        // The ray parameter for a ray query, the distance for a closest-point query.
        double distance = std::numeric_limits<double>::infinity();
        std::array<double, 3> position { 0., 0., 0. };
        std::array<double, 2> uv { 0., 0. };
    };

    std::size_t triangleCount() const
    {
        return _triangles.size();
    }

    /**
     * @brief The hit nearest the origin among origin + t * direction for t in [0, maxT]. Triangles
     * are two-sided. A non-null group keeps only its member primitives.
     **/
    Hit intersect(const std::array<double, 3>& origin,
                  const std::array<double, 3>& direction,
                  double maxT = std::numeric_limits<double>::infinity(),
                  const GeoElementGroup* group = nullptr) const;

    /**
     * @brief Every hit along the ray, at most one per primitive (the nearest), into a cleared out
     * by increasing ray parameter.
     **/
    void intersectAll(const std::array<double, 3>& origin,
                      const std::array<double, 3>& direction,
                      double maxT,
                      std::vector<Hit>& out,
                      const GeoElementGroup* group = nullptr) const;

    /**
     * @brief Every triangle the ray crosses, in no particular order, into a cleared out: a polygon
     * can report several hits, where the ray crosses it more than once or meets an edge between
     * two of its triangles.
     **/
    void intersectTriangles(const std::array<double, 3>& origin,
                            const std::array<double, 3>& direction,
                            double maxT,
                            std::vector<Hit>& out,
                            const GeoElementGroup* group = nullptr) const;

    /**
     * @brief The hit farthest from the origin among all triangles the ray crosses, so a folded
     * primitive reports its far crossing. Equal distances go to the lower primitive number.
     **/
    Hit intersectFarthest(const std::array<double, 3>& origin,
                          const std::array<double, 3>& direction,
                          double maxT = std::numeric_limits<double>::infinity(),
                          const GeoElementGroup* group = nullptr) const;

    /** @brief The closest surface point within maxDistance (inclusive), or a miss. */
    Hit closest(const std::array<double, 3>& position,
                double maxDistance = std::numeric_limits<double>::infinity(),
                const GeoElementGroup* group = nullptr) const;

    /**
     * @brief As closest(), with distances measured in the space the affine map @p toSpace takes
     * the BVH's space to, where @p position and @p maxDistance are given. Row r of @p toSpace
     * gives coordinate r from (x, y, z, 1). Under a non-uniform scale this differs from closest()
     * on the unmapped position. The hit's position stays in the BVH's space; its distance is
     * measured in the mapped one.
     **/
    Hit closestMapped(const std::array<std::array<double, 4>, 3>& toSpace,
                      const std::array<double, 3>& position,
                      double maxDistance = std::numeric_limits<double>::infinity(),
                      const GeoElementGroup* group = nullptr) const;

    /**
     * @brief The vertex offsets and weights that interpolate the primitive at uv; false when the
     * number is not a polygon the BVH holds. A uv outside the primitive's parametric domain is
     * clamped onto it.
     **/
    bool vertexWeights(GeoIndex primitive,
                       const std::array<double, 2>& uv,
                       std::array<GeoOffset, 3>& vertices,
                       std::array<double, 3>& weights) const;

    /** @brief The surface position at a primitive's uv, or false as vertexWeights(). */
    bool position(GeoIndex primitive, const std::array<double, 2>& uv, std::array<double, 3>& out) const;

private:
    struct Triangle {
        std::array<std::array<double, 3>, 3> p;
        // Corner numbers within the primitive's vertex range.
        std::array<std::uint32_t, 3> corners;
        std::uint32_t primitive = 0;
    };

    struct Primitive {
        GeoOffset offset = GeoIndexMap::kInvalidOffset;
        GeoOffset vertexStart = GeoIndexMap::kInvalidOffset;
        std::uint32_t vertexCount = 0;
        std::uint32_t firstTriangle = 0;
        std::uint32_t triangleCount = 0;
    };

    struct Node {
        std::array<double, 3> lo;
        std::array<double, 3> hi;
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        std::int32_t left = -1;
        std::int32_t right = -1;
    };

    struct Build;

    std::array<double, 2> cornerUV(const Primitive& primitive, std::uint32_t corner) const;
    std::array<double, 2> triangleUV(const Triangle& t, double b1, double b2) const;
    bool included(const Triangle& t, const GeoElementGroup* group) const;
    bool locate(GeoIndex primitive, const std::array<double, 2>& uv, std::uint32_t& triangle,
                std::array<double, 3>& weights) const;

    std::vector<Primitive> _primitives;
    std::vector<Triangle> _triangles;
    // Triangle numbers in leaf order; a leaf covers [begin, end) of it.
    std::vector<std::uint32_t> _order;
    std::vector<Node> _nodes;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoBVH_h
