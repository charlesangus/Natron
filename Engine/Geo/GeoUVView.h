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
#include <utility>
#include <vector>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoUVIslands.h"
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
    // Optional point positions, three floats per point, indexed by faceVertexIndices. Needed for
    // the stretch metrics; a corner whose point is out of range makes its triangles degenerate.
    std::span<const float> positions;
};

// Stretch metric ramps. Area ratio is log2-mapped: kStretchAreaLog2Range (+-1, i.e. 2x or 0.5x the
// mesh average) is full red (stretched) or full blue (compressed). Angle distortion in degrees
// goes white to full red at kStretchAngleFullDegrees.
constexpr float kStretchAreaLog2Range = 1.f;
constexpr float kStretchAngleFullDegrees = 45.f;
// Stored for a triangle that is degenerate in 3D (area ratio), or in either space (angle).
constexpr float kStretchDegenerateAreaRatio = 1024.f;
constexpr float kStretchDegenerateAngleDegrees = 180.f;

struct GeoStretchColor {
    float r = 1.f;
    float g = 1.f;
    float b = 1.f;
};

/** @brief Blue (compressed) - white (1) - red (stretched); a non-positive or non-finite ratio is full blue or red as it tends. */
GeoStretchColor geoStretchAreaColor(float areaRatio);

/** @brief White (0) to red (kStretchAngleFullDegrees and above). */
GeoStretchColor geoStretchAngleColor(float angleDegrees);

/**
 * @brief The UDIM tiles uTile, vFirst to vLast of one column (u in [0, 10)), inclusive. A list of
 * them is ascending by uTile then vFirst, and runs of a column neither overlap nor abut.
 **/
struct GeoUDIMSpan {
    int uTile = 0;
    int vFirst = 0;
    int vLast = 0;

    bool operator==(const GeoUDIMSpan& other) const = default;
};

// The highest v tile a UDIM number held in an int32 can name.
constexpr int kGeoUDIMMaxVTile = (2147483647 - 1010) / 10;

/** @brief @p spans merged into one list as GeoUDIMSpan describes, whatever their order and overlaps. */
std::vector<GeoUDIMSpan> geoMergeUDIMSpans(std::vector<GeoUDIMSpan> spans);

/** @brief The UDIM numbers of every tile of @p spans, ascending. */
std::vector<std::int32_t> geoUDIMTileNumbers(const std::vector<GeoUDIMSpan>& spans);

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
    // Per triangle, only filled when 3D positions were available (otherwise both are empty).
    // Area ratio is (uv area / 3D area) over the mesh's total uv area / total 3D area, so 1 means
    // no area distortion; angle distortion is the largest absolute difference in degrees between
    // a corner angle in 3D and in uv. A triangle degenerate in 3D gets kStretchDegenerateAreaRatio,
    // one degenerate in uv alone an area ratio of 0, fully compressed; either gets
    // kStretchDegenerateAngleDegrees.
    std::vector<float> triangleAreaRatio;
    std::vector<float> triangleAngleDistortion;
    // The UDIM tiles a face's uv bounds touch, as runs of a column, so that a face spanning many
    // tiles costs one run per column it crosses rather than one entry per tile.
    std::vector<GeoUDIMSpan> udimSpans;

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
 * @brief Reads uv from the attribute geoFindUVAttribute() resolves @p uvAttribute to. Only live
 * polygons are read. Empty when it resolves to none.
 **/
GeoUVViewData geoExtractUVView(const GeoDetail& detail,
                               const std::string& uvAttribute = "uv");

/**
 * @brief Whether @p attribute can hold uv: non-array float with two or three components, and none
 * of the standard position, normal, colour and velocity attributes.
 **/
bool geoIsUVAttribute(const GeoAttribute& attribute);

/**
 * @brief The vertex attribute named @p name that geoIsUVAttribute() accepts, else the point one of
 * that name; null when neither is. @p onPoints, when given, is set to whether the point one was
 * taken. Every reader of a uv attribute by name resolves it this way, so that they agree.
 **/
const GeoAttribute* geoFindUVAttribute(const GeoDetail& detail,
                                       const std::string& name,
                                       bool* onPoints = nullptr);

/** @brief Names of the vertex and point attributes geoIsUVAttribute() accepts, vertex ones first, each once. */
std::vector<std::string> geoUVAttributeNames(const GeoDetail& detail);

/** @brief 1001 + u_tile + 10 * v_tile, or 0 when the tile is outside the UDIM range (u in [0, 10), v >= 0). */
std::int32_t geoUDIMTileNumber(int uTile,
                               int vTile);

/** @brief What a pick or a box selection in uv space returns. */
enum GeoUVComponentEnum {
    eGeoUVComponentPoints = 0,
    eGeoUVComponentVertices,
    eGeoUVComponentEdges,
    eGeoUVComponentFaces,
    eGeoUVComponentIslands,
};

/**
 * @brief Picked components in the detail's numbering, the one the 3D component selection uses:
 * point, vertex and primitive indices (not offsets), edges as point-index pairs with p0 <= p1.
 * elements is ascending and unique and holds the points, vertices, faces (primitive indices) or
 * island numbers (positions in GeoUVIslands::islands) by type. For edges, edges holds the picked
 * polygon edges and vertices the vertex indices at both ends of each picked edge on the side of
 * the face that was picked or boxed: across a seam only that side's vertices are listed. For
 * points, vertices holds every corner of the picked points, on both sides of a seam.
 **/
struct GeoUVSelection {
    GeoUVComponentEnum type = eGeoUVComponentPoints;
    std::vector<GeoIndex> elements;
    std::vector<GeoEdge> edges;
    std::vector<GeoIndex> vertices;

    bool empty() const
    {
        return elements.empty() && edges.empty() && vertices.empty();
    }
};

/**
 * @brief Picks in uv space on the polygons of a detail, on a snapshot taken at construction.
 * Polygons with fewer than three corners or a non-finite or out of range uv are ignored, as in
 * geoExtractUVView. Radii are in uv units; the caller converts from pixels. Picks that hit
 * nothing return an empty selection.
 **/
class GeoUVPicker {
public:
    // A polygon corner as read: its uv and its vertex and point indices.
    struct Corner {
        double u = 0.;
        double v = 0.;
        GeoIndex vertex = -1;
        GeoIndex point = -1;
    };
    // A polygon read, its corners in order at [first, first + count) of corners().
    struct Face {
        GeoIndex primitive = -1;
        GeoOffset primitiveOffset = -1;
        std::size_t first = 0;
        std::size_t count = 0;
        // -1 until the islands are read, and for a face in no island.
        int island = -1;
    };

    /**
     * @brief @p islandOptions decide the islands pickIsland() and the island box selection use;
     * its uvAttribute should name @p uvAttribute. With @p withIslands false they are only found
     * by readIslands(), which spares their cost until an island is asked for. When the islands
     * cannot be computed no island is ever picked.
     **/
    explicit GeoUVPicker(const GeoDetail& detail,
                         const std::string& uvAttribute = "uv",
                         const GeoUVIslandOptions& islandOptions = GeoUVIslandOptions(),
                         bool withIslands = true);

    /** @brief Finds the islands on @p detail, which must be the detail the picker was made on. Once only. */
    void readIslands(const GeoDetail& detail);
    /**
     * @brief Takes the islands @p other read, for a detail of the same topology
     * whose uvs differ only by changes that keep the islands, as a drag of whole islands does. False, and nothing
     * taken, when @p other has not read them or reads other faces.
     **/
    bool takeIslands(const GeoUVPicker& other);
    bool islandsRead() const
    {
        return _islandsRead;
    }

    /** @brief Whether the uvs were read from a point attribute, there being no vertex one. */
    bool onPoints() const
    {
        return _onPoints;
    }

    const std::vector<Corner>& corners() const
    {
        return _corners;
    }

    const std::vector<Face>& faces() const
    {
        return _faces;
    }

    /** @brief The corner of a vertex index, or null for a vertex of no polygon read. */
    const Corner* cornerOfVertex(GeoIndex vertex) const;

    /**
     * @brief @p vertices together with every other corner of the same point whose uv is at the
     * same spot as one of theirs, ascending and unique: the corners a move of @p vertices takes
     * along so that a layout continuous there stays so. Across a seam, where the uvs differ,
     * the other side stays behind. Once the islands are read, only corners of the same island
     * are taken, so an island touching another at one corner leaves it be. A vertex of no
     * polygon read is kept as given.
     **/
    std::vector<GeoIndex> withCoincidentCorners(std::span<const GeoIndex> vertices) const;

    /** @brief Every corner of @p points, across seams too, as vertex indices ascending and unique. */
    std::vector<GeoIndex> verticesOfPoints(std::span<const GeoIndex> points) const;

    /** @brief The points of @p vertices, ascending and unique; a vertex of no polygon read gives none. */
    std::vector<GeoIndex> pointsOfVertices(std::span<const GeoIndex> vertices) const;

    /**
     * @brief Every polygon edge joining the two points of one of @p edges, as the vertex indices
     * at its ends, lower first, ascending and unique: across a seam each side is listed.
     **/
    std::vector<std::pair<GeoIndex, GeoIndex>> sidesOfEdges(std::span<const GeoEdge> edges) const;

    /**
     * @brief The point-index edges of the polygon edges given by the vertex indices at their ends,
     * ascending and unique; a pair with a vertex of no polygon read gives none.
     **/
    std::vector<GeoEdge> edgesOfSides(std::span<const std::pair<GeoIndex, GeoIndex>> sides) const;

    /** @brief The primitive indices of the faces of @p islands, ascending; none until the islands are read. */
    std::vector<GeoIndex> primitivesOfIslands(std::span<const GeoIndex> islands) const;

    /** @brief The islands of the faces of @p primitives, ascending and unique; none until the islands are read. */
    std::vector<GeoIndex> islandsOfPrimitives(std::span<const GeoIndex> primitives) const;

    /** @brief The point of the nearest corner within @p radius, with vertices holding all of its corners. */
    GeoUVSelection pickPoint(double u,
                             double v,
                             double radius) const;

    /** @brief The nearest corner within @p radius, with the corners of other faces sitting at the same uv. */
    GeoUVSelection pickVertex(double u,
                              double v,
                              double radius) const;

    /**
     * @brief The nearest polygon edge within @p radius as drawn in uv, together with the edges of
     * other faces lying on the same uv segment (so an edge inside an island is one pick, a seam
     * edge picks only the side under the cursor).
     **/
    GeoUVSelection pickEdge(double u,
                            double v,
                            double radius) const;

    /** @brief The lowest-numbered face whose uv polygon contains the point. */
    GeoUVSelection pickFace(double u,
                            double v) const;

    /** @brief The island of the face pickFace() would return. */
    GeoUVSelection pickIsland(double u,
                              double v) const;

    /**
     * @brief Everything of @p type inside the box. Points and vertices need their uv inside;
     * edges need both ends inside; a face needs its uv centroid inside; an island is taken
     * when one of its faces is. Bounds in either order.
     **/
    GeoUVSelection selectBox(GeoUVComponentEnum type,
                             double u0,
                             double v0,
                             double u1,
                             double v1) const;

private:
    int faceAt(double u,
               double v) const;

    GeoUVIslandOptions _islandOptions;
    bool _islandsRead = false;
    bool _onPoints = false;
    std::vector<Corner> _corners;
    std::vector<Face> _faces;
    // By vertex index, its position in _corners, or npos.
    std::vector<std::size_t> _cornerOfVertex;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoUVView_h
