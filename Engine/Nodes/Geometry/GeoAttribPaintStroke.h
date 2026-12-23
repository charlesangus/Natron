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

#ifndef Engine_Nodes_Geometry_GeoAttribPaintStroke_h
#define Engine_Nodes_Geometry_GeoAttribPaintStroke_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/SceneRasterCamera.h"

NATRON_NAMESPACE_ENTER

struct GeoPaintMesh;

// What a mouse button and modifier do; the choices of the six operation knobs, in their order.
enum GeoPaintOperationEnum {
    eGeoPaintOperationPaintFG = 0,
    eGeoPaintOperationSmooth,
    eGeoPaintOperationErase,
    eGeoPaintOperationSampleFG,
    eGeoPaintOperationPaintBG,
    eGeoPaintOperationSampleBG,
};

// What a recorded stroke does: painting a value (foreground or background, resolved into the
// stroke's value), smoothing or erasing.
enum GeoPaintStrokeOperationEnum {
    eGeoPaintStrokePaint = 0,
    eGeoPaintStrokeSmooth,
    eGeoPaintStrokeErase,
};

enum GeoPaintModeEnum {
    eGeoPaintModeOver = 0,
    eGeoPaintModeAdd,
    eGeoPaintModeMaximum,
    eGeoPaintModeMinimum,
    eGeoPaintModeMultiply,
};

enum GeoPaintShapeEnum {
    eGeoPaintShapeVolume = 0,
    eGeoPaintShapeSurface,
    eGeoPaintShapeScreen,
    eGeoPaintShapeFill,
    eGeoPaintShapeNearestPoint,
};

enum GeoPaintRecacheEnum {
    eGeoPaintRecacheOriginalValues = 0,
    eGeoPaintRecacheReSendRays,
    eGeoPaintRecachePrimitiveUV,
    eGeoPaintRecacheTextureUV,
};

enum GeoPaintAttribTypeEnum {
    eGeoPaintAttribColor = 0,
    eGeoPaintAttribFloat,
    eGeoPaintAttribInteger,
};

/**
 * @brief One brush sample of a stroke: the view it was painted through and what it hit there.
 *
 * (u, v) is the normalised view position, (0, 0) at the bottom-left corner and (1, 1) at the
 * top-right one, of a viewWidth x viewHeight pixel view through camera. A sample without a hit
 * (hasHit false) places only by its view position. A hit on a polygon names its primitive number,
 * the primitive's vertex count, the fan triangle within it (triangle k uses the polygon's
 * vertices 0, k + 1 and k + 2) and the weights of that triangle's corners; point is -1. A hit
 * that fell back to a point (no polygon under the pen) names that point number, and primitive is
 * -1.
 **/
struct GeoPaintSample {
    SceneRaster::ExplicitCamera camera;
    int viewWidth = 0;
    int viewHeight = 0;
    double u = 0.;
    double v = 0.;
    double pressure = 1.;
    bool hasHit = false;
    std::array<double, 3> hitPosition = { 0., 0., 0. };
    std::array<double, 3> hitNormal = { 0., 0., 0. };
    GeoIndex primitive = -1;
    std::int32_t primitiveVertexCount = 0;
    std::int32_t primitiveTriangle = 0;
    std::array<double, 3> barycentrics = { 0., 0., 0. };
    GeoIndex point = -1;
    bool hasUv = false;
    std::array<double, 2> uv = { 0., 0. };

    // Exact comparison of every field, the camera's included.
    bool operator==(const GeoPaintSample& other) const;
};

/**
 * @brief A recorded stroke: the brush settings it was painted with and its samples. The paint
 * value is resolved when the stroke is recorded: value holds the colour, or the float in its
 * first component, and intValue the integer.
 **/
struct GeoPaintStroke {
    GeoPaintStrokeOperationEnum operation = eGeoPaintStrokePaint;
    std::string attribute;
    GeoPaintAttribTypeEnum attribType = eGeoPaintAttribColor;
    std::array<double, 3> value = { 0., 0., 0. };
    std::int32_t intValue = 0;
    GeoPaintModeEnum mode = eGeoPaintModeOver;
    GeoPaintShapeEnum shape = eGeoPaintShapeSurface;
    double radius = 0.1;
    double spraySize = 50.;
    double opacity = 1.;
    double softEdge = 0.5;
    bool connectedOnly = false;
    bool frontFaceOnly = false;
    bool visibleOnly = false;
    double visibilityBias = 0.01;
    double opacityPressure = 1.;
    double radiusPressure = 0.;
    std::string group;
    bool mirror = false;
    std::array<double, 3> mirrorOrigin = { 0., 0., 0. };
    std::array<double, 3> mirrorDirection = { 1., 0., 0. };
    std::vector<GeoPaintSample> samples;

    bool operator==(const GeoPaintStroke& other) const = default;
};

/**
 * @brief The strokes as a detail: one polyline primitive per stroke, in order, whose vertices
 * are its samples. Stroke fields are primitive attributes (strings in string attributes) and
 * sample fields point attributes, P holding the hit position at double precision.
 **/
GeoDetail geoPaintStrokesToDetail(const std::vector<GeoPaintStroke>& strokes);

/** @brief The inverse of geoPaintStrokesToDetail(). False with @p error set for a detail it did not write. */
bool geoPaintStrokesFromDetail(const GeoDetail& detail,
                               std::vector<GeoPaintStroke>* strokes,
                               std::string* error) WARN_UNUSED_RETURN;

/** @brief The strokes' detail, .ngeo-encoded (geoFileEncode) and base64'd; "" for no strokes. */
std::string encodeStrokes(const std::vector<GeoPaintStroke>& strokes);

/** @brief The inverse of encodeStrokes(); "" gives no strokes. False with @p error set for corrupt text. */
bool decodeStrokes(const std::string& encoded,
                   std::vector<GeoPaintStroke>* strokes,
                   std::string* error) WARN_UNUSED_RETURN;

/** @brief @p detail .ngeo-encoded (geoFileEncode) and base64'd. Throws GeoFileError. */
std::string geoPaintEncodeDetail(const GeoDetail& detail);

/** @brief The inverse of geoPaintEncodeDetail(). False with @p error set for corrupt text. */
bool geoPaintDecodeDetail(const std::string& encoded,
                          GeoDetail* detail,
                          std::string* error) WARN_UNUSED_RETURN;

/** @brief A hash of encoded strokes' bytes; 0 for "". */
U64 strokesHash(const std::string& encoded);

/**
 * @brief Places a recorded sample on the current input @p detail, whose paint mesh is @p mesh,
 * by @p method:
 *   - Original Values keeps the recorded hit;
 *   - Re-Send Rays casts the recorded view ray again, falling back to the point nearest it within
 *     @p spraySize pixels when it meets no polygon;
 *   - Primitive UV evaluates the recorded primitive's triangle at the recorded weights, or the
 *     recorded point for a point hit; the primitive must exist with the recorded vertex count;
 *   - Texture UV finds the triangle whose uv contains the recorded uv and interpolates there.
 * A sample without a hit always places, as it is. False means the sample is skipped.
 **/
bool geoPaintPlaceSample(const GeoDetail& detail,
                         const GeoPaintMesh& mesh,
                         GeoPaintRecacheEnum method,
                         const GeoPaintSample& recorded,
                         GeoPaintSample* placed,
                         double spraySize = 0.) WARN_UNUSED_RETURN;

/**
 * @brief Casts the view ray of @p sample's camera and (u, v) at @p mesh and fills its hit fields
 * from the nearest triangle: position, the triangle's normal, primitive, fan triangle, weights
 * and uv. False, with the hit fields cleared, when the ray meets nothing.
 **/
bool geoPaintRaycast(const GeoPaintMesh& mesh,
                     GeoPaintSample* sample);

/**
 * @brief Fills @p sample's hit fields from triangle @p triangle of @p mesh at @p barycentrics:
 * position, the triangle's normal, primitive, fan triangle and uv.
 **/
void geoPaintSetTriangleHit(const GeoPaintMesh& mesh,
                            std::int64_t triangle,
                            const std::array<double, 3>& barycentrics,
                            GeoPaintSample* sample);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPaintStroke_h
