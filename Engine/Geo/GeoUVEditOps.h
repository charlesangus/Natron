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

#ifndef Engine_Geo_GeoUVEditOps_h
#define Engine_Geo_GeoUVEditOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <span>
#include <vector>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoUVView.h"

NATRON_NAMESPACE_ENTER

/** @brief A face corner (vertex index) and the uv it holds, or is to be given. */
struct GeoUVCornerValue {
    GeoIndex vertex = -1;
    double u = 0.;
    double v = 0.;
};

enum GeoUVAxisEnum {
    eGeoUVAxisU = 0,
    eGeoUVAxisV,
};

enum GeoUVAlignEnum {
    eGeoUVAlignMin = 0,
    eGeoUVAlignMax,
    eGeoUVAlignCentre,
};

/**
 * @brief The uv of @p vertices and of the corners a move of them takes along
 * (GeoUVPicker::withCoincidentCorners), ascending by vertex. A vertex of no polygon read is dropped.
 **/
std::vector<GeoUVCornerValue> geoUVCornerValues(const GeoUVPicker& picker,
                                                std::span<const GeoIndex> vertices);

/**
 * @brief @p corners with their coordinate on @p axis set to the smallest, the largest or the
 * middle of the range @p corners span on it; the other coordinate is untouched. Empty in, empty out.
 **/
std::vector<GeoUVCornerValue> geoAlignUV(std::span<const GeoUVCornerValue> corners,
                                         GeoUVAxisEnum axis,
                                         GeoUVAlignEnum mode);

/** @brief Points in order along a polyline; closed when the last joins back to the first. */
struct GeoUVEdgeChain {
    std::vector<GeoIndex> points;
    bool closed = false;
};

/**
 * @brief Orders @p edges (point pairs) into one chain. False, with @p chain left empty, when
 * there are no edges, when a point has more than two edges, or when the edges are not connected.
 * Repeated edges count once. An open chain starts at its lower-numbered end.
 **/
bool geoOrderEdgeChain(std::span<const GeoEdge> edges,
                       GeoUVEdgeChain& chain);

/**
 * @brief The corners of the chain's points, one list per point in chain order, taken from
 * @p vertices (expanded to coincident corners). A point with none of @p vertices takes all
 * its corners. Points of no polygon read give an empty list.
 **/
std::vector<std::vector<GeoUVCornerValue>> geoUVChainCorners(const GeoUVPicker& picker,
                                                             const GeoUVEdgeChain& chain,
                                                             std::span<const GeoIndex> vertices);

/**
 * @brief Moves the points of an open chain onto the least-squares (total) line through them.
 * Each point's corners all move to the same spot, that of its first corner projected on the
 * line. With @p distributeEvenly the points are spaced equally between the projections of the
 * first and last, otherwise each keeps its projected place along the line. Returns the moved
 * corners; empty, with nothing to move, when the chain has fewer than two points or every point
 * is at one spot, so no line exists.
 **/
std::vector<GeoUVCornerValue> geoStraightenUV(std::span<const std::vector<GeoUVCornerValue>> chainCorners,
                                              bool distributeEvenly);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoUVEditOps_h
