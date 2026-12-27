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

#ifndef Engine_Nodes_Geometry_GeoAttribPaintBrush_h
#define Engine_Nodes_Geometry_GeoAttribPaintBrush_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/Nodes/Scene/SceneRaster.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Adds one sample's brush to @p weights, per point number, keeping the larger weight;
 * @p weights grows to the point count when shorter.
 *
 * The brush radius is stroke.radius * lerp(1, pressure, radiusPressure) world units, and the
 * Screen shape's spray size scales alike in pixels. A point's weight is
 * opacity * lerp(1, pressure, opacityPressure) * falloff, where falloff is 1 within
 * radius * (1 - softEdge) of the hit and smoothsteps to 0 at the radius.
 *
 * Shapes: Volume takes the points within the radius of the hit; Surface floods over polygon
 * edges from the hit triangle's corners through points within the radius (as Volume for a hit
 * on a point); Screen takes the points that project within the spray size of (u, v) in the
 * sample's view; Fill takes every point at full weight; Nearest Point takes the hit triangle's
 * corner nearest the hit, or the point hit. Only Screen and Fill paint without a hit.
 *
 * Restrictions: @p paintable, per point storage offset, keeps the points it marks, every point
 * when empty. Connected Only keeps the hit's piece, so it paints nothing without a hit. Front Face
 * Only keeps points whose normal faces the camera as the hit normal does (facing it, without a
 * hit), and points of no normal; Surface ignores it. Visible Only keeps the points the sample's
 * camera sees (PaintMeshIndex::visible, with stroke.visibilityBias).
 *
 * @p mirrored paints the stroke's mirrored pass: the sample as geoPaintMirrorSample() reflects it.
 * @p aborted, when set, is polled every 65536 points; on a true answer the weights are partial.
 **/
void geoPaintStencil(const GeoDetail& detail,
                     const GeoPaintMesh& mesh,
                     const GeoPaintStroke& stroke,
                     const GeoPaintSample& sample,
                     const GeoElementMask& paintable,
                     bool mirrored,
                     std::vector<float>* weights,
                     const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief @p sample reflected through the stroke's mirror plane (through mirrorOrigin, normal to
 * mirrorDirection): its hit position, hit normal and camera reflect, so that the mirrored camera
 * sees the mirrored scene as the camera sees the scene, flipped left to right; u becomes 1 - u.
 * The reflected hit names no primitive, point or uv. The sample as it is for a zero direction.
 **/
GeoPaintSample geoPaintMirrorSample(const GeoPaintStroke& stroke,
                                    const GeoPaintSample& sample);

/**
 * @brief The hit for a pen over no polygon: the point no polygon uses (GeoPaintMesh::loosePoints)
 * whose projection through @p camera lies nearest (u, v), within @p spraySize pixels of the sample's viewWidth x viewHeight view, the
 * lowest point number on a tie. Fills @p sample's hit fields with that point, its position and
 * normal (GeoPaintMesh::pointNormals), primitive -1. False, with the hit fields cleared, when no
 * point lies that near.
 **/
bool geoPaintHitFallback(const GeoDetail& detail,
                         const GeoPaintMesh& mesh,
                         const SceneRaster::ExplicitCamera& camera,
                         double u,
                         double v,
                         double spraySize,
                         GeoPaintSample* sample);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPaintBrush_h
