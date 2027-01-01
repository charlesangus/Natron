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

#include "GeoScatterAlign.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoMaskNoise.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

constexpr double kPi = 3.14159265358979323846;
constexpr double kEpsilon = 1e-12;
// The candidate density for By Point Spacing, below the 1.155 / spacing^2 of a hexagonal
// packing so relaxing has room to even the points out before Remove Overlapping culls.
constexpr double kSpacingDensity = 0.9;
// The radius of a point's share of a hexagonal packing at density 1, as GeoScatter uses.
constexpr double kDensityRadius = 0.537;
constexpr double kAttraction = 0.25;

constexpr std::uint64_t kStreamCone = 1;
constexpr std::uint64_t kStreamSpin = 2;
constexpr std::uint64_t kStreamSize = 3;
constexpr std::uint64_t kStreamThin = 4;
constexpr std::uint64_t kStreamJitter = 5;

const char* const kScratchRadius = "__scatterAlignRadius";
const char* const kScratchId = "__scatterAlignId";
const char* const kAbortedMessage = "GeoScatterAlign: aborted.";

Vec3
add(const Vec3& a,
    const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
scale(const Vec3& a,
      double s)
{
    return { a[0] * s, a[1] * s, a[2] * s };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

Vec3
normalized(const Vec3& a,
           const Vec3& fallback)
{
    const double l = length(a);

    return (l > kEpsilon) ? scale(a, 1. / l) : fallback;
}

Vec3
perpendicular(const Vec3& v)
{
    const double ax = std::abs(v[0]);
    const double ay = std::abs(v[1]);
    const double az = std::abs(v[2]);
    const Vec3 e = ((ax <= ay) && (ax <= az)) ? Vec3 { 1., 0., 0. } : ((ay <= az) ? Vec3 { 0., 1., 0. } : Vec3 { 0., 0., 1. });

    return normalized(cross(v, e), { 1., 0., 0. });
}

struct Quat {
    double x = 0.;
    double y = 0.;
    double z = 0.;
    double w = 1.;
};

Quat
multiply(const Quat& a,
         const Quat& b)
{
    return { a.w * b.x + b.w * a.x + (a.y * b.z - a.z * b.y),
             a.w * b.y + b.w * a.y + (a.z * b.x - a.x * b.z),
             a.w * b.z + b.w * a.z + (a.x * b.y - a.y * b.x),
             a.w * b.w - (a.x * b.x + a.y * b.y + a.z * b.z) };
}

Quat
normalizedQuat(const Quat& q)
{
    const double l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l <= kEpsilon) {
        return Quat();
    }

    return { q.x / l, q.y / l, q.z / l, q.w / l };
}

Quat
axisAngle(const Vec3& axis,
          double radians)
{
    const double s = std::sin(radians * 0.5);

    return { axis[0] * s, axis[1] * s, axis[2] * s, std::cos(radians * 0.5) };
}

Quat
fromTo(const Vec3& a,
       const Vec3& b)
{
    const double d = dot(a, b);
    if (d < -1. + 1e-12) {
        const Vec3 axis = perpendicular(a);

        return { axis[0], axis[1], axis[2], 0. };
    }
    const Vec3 c = cross(a, b);

    return normalizedQuat({ c[0], c[1], c[2], 1. + d });
}

// Shepperd's method on a rotation matrix m[row][column] acting on column vectors.
Quat
fromMatrix(const std::array<std::array<double, 3>, 3>& m)
{
    Quat q;
    const double trace = m[0][0] + m[1][1] + m[2][2];
    if (trace > 0.) {
        const double s = std::sqrt(trace + 1.) * 2.;
        q = { (m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, 0.25 * s };
    } else if ((m[0][0] > m[1][1]) && (m[0][0] > m[2][2])) {
        const double s = std::sqrt(1. + m[0][0] - m[1][1] - m[2][2]) * 2.;
        q = { 0.25 * s, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s };
    } else if (m[1][1] > m[2][2]) {
        const double s = std::sqrt(1. + m[1][1] - m[0][0] - m[2][2]) * 2.;
        q = { (m[0][1] + m[1][0]) / s, 0.25 * s, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s };
    } else {
        const double s = std::sqrt(1. + m[2][2] - m[0][0] - m[1][1]) * 2.;
        q = { (m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, 0.25 * s, (m[1][0] - m[0][1]) / s };
    }

    return normalizedQuat(q);
}

double
unitRandom(std::mt19937_64& rng)
{
    return (double)(rng() >> 11) * (1. / 9007199254740992.);
}

std::uint64_t
mix64(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;

    return x ^ (x >> 31);
}

std::mt19937_64
pointStream(int globalSeed,
            std::int64_t id,
            std::uint64_t stream)
{
    const std::uint64_t key = mix64((std::uint64_t)id * 8u + stream);

    return std::mt19937_64(mix64(mix64((std::uint64_t)(std::int64_t)globalSeed) ^ key));
}

// Where a point sits on the surface: the BVH triangle's vertices and weights, and its primitive.
struct Location {
    bool valid = false;
    GeoIndex primitiveIndex = -1;
    GeoOffset primitive = 0;
    std::array<GeoOffset, 3> vertices { 0, 0, 0 };
    std::array<GeoOffset, 3> points { 0, 0, 0 };
    std::array<double, 3> weights { 1., 0., 0. };
    std::array<double, 2> uv { 0., 0. };
    Vec3 position { 0., 0., 0. };
};

bool
usableNumeric(const GeoAttribute* a)
{
    return a && !a->isArray() && geoIsNumeric(*a);
}

// The attribute at a surface location, looked for on vertices, then points, primitives and the
// detail, the first class holding it winning. Missing components read 0.
bool
readAt(const GeoDetail& detail,
       std::string_view name,
       const Location& location,
       std::span<double> out)
{
    const GeoAttribClassEnum classes[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (GeoAttribClassEnum cls : classes) {
        const GeoAttribute* a = detail.findAttribute(cls, name);
        if (!usableNumeric(a)) {
            continue;
        }
        std::fill(out.begin(), out.end(), 0.);
        std::vector<double> tuple((std::size_t)a->tupleSize());
        const std::size_t n = std::min(tuple.size(), out.size());
        auto accumulate = [&](GeoOffset offset,
                              double weight) {
            geoReadNumeric(*a, (std::size_t)offset, tuple);
            for (std::size_t k = 0; k < n; ++k) {
                out[k] += weight * tuple[k];
            }
        };
        switch (cls) {
        case eGeoAttribClassVertex:
            for (int c = 0; c < 3; ++c) {
                accumulate(location.vertices[(std::size_t)c], location.weights[(std::size_t)c]);
            }
            break;
        case eGeoAttribClassPoint:
            for (int c = 0; c < 3; ++c) {
                accumulate(location.points[(std::size_t)c], location.weights[(std::size_t)c]);
            }
            break;
        case eGeoAttribClassPrimitive:
            accumulate(location.primitive, 1.);
            break;
        default:
            accumulate(0, 1.);
            break;
        }

        return true;
    }

    return false;
}

// The attribute on one point of a point cloud, or on its detail.
bool
readPoint(const GeoDetail& detail,
          std::string_view name,
          GeoOffset point,
          std::span<double> out)
{
    const std::pair<GeoAttribClassEnum, GeoOffset> places[] = { { eGeoAttribClassPoint, point }, { eGeoAttribClassDetail, 0 } };
    for (const auto& [cls, offset] : places) {
        const GeoAttribute* a = detail.findAttribute(cls, name);
        if (!usableNumeric(a)) {
            continue;
        }
        std::vector<double> tuple((std::size_t)a->tupleSize());
        geoReadNumeric(*a, (std::size_t)offset, tuple);
        std::fill(out.begin(), out.end(), 0.);
        for (std::size_t k = 0; k < std::min(tuple.size(), out.size()); ++k) {
            out[k] = tuple[k];
        }

        return true;
    }

    return false;
}

bool
hasNumeric(const GeoDetail& detail,
           std::string_view name)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        if (usableNumeric(detail.findAttribute(cls, name))) {
            return true;
        }
    }

    return false;
}

// The extreme first component of a numeric attribute over every live element holding it.
bool
attributeRange(const GeoDetail& detail,
               std::string_view name,
               double* lowest,
               double* highest)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        const GeoAttribute* a = detail.findAttribute(cls, name);
        if (!usableNumeric(a)) {
            continue;
        }
        std::vector<double> tuple((std::size_t)a->tupleSize());
        double lo = std::numeric_limits<double>::infinity();
        double hi = -std::numeric_limits<double>::infinity();
        auto visit = [&](GeoOffset offset) {
            geoReadNumeric(*a, (std::size_t)offset, tuple);
            lo = std::min(lo, tuple[0]);
            hi = std::max(hi, tuple[0]);
        };
        if (cls == eGeoAttribClassDetail) {
            visit(0);
        } else {
            const GeoIndexMap& map = detail.indexMap(cls);
            for (GeoIndex i = 0; i < map.size(); ++i) {
                visit(map.offsetFromIndex(i));
            }
        }
        *lowest = lo;
        *highest = hi;

        return true;
    }

    return false;
}

class Surface {
public:
    bool init(const GeoDetail* detail,
              const std::string& group,
              std::string* error)
    {
        _detail = detail;
        if (!detail) {
            return true;
        }
        _bvh = detail->bvh();
        std::string trimmed = group;
        trimmed.erase(0, trimmed.find_first_not_of(" \t"));
        if (!trimmed.empty()) {
            GeoElementMask mask;
            if (!geoSelectGroupAs(*detail, group, eGeoSelectionClassPrimitives, &mask, error)) {
                return false;
            }
            for (GeoOffset o : geoMaskedOffsets(mask)) {
                _group.add(o);
            }
            _grouped = true;
        }

        return true;
    }

    bool hasPolygons() const
    {
        return _bvh && (_bvh->triangleCount() > 0);
    }

    const GeoDetail* detail() const
    {
        return _detail;
    }

    bool locate(const Vec3& p,
                double maxDistance,
                Location* out) const
    {
        *out = Location();
        if (!hasPolygons()) {
            return false;
        }
        const GeoBVH::Hit hit = _bvh->closest(p, maxDistance, _grouped ? &_group : nullptr);
        if ((hit.primitive < 0) || !_bvh->vertexWeights(hit.primitive, hit.uv, out->vertices, out->weights)) {
            return false;
        }
        out->valid = true;
        out->primitiveIndex = hit.primitive;
        out->primitive = _detail->primitiveMap().offsetFromIndex(hit.primitive);
        out->uv = hit.uv;
        out->position = hit.position;
        for (int c = 0; c < 3; ++c) {
            out->points[(std::size_t)c] = _detail->vertexPoint(out->vertices[(std::size_t)c]);
        }

        return true;
    }

    // The surface N when it has one, else the Newell normal of the primitive's polygon.
    Vec3 normal(const Location& location) const
    {
        std::array<double, 3> n { 0., 0., 0. };
        if (readAt(*_detail, "N", location, n) && (length(n) > kEpsilon)) {
            return normalized(n, { 0., 1., 0. });
        }
        const GeoVertexRange range = _detail->primitiveVertices(location.primitive);
        Vec3 newell { 0., 0., 0. };
        for (GeoOffset c = 0; c < range.count; ++c) {
            const Vec3 a = _detail->pointPosition(_detail->vertexPoint(range.start + c));
            const Vec3 b = _detail->pointPosition(_detail->vertexPoint(range.start + (c + 1) % range.count));
            newell[0] += (a[1] - b[1]) * (a[2] + b[2]);
            newell[1] += (a[2] - b[2]) * (a[0] + b[0]);
            newell[2] += (a[0] - b[0]) * (a[1] + b[1]);
        }

        return normalized(newell, { 0., 1., 0. });
    }

private:
    const GeoDetail* _detail = nullptr;
    std::shared_ptr<const GeoBVH> _bvh;
    GeoElementGroup _group;
    bool _grouped = false;
};

// Points of the constraint input with a signed radius each: pscale (or 1) times a scale.
class ConstraintSet {
public:
    bool init(const GeoDetail& detail,
              const std::string& group,
              double radiusScale,
              std::string* error)
    {
        GeoElementMask mask;
        if (!geoSelectGroupAs(detail, group, eGeoSelectionClassPoints, &mask, error)) {
            return false;
        }
        const GeoAttribute* pscale = detail.findAttribute(eGeoAttribClassPoint, "pscale");
        if (!usableNumeric(pscale)) {
            pscale = nullptr;
        }
        std::vector<double> tuple(pscale ? (std::size_t)pscale->tupleSize() : 1u);
        for (GeoOffset o : geoMaskedOffsets(mask)) {
            double r = 1.;
            if (pscale) {
                geoReadNumeric(*pscale, (std::size_t)o, tuple);
                r = tuple[0];
            }
            r *= radiusScale;
            _positions.push_back(detail.pointPosition(o));
            _radii.push_back(r);
            _reach = std::max(_reach, std::abs(r));
        }
        std::vector<GeoIndex> indices(_positions.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            indices[i] = (GeoIndex)i;
        }
        _tree = std::make_unique<GeoPointTree>(std::span<const Vec3>(_positions), std::span<const GeoIndex>(indices));

        return true;
    }

    bool empty() const
    {
        return _positions.empty();
    }

    double reach() const
    {
        return _reach;
    }

    // Whether @p p lies within the radius of a constraint point.
    bool covers(const Vec3& p,
                std::vector<GeoIndex>& scratch) const
    {
        if (empty()) {
            return false;
        }
        _tree->within(p, _reach, 0, scratch);
        for (GeoIndex i : scratch) {
            if (length(sub(p, _positions[(std::size_t)i])) <= std::abs(_radii[(std::size_t)i])) {
                return true;
            }
        }

        return false;
    }

    void near(const Vec3& p,
              double distance,
              std::vector<GeoIndex>& out) const
    {
        out.clear();
        if (!empty()) {
            _tree->within(p, distance, 0, out);
        }
    }

    const Vec3& position(GeoIndex i) const
    {
        return _positions[(std::size_t)i];
    }

    double radius(GeoIndex i) const
    {
        return _radii[(std::size_t)i];
    }

private:
    std::vector<Vec3> _positions;
    std::vector<double> _radii;
    std::unique_ptr<GeoPointTree> _tree;
    double _reach = 0.;
};

// A uniform hash grid over positions, with cells at least as wide as any pair's reach.
class HashGrid {
public:
    explicit HashGrid(double cell)
        : _cell(cell)
    {
    }

    void insert(const Vec3& p,
                std::size_t index)
    {
        _cells[key(cellOf(p))].push_back(index);
    }

    template <typename F>
    void forNear(const Vec3& p,
                 F&& visit) const
    {
        const std::array<long long, 3> c = cellOf(p);
        for (long long dx = -1; dx <= 1; ++dx) {
            for (long long dy = -1; dy <= 1; ++dy) {
                for (long long dz = -1; dz <= 1; ++dz) {
                    const auto it = _cells.find(key({ c[0] + dx, c[1] + dy, c[2] + dz }));
                    if (it == _cells.end()) {
                        continue;
                    }
                    for (std::size_t j : it->second) {
                        visit(j);
                    }
                }
            }
        }
    }

private:
    std::array<long long, 3> cellOf(const Vec3& p) const
    {
        return { (long long)std::floor(p[0] / _cell), (long long)std::floor(p[1] / _cell), (long long)std::floor(p[2] / _cell) };
    }

    static std::uint64_t key(const std::array<long long, 3>& c)
    {
        return mix64(((std::uint64_t)c[0] & 0x1FFFFFull) | (((std::uint64_t)c[1] & 0x1FFFFFull) << 21) | (((std::uint64_t)c[2] & 0x1FFFFFull) << 42));
    }

    double _cell;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> _cells;
};

void
setError(std::string* error,
         const std::string& message)
{
    if (error) {
        *error = message;
    }
}

Vec3
axisVector(GeoScatterAlignAxisEnum axis,
           const std::array<double, 3>& custom)
{
    switch (axis) {
    case eGeoScatterAlignAxisX:
        return { 1., 0., 0. };
    case eGeoScatterAlignAxisZ:
        return { 0., 0., 1. };
    case eGeoScatterAlignAxisCustom:
        return normalized(custom, { 0., 1., 0. });
    default:
        return { 0., 1., 0. };
    }
}

typedef std::function<bool(const std::string& name, std::span<double> out)> AttributeReader;

double
scalarOr(const AttributeReader& read,
         const std::string& name,
         double fallback)
{
    std::array<double, 1> v { fallback };

    return read(name, v) ? v[0] : fallback;
}

// The orient quaternion of one point: Normal Direction onto the (blended, tilted) normal, the
// forward axis toward the target when there is one, then spun around the normal.
Quat
orientPoint(const GeoScatterAlignParams& p,
            const Vec3& surfaceNormal,
            const AttributeReader& read,
            std::int64_t id)
{
    Vec3 up = surfaceNormal;
    if (p.blendNormals) {
        Vec3 target { 0., 1., 0. };
        switch (p.blendNormalsWith) {
        case eGeoScatterAlignBlendX:
            target = { 1., 0., 0. };
            break;
        case eGeoScatterAlignBlendZ:
            target = { 0., 0., 1. };
            break;
        case eGeoScatterAlignBlendCustom:
            target = p.customTarget;
            break;
        case eGeoScatterAlignBlendAttribute: {
            std::array<double, 3> v { 0., 1., 0. };
            if (read(p.blendTargetAttribute, v)) {
                target = v;
            }
            break;
        }
        default:
            break;
        }
        target = normalized(target, up);
        const double amount = p.amount * (p.scaleBlendByAttribute ? scalarOr(read, p.blendAttribute, 1.) : 1.);
        up = normalized(add(scale(up, 1. - amount), scale(target, amount)), up);
    }

    std::mt19937_64 coneRng = pointStream(p.globalSeed, id, kStreamCone);
    const double u1 = unitRandom(coneRng);
    const double u2 = unitRandom(coneRng);
    const double cone = std::clamp(p.maxRandomConeAngle * (p.scaleConeByAttribute ? scalarOr(read, p.coneAngleAttribute, 1.) : 1.), 0., 180.);
    if (cone > 0.) {
        const double cosT = 1. - u1 * (1. - std::cos(cone * kPi / 180.));
        const double sinT = std::sqrt(std::max(0., 1. - cosT * cosT));
        const double phi = 2. * kPi * u2;
        const Vec3 b1 = perpendicular(up);
        const Vec3 b2 = cross(up, b1);
        up = normalized(add(scale(up, cosT), scale(add(scale(b1, std::cos(phi)), scale(b2, std::sin(phi))), sinT)), up);
    }

    const Vec3 a = axisVector(p.normalDirection, p.customNormalVector);
    Quat base = fromTo(a, up);
    if (p.targetForwardVector != eGeoScatterAlignTargetNone) {
        Vec3 target { 0., 0., 1. };
        bool haveTarget = true;
        switch (p.targetForwardVector) {
        case eGeoScatterAlignTargetX:
            target = { 1., 0., 0. };
            break;
        case eGeoScatterAlignTargetY:
            target = { 0., 1., 0. };
            break;
        case eGeoScatterAlignTargetCustom:
            target = p.customForwardVector;
            break;
        case eGeoScatterAlignTargetAttribute: {
            std::array<double, 3> v { 0., 0., 0. };
            haveTarget = read(p.targetForwardAttribute, v);
            target = v;
            break;
        }
        default:
            break;
        }
        const Vec3 f = axisVector(p.forwardDirection, p.customForwardDirection);
        const Vec3 fPerp = sub(f, scale(a, dot(f, a)));
        const Vec3 tPerp = sub(target, scale(up, dot(target, up)));
        if (haveTarget && (length(fPerp) > 1e-9) && (length(tPerp) > 1e-9)) {
            const Vec3 fu = normalized(fPerp, f);
            const Vec3 tu = normalized(tPerp, target);
            const Vec3 to[3] = { up, tu, cross(up, tu) };
            const Vec3 from[3] = { a, fu, cross(a, fu) };
            std::array<std::array<double, 3>, 3> m {};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    double s = 0.;
                    for (int k = 0; k < 3; ++k) {
                        s += to[k][(std::size_t)r] * from[k][(std::size_t)c];
                    }
                    m[(std::size_t)r][(std::size_t)c] = s;
                }
            }
            base = fromMatrix(m);
        }
    }

    std::mt19937_64 spinRng = pointStream(p.globalSeed, id, kStreamSpin);
    double u = unitRandom(spinRng);
    if (p.remapUsingDistributionRamp && p.rotationDistributionRamp) {
        u = std::clamp(p.rotationDistributionRamp(u), 0., 1.);
    }
    double angle = p.minAngle + (p.maxAngle - p.minAngle) * u;
    if (p.roundRotationAroundNormal && (std::abs(p.roundToMultipleOf) > kEpsilon)) {
        angle = std::round(angle / p.roundToMultipleOf) * p.roundToMultipleOf;
    }
    angle += p.offsetAngle * (p.scaleOffsetAngleByAttribute ? scalarOr(read, p.offsetAngleAttribute, 1.) : 1.);

    return normalizedQuat(multiply(axisAngle(up, angle * kPi / 180.), base));
}

// The attributes the switched-on orientation settings read.
std::vector<std::string>
orientationAttributes(const GeoScatterAlignParams& p)
{
    std::vector<std::string> names;
    if (p.targetForwardVector == eGeoScatterAlignTargetAttribute) {
        names.push_back(p.targetForwardAttribute);
    }
    if (p.blendNormals && (p.blendNormalsWith == eGeoScatterAlignBlendAttribute)) {
        names.push_back(p.blendTargetAttribute);
    }
    if (p.blendNormals && p.scaleBlendByAttribute) {
        names.push_back(p.blendAttribute);
    }
    if (p.scaleConeByAttribute) {
        names.push_back(p.coneAngleAttribute);
    }
    if (p.scaleOffsetAngleByAttribute) {
        names.push_back(p.offsetAngleAttribute);
    }

    return names;
}

double
spacingAt(const GeoScatterAlignParams& p,
          double attribute)
{
    double s = p.spacing * ((p.spacingScaleMode == eGeoScatterAlignScaleModeByAttribute) ? attribute : 1.);
    if (p.useMinimumSpacing) {
        s = std::max(s, p.minimumSpacing);
    }

    return s;
}

double
sizeRadius(const GeoScatterAlignParams& p,
           std::int64_t id)
{
    std::mt19937_64 rng = pointStream(p.globalSeed, id, kStreamSize);
    const double lo = std::min(p.minRadius, p.maxRadius);
    const double hi = std::max(p.minRadius, p.maxRadius);

    return (lo + (hi - lo) * unitRandom(rng)) * p.uniformScale;
}

GeoAttribute*
numericPointAttribute(GeoDetailBuilder& builder,
                      const std::string& name,
                      GeoStorageEnum storage,
                      int tupleSize,
                      GeoTypeInfoEnum typeInfo)
{
    if (GeoAttribute* existing = builder.attributeForWriting(eGeoAttribClassPoint, name)) {
        if (usableNumeric(existing) && (existing->tupleSize() == tupleSize)) {
            return existing;
        }
        builder.removeAttribute(eGeoAttribClassPoint, name);
    }

    return &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { name, storage, tupleSize, typeInfo, false });
}

GeoAttribute*
stringPointAttribute(GeoDetailBuilder& builder,
                     const std::string& name)
{
    if (GeoAttribute* existing = builder.attributeForWriting(eGeoAttribClassPoint, name)) {
        if ((existing->desc().storage == eGeoStorageString) && (existing->tupleSize() == 1) && !existing->isArray()) {
            return existing;
        }
        builder.removeAttribute(eGeoAttribClassPoint, name);
    }

    return &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { name, eGeoStorageString, 1, eGeoTypeInfoNone, false });
}

struct Transfer {
    const GeoAttribute* source = nullptr;
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    GeoAttribute* destination = nullptr;
};

struct GroupTransfer {
    const GeoElementGroup* source = nullptr;
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    GeoElementGroup* destination = nullptr;
};

// Writes the instancing attributes, then the surface attributes and groups the patterns name, to
// the points @p targets of @p builder. Names already on the points are not transferred over.
void
writePoints(GeoDetailBuilder& builder,
            std::span<const GeoOffset> targets,
            const std::vector<double>& radii,
            const std::vector<Quat>& orients,
            const std::vector<Location>& locations,
            const Surface& surface,
            const GeoScatterAlignParams& p)
{
    std::set<std::string> taken { GeoDetail::kPositionName };
    for (std::size_t i = 0, n = builder.detail().attributeCount(eGeoAttribClassPoint); i < n; ++i) {
        taken.insert(builder.detail().attribute(eGeoAttribClassPoint, i).desc().name);
    }
    auto outputName = [&taken](bool enabled,
                               const std::string& name) {
        if (!enabled || name.empty() || (name == GeoDetail::kPositionName)) {
            return std::string();
        }
        taken.insert(name);

        return name;
    };
    const std::string radiusName = outputName(p.outputRadiusAttribute, p.radiusAttribute);
    const std::string orientName = outputName(p.outputOrientAttribute, p.orientAttribute);
    const std::string primNumName = outputName(p.usePrimNumAttribute && surface.detail(), p.primNumAttribute);
    const std::string primUVWName = outputName(p.usePrimUVWAttribute && surface.detail(), p.primUVWAttribute);
    taken.insert(kGeoScatterAlignTagAttribute);

    GeoAttribute* radius = radiusName.empty() ? nullptr : numericPointAttribute(builder, radiusName, eGeoStorageFloat32, 1, eGeoTypeInfoNone);
    GeoAttribute* orient = orientName.empty() ? nullptr : numericPointAttribute(builder, orientName, eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion);
    GeoAttribute* primNum = primNumName.empty() ? nullptr : numericPointAttribute(builder, primNumName, eGeoStorageInt32, 1, eGeoTypeInfoNone);
    GeoAttribute* primUVW = primUVWName.empty() ? nullptr : numericPointAttribute(builder, primUVWName, eGeoStorageFloat32, 3, eGeoTypeInfoNone);
    GeoAttribute* tag = stringPointAttribute(builder, kGeoScatterAlignTagAttribute);

    std::vector<Transfer> transfers;
    std::vector<GroupTransfer> groups;
    if (const GeoDetail* source = surface.detail()) {
        const std::pair<GeoAttribClassEnum, const std::string*> patterns[] = {
            { eGeoAttribClassVertex, &p.surfaceVertexAttributes },
            { eGeoAttribClassPoint, &p.surfacePointAttributes },
            { eGeoAttribClassPrimitive, &p.surfacePrimitiveAttributes },
            { eGeoAttribClassDetail, &p.surfaceDetailAttributes },
        };
        for (const auto& [cls, pattern] : patterns) {
            if (pattern->empty()) {
                continue;
            }
            for (std::size_t i = 0, n = source->attributeCount(cls); i < n; ++i) {
                const GeoAttribute& a = source->attribute(cls, i);
                const std::string& name = a.desc().name;
                if (taken.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                    continue;
                }
                taken.insert(name);
                transfers.push_back({ &a, cls, &builder.addAttribute(eGeoAttribClassPoint, a.desc()) });
            }
        }
        if (p.matchGroups) {
            std::set<std::string> takenGroups;
            for (const std::string& name : builder.detail().groupNames(eGeoAttribClassPoint)) {
                takenGroups.insert(name);
            }
            for (const auto& [cls, pattern] : patterns) {
                if (pattern->empty() || (cls == eGeoAttribClassDetail)) {
                    continue;
                }
                for (const std::string& name : source->groupNames(cls)) {
                    const GeoElementGroup* group = source->findGroup(cls, name);
                    if (!group || takenGroups.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                        continue;
                    }
                    takenGroups.insert(name);
                    groups.push_back({ group, cls, &builder.addGroup(eGeoAttribClassPoint, name) });
                }
            }
        }
    }

    for (std::size_t i = 0; i < targets.size(); ++i) {
        const std::size_t point = (std::size_t)targets[i];
        if (radius) {
            const double value = radii[i];
            geoWriteNumeric(*radius, point, std::span<const double>(&value, 1));
        }
        if (orient) {
            const double q[4] = { orients[i].x, orients[i].y, orients[i].z, orients[i].w };
            geoWriteNumeric(*orient, point, std::span<const double>(q, 4));
        }
        tag->setString(point, p.tagName);
        const Location& at = locations[i];
        if (!at.valid) {
            continue;
        }
        if (primNum) {
            const double value = (double)at.primitiveIndex;
            geoWriteNumeric(*primNum, point, std::span<const double>(&value, 1));
        }
        if (primUVW) {
            const double uvw[3] = { at.uv[0], at.uv[1], 0. };
            geoWriteNumeric(*primUVW, point, std::span<const double>(uvw, 3));
        }
        const std::span<const GeoOffset> vertexSpan(at.vertices.data(), 3);
        const std::span<const GeoOffset> pointSpan(at.points.data(), 3);
        const std::span<const double> weightSpan(at.weights.data(), 3);
        for (const Transfer& transfer : transfers) {
            switch (transfer.from) {
            case eGeoAttribClassVertex:
                geoBlendElement(*transfer.destination, point, *transfer.source, vertexSpan, weightSpan);
                break;
            case eGeoAttribClassPoint:
                geoBlendElement(*transfer.destination, point, *transfer.source, pointSpan, weightSpan);
                break;
            case eGeoAttribClassPrimitive:
                geoCopyElement(*transfer.destination, point, *transfer.source, (std::size_t)at.primitive);
                break;
            default:
                geoCopyElement(*transfer.destination, point, *transfer.source, 0);
                break;
            }
        }
        for (const GroupTransfer& group : groups) {
            bool member = false;
            if (group.from == eGeoAttribClassPrimitive) {
                member = group.source->contains(at.primitive);
            } else {
                double share = 0.;
                for (std::size_t c = 0; c < 3; ++c) {
                    if (group.source->contains((group.from == eGeoAttribClassVertex) ? at.vertices[c] : at.points[c])) {
                        share += at.weights[c];
                    }
                }
                member = share >= 0.5;
            }
            if (member) {
                group.destination->add((GeoOffset)point);
            }
        }
    }
}

std::string
missingAttributeMessage(const std::string& name,
                        const char* where)
{
    return std::string("GeoScatterAlign: no numeric attribute \"") + name + "\" on the " + where + ".";
}

// One point being scattered.
struct Candidate {
    Vec3 p;
    double radius = 0.;
    std::int64_t id = 0;
    Location location;
};

// Pushes overlapping points apart by half their overlap, pushes them out of repelling constraint
// points and pulls them toward attracting ones, then puts them back on the surface.
bool
relax(std::vector<Candidate>& points,
      const Surface& surface,
      const ConstraintSet* avoid,
      const GeoScatterAlignParams& p,
      const std::function<bool()>& aborted)
{
    double maxRadius = 0.;
    for (const Candidate& c : points) {
        maxRadius = std::max(maxRadius, c.radius);
    }
    if ((maxRadius <= 0.) || points.empty()) {
        return true;
    }
    std::vector<Vec3> moves(points.size());
    std::vector<GeoIndex> near;
    for (int iteration = 0; iteration < p.relaxIterations; ++iteration) {
        if (aborted && aborted()) {
            return false;
        }
        HashGrid grid(2. * maxRadius);
        for (std::size_t i = 0; i < points.size(); ++i) {
            grid.insert(points[i].p, i);
        }
        for (std::size_t i = 0; i < points.size(); ++i) {
            Vec3 move { 0., 0., 0. };
            const Candidate& a = points[i];
            grid.forNear(a.p, [&](std::size_t j) {
                if (j == i) {
                    return;
                }
                const Candidate& b = points[j];
                const Vec3 d = sub(a.p, b.p);
                const double distance = length(d);
                const double overlap = a.radius + b.radius - distance;
                if (overlap <= 0.) {
                    return;
                }
                Vec3 direction;
                if (distance > kEpsilon) {
                    direction = scale(d, 1. / distance);
                } else {
                    // Coincident points part along a direction fixed by the pair, opposite for each.
                    std::mt19937_64 rng = pointStream(p.globalSeed, std::min(a.id, b.id) * 1000003 + std::max(a.id, b.id), kStreamJitter);
                    const Vec3 r { unitRandom(rng) - 0.5, unitRandom(rng) - 0.5, unitRandom(rng) - 0.5 };
                    direction = scale(normalized(r, { 1., 0., 0. }), (a.id < b.id) ? 1. : -1.);
                }
                move = add(move, scale(direction, 0.5 * overlap));
            });
            if (avoid) {
                avoid->near(a.p, a.radius + 2. * avoid->reach(), near);
                for (GeoIndex k : near) {
                    const double rc = avoid->radius(k);
                    const Vec3 d = sub(a.p, avoid->position(k));
                    const double distance = length(d);
                    if (distance <= kEpsilon) {
                        continue;
                    }
                    const Vec3 direction = scale(d, 1. / distance);
                    if (rc > 0.) {
                        const double overlap = a.radius + rc - distance;
                        if (overlap > 0.) {
                            move = add(move, scale(direction, overlap));
                        }
                    } else if (rc < 0.) {
                        if ((distance < a.radius + 2. * -rc) && (distance > a.radius)) {
                            move = sub(move, scale(direction, kAttraction * (distance - a.radius)));
                        }
                    }
                }
            }
            moves[i] = move;
        }
        for (std::size_t i = 0; i < points.size(); ++i) {
            const Vec3 moved = add(points[i].p, moves[i]);
            Location at;
            if (surface.locate(moved, std::numeric_limits<double>::infinity(), &at)) {
                points[i].p = at.position;
            }
        }
    }

    return true;
}

// Keeps, in order, each point that overlaps no point kept before it, nor a repelling constraint
// point, by more than Overlap Tolerance of the two radii.
void
removeOverlapping(std::vector<Candidate>& points,
                  const ConstraintSet* avoid,
                  const GeoScatterAlignParams& p)
{
    double maxRadius = 0.;
    for (const Candidate& c : points) {
        maxRadius = std::max(maxRadius, c.radius);
    }
    const double keepFraction = 1. - std::clamp(p.overlapTolerance, 0., 1.);
    std::vector<Candidate> kept;
    HashGrid grid(std::max(2. * maxRadius, kEpsilon));
    std::vector<GeoIndex> near;
    for (const Candidate& c : points) {
        bool clear = true;
        if (maxRadius > 0.) {
            grid.forNear(c.p, [&](std::size_t j) {
                const Candidate& other = kept[j];
                if (length(sub(c.p, other.p)) < (c.radius + other.radius) * keepFraction) {
                    clear = false;
                }
            });
        }
        if (clear && avoid) {
            avoid->near(c.p, c.radius + avoid->reach(), near);
            for (GeoIndex k : near) {
                const double rc = avoid->radius(k);
                if ((rc > 0.) && (length(sub(c.p, avoid->position(k))) < (c.radius + rc) * keepFraction)) {
                    clear = false;
                    break;
                }
            }
        }
        if (clear) {
            grid.insert(c.p, kept.size());
            kept.push_back(c);
        }
    }
    points.swap(kept);
}

bool
scatterOnSurface(const GeoDetail* surfaceDetail,
                 const GeoDetail* constraints,
                 const GeoScatterAlignParams& p,
                 GeoDetail* output,
                 std::string* error,
                 std::string* warning,
                 const std::function<bool()>& aborted)
{
    const bool around = p.mode == eGeoScatterAlignModeScatterAroundPoints;
    if (!surfaceDetail) {
        setError(error, "GeoScatterAlign needs a surface on its Scatter Surface input to scatter on.");

        return false;
    }
    if (around && !constraints) {
        setError(error, "GeoScatterAlign needs points on its Constraint Points input to scatter around.");

        return false;
    }
    if (p.avoidConstraintPoints && !constraints) {
        setError(error, "GeoScatterAlign needs points on its Constraint Points input to avoid.");

        return false;
    }
    Surface surface;
    if (!surface.init(surfaceDetail, p.group, error)) {
        return false;
    }
    if (!surface.hasPolygons()) {
        setError(error, "GeoScatterAlign: the Scatter Surface has no polygons to scatter on.");

        return false;
    }
    const bool bySize = p.pointCountMethod == eGeoScatterAlignCountBySize;
    const bool bySpacing = p.pointCountMethod == eGeoScatterAlignCountBySpacing;
    const bool coverageAttribute = bySize && (p.coverageScaleMode == eGeoScatterAlignScaleModeByAttribute);
    const bool spacingAttribute = bySpacing && (p.spacingScaleMode == eGeoScatterAlignScaleModeByAttribute);
    std::vector<std::string> required = orientationAttributes(p);
    if (coverageAttribute) {
        required.push_back(p.coverageAttribute);
    }
    if (spacingAttribute) {
        required.push_back(p.spacingAttribute);
    }
    for (const std::string& name : required) {
        if (!hasNumeric(*surfaceDetail, name)) {
            setError(error, missingAttributeMessage(name, "Scatter Surface"));

            return false;
        }
    }

    ConstraintSet aroundSet;
    ConstraintSet avoidSet;
    if (around && !aroundSet.init(*constraints, p.scatterAroundGroup, p.scatterRadiusScale, error)) {
        return false;
    }
    if (p.avoidConstraintPoints && !avoidSet.init(*constraints, p.constraintPointGroup, p.radiusScale, error)) {
        return false;
    }
    const ConstraintSet* avoid = p.avoidConstraintPoints ? &avoidSet : nullptr;

    GeoScatterParams core;
    core.group = p.group;
    core.generate = eGeoScatterGenerateByDensity;
    core.forceTotalCount = false;
    core.globalSeed = p.globalSeed;
    core.randomizePointOrder = false;
    core.relaxPoints = false;
    core.useMaxPointLimit = p.useEmergencyLimit;
    core.maxPointLimit = p.emergencyLimit;
    core.useOutputRadiusAttribute = true;
    core.outputRadiusAttribute = kScratchRadius;
    core.useOutputIDAttribute = true;
    core.outputIDAttribute = kScratchId;
    double maxCoverage = 0.;
    double minSpacing = 0.;
    switch (p.pointCountMethod) {
    case eGeoScatterAlignCountNumberOfPoints:
        core.forceTotalCount = true;
        core.totalCount = std::max(0, p.totalPoints);
        break;
    case eGeoScatterAlignCountByDensity:
        core.densityScale = std::max(0., p.densityScale);
        core.useDensityAttribute = p.useDensityAttribute;
        core.densityAttribute = p.densityAttribute;
        break;
    case eGeoScatterAlignCountBySpacing: {
        double lo = 1.;
        double hi = 1.;
        if (spacingAttribute) {
            attributeRange(*surfaceDetail, p.spacingAttribute, &lo, &hi);
        }
        minSpacing = std::min(spacingAt(p, lo), spacingAt(p, hi));
        if (!(minSpacing > 0.)) {
            setError(error, "GeoScatterAlign: the spacing reaches 0 on the surface; raise Spacing or turn on Use Minimum Spacing.");

            return false;
        }
        core.densityScale = kSpacingDensity / (minSpacing * minSpacing);
        break;
    }
    default: {
        double lo = 1.;
        double hi = 1.;
        if (coverageAttribute) {
            attributeRange(*surfaceDetail, p.coverageAttribute, &lo, &hi);
        }
        maxCoverage = std::max(0., p.coverage * std::max(lo, hi));
        const double a = std::min(p.minRadius, p.maxRadius) * p.uniformScale;
        const double b = std::max(p.minRadius, p.maxRadius) * p.uniformScale;
        const double meanSquare = (a * a + a * b + b * b) / 3.;
        if (!(meanSquare > 0.)) {
            setError(error, "GeoScatterAlign: Min Radius and Max Radius must not both be 0.");

            return false;
        }
        core.densityScale = maxCoverage / (kPi * meanSquare);
        break;
    }
    }

    GeoDetailBuilder scratch;
    if (!scatterGeometry(*surfaceDetail, core, nullptr, scratch, error, warning, aborted)) {
        return false;
    }
    if (warning) {
        const std::string coreName = "Max Point Limit";
        for (std::size_t at = warning->find(coreName); at != std::string::npos; at = warning->find(coreName, at)) {
            warning->replace(at, coreName.size(), "Emergency Limit");
        }
    }
    const GeoDetail raw = scratch.finish();
    const GeoAttribute* rawRadius = raw.findAttribute(eGeoAttribClassPoint, kScratchRadius);
    const GeoAttribute* rawId = raw.findAttribute(eGeoAttribClassPoint, kScratchId);

    std::vector<Candidate> points;
    points.reserve((std::size_t)raw.pointCount());
    const GeoIndexMap& map = raw.pointMap();
    double value = 0.;
    std::size_t offSurface = 0;
    for (GeoIndex i = 0; i < map.size(); ++i) {
        const GeoOffset o = map.offsetFromIndex(i);
        Candidate c;
        c.p = raw.pointPosition(o);
        c.id = i;
        if (rawId) {
            geoReadNumeric(*rawId, (std::size_t)o, std::span<double>(&value, 1));
            c.id = (std::int64_t)value;
        }
        const double tolerance = 1e-6 * (1. + std::max({ std::abs(c.p[0]), std::abs(c.p[1]), std::abs(c.p[2]) }));
        if (!surface.locate(c.p, tolerance, &c.location)) {
            ++offSurface;
            continue;
        }
        std::array<double, 1> local { 1. };
        switch (p.pointCountMethod) {
        case eGeoScatterAlignCountBySize: {
            if (coverageAttribute) {
                readAt(*surfaceDetail, p.coverageAttribute, c.location, local);
            }
            const double coverage = std::max(0., p.coverage * local[0]);
            std::mt19937_64 rng = pointStream(p.globalSeed, c.id, kStreamThin);
            if ((maxCoverage <= 0.) || (unitRandom(rng) >= coverage / maxCoverage)) {
                continue;
            }
            c.radius = sizeRadius(p, c.id);
            break;
        }
        case eGeoScatterAlignCountBySpacing: {
            if (spacingAttribute) {
                readAt(*surfaceDetail, p.spacingAttribute, c.location, local);
            }
            const double s = spacingAt(p, local[0]);
            std::mt19937_64 rng = pointStream(p.globalSeed, c.id, kStreamThin);
            if (!(s > 0.) || (unitRandom(rng) >= (minSpacing * minSpacing) / (s * s))) {
                continue;
            }
            c.radius = 0.5 * s;
            break;
        }
        default:
            if (rawRadius) {
                geoReadNumeric(*rawRadius, (std::size_t)o, std::span<double>(&value, 1));
                c.radius = value;
            } else {
                c.radius = kDensityRadius / std::sqrt(std::max(p.densityScale, kEpsilon));
            }
            break;
        }
        points.push_back(c);
    }
    if (aborted && aborted()) {
        setError(error, kAbortedMessage);

        return false;
    }
    if (warning && (offSurface > 0)) {
        if (!warning->empty()) {
            *warning += "\n";
        }
        *warning += "GeoScatterAlign: " + std::to_string(offSurface) + " scattered points on curves or volumes were dropped; only polygons are scattered on.";
    }

    if (p.addScatterNoise && (p.elementSize > 0.)) {
        const Vec3 offsets[3] = { { 0., 0., 0. }, { 17.31, -5.71, 3.93 }, { -11.27, 23.51, 7.79 } };
        const double shift = (double)p.globalSeed * 13.37;
        for (Candidate& c : points) {
            Vec3 d;
            for (int k = 0; k < 3; ++k) {
                const Vec3& o = offsets[k];
                const Vec3 q { c.p[0] / p.elementSize + o[0] + shift, c.p[1] / p.elementSize + o[1], c.p[2] / p.elementSize + o[2] };
                d[(std::size_t)k] = p.amplitude * 2. * (geoMaskPerlinNoise(q, p.roughness) - 0.5);
            }
            Location at;
            if (surface.locate(add(c.p, d), std::numeric_limits<double>::infinity(), &at)) {
                c.p = at.position;
            }
        }
    }

    std::vector<GeoIndex> scratchIndices;
    auto keepAround = [&]() {
        if (!around) {
            return;
        }
        points.erase(std::remove_if(points.begin(), points.end(), [&](const Candidate& c) {
                         return !aroundSet.covers(c.p, scratchIndices);
                     }),
                     points.end());
    };
    keepAround();
    if (!relax(points, surface, avoid, p, aborted)) {
        setError(error, kAbortedMessage);

        return false;
    }
    keepAround();
    if (p.removeOverlapping) {
        removeOverlapping(points, avoid, p);
    }

    std::vector<double> radii;
    std::vector<Quat> orients;
    std::vector<Location> locations;
    radii.reserve(points.size());
    orients.reserve(points.size());
    locations.reserve(points.size());
    for (Candidate& c : points) {
        Location at;
        if (!surface.locate(c.p, std::numeric_limits<double>::infinity(), &at)) {
            at = c.location;
        }
        const AttributeReader read = [&](const std::string& name,
                                         std::span<double> out) {
            return readAt(*surfaceDetail, name, at, out);
        };
        radii.push_back(c.radius);
        orients.push_back(orientPoint(p, surface.normal(at), read, c.id));
        locations.push_back(at);
    }

    GeoDetailBuilder builder;
    if (!points.empty()) {
        const GeoOffset first = builder.appendPoints((GeoIndex)points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            builder.setPointPosition(first + (GeoOffset)i, points[i].p[0], points[i].p[1], points[i].p[2]);
        }
    }
    std::vector<GeoOffset> targets(points.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        targets[i] = (GeoOffset)i;
    }
    writePoints(builder, targets, radii, orients, locations, surface, p);
    *output = builder.finish();

    return true;
}

bool
addToExisting(const GeoDetail* surfaceInput,
              const GeoDetail* constraints,
              const GeoScatterAlignParams& p,
              GeoDetail* output,
              std::string* error)
{
    const GeoDetail* cloud = constraints ? constraints : surfaceInput;
    const GeoDetail* surfaceDetail = constraints ? surfaceInput : nullptr;
    if (!cloud) {
        setError(error, "GeoScatterAlign needs a point cloud on its Constraint Points or Scatter Surface input.");

        return false;
    }
    Surface surface;
    if (!surface.init(surfaceDetail, p.group, error)) {
        return false;
    }
    std::vector<std::string> required = orientationAttributes(p);
    if ((p.pointCountMethod == eGeoScatterAlignCountBySpacing) && (p.spacingScaleMode == eGeoScatterAlignScaleModeByAttribute)) {
        required.push_back(p.spacingAttribute);
    }
    if ((p.pointCountMethod == eGeoScatterAlignCountByDensity) && p.useDensityAttribute) {
        required.push_back(p.densityAttribute);
    }
    for (const std::string& name : required) {
        if (!hasNumeric(*cloud, name) && !(surfaceDetail && hasNumeric(*surfaceDetail, name))) {
            setError(error, missingAttributeMessage(name, "points or the Scatter Surface"));

            return false;
        }
    }
    GeoElementMask mask;
    if (!geoSelectGroupAs(*cloud, p.pointGroup, eGeoSelectionClassPoints, &mask, error)) {
        return false;
    }
    const std::vector<GeoOffset> targets = geoMaskedOffsets(mask);

    std::vector<double> radii;
    std::vector<Quat> orients;
    std::vector<Location> locations;
    radii.reserve(targets.size());
    orients.reserve(targets.size());
    locations.reserve(targets.size());
    for (GeoOffset t : targets) {
        const std::int64_t id = cloud->pointMap().indexFromOffset(t);
        const Vec3 position = cloud->pointPosition(t);
        Location at;
        surface.locate(position, std::numeric_limits<double>::infinity(), &at);
        const AttributeReader read = [&](const std::string& name,
                                         std::span<double> out) {
            return readPoint(*cloud, name, t, out) || (at.valid && readAt(*surfaceDetail, name, at, out));
        };
        std::array<double, 3> n { 0., 0., 0. };
        Vec3 normal { 0., 1., 0. };
        if (readPoint(*cloud, "N", t, n) && (length(n) > kEpsilon)) {
            normal = normalized(n, normal);
        } else if (at.valid) {
            normal = surface.normal(at);
        }

        double radius = 1.;
        switch (p.pointCountMethod) {
        case eGeoScatterAlignCountBySize:
            radius = sizeRadius(p, id);
            break;
        case eGeoScatterAlignCountBySpacing:
            radius = 0.5 * spacingAt(p, scalarOr(read, p.spacingAttribute, 1.)) * scalarOr(read, "pscale", 1.);
            break;
        case eGeoScatterAlignCountByDensity: {
            const double density = p.densityScale * (p.useDensityAttribute ? scalarOr(read, p.densityAttribute, 1.) : 1.);
            radius = (density > 0.) ? kDensityRadius / std::sqrt(density) : 0.;
            break;
        }
        default:
            radius = scalarOr(read, p.radiusAttribute, 1.);
            break;
        }
        radii.push_back(radius);
        orients.push_back(orientPoint(p, normal, read, id));
        locations.push_back(at);
    }

    GeoDetailBuilder builder(*cloud);
    writePoints(builder, targets, radii, orients, locations, surface, p);
    *output = builder.finish();

    return true;
}
} // anonymous namespace

bool
scatterAlignGeometry(const GeoDetail* surface,
                     const GeoDetail* constraints,
                     const GeoScatterAlignParams& params,
                     GeoDetail* output,
                     std::string* errorMessage,
                     std::string* warning,
                     const std::function<bool()>& aborted)
{
    if (warning) {
        warning->clear();
    }
    if (params.mode == eGeoScatterAlignModeAddAttributes) {
        return addToExisting(surface, constraints, params, output, errorMessage);
    }

    return scatterOnSurface(surface, constraints, params, output, errorMessage, warning, aborted);
}

GeoScatterAlign::GeoScatterAlign(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoScatterAlign::~GeoScatterAlign()
{
}

const NodeSpec*
GeoScatterAlign::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoScatterAlign::initializeKnobs()
{
    using namespace GeoAttribOps;

    const int intMin = std::numeric_limits<int>::min();
    const int intMax = std::numeric_limits<int>::max();
    auto vector3 = [this](const KnobPagePtr& page,
                          const QString& label,
                          const char* name,
                          const QString& toolTip,
                          const std::array<double, 3>& value) {
        KnobDoublePtr knob = geoOpsAddDoubleKnob(this, page, label, name, toolTip, 3, 0., -1., 1.);
        for (int d = 0; d < 3; ++d) {
            knob->setDefaultValue(value[(std::size_t)d], d);
        }

        return knob;
    };
    const std::vector<ChoiceOption> scaleModes = {
        ChoiceOption("none", tr("None").toStdString(), tr("The value is the same everywhere.").toStdString()),
        ChoiceOption("byAttribute", tr("Scale by Attribute").toStdString(), tr("The value is multiplied by the named surface attribute.").toStdString()),
    };
    const std::vector<ChoiceOption> axes = {
        ChoiceOption("x", tr("X").toStdString(), ""),
        ChoiceOption("y", tr("Y").toStdString(), ""),
        ChoiceOption("z", tr("Z").toStdString(), ""),
        ChoiceOption("custom", tr("Custom").toStdString(), ""),
    };

    KnobPagePtr scatter = createKnob<KnobPage>(tr("Scatter").toStdString());
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("surface", tr("Scatter Points on Geometry Surface").toStdString(),
                                 tr("New points over the polygons of the Scatter Surface.").toStdString()));
    modes.push_back(ChoiceOption("existing", tr("Add Attributes to Existing Point Cloud").toStdString(),
                                 tr("No new points: the points of Constraint Points, or of Scatter Surface when Constraint Points is not "
                                    "connected, get the instancing attributes. A surface on Scatter Surface supplies normals and attributes.")
                                     .toStdString()));
    modes.push_back(ChoiceOption("around", tr("Scatter Points Around Constraint Points").toStdString(),
                                 tr("New points over the Scatter Surface, kept within Scatter Radius Scale times the pscale of the "
                                    "constraint points.")
                                     .toStdString()));
    _mode = geoOpsAddChoiceKnob(this, scatter, tr("Mode"), kGeoScatterAlignParamMode,
                                tr("Whether to scatter new points over the surface, around the constraint points, or only add "
                                   "attributes to existing points."),
                                modes, (int)eGeoScatterAlignModeScatterOnSurface);
    _group.declare(this, scatter, kGeoScatterAlignParamGroup, nullptr, { { eGeoSelectionClassPrimitives }, eGeoSelectionClassPrimitives },
                   tr("The surface primitives to scatter on and read normals and attributes from."));
    _pointGroup = geoOpsAddStringKnob(this, scatter, tr("Point Group"), kGeoScatterAlignParamPointGroup,
                                      tr("In Add Attributes to Existing Point Cloud, the points that get attributes. Blank is every point; "
                                         "@tag=name selects by tag."),
                                      "");
    _tagName = geoOpsAddStringKnob(this, scatter, tr("Tag Name"), kGeoScatterAlignParamTagName,
                                   tr("The value of the string point attribute tag on every point. $OS is the name of this node. The tag "
                                      "attribute is always written, empty when this is."),
                                   "$OS");
    _globalSeed = geoOpsAddIntKnob(this, scatter, tr("Global Seed"), kGeoScatterAlignParamGlobalSeed,
                                   tr("The seed of every random choice. The same seed always gives the same points."), 0, intMin, intMax, 100);
    _scatterAroundGroup = geoOpsAddStringKnob(this, scatter, tr("Scatter Around Group"), kGeoScatterAlignParamScatterAroundGroup,
                                              tr("In Scatter Points Around Constraint Points, the constraint points to scatter around. Blank "
                                                 "is every point; @tag=name selects by tag."),
                                              "");
    _scatterRadiusScale = geoOpsAddDoubleKnob(this, scatter, tr("Scatter Radius Scale"), kGeoScatterAlignParamScatterRadiusScale,
                                              tr("Multiplies the pscale of each constraint point (1 without one) to give the distance around "
                                                 "it that points are scattered within."),
                                              1, 2., 0., 10.);
    _coverage = geoOpsAddDoubleKnob(this, scatter, tr("Coverage"), kGeoScatterAlignParamCoverage,
                                    tr("With By Size, the fraction of the surface the discs of the points' radii try to cover."), 1, 0.5, 0., 1.);
    _coverageScaleMode = geoOpsAddChoiceKnob(this, scatter, tr("Coverage Scale Mode"), kGeoScatterAlignParamCoverageScaleMode,
                                             tr("Whether a surface attribute scales Coverage."), scaleModes, (int)eGeoScatterAlignScaleModeNone);
    _coverageAttribute = geoOpsAddStringKnob(this, scatter, tr("Coverage Attribute"), kGeoScatterAlignParamCoverageAttribute,
                                             tr("The numeric surface attribute that scales Coverage."), "coverage");

    std::vector<ChoiceOption> methods;
    methods.push_back(ChoiceOption("bySize", tr("By Size").toStdString(),
                                   tr("Each point gets a random radius between Min Radius and Max Radius, and there are as many as "
                                      "Coverage asks for.")
                                       .toStdString()));
    methods.push_back(ChoiceOption("byDensity", tr("By Density").toStdString(),
                                   tr("Density Scale points per unit area, scaled by Density Attribute.").toStdString()));
    methods.push_back(ChoiceOption("bySpacing", tr("By Point Spacing").toStdString(),
                                   tr("As many points as fit Spacing apart; each radius is half its spacing.").toStdString()));
    methods.push_back(ChoiceOption("numberOfPoints", tr("Number of Points").toStdString(), tr("Total Points points.").toStdString()));
    _pointCountMethod = geoOpsAddChoiceKnob(this, scatter, tr("Point Count Method"), kGeoScatterAlignParamPointCountMethod,
                                            tr("How the number of points and their radii are decided."), methods, (int)eGeoScatterAlignCountBySize);
    _totalPoints = geoOpsAddIntKnob(this, scatter, tr("Total Points"), kGeoScatterAlignParamTotalPoints,
                                    tr("With Number of Points, how many points to scatter before relaxing and removing overlaps."), 1000, 0,
                                    intMax, 10000);
    _minRadius = geoOpsAddDoubleKnob(this, scatter, tr("Min Radius"), kGeoScatterAlignParamMinRadius,
                                     tr("With By Size, the radius of the smallest object that will be copied onto the points."), 1, 0.1, 0., 1.);
    _maxRadius = geoOpsAddDoubleKnob(this, scatter, tr("Max Radius"), kGeoScatterAlignParamMaxRadius,
                                     tr("With By Size, the radius of the largest object that will be copied onto the points."), 1, 0.2, 0., 1.);
    _uniformScale = geoOpsAddDoubleKnob(this, scatter, tr("Uniform Scale"), kGeoScatterAlignParamUniformScale,
                                        tr("With By Size, multiplies every radius."), 1, 1., 0., 10.);
    _densityScale = geoOpsAddDoubleKnob(this, scatter, tr("Density Scale"), kGeoScatterAlignParamDensityScale,
                                        tr("With By Density, the points per unit area."), 1, 10., 0., 100.);
    _useDensityAttribute = geoOpsAddBoolKnob(this, scatter, tr("Use Density Attribute"), kGeoScatterAlignParamUseDensityAttribute,
                                             tr("Scale the density by Density Attribute."), false);
    _densityAttribute = geoOpsAddStringKnob(this, scatter, tr("Density Attribute"), kGeoScatterAlignParamDensityAttribute,
                                            tr("The numeric surface attribute that scales the density."), "density");
    _spacing = geoOpsAddDoubleKnob(this, scatter, tr("Spacing"), kGeoScatterAlignParamSpacing,
                                   tr("With By Point Spacing, the distance kept between points once relaxed."), 1, 0.1, 0., 1.);
    _spacingScaleMode = geoOpsAddChoiceKnob(this, scatter, tr("Spacing Scale Mode"), kGeoScatterAlignParamSpacingScaleMode,
                                            tr("Whether a surface attribute scales Spacing."), scaleModes, (int)eGeoScatterAlignScaleModeNone);
    _spacingAttribute = geoOpsAddStringKnob(this, scatter, tr("Spacing Attribute"), kGeoScatterAlignParamSpacingAttribute,
                                            tr("The numeric surface attribute that scales Spacing."), "spacing");
    _useMinimumSpacing = geoOpsAddBoolKnob(this, scatter, tr("Use Minimum Spacing"), kGeoScatterAlignParamUseMinimumSpacing,
                                           tr("Never space points closer than Minimum Spacing, which guards against a spacing attribute "
                                              "near 0 asking for a huge number of points."),
                                           true);
    _minimumSpacing = geoOpsAddDoubleKnob(this, scatter, tr("Minimum Spacing"), kGeoScatterAlignParamMinimumSpacing,
                                          tr("The smallest spacing allowed."), 1, 0.01, 0., 0.1);

    KnobPagePtr orientation = createKnob<KnobPage>(tr("Orientation").toStdString());
    _normalDirection = geoOpsAddChoiceKnob(this, orientation, tr("Normal Direction"), kGeoScatterAlignParamNormalDirection,
                                           tr("The axis of the copied object that is turned onto the surface normal."), axes,
                                           (int)eGeoScatterAlignAxisY);
    _customNormalVector = vector3(orientation, tr("Custom Normal Vector"), kGeoScatterAlignParamCustomNormalVector,
                                  tr("The object axis turned onto the normal, with Normal Direction on Custom."), { 0., 1., 0. });
    _forwardDirection = geoOpsAddChoiceKnob(this, orientation, tr("Forward Direction"), kGeoScatterAlignParamForwardDirection,
                                            tr("The axis of the copied object that is turned toward Target Forward Vector."), axes,
                                            (int)eGeoScatterAlignAxisZ);
    _customForwardDirection = vector3(orientation, tr("Custom Forward Direction"), kGeoScatterAlignParamCustomForwardDirection,
                                      tr("The forward object axis, with Forward Direction on Custom."), { 0., 0., 1. });
    std::vector<ChoiceOption> targets;
    targets.push_back(ChoiceOption("none", tr("No Target").toStdString(), tr("The object turns by the shortest rotation onto the normal.").toStdString()));
    targets.push_back(ChoiceOption("x", tr("X").toStdString(), ""));
    targets.push_back(ChoiceOption("y", tr("Y").toStdString(), ""));
    targets.push_back(ChoiceOption("z", tr("Z").toStdString(), ""));
    targets.push_back(ChoiceOption("custom", tr("Custom").toStdString(), ""));
    targets.push_back(ChoiceOption("attribute", tr("Attribute").toStdString(), ""));
    _targetForwardVector = geoOpsAddChoiceKnob(this, orientation, tr("Target Forward Vector"), kGeoScatterAlignParamTargetForwardVector,
                                               tr("The direction the forward axis points toward, as far as the normal allows."), targets,
                                               (int)eGeoScatterAlignTargetNone);
    _customForwardVector = vector3(orientation, tr("Custom Forward Vector"), kGeoScatterAlignParamCustomForwardVector,
                                   tr("The forward target, with Target Forward Vector on Custom."), { 0., 0., 1. });
    _targetForwardAttribute = geoOpsAddStringKnob(this, orientation, tr("Target Forward Attribute"), kGeoScatterAlignParamTargetForwardAttribute,
                                                  tr("The vector attribute giving the forward target, with Target Forward Vector on "
                                                     "Attribute."),
                                                  "up");
    _blendNormals = geoOpsAddBoolKnob(this, orientation, tr("Blend Normals"), kGeoScatterAlignParamBlendNormals,
                                      tr("Bend the surface normal toward Blend Normals With, so objects on a slope can stand more upright."), false);
    std::vector<ChoiceOption> blends(axes);
    blends.push_back(ChoiceOption("attribute", tr("Attribute").toStdString(), ""));
    _blendNormalsWith = geoOpsAddChoiceKnob(this, orientation, tr("Blend Normals With"), kGeoScatterAlignParamBlendNormalsWith,
                                            tr("The direction the normal is blended toward."), blends, (int)eGeoScatterAlignBlendY);
    _customTarget = vector3(orientation, tr("Custom Target"), kGeoScatterAlignParamCustomTarget,
                            tr("The blend direction, with Blend Normals With on Custom."), { 0., 1., 0. });
    _blendTargetAttribute = geoOpsAddStringKnob(this, orientation, tr("Blend Target Attribute"), kGeoScatterAlignParamBlendTargetAttribute,
                                                tr("The vector attribute giving the blend direction, with Blend Normals With on Attribute."),
                                                "blendtarget");
    _amount = geoOpsAddDoubleKnob(this, orientation, tr("Amount"), kGeoScatterAlignParamAmount,
                                  tr("How far the normal is blended: 0 keeps it, 1 replaces it with the target."), 1, 0.5, 0., 1.);
    _scaleBlendByAttribute = geoOpsAddBoolKnob(this, orientation, tr("Scale Blend By Attribute"), kGeoScatterAlignParamScaleBlendByAttribute,
                                               tr("Multiply Amount by Blend Attribute."), false);
    _blendAttribute = geoOpsAddStringKnob(this, orientation, tr("Blend Attribute"), kGeoScatterAlignParamBlendAttribute,
                                          tr("The numeric attribute that scales Amount."), "blend");
    _maxRandomConeAngle = geoOpsAddDoubleKnob(this, orientation, tr("Max Random Cone Angle"), kGeoScatterAlignParamMaxRandomConeAngle,
                                              tr("Tilts each normal by a random amount, up to this many degrees, spread evenly over the cone."),
                                              1, 0., 0., 90.);
    _scaleConeByAttribute = geoOpsAddBoolKnob(this, orientation, tr("Scale Cone By Attribute"), kGeoScatterAlignParamScaleConeByAttribute,
                                              tr("Multiply Max Random Cone Angle by Cone Angle Attribute."), false);
    _coneAngleAttribute = geoOpsAddStringKnob(this, orientation, tr("Cone Angle Attribute"), kGeoScatterAlignParamConeAngleAttribute,
                                              tr("The numeric attribute that scales the cone angle."), "coneangle");
    _minAngle = geoOpsAddDoubleKnob(this, orientation, tr("Min Angle"), kGeoScatterAlignParamMinAngle,
                                    tr("The smallest random rotation around the normal, in degrees."), 1, 0., 0., 360.);
    _maxAngle = geoOpsAddDoubleKnob(this, orientation, tr("Max Angle"), kGeoScatterAlignParamMaxAngle,
                                    tr("The largest random rotation around the normal, in degrees."), 1, 360., 0., 360.);
    _roundRotationAroundNormal = geoOpsAddBoolKnob(this, orientation, tr("Round Rotation Around Normal"),
                                                   kGeoScatterAlignParamRoundRotationAroundNormal,
                                                   tr("Round each random rotation to a multiple of Round To Multiple Of."), false);
    _roundToMultipleOf = geoOpsAddDoubleKnob(this, orientation, tr("Round To Multiple Of"), kGeoScatterAlignParamRoundToMultipleOf,
                                             tr("The step, in degrees, rotations round to."), 1, 90., 0., 180.);
    _offsetAngle = geoOpsAddDoubleKnob(this, orientation, tr("Offset Angle"), kGeoScatterAlignParamOffsetAngle,
                                       tr("Degrees added to every rotation around the normal, after rounding."), 1, 0., -180., 180.);
    _scaleOffsetAngleByAttribute = geoOpsAddBoolKnob(this, orientation, tr("Scale Offset Angle By Attribute"),
                                                     kGeoScatterAlignParamScaleOffsetAngleByAttribute,
                                                     tr("Multiply Offset Angle by Offset Angle Attribute."), false);
    _offsetAngleAttribute = geoOpsAddStringKnob(this, orientation, tr("Offset Angle Attribute"), kGeoScatterAlignParamOffsetAngleAttribute,
                                                tr("The numeric attribute that scales Offset Angle."), "offsetangle");
    _remapUsingDistributionRamp = geoOpsAddBoolKnob(this, orientation, tr("Remap Using Distribution Ramp"),
                                                    kGeoScatterAlignParamRemapUsingDistributionRamp,
                                                    tr("Shape how the random rotations spread between Min Angle and Max Angle with the ramp."), false);
    KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(this, tr("Rotation Distribution Ramp"), 1);
    ramp->setName(kGeoScatterAlignParamRotationDistributionRamp);
    ramp->setHintToolTip(tr("Maps an even random draw (across) to the fraction of the way from Min Angle to Max Angle (up). "
                            "The straight line keeps the rotations even; a curve bunches them where it is flat.")
                             .toStdString());
    ramp->setDimensionName(0, "rotation");
    geoMaskSetupRamp(ramp);
    orientation->addKnob(ramp);
    _rotationDistributionRamp = ramp;

    KnobPagePtr generation = createKnob<KnobPage>(tr("Point Generation").toStdString());
    _addScatterNoise = geoOpsAddBoolKnob(this, generation, tr("Add Scatter Noise"), kGeoScatterAlignParamAddScatterNoise,
                                         tr("Displace the points along the surface with noise before relaxing, for clumps and gaps."), false);
    _roughness = geoOpsAddDoubleKnob(this, generation, tr("Roughness"), kGeoScatterAlignParamRoughness,
                                     tr("How much each finer layer of the noise adds."), 1, 0.5, 0., 1.);
    _amplitude = geoOpsAddDoubleKnob(this, generation, tr("Amplitude"), kGeoScatterAlignParamAmplitude,
                                     tr("The largest displacement the noise gives."), 1, 0.5, 0., 2.);
    _elementSize = geoOpsAddDoubleKnob(this, generation, tr("Element Size"), kGeoScatterAlignParamElementSize,
                                       tr("The size of the noise's largest features."), 1, 1., 0., 10.);
    _relaxIterations = geoOpsAddIntKnob(this, generation, tr("Relax Iterations"), kGeoScatterAlignParamRelaxIterations,
                                        tr("How many times overlapping points are pushed apart. More even out the spacing but take longer."),
                                        10, 0, intMax, 100);
    _removeOverlapping = geoOpsAddBoolKnob(this, generation, tr("Remove Overlapping"), kGeoScatterAlignParamRemoveOverlapping,
                                           tr("After relaxing, delete points whose radii still overlap another point's."), false);
    _overlapTolerance = geoOpsAddDoubleKnob(this, generation, tr("Overlap Tolerance"), kGeoScatterAlignParamOverlapTolerance,
                                            tr("The overlap allowed before a point is removed, as a fraction of the two radii: 0 allows none."),
                                            1, 0.1, 0., 1.);
    _avoidConstraintPoints = geoOpsAddBoolKnob(this, generation, tr("Avoid Constraint Points"), kGeoScatterAlignParamAvoidConstraintPoints,
                                               tr("While relaxing, push points away from the constraint points in Constraint Point Group "
                                                  "with a positive pscale and pull them toward those with a negative one."),
                                               false);
    _constraintPointGroup = geoOpsAddStringKnob(this, generation, tr("Constraint Point Group"), kGeoScatterAlignParamConstraintPointGroup,
                                                tr("The constraint points to avoid or be drawn to. Blank is every point; @tag=name selects "
                                                   "by tag."),
                                                "");
    _radiusScale = geoOpsAddDoubleKnob(this, generation, tr("Radius Scale"), kGeoScatterAlignParamRadiusScale,
                                       tr("Multiplies the pscale of the avoided constraint points."), 1, 1., 0., 10.);
    _useEmergencyLimit = geoOpsAddBoolKnob(this, generation, tr("Use Emergency Limit"), kGeoScatterAlignParamUseEmergencyLimit,
                                           tr("Never make more than Emergency Limit points."), true);
    _emergencyLimit = geoOpsAddIntKnob(this, generation, tr("Emergency Limit"), kGeoScatterAlignParamEmergencyLimit,
                                       tr("The most candidate points scattered before thinning by size or spacing. Reaching it shows a warning."), 1000000, 0, intMax, 10000000);

    KnobPagePtr attributes = createKnob<KnobPage>(tr("Attributes").toStdString());
    _usePrimNumAttribute = geoOpsAddBoolKnob(this, attributes, tr("Use Prim Num Attribute"), kGeoScatterAlignParamUsePrimNumAttribute,
                                             tr("Write the number of the surface primitive under each point."), false);
    _primNumAttribute = geoOpsAddStringKnob(this, attributes, tr("Prim Num Attribute"), kGeoScatterAlignParamPrimNumAttribute,
                                            tr("The integer point attribute holding the primitive number."), "sourceprim");
    _usePrimUVWAttribute = geoOpsAddBoolKnob(this, attributes, tr("Use Prim UVW Attribute"), kGeoScatterAlignParamUsePrimUVWAttribute,
                                             tr("Write where on its primitive each point lies."), false);
    _primUVWAttribute = geoOpsAddStringKnob(this, attributes, tr("Prim UVW Attribute"), kGeoScatterAlignParamPrimUVWAttribute,
                                            tr("The point attribute holding the primitive's parametric u and v, and 0."), "sourceprimuv");
    _outputRadiusAttribute = geoOpsAddBoolKnob(this, attributes, tr("Output Radius Attribute"), kGeoScatterAlignParamOutputRadiusAttribute,
                                               tr("Write each point's radius."), true);
    _radiusAttribute = geoOpsAddStringKnob(this, attributes, tr("Radius Attribute"), kGeoScatterAlignParamRadiusAttribute,
                                           tr("The point attribute holding the radius; pscale scales copied objects."), "pscale");
    _outputOrientAttribute = geoOpsAddBoolKnob(this, attributes, tr("Output Orient Attribute"), kGeoScatterAlignParamOutputOrientAttribute,
                                               tr("Write each point's orientation."), true);
    _orientAttribute = geoOpsAddStringKnob(this, attributes, tr("Orient Attribute"), kGeoScatterAlignParamOrientAttribute,
                                           tr("The quaternion point attribute (x, y, z, w) holding the orientation; orient rotates copied "
                                              "objects."),
                                           "orient");
    _surfacePointAttributes = geoOpsAddStringKnob(this, attributes, tr("Surface Point Attributes"), kGeoScatterAlignParamSurfacePointAttributes,
                                                  tr("Surface point attributes interpolated onto the points. A space-separated list of names "
                                                     "and globs; a ^ in front removes what it matches."),
                                                  "*");
    _surfaceVertexAttributes = geoOpsAddStringKnob(this, attributes, tr("Surface Vertex Attributes"), kGeoScatterAlignParamSurfaceVertexAttributes,
                                                   tr("Surface vertex attributes interpolated onto the points. They win over point attributes "
                                                      "of the same name."),
                                                   "*");
    _surfacePrimitiveAttributes = geoOpsAddStringKnob(this, attributes, tr("Surface Primitive Attributes"),
                                                      kGeoScatterAlignParamSurfacePrimitiveAttributes,
                                                      tr("Attributes of the primitive under each point, copied onto it."), "");
    _surfaceDetailAttributes = geoOpsAddStringKnob(this, attributes, tr("Surface Detail Attributes"), kGeoScatterAlignParamSurfaceDetailAttributes,
                                                   tr("Detail attributes of the surface, copied onto every point."), "");
    _matchGroups = geoOpsAddBoolKnob(this, attributes, tr("Match Groups"), kGeoScatterAlignParamMatchGroups,
                                     tr("Copy the surface point, vertex and primitive groups the patterns above match onto the points "
                                        "over them."),
                                     false);

    updateEnabled();
} // GeoScatterAlign::initializeKnobs

void
GeoScatterAlign::updateEnabled()
{
    const KnobChoicePtr modeKnob = _mode.lock();
    const KnobChoicePtr methodKnob = _pointCountMethod.lock();
    if (!modeKnob || !methodKnob) {
        return;
    }
    const int mode = modeKnob->getValue();
    const int method = methodKnob->getValue();
    auto on = [](const KnobBoolWPtr& weak) {
        const KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    auto choice = [](const KnobChoiceWPtr& weak) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValue() : 0;
    };
    auto enable = [](const KnobIPtr& knob,
                     bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    const bool existing = mode == (int)eGeoScatterAlignModeAddAttributes;
    const bool around = mode == (int)eGeoScatterAlignModeScatterAroundPoints;
    const bool bySize = method == (int)eGeoScatterAlignCountBySize;
    const bool byDensity = method == (int)eGeoScatterAlignCountByDensity;
    const bool bySpacing = method == (int)eGeoScatterAlignCountBySpacing;
    enable(_pointGroup.lock(), existing);
    enable(_scatterAroundGroup.lock(), around);
    enable(_scatterRadiusScale.lock(), around);
    enable(_coverage.lock(), bySize && !existing);
    enable(_coverageScaleMode.lock(), bySize && !existing);
    enable(_coverageAttribute.lock(), bySize && !existing && (choice(_coverageScaleMode) == (int)eGeoScatterAlignScaleModeByAttribute));
    enable(_totalPoints.lock(), (method == (int)eGeoScatterAlignCountNumberOfPoints) && !existing);
    enable(_minRadius.lock(), bySize);
    enable(_maxRadius.lock(), bySize);
    enable(_uniformScale.lock(), bySize);
    enable(_densityScale.lock(), byDensity);
    enable(_useDensityAttribute.lock(), byDensity);
    enable(_densityAttribute.lock(), byDensity && on(_useDensityAttribute));
    enable(_spacing.lock(), bySpacing);
    enable(_spacingScaleMode.lock(), bySpacing);
    enable(_spacingAttribute.lock(), bySpacing && (choice(_spacingScaleMode) == (int)eGeoScatterAlignScaleModeByAttribute));
    enable(_useMinimumSpacing.lock(), bySpacing);
    enable(_minimumSpacing.lock(), bySpacing && on(_useMinimumSpacing));

    const int target = choice(_targetForwardVector);
    enable(_customNormalVector.lock(), choice(_normalDirection) == (int)eGeoScatterAlignAxisCustom);
    enable(_forwardDirection.lock(), target != (int)eGeoScatterAlignTargetNone);
    enable(_customForwardDirection.lock(), (target != (int)eGeoScatterAlignTargetNone) && (choice(_forwardDirection) == (int)eGeoScatterAlignAxisCustom));
    enable(_customForwardVector.lock(), target == (int)eGeoScatterAlignTargetCustom);
    enable(_targetForwardAttribute.lock(), target == (int)eGeoScatterAlignTargetAttribute);
    const bool blend = on(_blendNormals);
    const int blendWith = choice(_blendNormalsWith);
    enable(_blendNormalsWith.lock(), blend);
    enable(_customTarget.lock(), blend && (blendWith == (int)eGeoScatterAlignBlendCustom));
    enable(_blendTargetAttribute.lock(), blend && (blendWith == (int)eGeoScatterAlignBlendAttribute));
    enable(_amount.lock(), blend);
    enable(_scaleBlendByAttribute.lock(), blend);
    enable(_blendAttribute.lock(), blend && on(_scaleBlendByAttribute));
    enable(_coneAngleAttribute.lock(), on(_scaleConeByAttribute));
    enable(_roundToMultipleOf.lock(), on(_roundRotationAroundNormal));
    enable(_offsetAngleAttribute.lock(), on(_scaleOffsetAngleByAttribute));
    enable(_rotationDistributionRamp.lock(), on(_remapUsingDistributionRamp));

    const bool noise = on(_addScatterNoise) && !existing;
    enable(_addScatterNoise.lock(), !existing);
    enable(_roughness.lock(), noise);
    enable(_amplitude.lock(), noise);
    enable(_elementSize.lock(), noise);
    enable(_relaxIterations.lock(), !existing);
    enable(_removeOverlapping.lock(), !existing);
    enable(_overlapTolerance.lock(), !existing && on(_removeOverlapping));
    enable(_avoidConstraintPoints.lock(), !existing);
    enable(_constraintPointGroup.lock(), !existing && on(_avoidConstraintPoints));
    enable(_radiusScale.lock(), !existing && on(_avoidConstraintPoints));
    enable(_useEmergencyLimit.lock(), !existing);
    enable(_emergencyLimit.lock(), !existing && on(_useEmergencyLimit));

    enable(_primNumAttribute.lock(), on(_usePrimNumAttribute));
    enable(_primUVWAttribute.lock(), on(_usePrimUVWAttribute));
    enable(_radiusAttribute.lock(), on(_outputRadiusAttribute));
    enable(_orientAttribute.lock(), on(_outputOrientAttribute));
} // GeoScatterAlign::updateEnabled

void
GeoScatterAlign::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoScatterAlign::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    const KnobIPtr triggers[] = {
        _mode.lock(),
        _coverageScaleMode.lock(),
        _pointCountMethod.lock(),
        _useDensityAttribute.lock(),
        _spacingScaleMode.lock(),
        _useMinimumSpacing.lock(),
        _normalDirection.lock(),
        _forwardDirection.lock(),
        _targetForwardVector.lock(),
        _blendNormals.lock(),
        _blendNormalsWith.lock(),
        _scaleBlendByAttribute.lock(),
        _scaleConeByAttribute.lock(),
        _roundRotationAroundNormal.lock(),
        _scaleOffsetAngleByAttribute.lock(),
        _remapUsingDistributionRamp.lock(),
        _addScatterNoise.lock(),
        _removeOverlapping.lock(),
        _avoidConstraintPoints.lock(),
        _useEmergencyLimit.lock(),
        _usePrimNumAttribute.lock(),
        _usePrimUVWAttribute.lock(),
        _outputRadiusAttribute.lock(),
        _outputOrientAttribute.lock(),
    };
    for (const KnobIPtr& trigger : triggers) {
        if (trigger && (trigger.get() == k)) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoScatterAlignParams
GeoScatterAlign::readParams(double time,
                            ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    GeoScatterAlignParams p;
    auto text = [time, view](const KnobStringWPtr& weak,
                             const std::string& fallback) {
        const KnobStringPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto vector = [time, view](const KnobDoubleWPtr& weak,
                               const std::array<double, 3>& fallback) {
        std::array<double, 3> v = fallback;
        if (const KnobDoublePtr knob = weak.lock()) {
            for (int d = 0; d < 3; ++d) {
                v[(std::size_t)d] = knob->getValueAtTime(time, d, view);
            }
        }

        return v;
    };
    p.mode = (GeoScatterAlignModeEnum)valueAt(_mode, (int)p.mode, time, view);
    p.group = _group.pattern(time, view);
    p.pointGroup = text(_pointGroup, p.pointGroup);
    p.tagName = text(_tagName, p.tagName);
    p.globalSeed = valueAt(_globalSeed, p.globalSeed, time, view);
    p.scatterAroundGroup = text(_scatterAroundGroup, p.scatterAroundGroup);
    p.scatterRadiusScale = valueAt(_scatterRadiusScale, p.scatterRadiusScale, time, view);
    p.coverage = valueAt(_coverage, p.coverage, time, view);
    p.coverageScaleMode = (GeoScatterAlignScaleModeEnum)valueAt(_coverageScaleMode, (int)p.coverageScaleMode, time, view);
    p.coverageAttribute = text(_coverageAttribute, p.coverageAttribute);
    p.pointCountMethod = (GeoScatterAlignCountEnum)valueAt(_pointCountMethod, (int)p.pointCountMethod, time, view);
    p.totalPoints = valueAt(_totalPoints, p.totalPoints, time, view);
    p.minRadius = valueAt(_minRadius, p.minRadius, time, view);
    p.maxRadius = valueAt(_maxRadius, p.maxRadius, time, view);
    p.uniformScale = valueAt(_uniformScale, p.uniformScale, time, view);
    p.densityScale = valueAt(_densityScale, p.densityScale, time, view);
    p.useDensityAttribute = valueAt(_useDensityAttribute, p.useDensityAttribute, time, view);
    p.densityAttribute = text(_densityAttribute, p.densityAttribute);
    p.spacing = valueAt(_spacing, p.spacing, time, view);
    p.spacingScaleMode = (GeoScatterAlignScaleModeEnum)valueAt(_spacingScaleMode, (int)p.spacingScaleMode, time, view);
    p.spacingAttribute = text(_spacingAttribute, p.spacingAttribute);
    p.useMinimumSpacing = valueAt(_useMinimumSpacing, p.useMinimumSpacing, time, view);
    p.minimumSpacing = valueAt(_minimumSpacing, p.minimumSpacing, time, view);

    p.normalDirection = (GeoScatterAlignAxisEnum)valueAt(_normalDirection, (int)p.normalDirection, time, view);
    p.customNormalVector = vector(_customNormalVector, p.customNormalVector);
    p.forwardDirection = (GeoScatterAlignAxisEnum)valueAt(_forwardDirection, (int)p.forwardDirection, time, view);
    p.customForwardDirection = vector(_customForwardDirection, p.customForwardDirection);
    p.targetForwardVector = (GeoScatterAlignTargetEnum)valueAt(_targetForwardVector, (int)p.targetForwardVector, time, view);
    p.customForwardVector = vector(_customForwardVector, p.customForwardVector);
    p.targetForwardAttribute = text(_targetForwardAttribute, p.targetForwardAttribute);
    p.blendNormals = valueAt(_blendNormals, p.blendNormals, time, view);
    p.blendNormalsWith = (GeoScatterAlignBlendEnum)valueAt(_blendNormalsWith, (int)p.blendNormalsWith, time, view);
    p.customTarget = vector(_customTarget, p.customTarget);
    p.blendTargetAttribute = text(_blendTargetAttribute, p.blendTargetAttribute);
    p.amount = valueAt(_amount, p.amount, time, view);
    p.scaleBlendByAttribute = valueAt(_scaleBlendByAttribute, p.scaleBlendByAttribute, time, view);
    p.blendAttribute = text(_blendAttribute, p.blendAttribute);
    p.maxRandomConeAngle = valueAt(_maxRandomConeAngle, p.maxRandomConeAngle, time, view);
    p.scaleConeByAttribute = valueAt(_scaleConeByAttribute, p.scaleConeByAttribute, time, view);
    p.coneAngleAttribute = text(_coneAngleAttribute, p.coneAngleAttribute);
    p.minAngle = valueAt(_minAngle, p.minAngle, time, view);
    p.maxAngle = valueAt(_maxAngle, p.maxAngle, time, view);
    p.roundRotationAroundNormal = valueAt(_roundRotationAroundNormal, p.roundRotationAroundNormal, time, view);
    p.roundToMultipleOf = valueAt(_roundToMultipleOf, p.roundToMultipleOf, time, view);
    p.offsetAngle = valueAt(_offsetAngle, p.offsetAngle, time, view);
    p.scaleOffsetAngleByAttribute = valueAt(_scaleOffsetAngleByAttribute, p.scaleOffsetAngleByAttribute, time, view);
    p.offsetAngleAttribute = text(_offsetAngleAttribute, p.offsetAngleAttribute);
    p.remapUsingDistributionRamp = valueAt(_remapUsingDistributionRamp, p.remapUsingDistributionRamp, time, view);
    if (p.remapUsingDistributionRamp) {
        p.rotationDistributionRamp = geoMaskRampOf(_rotationDistributionRamp);
    }

    p.addScatterNoise = valueAt(_addScatterNoise, p.addScatterNoise, time, view);
    p.roughness = valueAt(_roughness, p.roughness, time, view);
    p.amplitude = valueAt(_amplitude, p.amplitude, time, view);
    p.elementSize = valueAt(_elementSize, p.elementSize, time, view);
    p.relaxIterations = valueAt(_relaxIterations, p.relaxIterations, time, view);
    p.removeOverlapping = valueAt(_removeOverlapping, p.removeOverlapping, time, view);
    p.overlapTolerance = valueAt(_overlapTolerance, p.overlapTolerance, time, view);
    p.avoidConstraintPoints = valueAt(_avoidConstraintPoints, p.avoidConstraintPoints, time, view);
    p.constraintPointGroup = text(_constraintPointGroup, p.constraintPointGroup);
    p.radiusScale = valueAt(_radiusScale, p.radiusScale, time, view);
    p.useEmergencyLimit = valueAt(_useEmergencyLimit, p.useEmergencyLimit, time, view);
    p.emergencyLimit = valueAt(_emergencyLimit, p.emergencyLimit, time, view);

    p.usePrimNumAttribute = valueAt(_usePrimNumAttribute, p.usePrimNumAttribute, time, view);
    p.primNumAttribute = text(_primNumAttribute, p.primNumAttribute);
    p.usePrimUVWAttribute = valueAt(_usePrimUVWAttribute, p.usePrimUVWAttribute, time, view);
    p.primUVWAttribute = text(_primUVWAttribute, p.primUVWAttribute);
    p.outputRadiusAttribute = valueAt(_outputRadiusAttribute, p.outputRadiusAttribute, time, view);
    p.radiusAttribute = text(_radiusAttribute, p.radiusAttribute);
    p.outputOrientAttribute = valueAt(_outputOrientAttribute, p.outputOrientAttribute, time, view);
    p.orientAttribute = text(_orientAttribute, p.orientAttribute);
    p.surfacePointAttributes = text(_surfacePointAttributes, p.surfacePointAttributes);
    p.surfaceVertexAttributes = text(_surfaceVertexAttributes, p.surfaceVertexAttributes);
    p.surfacePrimitiveAttributes = text(_surfacePrimitiveAttributes, p.surfacePrimitiveAttributes);
    p.surfaceDetailAttributes = text(_surfaceDetailAttributes, p.surfaceDetailAttributes);
    p.matchGroups = valueAt(_matchGroups, p.matchGroups, time, view);

    return p;
} // GeoScatterAlign::readParams

StatusEnum
GeoScatterAlign::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const GeoDetailConstPtr surface = args.getInputDetail(0);
    const GeoDetailConstPtr constraints = args.getInputDetail(1);
    GeoScatterAlignParams params = readParams(args.time, args.view);
    const std::string nodeName = getNode()->getScriptName_mt_safe();
    for (std::size_t at = params.tagName.find("$OS"); at != std::string::npos; at = params.tagName.find("$OS", at + nodeName.size())) {
        params.tagName.replace(at, 3, nodeName);
    }

    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    std::function<bool()> aborted;
    if (render) {
        aborted = [render]() {
            return render->isAborted();
        };
    }
    GeoDetail detail;
    std::string error;
    std::string warning;
    if (!scatterAlignGeometry(surface.get(), constraints.get(), params, &detail, &error, &warning, aborted)) {
        clearPersistentMessage(false);
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }
    *outputDetail = std::make_shared<const GeoDetail>(std::move(detail));

    return eStatusOK;
} // GeoScatterAlign::renderGeometry

NATRON_NAMESPACE_EXIT
