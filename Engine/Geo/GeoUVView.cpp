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
#include "Engine/Geo/GeoParticles.h"

NATRON_NAMESPACE_ENTER

namespace {
using UV = std::array<float, 2>;
using P3 = std::array<double, 3>;

struct Tri2 {
    double x[3];
    double y[3];
};

double
area2D(const Tri2& t)
{
    return 0.5 * std::abs((t.x[1] - t.x[0]) * (t.y[2] - t.y[0]) - (t.x[2] - t.x[0]) * (t.y[1] - t.y[0]));
}

double
area3D(const P3& a,
       const P3& b,
       const P3& c)
{
    const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
    const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;

    return 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
}

// Corner angles in radians from the three edge lengths (law of cosines), which is dimension independent.
std::array<double, 3>
cornerAngles(double lenA,
             double lenB,
             double lenC)
{
    auto angle = [](double opposite,
                    double s1,
                    double s2) {
        const double cosine = (s1 * s1 + s2 * s2 - opposite * opposite) / (2. * s1 * s2);

        return std::acos(std::clamp(cosine, -1., 1.));
    };

    return { angle(lenA, lenB, lenC), angle(lenB, lenA, lenC), angle(lenC, lenA, lenB) };
}

// Below this a triangle has no usable shape; relative to nothing on purpose, uv and 3D scales differ.
const double kMinArea = 1e-24;

std::array<double, 3>
edgeLengths3D(const P3& a,
              const P3& b,
              const P3& c)
{
    auto dist = [](const P3& p,
                   const P3& q) {
        return std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
    };

    return { dist(b, c), dist(a, c), dist(a, b) };
}

std::array<double, 3>
edgeLengths2D(const Tri2& t)
{
    auto dist = [&](int i,
                    int j) {
        return std::hypot(t.x[i] - t.x[j], t.y[i] - t.y[j]);
    };

    return { dist(1, 2), dist(0, 2), dist(0, 1) };
}

bool
finite3(const P3& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

class Builder {
public:
    explicit Builder(bool withPositions)
        : _withPositions(withPositions)
    {
    }

    void addFace(std::int32_t faceId,
                 const std::vector<UV>& corners,
                 const std::vector<P3>& positions)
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
            if (_withPositions) {
                addStretch(corners, positions, 0, i, i + 1);
            }
        }
        addTiles(corners);
    }

    GeoUVViewData finish()
    {
        _out.udimSpans = geoMergeUDIMSpans(std::move(_spans));
        if (_withPositions) {
            finishStretch();
        }

        return std::move(_out);
    }

private:
    struct RawStretch {
        double uvArea = 0.;
        double area3D = 0.;
        bool usable = false;
    };

    void addStretch(const std::vector<UV>& corners,
                    const std::vector<P3>& positions,
                    std::size_t i0,
                    std::size_t i1,
                    std::size_t i2)
    {
        const std::size_t idx[3] = { i0, i1, i2 };
        Tri2 t;
        P3 p[3];
        bool finitePositions = positions.size() == corners.size();
        for (int k = 0; k < 3; ++k) {
            t.x[k] = corners[idx[k]][0];
            t.y[k] = corners[idx[k]][1];
            if (finitePositions) {
                p[k] = positions[idx[k]];
                finitePositions = finite3(p[k]);
            }
        }
        RawStretch raw;
        float angle = kStretchDegenerateAngleDegrees;
        if (finitePositions) {
            raw.uvArea = area2D(t);
            raw.area3D = area3D(p[0], p[1], p[2]);
            const bool uvOk = raw.uvArea > kMinArea;
            const bool posOk = raw.area3D > kMinArea;
            raw.usable = uvOk && posOk;
            if (raw.usable) {
                const std::array<double, 3> l3 = edgeLengths3D(p[0], p[1], p[2]);
                const std::array<double, 3> a3 = cornerAngles(l3[0], l3[1], l3[2]);
                const std::array<double, 3> l2 = edgeLengths2D(t);
                const std::array<double, 3> a2 = cornerAngles(l2[0], l2[1], l2[2]);
                double worst = 0.;
                for (int k = 0; k < 3; ++k) {
                    worst = std::max(worst, std::abs(a3[k] - a2[k]));
                }
                angle = (float)(worst * 180. / M_PI);
            }
        }
        _raw.push_back(raw);
        _degenerate3D.push_back(!finitePositions || raw.area3D <= kMinArea);
        _out.triangleAngleDistortion.push_back(angle);
    }

    void finishStretch()
    {
        double totalUV = 0.;
        double total3D = 0.;
        for (const RawStretch& r : _raw) {
            if (r.usable) {
                totalUV += r.uvArea;
                total3D += r.area3D;
            }
        }
        const double mean = ((totalUV > 0.) && (total3D > 0.)) ? totalUV / total3D : 1.;
        _out.triangleAreaRatio.resize(_raw.size());
        for (std::size_t i = 0; i < _raw.size(); ++i) {
            float ratio;
            if (_raw[i].usable) {
                ratio = (float)std::min((_raw[i].uvArea / _raw[i].area3D) / mean, (double)kStretchDegenerateAreaRatio);
            } else {
                ratio = _degenerate3D[i] ? kStretchDegenerateAreaRatio : 0.f;
            }
            _out.triangleAreaRatio[i] = ratio;
        }
    }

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
        double first[2];
        double last[2];
        for (int k = 0; k < 2; ++k) {
            first[k] = std::floor((double)lo[k]);
            last[k] = std::max(first[k], std::ceil((double)hi[k]) - 1.);
        }
        // Past those tiles a uv has no UDIM number; the clamps keep the conversions to int defined.
        const int uFirst = (int)std::clamp(first[0], 0., 10.);
        const int uLast = (int)std::clamp(last[0], -1., 9.);
        const int vFirst = (int)std::clamp(first[1], 0., (double)kGeoUDIMMaxVTile + 1.);
        const int vLast = (int)std::clamp(last[1], -1., (double)kGeoUDIMMaxVTile);
        if (vFirst > vLast) {
            return;
        }
        for (int u = uFirst; u <= uLast; ++u) {
            _spans.push_back(GeoUDIMSpan { u, vFirst, vLast });
        }
    }

    GeoUVViewData _out;
    bool _withPositions;
    std::vector<RawStretch> _raw;
    std::vector<bool> _degenerate3D;
    std::set<std::array<float, 4>> _seen;
    std::vector<GeoUDIMSpan> _spans;
};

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

std::vector<GeoUDIMSpan>
geoMergeUDIMSpans(std::vector<GeoUDIMSpan> spans)
{
    std::sort(spans.begin(), spans.end(), [](const GeoUDIMSpan& a, const GeoUDIMSpan& b) {
        return (a.uTile != b.uTile) ? (a.uTile < b.uTile) : (a.vFirst < b.vFirst);
    });
    std::vector<GeoUDIMSpan> merged;
    for (const GeoUDIMSpan& span : spans) {
        if (span.vFirst > span.vLast) {
            continue;
        }
        if (!merged.empty() && (merged.back().uTile == span.uTile) && ((std::int64_t)span.vFirst <= (std::int64_t)merged.back().vLast + 1)) {
            merged.back().vLast = std::max(merged.back().vLast, span.vLast);
        } else {
            merged.push_back(span);
        }
    }

    return merged;
}

std::vector<std::int32_t>
geoUDIMTileNumbers(const std::vector<GeoUDIMSpan>& spans)
{
    std::vector<std::int32_t> tiles;
    for (const GeoUDIMSpan& span : spans) {
        for (std::int64_t v = span.vFirst; v <= span.vLast; ++v) {
            tiles.push_back(geoUDIMTileNumber(span.uTile, (int)v));
        }
    }
    std::sort(tiles.begin(), tiles.end());

    return tiles;
}

bool
geoIsUVAttribute(const GeoAttribute& attribute)
{
    // Standard attributes that are float vectors but never texture coordinates.
    static const std::array<std::string, 4> notUV = { GeoDetail::kPositionName, "N", kGeoParticleAttrColour, kGeoParticleAttrVelocity };

    return !attribute.isArray() && ((attribute.storage() == eGeoStorageFloat32) || (attribute.storage() == eGeoStorageFloat64))
        && (attribute.tupleSize() >= 2) && (attribute.tupleSize() <= 3)
        && (std::find(notUV.begin(), notUV.end(), attribute.name()) == notUV.end());
}

const GeoAttribute*
geoFindUVAttribute(const GeoDetail& detail,
                   const std::string& name,
                   bool* onPoints)
{
    bool points = false;
    const GeoAttribute* uv = detail.findAttribute(eGeoAttribClassVertex, name);
    if (!uv || !geoIsUVAttribute(*uv)) {
        uv = detail.findAttribute(eGeoAttribClassPoint, name);
        points = true;
    }
    if (!uv || !geoIsUVAttribute(*uv)) {
        return nullptr;
    }
    if (onPoints) {
        *onPoints = points;
    }

    return uv;
}

GeoStretchColor
geoStretchAreaColor(float areaRatio)
{
    float t = 1.f;
    if (std::isnan(areaRatio) || (areaRatio <= 0.f)) {
        t = -1.f;
    } else if (!std::isinf(areaRatio)) {
        t = std::clamp(std::log2(areaRatio) / kStretchAreaLog2Range, -1.f, 1.f);
    }
    GeoStretchColor c;
    if (t < 0.f) {
        c.r = c.g = 1.f + t;
    } else {
        c.g = c.b = 1.f - t;
    }

    return c;
}

GeoStretchColor
geoStretchAngleColor(float angleDegrees)
{
    const float t = std::isnan(angleDegrees) ? 1.f : std::clamp(angleDegrees / kStretchAngleFullDegrees, 0.f, 1.f);
    GeoStretchColor c;
    c.g = c.b = 1.f - t;

    return c;
}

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
    const bool withPositions = mesh.positions.size() >= 3;
    const std::size_t positionCount = mesh.positions.size() / 3;
    Builder builder(withPositions);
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
    std::vector<P3> positions;
    for (std::size_t f = 0; f < mesh.faceVertexCounts.size(); ++f) {
        const std::int32_t count = mesh.faceVertexCounts[f];
        if ((count < 0) || (cornerStart + (std::size_t)count > mesh.faceVertexIndices.size())) {
            break;
        }
        corners.clear();
        positions.clear();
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
                if (withPositions) {
                    const std::int32_t point = mesh.faceVertexIndices[corner];
                    const double nan = std::nan("");
                    if ((point >= 0) && ((std::size_t)point < positionCount)) {
                        const float* q = mesh.positions.data() + (std::size_t)point * 3;
                        positions.push_back({ q[0], q[1], q[2] });
                    } else {
                        positions.push_back({ nan, nan, nan });
                    }
                }
            }
        }
        cornerStart += (std::size_t)count;
        if (ok) {
            builder.addFace((std::int32_t)f, corners, positions);
        }
    }

    return builder.finish();
}

GeoUVViewData
geoExtractUVView(const GeoDetail& detail,
                 const std::string& uvAttribute)
{
    bool onPoints = false;
    const GeoAttribute* uv = geoFindUVAttribute(detail, uvAttribute, &onPoints);
    if (!uv) {
        return GeoUVViewData();
    }

    Builder builder(true);
    std::vector<UV> corners;
    std::vector<P3> positions;
    detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        corners.clear();
        positions.clear();
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoOffset vertex = range.start + k;
            const GeoOffset element = onPoints ? detail.vertexPoint(vertex) : vertex;
            corners.push_back(readUV(*uv, (std::size_t)element));
            positions.push_back(detail.pointPosition(detail.vertexPoint(vertex)));
        }
        builder.addFace((std::int32_t)primitive, corners, positions);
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
            if (!geoIsUVAttribute(a)) {
                continue;
            }
            if (std::find(names.begin(), names.end(), a.name()) == names.end()) {
                names.push_back(a.name());
            }
        }
    }

    return names;
}

namespace {
// Corners whose uv differ by less than this are the same spot, so duplicates split across a
// mesh's faces by float noise still pick together.
constexpr double kCoincidentUV = 1e-6;

double
distanceToSegment(double px,
                  double py,
                  double ax,
                  double ay,
                  double bx,
                  double by)
{
    const double dx = bx - ax, dy = by - ay;
    const double lengthSquared = dx * dx + dy * dy;
    double t = 0.;
    if (lengthSquared > 0.) {
        t = std::clamp(((px - ax) * dx + (py - ay) * dy) / lengthSquared, 0., 1.);
    }
    const double cx = ax + t * dx - px, cy = ay + t * dy - py;

    return std::sqrt(cx * cx + cy * cy);
}

bool
sameSpot(double u0,
         double v0,
         double u1,
         double v1)
{
    return (std::abs(u0 - u1) <= kCoincidentUV) && (std::abs(v0 - v1) <= kCoincidentUV);
}

template <typename T>
void
sortUnique(std::vector<T>& values)
{
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}
} // anonymous namespace

GeoUVPicker::GeoUVPicker(const GeoDetail& detail,
                         const std::string& uvAttribute,
                         const GeoUVIslandOptions& islandOptions,
                         bool withIslands)
    : _islandOptions(islandOptions)
{
    bool onPoints = false;
    const GeoAttribute* uv = geoFindUVAttribute(detail, uvAttribute, &onPoints);
    if (!uv) {
        return;
    }
    _onPoints = onPoints;
    if (_islandOptions.uvAttribute == uvAttribute) {
        _islandOptions.uvAttributeClass = onPoints ? eGeoAttribClassPoint : eGeoAttribClassVertex;
    }

    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& vertices = detail.vertexMap();
    _cornerOfVertex.assign((std::size_t)std::max<GeoIndex>(0, vertices.size()), std::string::npos);
    const bool doubles = (uv->storage() == eGeoStorageFloat64);
    const std::size_t uvCount = uv->size();
    detail.primitiveMap().forEachLive([&](GeoIndex primitiveIndex, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(primitive);
        if (range.count < 3) {
            return;
        }
        const std::size_t first = _corners.size();
        bool valid = true;
        for (GeoOffset k = 0; k < range.count && valid; ++k) {
            const GeoOffset vertex = range.start + k;
            const GeoOffset point = detail.vertexPoint(vertex);
            const GeoOffset element = onPoints ? point : vertex;
            if ((element < 0) || ((std::size_t)element >= uvCount)) {
                valid = false;
                break;
            }
            Corner corner;
            corner.u = doubles ? uv->get<double>((std::size_t)element, 0) : (double)uv->get<float>((std::size_t)element, 0);
            corner.v = doubles ? uv->get<double>((std::size_t)element, 1) : (double)uv->get<float>((std::size_t)element, 1);
            if (!std::isfinite(corner.u) || !std::isfinite(corner.v)) {
                valid = false;
                break;
            }
            corner.vertex = vertices.indexFromOffset(vertex);
            corner.point = points.indexFromOffset(point);
            _corners.push_back(corner);
        }
        if (!valid) {
            _corners.resize(first);

            return;
        }
        Face face;
        face.primitive = primitiveIndex;
        face.primitiveOffset = primitive;
        face.first = first;
        face.count = (std::size_t)range.count;
        for (std::size_t k = first; k < _corners.size(); ++k) {
            const GeoIndex vertex = _corners[k].vertex;
            if ((vertex >= 0) && ((std::size_t)vertex < _cornerOfVertex.size())) {
                _cornerOfVertex[(std::size_t)vertex] = k;
            }
        }
        _faces.push_back(face);
    });
    if (withIslands) {
        readIslands(detail);
    }
}

void
GeoUVPicker::readIslands(const GeoDetail& detail)
{
    if (_islandsRead) {
        return;
    }
    _islandsRead = true;
    GeoUVIslands islands;
    std::string error;
    if (_faces.empty() || !geoComputeUVIslands(detail, _islandOptions, &islands, &error)) {
        return;
    }
    for (Face& face : _faces) {
        if ((face.primitiveOffset >= 0) && ((std::size_t)face.primitiveOffset < islands.islandOfPrimitive.size())) {
            face.island = islands.islandOfPrimitive[(std::size_t)face.primitiveOffset];
        }
    }
}

bool
GeoUVPicker::takeIslands(const GeoUVPicker& other)
{
    if (!other._islandsRead || (other._faces.size() != _faces.size())) {
        return false;
    }
    for (std::size_t f = 0; f < _faces.size(); ++f) {
        if ((other._faces[f].primitive != _faces[f].primitive) || (other._faces[f].count != _faces[f].count)) {
            return false;
        }
    }
    for (std::size_t f = 0; f < _faces.size(); ++f) {
        _faces[f].island = other._faces[f].island;
    }
    _islandsRead = true;

    return true;
}

const GeoUVPicker::Corner*
GeoUVPicker::cornerOfVertex(GeoIndex vertex) const
{
    if ((vertex < 0) || ((std::size_t)vertex >= _cornerOfVertex.size()) || (_cornerOfVertex[(std::size_t)vertex] == std::string::npos)) {
        return nullptr;
    }

    return &_corners[_cornerOfVertex[(std::size_t)vertex]];
}

std::vector<GeoIndex>
GeoUVPicker::withCoincidentCorners(std::span<const GeoIndex> vertices) const
{
    std::vector<GeoIndex> out(vertices.begin(), vertices.end());
    GeoIndex maxPoint = -1;
    for (const Corner& corner : _corners) {
        maxPoint = std::max(maxPoint, corner.point);
    }
    // The corners of each point, grouped by point: those of point p at [start[p], start[p + 1]).
    std::vector<std::size_t> start((std::size_t)(maxPoint + 2), 0);
    for (const Corner& corner : _corners) {
        if (corner.point >= 0) {
            ++start[(std::size_t)corner.point + 1];
        }
    }
    for (std::size_t p = 1; p < start.size(); ++p) {
        start[p] += start[p - 1];
    }
    std::vector<std::size_t> byPoint(start.back());
    {
        std::vector<std::size_t> next(start.begin(), start.end() - 1);
        for (std::size_t c = 0; c < _corners.size(); ++c) {
            if (_corners[c].point >= 0) {
                byPoint[next[(std::size_t)_corners[c].point]++] = c;
            }
        }
    }
    std::vector<int> islandOfCorner;
    if (_islandsRead) {
        islandOfCorner.assign(_corners.size(), -1);
        for (const Face& face : _faces) {
            std::fill(islandOfCorner.begin() + (std::ptrdiff_t)face.first, islandOfCorner.begin() + (std::ptrdiff_t)(face.first + face.count), face.island);
        }
    }
    for (GeoIndex vertex : vertices) {
        const Corner* corner = cornerOfVertex(vertex);
        if (!corner || (corner->point < 0)) {
            continue;
        }
        const std::size_t c = (std::size_t)(corner - _corners.data());
        const std::size_t p = (std::size_t)corner->point;
        for (std::size_t i = start[p]; i < start[p + 1]; ++i) {
            const Corner& other = _corners[byPoint[i]];
            if (!islandOfCorner.empty() && (islandOfCorner[byPoint[i]] != islandOfCorner[c])) {
                continue;
            }
            if (sameSpot(other.u, other.v, corner->u, corner->v)) {
                out.push_back(other.vertex);
            }
        }
    }
    sortUnique(out);

    return out;
}

std::vector<GeoIndex>
GeoUVPicker::verticesOfPoints(std::span<const GeoIndex> points) const
{
    std::vector<GeoIndex> sorted(points.begin(), points.end());
    sortUnique(sorted);
    std::vector<GeoIndex> out;
    for (const Corner& corner : _corners) {
        if (std::binary_search(sorted.begin(), sorted.end(), corner.point)) {
            out.push_back(corner.vertex);
        }
    }
    sortUnique(out);

    return out;
}

std::vector<GeoIndex>
GeoUVPicker::pointsOfVertices(std::span<const GeoIndex> vertices) const
{
    std::vector<GeoIndex> out;
    out.reserve(vertices.size());
    for (GeoIndex vertex : vertices) {
        const Corner* corner = cornerOfVertex(vertex);
        if (corner && (corner->point >= 0)) {
            out.push_back(corner->point);
        }
    }
    sortUnique(out);

    return out;
}

std::vector<std::pair<GeoIndex, GeoIndex>>
GeoUVPicker::sidesOfEdges(std::span<const GeoEdge> edges) const
{
    std::vector<GeoEdge> sorted(edges.begin(), edges.end());
    sortUnique(sorted);
    std::vector<std::pair<GeoIndex, GeoIndex>> out;
    if (sorted.empty()) {
        return out;
    }
    for (const Face& face : _faces) {
        for (std::size_t k = 0; k < face.count; ++k) {
            const Corner& a = _corners[face.first + k];
            const Corner& b = _corners[face.first + ((k + 1) % face.count)];
            if (std::binary_search(sorted.begin(), sorted.end(), GeoEdge(a.point, b.point))) {
                out.push_back(std::minmax(a.vertex, b.vertex));
            }
        }
    }
    sortUnique(out);

    return out;
}

std::vector<GeoEdge>
GeoUVPicker::edgesOfSides(std::span<const std::pair<GeoIndex, GeoIndex>> sides) const
{
    std::vector<GeoEdge> out;
    out.reserve(sides.size());
    for (const std::pair<GeoIndex, GeoIndex>& side : sides) {
        const Corner* a = cornerOfVertex(side.first);
        const Corner* b = cornerOfVertex(side.second);
        if (a && b && (a->point >= 0) && (b->point >= 0)) {
            out.push_back(GeoEdge(a->point, b->point));
        }
    }
    sortUnique(out);

    return out;
}

std::vector<GeoIndex>
GeoUVPicker::primitivesOfIslands(std::span<const GeoIndex> islands) const
{
    std::vector<GeoIndex> sorted(islands.begin(), islands.end());
    sortUnique(sorted);
    std::vector<GeoIndex> out;
    if (!_islandsRead || sorted.empty()) {
        return out;
    }
    for (const Face& face : _faces) {
        if ((face.island >= 0) && std::binary_search(sorted.begin(), sorted.end(), GeoIndex(face.island))) {
            out.push_back(face.primitive);
        }
    }
    sortUnique(out);

    return out;
}

std::vector<GeoIndex>
GeoUVPicker::islandsOfPrimitives(std::span<const GeoIndex> primitives) const
{
    std::vector<GeoIndex> sorted(primitives.begin(), primitives.end());
    sortUnique(sorted);
    std::vector<GeoIndex> out;
    if (!_islandsRead || sorted.empty()) {
        return out;
    }
    for (const Face& face : _faces) {
        if ((face.island >= 0) && std::binary_search(sorted.begin(), sorted.end(), face.primitive)) {
            out.push_back(GeoIndex(face.island));
        }
    }
    sortUnique(out);

    return out;
}

GeoUVSelection
GeoUVPicker::pickPoint(double u,
                       double v,
                       double radius) const
{
    GeoUVSelection result;
    result.type = eGeoUVComponentPoints;
    const Corner* best = nullptr;
    double bestDistance = radius;
    for (const Corner& corner : _corners) {
        const double distance = std::hypot(corner.u - u, corner.v - v);
        if ((distance <= bestDistance) && (!best || (distance < bestDistance))) {
            best = &corner;
            bestDistance = distance;
        }
    }
    if (best) {
        result.elements.push_back(best->point);
        result.vertices = verticesOfPoints(result.elements);
    }

    return result;
}

GeoUVSelection
GeoUVPicker::pickVertex(double u,
                        double v,
                        double radius) const
{
    GeoUVSelection result;
    result.type = eGeoUVComponentVertices;
    const Corner* best = nullptr;
    double bestDistance = radius;
    for (const Corner& corner : _corners) {
        const double distance = std::hypot(corner.u - u, corner.v - v);
        if ((distance <= bestDistance) && (!best || (distance < bestDistance))) {
            best = &corner;
            bestDistance = distance;
        }
    }
    if (best) {
        for (const Corner& corner : _corners) {
            if (sameSpot(corner.u, corner.v, best->u, best->v)) {
                result.elements.push_back(corner.vertex);
            }
        }
        sortUnique(result.elements);
    }

    return result;
}

GeoUVSelection
GeoUVPicker::pickEdge(double u,
                      double v,
                      double radius) const
{
    GeoUVSelection result;
    result.type = eGeoUVComponentEdges;
    const Corner* bestA = nullptr;
    const Corner* bestB = nullptr;
    double bestDistance = radius;
    for (const Face& face : _faces) {
        for (std::size_t k = 0; k < face.count; ++k) {
            const Corner& a = _corners[face.first + k];
            const Corner& b = _corners[face.first + (k + 1) % face.count];
            const double distance = distanceToSegment(u, v, a.u, a.v, b.u, b.v);
            if ((distance <= bestDistance) && (!bestA || (distance < bestDistance))) {
                bestA = &a;
                bestB = &b;
                bestDistance = distance;
            }
        }
    }
    if (!bestA) {
        return result;
    }
    for (const Face& face : _faces) {
        for (std::size_t k = 0; k < face.count; ++k) {
            const Corner& a = _corners[face.first + k];
            const Corner& b = _corners[face.first + (k + 1) % face.count];
            const bool same = (sameSpot(a.u, a.v, bestA->u, bestA->v) && sameSpot(b.u, b.v, bestB->u, bestB->v))
                || (sameSpot(a.u, a.v, bestB->u, bestB->v) && sameSpot(b.u, b.v, bestA->u, bestA->v));
            if (same) {
                result.edges.push_back(GeoEdge(a.point, b.point));
                result.vertices.push_back(a.vertex);
                result.vertices.push_back(b.vertex);
            }
        }
    }
    sortUnique(result.edges);
    sortUnique(result.vertices);

    return result;
}

int
GeoUVPicker::faceAt(double u,
                    double v) const
{
    for (std::size_t f = 0; f < _faces.size(); ++f) {
        const Face& face = _faces[f];
        bool inside = false;
        for (std::size_t i = 0, j = face.count - 1; i < face.count; j = i++) {
            const Corner& a = _corners[face.first + i];
            const Corner& b = _corners[face.first + j];
            if (((a.v > v) != (b.v > v)) && (u < (b.u - a.u) * (v - a.v) / (b.v - a.v) + a.u)) {
                inside = !inside;
            }
        }
        if (inside) {
            return (int)f;
        }
    }

    return -1;
}

GeoUVSelection
GeoUVPicker::pickFace(double u,
                      double v) const
{
    GeoUVSelection result;
    result.type = eGeoUVComponentFaces;
    const int face = faceAt(u, v);
    if (face >= 0) {
        result.elements.push_back(_faces[(std::size_t)face].primitive);
    }

    return result;
}

GeoUVSelection
GeoUVPicker::pickIsland(double u,
                        double v) const
{
    GeoUVSelection result;
    result.type = eGeoUVComponentIslands;
    const int face = faceAt(u, v);
    if ((face >= 0) && (_faces[(std::size_t)face].island >= 0)) {
        result.elements.push_back(_faces[(std::size_t)face].island);
    }

    return result;
}

GeoUVSelection
GeoUVPicker::selectBox(GeoUVComponentEnum type,
                       double u0,
                       double v0,
                       double u1,
                       double v1) const
{
    GeoUVSelection result;
    result.type = type;
    const double uMin = std::min(u0, u1), uMax = std::max(u0, u1);
    const double vMin = std::min(v0, v1), vMax = std::max(v0, v1);
    auto inside = [&](double u,
                      double v) {
        return (u >= uMin) && (u <= uMax) && (v >= vMin) && (v <= vMax);
    };

    for (const Face& face : _faces) {
        switch (type) {
        case eGeoUVComponentPoints:
        case eGeoUVComponentVertices:
            for (std::size_t k = 0; k < face.count; ++k) {
                const Corner& corner = _corners[face.first + k];
                if (inside(corner.u, corner.v)) {
                    result.elements.push_back(type == eGeoUVComponentPoints ? corner.point : corner.vertex);
                }
            }
            break;
        case eGeoUVComponentEdges:
            for (std::size_t k = 0; k < face.count; ++k) {
                const Corner& a = _corners[face.first + k];
                const Corner& b = _corners[face.first + (k + 1) % face.count];
                if (inside(a.u, a.v) && inside(b.u, b.v)) {
                    result.edges.push_back(GeoEdge(a.point, b.point));
                    result.vertices.push_back(a.vertex);
                    result.vertices.push_back(b.vertex);
                }
            }
            break;
        case eGeoUVComponentFaces:
        case eGeoUVComponentIslands: {
            double cu = 0., cv = 0.;
            for (std::size_t k = 0; k < face.count; ++k) {
                cu += _corners[face.first + k].u;
                cv += _corners[face.first + k].v;
            }
            if (inside(cu / (double)face.count, cv / (double)face.count)) {
                if (type == eGeoUVComponentFaces) {
                    result.elements.push_back(face.primitive);
                } else if (face.island >= 0) {
                    result.elements.push_back(face.island);
                }
            }
            break;
        }
        }
    }
    sortUnique(result.elements);
    if (type == eGeoUVComponentPoints) {
        result.vertices = verticesOfPoints(result.elements);
    }
    sortUnique(result.edges);
    sortUnique(result.vertices);

    return result;
}

NATRON_NAMESPACE_EXIT
