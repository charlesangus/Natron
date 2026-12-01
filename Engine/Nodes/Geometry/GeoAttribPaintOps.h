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

#ifndef Engine_Nodes_Geometry_GeoAttribPaintOps_h
#define Engine_Nodes_Geometry_GeoAttribPaintOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The paint of one attribute, per point number: a value and a mask. The output is the
 * composite lerp(input, value, mask) for colour and float, and value where the mask is at least
 * 0.5 (else the input) for integer. Colour holds three floats per point in values, float one,
 * integer one int in ints.
 **/
struct GeoPaintLayer {
    GeoPaintAttribTypeEnum type = eGeoPaintAttribColor;
    std::vector<float> values;
    std::vector<std::int32_t> ints;
    std::vector<float> mask;

    // 3 for colour, else 1.
    int tupleSize() const
    {
        return (type == eGeoPaintAttribColor) ? 3 : 1;
    }

    GeoIndex pointCount() const
    {
        return GeoIndex(mask.size());
    }

    // An empty layer of type over pointCount points: values and mask 0.
    void reset(GeoPaintAttribTypeEnum layerType, GeoIndex pointCount);

    bool operator==(const GeoPaintLayer& other) const = default;
};

/**
 * @brief The input values of a layer's attribute, per point number: tupleSize() floats per point
 * in values for colour and float, one int per point in ints for integer.
 **/
struct GeoPaintInput {
    std::span<const float> values;
    std::span<const std::int32_t> ints;
};

/** @brief The composite of component @p component of point @p point (colour and float). */
float geoPaintComposite(const GeoPaintLayer& layer, const GeoPaintInput& input, GeoIndex point, int component);

/** @brief The composite of point @p point (integer). */
std::int32_t geoPaintCompositeInt(const GeoPaintLayer& layer, const GeoPaintInput& input, GeoIndex point);

/**
 * @brief Applies one stroke's stencil, @p weights per point number (geoPaintStencil), to
 * @p layer once. With out the composite and w the weight:
 *   - Paint blends out toward t = blend(out, paint, mode) by w; the layer keeps
 *     m' = m + w(1 - m) and v' = (out' - input(1 - m')) / m', so the composite is out'.
 *   - Smooth does the same with t the mean of the composites of the point's edge neighbours
 *     (GeoPaintMesh::pointNeighbours), or of the points within stroke.radius for a point on no
 *     edge, read before the stroke.
 *   - Erase keeps m' = m(1 - w), fading back to the input.
 * Integer layers are not blended: where w is at least 0.5, Paint sets the value to
 * blend(out, paint, mode) with mask 1 and Erase clears the mask; Smooth leaves them alone.
 * @p aborted, when set, is polled every 65536 points; false on a true answer, the layer partly
 * painted.
 **/
bool geoPaintApplyStroke(GeoPaintLayer* layer,
                         const GeoPaintInput& input,
                         const std::vector<float>& weights,
                         const GeoPaintStroke& stroke,
                         const GeoPaintMesh& mesh,
                         const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

/** @brief Every layer of a node over one input, by attribute name, and the strokes it holds. */
struct GeoPaintCache {
    GeoIndex pointCount = 0;
    // strokesHash() of the encoded strokes the layers hold.
    U64 strokesHash = 0;
    std::map<std::string, GeoPaintLayer> layers;

    bool operator==(const GeoPaintCache& other) const = default;
};

/**
 * @brief The cache as a detail of pointCount points: per layer, the point attributes `<name>`
 * (float32 of three components for colour, of one for float, int32 for integer) and
 * `__mask_<name>` (float32), and the detail attribute `__strokesHash` (int64). False with
 * @p error set for a layer named P or whose names collide with another's, or whose sizes do not
 * match pointCount.
 **/
bool geoPaintCacheToDetail(const GeoPaintCache& cache, GeoDetail* detail, std::string* error) WARN_UNUSED_RETURN;

/** @brief The inverse of geoPaintCacheToDetail(). False with @p error set for a detail it did not write. */
bool geoPaintCacheFromDetail(const GeoDetail& detail, GeoPaintCache* cache, std::string* error) WARN_UNUSED_RETURN;

/** @brief The cache's detail, .ngeo-encoded and base64'd as encodeStrokes() does. */
bool encodePaintCache(const GeoPaintCache& cache, std::string* encoded, std::string* error) WARN_UNUSED_RETURN;

/** @brief The inverse of encodePaintCache(); "" gives an empty cache. */
bool decodePaintCache(const std::string& encoded, GeoPaintCache* cache, std::string* error) WARN_UNUSED_RETURN;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribPaintOps_h
