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

#ifndef Engine_Geo_GeoExtrudeFronts_h
#define Engine_Geo_GeoExtrudeFronts_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <set>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/** @brief How the selected faces gather into fronts that extrude together. */
enum GeoExtrudeDivideEnum {
    // Faces sharing an edge outside the split edges form one front.
    eGeoExtrudeDivideConnectedComponents = 0,
    // Every face is a front of its own.
    eGeoExtrudeDivideIndividualElements,
};

/**
 * @brief A side of a front face that no other face of the front shares, from @p from to @p to
 * in the face's winding order.
 **/
struct GeoExtrudeBoundaryEdge {
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    GeoOffset from = GeoIndexMap::kInvalidOffset;
    GeoOffset to = GeoIndexMap::kInvalidOffset;
    GeoOffset fromVertex = GeoIndexMap::kInvalidOffset;
    GeoOffset toVertex = GeoIndexMap::kInvalidOffset;
};

/** @brief Faces that extrude together, with what extruding them needs. */
struct GeoExtrudeFront {
    // Ascending element numbers.
    std::vector<GeoOffset> primitives;
    // Every point the faces use, once, in the order the faces first use them.
    std::vector<GeoOffset> points;
    // In face order, then in each face's winding order.
    std::vector<GeoExtrudeBoundaryEdge> boundary;
    // The average of the faces' unit normals, normalized; zero when they cancel out.
    std::array<double, 3> normal = { 0., 0., 0. };
    // The average position of the points.
    std::array<double, 3> centre = { 0., 0., 0. };
};

/**
 * @brief Twice the polygon's area along its normal by Newell's method, so a non-planar polygon
 * still has a best-fit normal; zero for other primitive types and polygons under three vertices.
 **/
std::array<double, 3> geoExtrudeNewellNormal(const GeoDetail& detail,
                                             GeoOffset primitive);

/**
 * @brief Gathers the polygons of @p primitives (a mask over primitive offsets) into fronts,
 * ordered by their lowest element number. Other primitive types and polygons under three
 * vertices are left out. With connected components, faces sharing an edge that is not in
 * @p splitEdges join one front.
 **/
std::vector<GeoExtrudeFront> geoExtrudeFronts(const GeoDetail& detail,
                                              const GeoElementMask& primitives,
                                              const std::set<GeoEdge>& splitEdges,
                                              GeoExtrudeDivideEnum divide);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoExtrudeFronts_h
