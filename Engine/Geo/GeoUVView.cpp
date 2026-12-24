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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoUVView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>

#include "Engine/Geo/GeoAttribute.h"

NATRON_NAMESPACE_ENTER

namespace {
using UV = std::array<float, 2>;

// Bounds the tile loops against absurd uv values.
const int kMaxVTile = 1000;

class Builder {
public:
    void addFace(std::int32_t faceId,
                 const std::vector<UV>& corners)
    {
        const std::size_t n = corners.size();
        if (n < 3) {
            return;
        }
        for (const UV& c : corners) {
            if (!std::isfinite(c[0]) || !std::isfinite(c[1])) {
                return;
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            addSegment(faceId, corners[i], corners[(i + 1) % n]);
        }
        for (std::size_t i = 1; i + 1 < n; ++i) {
            for (const UV* c : { &corners[0], &corners[i], &corners[i + 1] }) {
                _out.triangles.push_back((*c)[0]);
                _out.triangles.push_back((*c)[1]);
            }
            _out.triangleFace.push_back(faceId);
        }
        addTiles(corners);
    }

    GeoUVViewData finish()
    {
        _out.udimTiles.assign(_tiles.begin(), _tiles.end());

        return std::move(_out);
    }

private:
    void addSegment(std::int32_t faceId,
                    const UV& a,
                    const UV& b)
    {
        if (a == b) {
            return;
        }
        const bool swap = (b < a);
        const std::array<float, 4> key = swap ? std::array<float, 4> { b[0], b[1], a[0], a[1] } : std::array<float, 4> { a[0], a[1], b[0], b[1] };
        if (!_seen.insert(key).second) {
            return;
        }
        _out.segments.insert(_out.segments.end(), { a[0], a[1], b[0], b[1] });
        _out.segmentFace.push_back(faceId);
    }

    void addTiles(const std::vector<UV>& corners)
    {
        float lo[2] = { corners[0][0], corners[0][1] };
        float hi[2] = { lo[0], lo[1] };
        for (const UV& c : corners) {
            for (int k = 0; k < 2; ++k) {
                lo[k] = std::min(lo[k], c[k]);
                hi[k] = std::max(hi[k], c[k]);
            }
        }
        // A face ending exactly on a tile border does not occupy the next tile.
        int first[2];
        int last[2];
        for (int k = 0; k < 2; ++k) {
            const double f = std::floor((double)lo[k]);
            const double l = std::max(f, std::ceil((double)hi[k]) - 1.);
            first[k] = (int)std::clamp(f, -1., 1e6);
            last[k] = (int)std::clamp(l, -1., 1e6);
        }
        for (int v = std::max(first[1], 0); v <= std::min(last[1], kMaxVTile); ++v) {
            for (int u = std::max(first[0], 0); u <= std::min(last[0], 9); ++u) {
                _tiles.insert(geoUDIMTileNumber(u, v));
            }
        }
    }

    GeoUVViewData _out;
    std::set<std::array<float, 4>> _seen;
    std::set<std::int32_t> _tiles;
};

bool
isFloatTuple(const GeoAttribute& attribute,
             int minTuple,
             int maxTuple)
{
    return !attribute.isArray() && ((attribute.storage() == eGeoStorageFloat32) || (attribute.storage() == eGeoStorageFloat64))
        && (attribute.tupleSize() >= minTuple) && (attribute.tupleSize() <= maxTuple);
}

UV
readUV(const GeoAttribute& attribute,
       std::size_t offset)
{
    if (attribute.storage() == eGeoStorageFloat64) {
        return { (float)attribute.get<double>(offset, 0), (float)attribute.get<double>(offset, 1) };
    }

    return { attribute.get<float>(offset, 0), attribute.get<float>(offset, 1) };
}
} // anonymous namespace

std::int32_t
geoUDIMTileNumber(int uTile,
                  int vTile)
{
    if ((uTile < 0) || (uTile > 9) || (vTile < 0)) {
        return 0;
    }

    return (std::int32_t)(1001 + uTile + 10 * vTile);
}

GeoUVViewData
geoExtractUVView(const GeoUVMeshInput& mesh)
{
    Builder builder;
    const int stride = std::max(mesh.stride, 2);
    const std::size_t valueRows = mesh.values.size() / (std::size_t)stride;
    const bool indexed = !mesh.indices.empty();
    const std::size_t pointCount = indexed ? mesh.indices.size() : valueRows;

    auto rowToUV = [&](std::int64_t slot,
                       UV* out) {
        std::int64_t row = slot;
        if (indexed) {
            if ((slot < 0) || ((std::size_t)slot >= mesh.indices.size())) {
                return false;
            }
            row = mesh.indices[(std::size_t)slot];
        }
        if ((row < 0) || ((std::size_t)row >= valueRows)) {
            return false;
        }
        const float* p = mesh.values.data() + (std::size_t)row * (std::size_t)stride;
        *out = { p[0], p[1] };

        return true;
    };

    std::size_t cornerStart = 0;
    std::vector<UV> corners;
    for (std::size_t f = 0; f < mesh.faceVertexCounts.size(); ++f) {
        const std::int32_t count = mesh.faceVertexCounts[f];
        if ((count < 0) || (cornerStart + (std::size_t)count > mesh.faceVertexIndices.size())) {
            break;
        }
        corners.clear();
        bool ok = true;
        for (std::int32_t k = 0; k < count && ok; ++k) {
            const std::size_t corner = cornerStart + (std::size_t)k;
            std::int64_t slot = (std::int64_t)corner;
            if (mesh.interpolation == eGeoUVInterpolationPoint) {
                slot = mesh.faceVertexIndices[corner];
                ok = (slot >= 0) && ((std::size_t)slot < pointCount);
            }
            UV uv;
            ok = ok && rowToUV(slot, &uv);
            if (ok) {
                corners.push_back(uv);
            }
        }
        cornerStart += (std::size_t)count;
        if (ok) {
            builder.addFace((std::int32_t)f, corners);
        }
    }

    return builder.finish();
}

GeoUVViewData
geoExtractUVView(const GeoDetail& detail,
                 const std::string& uvAttribute)
{
    const GeoAttribute* uv = detail.findAttribute(eGeoAttribClassVertex, uvAttribute);
    bool onPoints = false;
    if (!uv || !isFloatTuple(*uv, 2, 4)) {
        uv = detail.findAttribute(eGeoAttribClassPoint, uvAttribute);
        onPoints = true;
    }
    if (!uv || !isFloatTuple(*uv, 2, 4)) {
        return GeoUVViewData();
    }

    Builder builder;
    std::vector<UV> corners;
    detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        corners.clear();
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoOffset vertex = range.start + k;
            const GeoOffset element = onPoints ? detail.vertexPoint(vertex) : vertex;
            corners.push_back(readUV(*uv, (std::size_t)element));
        }
        builder.addFace((std::int32_t)primitive, corners);
    });

    return builder.finish();
}

std::vector<std::string>
geoUVAttributeNames(const GeoDetail& detail)
{
    std::vector<std::string> names;
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint }) {
        const std::size_t n = detail.attributeCount(cls);
        for (std::size_t i = 0; i < n; ++i) {
            const GeoAttribute& a = detail.attribute(cls, i);
            if (isFloatTuple(a, 2, 3) && (std::find(names.begin(), names.end(), a.name()) == names.end())) {
                names.push_back(a.name());
            }
        }
    }

    return names;
}

NATRON_NAMESPACE_EXIT
