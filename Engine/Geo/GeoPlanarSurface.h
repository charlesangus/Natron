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

#ifndef Engine_Geo_GeoPlanarSurface_h
#define Engine_Geo_GeoPlanarSurface_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

using GeoPlanarPoint = std::array<double, 2>;

/**
 * @brief A closed loop of points in a plane, its last point joined back to its first. An outer
 * boundary turns counter-clockwise, a hole clockwise.
 **/
using GeoPlanarRing = std::vector<GeoPlanarPoint>;

/**
 * @brief One connected area of a plane: an outer boundary and the holes inside it. No two rings
 * cross.
 **/
struct GeoPlanarPolygon {
    GeoPlanarRing outer;
    std::vector<GeoPlanarRing> holes;
};

/**
 * @brief An area of a plane made of polygons that neither overlap nor cross one another.
 **/
using GeoPlanarRegion = std::vector<GeoPlanarPolygon>;

/**
 * @brief The stroke's points with each one closer than radius / 10 to the last kept point
 * dropped. When more than one point is kept the stroke still ends at its last point, which takes
 * the place of the last kept one.
 **/
std::vector<GeoPlanarPoint> geoPlanarStrokeThin(std::span<const GeoPlanarPoint> points, double radius);

/**
 * @brief The pieces a stroke is made of: for each segment between thinned points a rectangle as
 * wide as the brush with a half disc at either end, or a single disc when the stroke is one
 * point. A half disc has resolution straight sides; each piece turns counter-clockwise. Empty for
 * no points or a radius that is not positive.
 **/
std::vector<GeoPlanarRing> geoPlanarStrokePieces(std::span<const GeoPlanarPoint> points, double radius, int resolution);

/**
 * @brief The area a round brush of radius sweeps along the polyline, as one region: every
 * segment's piece merged, so a stroke crossing itself is filled once and its inner edges are
 * gone. A stroke closing a loop around empty space keeps that space as a hole.
 **/
GeoPlanarRegion geoPlanarStrokeOutline(std::span<const GeoPlanarPoint> points, double radius, int resolution, bool* ok = nullptr);

/**
 * @brief Everything in a or in b, with the edges between touching polygons dissolved.
 *
 * Here and in the functions around it, ok is set false when the tessellator fails; the region
 * returned is then empty and means nothing, not an empty area.
 **/
GeoPlanarRegion geoPlanarUnion(const GeoPlanarRegion& a, const GeoPlanarRegion& b, bool* ok = nullptr);

/**
 * @brief Everything in a and not in b.
 **/
GeoPlanarRegion geoPlanarSubtract(const GeoPlanarRegion& a, const GeoPlanarRegion& b, bool* ok = nullptr);

/**
 * @brief The region covered by the rings under the nonzero winding rule, whatever way each
 * turns. Rings that overlap merge; a ring's inside counts once however often it is wound.
 **/
GeoPlanarRegion geoPlanarFromRings(std::span<const GeoPlanarRing> rings, bool* ok = nullptr);

/**
 * @brief Signed area of a ring: positive when it turns counter-clockwise.
 **/
double geoPlanarRingArea(const GeoPlanarRing& ring);

/**
 * @brief Area covered by the region: outer boundaries less their holes.
 **/
double geoPlanarRegionArea(const GeoPlanarRegion& region);

/**
 * @brief Whether point lies inside the region. A point on a boundary may go either way.
 **/
bool geoPlanarRegionContains(const GeoPlanarRegion& region, const GeoPlanarPoint& point);

/**
 * @brief The polygon as one ring that runs around its outer boundary and into each hole along a
 * cut there and back, so a point appears twice at either end of a cut. The ring encloses the
 * polygon's area and turns counter-clockwise; filling it with the nonzero rule gives the polygon
 * back, the two sides of each cut cancelling.
 **/
GeoPlanarRing geoPlanarBridgeHoles(const GeoPlanarPolygon& polygon);

/**
 * @brief A frame for the plane through origin with the given normal: u and v lie in the plane,
 * u x v is the normal, so counter-clockwise in (u, v) is counter-clockwise seen from the side
 * the normal points to. The same normal always gives the same frame. False when normal has no
 * length.
 **/
bool geoPlanarFrame(const std::array<double, 3>& normal,
                    std::array<double, 3>* unitNormal,
                    std::array<double, 3>* u,
                    std::array<double, 3>* v);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoPlanarSurface_h
