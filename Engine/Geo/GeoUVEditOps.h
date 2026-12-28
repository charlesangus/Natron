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

#include <array>
#include <cstdint>
#include <span>
#include <utility>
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

/**
 * @brief Moves each group of @p corners (@p groups[i] is the group of corners[i]) by a
 * translation along @p axis only, so that the smallest, largest or middle of the range the group
 * spans on it lands on the same of the range all @p corners span. A group keeps its shape.
 * Empty in, empty out. @p groups must hold one entry per corner.
 **/
std::vector<GeoUVCornerValue> geoAlignUVGroups(std::span<const GeoUVCornerValue> corners,
                                               std::span<const int> groups,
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
 * @brief The vertices at both ends of every polygon edge the picker read that joins two points
 * next to each other along @p chain, ascending and unique: the chain's corners on the faces it
 * runs through, and no corner of a face beyond a seam the chain only touches.
 **/
std::vector<GeoIndex> geoUVChainEdgeVertices(const GeoUVPicker& picker,
                                             const GeoUVEdgeChain& chain);

/**
 * @brief The corners of the chain's points, one list per point in chain order, taken from
 * @p vertices (expanded to coincident corners). A point with none of @p vertices, or of no
 * polygon read, gives an empty list.
 **/
std::vector<std::vector<GeoUVCornerValue>> geoUVChainCorners(const GeoUVPicker& picker,
                                                             const GeoUVEdgeChain& chain,
                                                             std::span<const GeoIndex> vertices);

/**
 * @brief Whether a point of @p chainCorners has corners at more than one uv, as one whose
 * corners lie on both sides of a seam does. Moving them all to one spot would tear the seam.
 **/
bool geoUVChainCornersSplit(std::span<const std::vector<GeoUVCornerValue>> chainCorners);

/**
 * @brief Moves the points of an open chain onto the least-squares (total) line through them.
 * Each point's corners all move to the same spot. With @p distributeEvenly the points are spaced
 * equally between the projections of the first and last on the line. Otherwise each gap along
 * the line is the length of the chain's edge between those two points, in chain order, so a
 * bent chain is unrolled rather than folded, and the whole is placed where the points move
 * least. Points are placed by their first corner. Returns the moved corners; empty, with nothing
 * to move, when the chain has fewer than two points or every point is at one spot, so no line
 * exists.
 **/
std::vector<GeoUVCornerValue> geoStraightenUV(std::span<const std::vector<GeoUVCornerValue>> chainCorners,
                                              bool distributeEvenly);

/** @brief What a snapped coordinate landed on; eGeoUVSnapNone when it stayed free. */
enum GeoUVSnapTargetEnum {
    eGeoUVSnapNone = 0,
    eGeoUVSnapGrid,
    eGeoUVSnapPixel,
    eGeoUVSnapTileEdge,
    eGeoUVSnapPoint,
};

/**
 * @brief The targets a uv snaps to. The grid and the pixels are lattices that always take a
 * coordinate; tile edges and points take it only within @p tolerance, in uv units. Pixel snapping
 * uses the corners of a pixelWidth by pixelHeight texture on each tile; without a resolution it
 * snaps to the grid instead. A grid spacing that is not positive leaves the grid off.
 **/
struct GeoUVSnapSettings {
    bool grid = false;
    double gridSpacing = 0.;
    bool pixel = false;
    int pixelWidth = 0;
    int pixelHeight = 0;
    bool tileEdge = false;
    bool point = false;
    double tolerance = 0.;
};

/**
 * @brief The uvs a drag may snap to, bucketed on a uniform grid once so that each query reads
 * only the cells within its distance, however many points there are.
 **/
class GeoUVSnapPoints {
public:
    GeoUVSnapPoints() = default;
    // @p cellSize, in uv units, is best near the tolerance queries use; one not positive is taken from the points' extent.
    GeoUVSnapPoints(std::vector<std::array<double, 2>> points,
                    double cellSize);

    bool empty() const
    {
        return _points.empty();
    }

    // The point nearest @p uv within @p maxDistance, into @p found; false when there is none.
    bool nearest(const std::array<double, 2>& uv,
                 double maxDistance,
                 std::array<double, 2>* found) const;

private:
    std::uint64_t cellKey(std::int64_t x,
                          std::int64_t y) const;
    std::int64_t cellOf(double coordinate) const;

    std::vector<std::array<double, 2>> _points;
    // (cell key, point index), sorted by key.
    std::vector<std::pair<std::uint64_t, std::uint32_t>> _cells;
    double _cellSize = 1.;
};

struct GeoUVSnapResult {
    std::array<double, 2> uv { 0., 0. };
    // What u and v landed on.
    std::array<GeoUVSnapTargetEnum, 2> targets { eGeoUVSnapNone, eGeoUVSnapNone };
};

/**
 * @brief @p uv snapped as @p settings says. A point of @p points within the tolerance wins and
 * sets both coordinates; otherwise each coordinate takes the nearest of the lattices on and of a
 * tile edge within the tolerance. Only the coordinates @p snapU and @p snapV ask for change, so a
 * drag along one axis keeps the other.
 **/
GeoUVSnapResult geoSnapUV(const std::array<double, 2>& uv,
                          const GeoUVSnapSettings& settings,
                          const GeoUVSnapPoints* points = nullptr,
                          bool snapU = true,
                          bool snapV = true);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoUVEditOps_h
