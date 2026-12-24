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

#ifndef Engine_Nodes_Geometry_GeoPaintMesh_h
#define Engine_Nodes_Geometry_GeoPaintMesh_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

struct GeoPaintUvGrid;

/**
 * @brief A detail's polygons as triangles for brush hit-testing, with the maps from each
 * triangle back to the detail and the point adjacency a brush needs.
 *
 * mesh.worldPoints are the live points in point-number order, so triangle corners are point
 * numbers. Polygons are fan-triangulated, (0, i, i + 1), as Hydra triangulates the meshes
 * GeoToUSD writes; triangle normals follow the polygon's winding (counter-clockwise seen from
 * the front). mesh.faceIndices hold primitive numbers. mesh.st holds the detail's `uv` at each
 * corner, its first two components, read from the vertex class, else the point class, else the
 * primitive class, else the detail; st and hasSt are empty without a numeric `uv`. Polylines,
 * packed primitives and polygons of fewer than three vertices give no triangles.
 *
 * Immutable once built and safe to read from many threads.
 **/
struct GeoPaintMesh {
    SceneRaster::TriangulatedMesh mesh;
    // Per triangle, its primitive number.
    std::vector<GeoIndex> trianglePrimitive;
    // Per triangle, the fan index of the triangle within its primitive: triangle k of a polygon
    // uses its vertices 0, k + 1 and k + 2.
    std::vector<std::int32_t> triangleInPrimitive;
    // Per triangle, its corners' point numbers and vertex numbers.
    std::vector<std::array<GeoIndex, 3>> cornerPoints;
    std::vector<std::array<GeoIndex, 3>> cornerVertices;
    // Per primitive number, its first triangle, -1 for a primitive with none; the primitive's
    // triangles are consecutive. Also its vertex count.
    std::vector<std::int64_t> primitiveFirstTriangle;
    std::vector<std::int32_t> primitiveVertexCount;
    // Per point number, its storage offset.
    std::vector<GeoOffset> pointOffsets;
    // Per point number, its unit normal: the point attribute N when the detail has a numeric one
    // of three components, else the area-weighted mean of the normals of the triangles using the
    // point; (0, 0, 0) for a point no triangle uses.
    std::vector<PXR_NS::GfVec3f> pointNormals;
    // An index over mesh as its only target, with no occluders.
    std::shared_ptr<PaintMeshIndex> index;
    std::shared_ptr<const GeoPointTree> points;
    // Labels are per point storage offset (see GeoConnectivity).
    GeoConnectivity pieces;
    // Per point number, the point numbers sharing a polygon edge with it, ascending.
    std::vector<std::vector<GeoIndex>> pointNeighbours;
    // The point numbers no polygon uses, ascending: the only points geoPaintHitFallback() offers.
    std::vector<GeoIndex> loosePoints;
    // Built on first use by geoPaintMeshFindUv(); shared by copies.
    std::shared_ptr<GeoPaintUvGrid> uvGrid;

    GeoIndex pointCount() const
    {
        return GeoIndex(pointOffsets.size());
    }

    // The piece of a point number, -1 for one out of range.
    std::int32_t pieceOf(GeoIndex point) const;

    // The triangle of a primitive number and fan index, -1 when there is none.
    std::int64_t triangleOf(GeoIndex primitive, std::int32_t triangleInPrimitive) const;
};

/**
 * @brief The attribute named @p name the scene shows for @p detail, with its class in @p cls:
 * GeoUsdConvert exports the first class, in the order detail, primitive, point, vertex, that holds
 * a numeric attribute of the name with @p minTuple to @p maxTuple components. Null when none does.
 **/
const GeoAttribute* geoPaintFindExported(const GeoDetail& detail,
                                         const char* name,
                                         int minTuple,
                                         int maxTuple,
                                         GeoAttribClassEnum* cls);

/**
 * @brief The uv of @p detail the scene shows as st (see geoPaintFindExported()), with its class
 * in @p cls. Both paint nodes hit-test through it, so a brush lands where the viewer draws.
 **/
const GeoAttribute* geoPaintFindUv(const GeoDetail& detail,
                                   GeoAttribClassEnum* cls);

/**
 * @brief The first two components of @p uv at element @p offset.
 **/
PXR_NS::GfVec2f geoPaintReadUv(const GeoAttribute& uv,
                               std::size_t offset);

/**
 * @brief Builds @p out from @p detail. @p aborted, when set, is polled between stages and every
 * 65536 elements; a true answer returns false with @p error empty. False with @p error set when
 * the ray tracer fails.
 **/
bool buildGeoPaintMesh(const GeoDetail& detail,
                       const std::function<bool()>& aborted,
                       GeoPaintMesh* out,
                       std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief The triangle of @p mesh whose st contains (u, v), with the weights of its corners
 * there, the lowest such triangle number where faces overlap. False when no triangle covers it
 * or the mesh has no st. The lookup grid over the st bounds is built once per mesh.
 **/
bool geoPaintMeshFindUv(const GeoPaintMesh& mesh,
                        double u,
                        double v,
                        std::int64_t* triangle,
                        std::array<double, 3>* barycentrics);

/**
 * @brief The frustum @p camera looks through (see SceneRaster::cameraFrustum). False for a
 * camera with an empty view or an invalid clip range.
 **/
bool geoPaintFrustum(const SceneRaster::ExplicitCamera& camera,
                     PXR_NS::GfFrustum* frustum) WARN_UNUSED_RETURN;

/** @brief Projects world points into the view of a frustum, with its matrices computed once. */
class GeoPaintProjector {
public:
    explicit GeoPaintProjector(const PXR_NS::GfFrustum& frustum);

    /**
     * @brief Where @p world lands in the view, (0, 0) at its bottom-left corner and (1, 1) at
     * its top-right one, as PaintMeshIndex::raycast() reads (u, v). False for a point at or
     * behind the camera.
     **/
    bool project(const PXR_NS::GfVec3d& world, double* u, double* v) const;

    // The direction from world toward the camera, not normalised: toward the eye for a
    // perspective view, against the view direction for an orthographic one.
    PXR_NS::GfVec3d towardCamera(const PXR_NS::GfVec3d& world) const;

private:
    PXR_NS::GfMatrix4d _view;
    PXR_NS::GfMatrix4d _viewProjection;
    PXR_NS::GfVec3d _eye;
    PXR_NS::GfVec3d _back;
    bool _perspective = true;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPaintMesh_h
