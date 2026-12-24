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

#ifndef Engine_Geo_GeoUVView_h
#define Engine_Geo_GeoUVView_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/** @brief How a texcoord primvar maps onto a mesh. */
enum GeoUVInterpolationEnum {
    // One value per face corner (USD faceVarying); indexed by corner position.
    eGeoUVInterpolationFaceVarying = 0,
    // One value per point (USD vertex and varying); indexed by the corner's point index.
    eGeoUVInterpolationPoint,
};

/**
 * @brief A mesh read as plain arrays, so no pxr type is needed. Values are stride floats each
 * (2 or 3, only the first two are used). When indices is not empty it maps a corner (face
 * varying) or a point (point) to a row of values.
 **/
struct GeoUVMeshInput {
    std::span<const std::int32_t> faceVertexCounts;
    std::span<const std::int32_t> faceVertexIndices;
    std::span<const float> values;
    int stride = 2;
    std::span<const std::int32_t> indices;
    GeoUVInterpolationEnum interpolation = eGeoUVInterpolationFaceVarying;
};

/**
 * @brief The uv layout of a mesh, ready to upload. Faces with fewer than three corners, with a
 * corner whose uv or index is out of range, or with a non-finite uv are left out. A face id is
 * the primitive offset for a detail and the face index for a GeoUVMeshInput.
 **/
struct GeoUVViewData {
    // Four floats per segment: u0 v0 u1 v1. An edge whose two uv endpoints repeat, in either
    // order, anywhere in the mesh is stored once; segmentFace holds the first face using it.
    std::vector<float> segments;
    std::vector<std::int32_t> segmentFace;
    // Six floats per triangle, each polygon a fan from its first corner; triangleFace is its face id.
    std::vector<float> triangles;
    std::vector<std::int32_t> triangleFace;
    // Ascending UDIM numbers (1001 + u_tile + 10 * v_tile) whose tile a face's uv bounds touch.
    std::vector<std::int32_t> udimTiles;

    std::size_t segmentCount() const
    {
        return segmentFace.size();
    }

    std::size_t triangleCount() const
    {
        return triangleFace.size();
    }

    bool empty() const
    {
        return triangleFace.empty();
    }
};

GeoUVViewData geoExtractUVView(const GeoUVMeshInput& mesh);

/**
 * @brief Reads uv from a vertex attribute named @p uvAttribute, or from the point attribute of
 * that name when there is no vertex one. Only live polygons are read. Empty when the attribute
 * is missing or has fewer than two float components.
 **/
GeoUVViewData geoExtractUVView(const GeoDetail& detail,
                               const std::string& uvAttribute = "uv");

/** @brief Names of non-array float attributes with two or three components, vertex ones first, each once. */
std::vector<std::string> geoUVAttributeNames(const GeoDetail& detail);

/** @brief 1001 + u_tile + 10 * v_tile, or 0 when the tile is outside the UDIM range (u in [0, 10), v >= 0). */
std::int32_t geoUDIMTileNumber(int uTile,
                               int vTile);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoUVView_h
