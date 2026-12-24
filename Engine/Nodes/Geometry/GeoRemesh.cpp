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

#include "GeoRemesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <queue>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

constexpr double kPi = 3.14159265358979323846;
constexpr std::uint8_t kInterior = 0;
constexpr std::uint8_t kFeature = 1;
constexpr std::uint8_t kFixed = 2;
constexpr std::uint8_t kEdgeFeature = 1;
constexpr std::uint8_t kEdgeLocked = 2;
constexpr double kSplitLength = 4. / 3.;
constexpr double kCollapseLength = 4. / 5.;
// Turns below this, in radians, are noise along a straight line and never pin a point.
constexpr double kMinPinTurn = 1e-2;
// A collapse may tilt a neighbouring triangle by up to about 78 degrees; more is a fold.
constexpr double kCollapseNormalCos = 0.2;
// Delaunay flips only straighten nearly flat pairs (within about 20 degrees), so a crease the
// angle threshold let through is never turned.
constexpr double kDelaunayFlatCos = 0.94;
constexpr int kDelaunayPasses = 8;
// The edge length of an even triangulation of the unit sphere with 16 points (28 triangles).
constexpr double kSixteenPointEdge = 1.018;
// A corner's vertex attributes are looked up this fraction of the way into its own triangle, so a
// corner on a vertex seam reads the side of the seam its triangle lies on.
constexpr double kCornerNudge = 1e-4;
constexpr double kSeamTolerance = 1e-6;

template <class T>
std::size_t
idx(T i)
{
    return static_cast<std::size_t>(i);
}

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

Vec3
lerp(const Vec3& a,
     const Vec3& b,
     double t)
{
    return { a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), a[2] + t * (b[2] - a[2]) };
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
norm(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

double
distance2(const Vec3& a,
          const Vec3& b)
{
    const Vec3 d = sub(a, b);

    return dot(d, d);
}

Vec3
normalized(const Vec3& a)
{
    const double n = norm(a);

    return n > 0. ? scale(a, 1. / n) : Vec3 { 0., 0., 0. };
}

double
angleBetween(const Vec3& a,
             const Vec3& b)
{
    const double na = norm(a);
    const double nb = norm(b);
    if (!(na > 0.) || !(nb > 0.)) {
        return 0.;
    }

    return std::acos(std::clamp(dot(a, b) / (na * nb), -1., 1.));
}

Vec3
triangleNormal(const Vec3& a,
               const Vec3& b,
               const Vec3& c)
{
    return cross(sub(b, a), sub(c, a));
}

Vec3
newellNormal(const std::vector<Vec3>& points)
{
    Vec3 normal { 0., 0., 0. };
    const std::size_t n = points.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& c = points[i];
        const Vec3& x = points[(i + 1) % n];
        normal[0] += (c[1] - x[1]) * (c[2] + x[2]);
        normal[1] += (c[2] - x[2]) * (c[0] + x[0]);
        normal[2] += (c[0] - x[0]) * (c[1] + x[1]);
    }

    return normal;
}

bool
isBlank(const std::string& pattern)
{
    return geoSplitPattern(pattern).empty();
}

std::int32_t
nextHalfEdge(std::int32_t h)
{
    return h % 3 == 2 ? h - 2 : h + 1;
}

std::int32_t
prevHalfEdge(std::int32_t h)
{
    return h % 3 == 0 ? h + 2 : h - 1;
}

/** An edge of the input that stays a line in the output: a boundary, a hard edge or a uv seam. */
struct Segment {
    GeoOffset a = -1;
    GeoOffset b = -1;
    // Kept exactly: never split, and its points never move.
    bool locked = false;
    // Shared with polygons outside the group.
    bool border = false;
};

struct SourceEdge {
    GeoOffset lo = -1;
    GeoOffset hi = -1;
    GeoOffset primitive = -1;
    GeoOffset from = -1;
    GeoOffset to = -1;
    bool forward = false;
    bool member = false;
};

struct InteriorEdge {
    GeoOffset lo = -1;
    GeoOffset hi = -1;
    GeoOffset primitive0 = -1;
    GeoOffset primitive1 = -1;
};

struct PointSample {
    bool valid = false;
    std::array<GeoOffset, 3> elements { -1, -1, -1 };
    std::array<double, 3> weights { 0., 0., 0. };
};

GeoOffset
largestOf(const PointSample& sample)
{
    if (!sample.valid) {
        return -1;
    }
    std::size_t best = 0;
    for (std::size_t k = 1; k < 3; ++k) {
        if (sample.weights[k] > sample.weights[best]) {
            best = k;
        }
    }

    return sample.elements[best];
}

class Remesher {
public:
    Remesher(const GeoDetail& source,
             const GeoDetail* rest,
             const GeoRemeshParams& params)
        : _src(source)
        , _rest(rest)
        , _p(params)
    {
    }

    bool analyse(std::string* error);
    bool build(std::string* error);
    void remesh();
    bool write(GeoDetailBuilder& builder, std::string* error);

    bool empty() const
    {
        return _groupPrims.empty();
    }

    std::size_t inputPolygonCount() const
    {
        return _groupPrims.size();
    }

    std::size_t outputTriangleCount() const
    {
        return _outputTriangles;
    }

private:
    bool computeSizes(std::string* error);
    std::string nonManifold(GeoOffset point) const;
    bool numericPointAttribute(const std::string& name, const char* label, const GeoAttribute** out, std::string* error) const;

    std::span<const std::int32_t> segmentsAt(GeoOffset point) const
    {
        return std::span<const std::int32_t>(_segList.data() + _segStart[idx(point)], idx(_segStart[idx(point) + 1] - _segStart[idx(point)]));
    }

    std::int32_t findSegment(GeoOffset a, GeoOffset b) const;
    Vec3 onSegment(const Vec3& p, std::int32_t segment, double* t) const;
    Vec3 slide(const Vec3& p, std::int32_t* segment, double* t) const;
    std::int32_t segmentNear(std::int32_t u, std::int32_t v, const Vec3& p) const;
    bool sampleSurface(const GeoBVH::Hit& hit, Vec3* lpos, double* size) const;
    const GeoElementGroup* filter() const
    {
        return _useFilter ? &_filter : nullptr;
    }

    std::int32_t addVertex(const Vec3& pos, const Vec3& lpos, double size, std::uint8_t kind, std::int32_t segment, GeoOffset origin);
    std::int32_t addFace(std::int32_t a, std::int32_t b, std::int32_t c);
    bool ring(std::int32_t v, std::vector<std::int32_t>& out) const;
    std::int32_t halfEdgeBetween(std::int32_t a, std::int32_t b, std::vector<std::int32_t>& scratch) const;
    void neighbours(std::int32_t v, std::vector<std::int32_t>& ringOut, std::vector<std::int32_t>& out, bool* boundary) const;
    int valence(std::int32_t v, bool* boundary) const;
    void featureNeighbours(std::int32_t v, const std::vector<std::int32_t>& ringOut, bool boundary, std::vector<std::int32_t>& out) const;
    double lengthRatio(std::int32_t a, std::int32_t b) const
    {
        return norm(sub(_lpos[idx(a)], _lpos[idx(b)])) / (0.5 * (_size[idx(a)] + _size[idx(b)]));
    }

    void link(std::int32_t h, std::int32_t twin, std::uint8_t flag);

    void splitPass();
    void split(std::int32_t h);
    void collapsePass();
    bool tryCollapse(std::int32_t h);
    bool collapseAllowed(std::int32_t h, std::int32_t r, std::int32_t k, const Vec3& pos, const Vec3& lpos, double size, bool moveKept);
    void collapse(std::int32_t h, std::int32_t r, std::int32_t k, const Vec3& pos, const Vec3& lpos, double size);
    bool flipPass(bool delaunay);
    bool tryFlip(std::int32_t h, bool delaunay);
    void flip(std::int32_t h);
    void relaxPass();
    double ringMinAngle(std::int32_t v, const std::vector<std::int32_t>& around, const Vec3& p) const;
    void shapePass();

    const GeoDetail& _src;
    const GeoDetail* _rest;
    const GeoRemeshParams& _p;
    std::shared_ptr<const GeoBVH> _bvh;
    GeoElementGroup _filter;
    bool _useFilter = false;

    std::vector<GeoOffset> _groupPrims;
    std::vector<char> _inGroup;
    std::vector<char> _groupPoint;
    std::vector<char> _usedByOther;
    std::vector<Vec3> _srcPos;
    std::vector<Vec3> _restPos;
    std::vector<Vec3> _primNormal;
    std::vector<double> _srcSize;
    std::vector<std::uint8_t> _srcKind;
    std::vector<double> _turn;
    std::vector<Segment> _segments;
    std::vector<std::int64_t> _segStart;
    std::vector<std::int32_t> _segList;
    std::vector<std::array<GeoOffset, 2>> _edgeEnds;
    std::vector<InteriorEdge> _interiorEdges;
    double _meanEdge = 1.;
    double _diag = 1.;

    std::vector<Vec3> _pos;
    std::vector<Vec3> _lpos;
    std::vector<double> _size;
    std::vector<std::uint8_t> _kind;
    std::vector<std::int32_t> _seg;
    std::vector<GeoOffset> _origin;
    std::vector<std::int32_t> _vout;
    std::vector<char> _alive;
    mutable bool _topologyError = false;
    std::vector<std::int32_t> _fv;
    std::vector<std::int32_t> _twin;
    std::vector<std::uint8_t> _flag;
    std::vector<char> _faceAlive;

    std::size_t _outputTriangles = 0;
};

std::string
Remesher::nonManifold(GeoOffset point) const
{
    return "GeoRemesh: the polygons to remesh are not a manifold surface at point " + std::to_string(static_cast<long long>(_src.pointMap().indexFromOffset(point)))
        + " (an edge shared by more than two polygons, neighbouring polygons facing opposite ways, or polygons meeting only at a point). "
          "Run GeoClean on the input first.";
}

bool
Remesher::numericPointAttribute(const std::string& name,
                                const char* label,
                                const GeoAttribute** out,
                                std::string* error) const
{
    *out = nullptr;
    if (isBlank(name)) {
        return true;
    }
    const GeoAttribute* attribute = _src.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute || !geoIsNumeric(*attribute)) {
        if (error) {
            *error = std::string("GeoRemesh: ") + label + " \"" + name + "\" is not a numeric point attribute of the input.";
        }

        return false;
    }
    *out = attribute;

    return true;
}

std::int32_t
Remesher::findSegment(GeoOffset a,
                      GeoOffset b) const
{
    const GeoOffset lo = std::min(a, b);
    const GeoOffset hi = std::max(a, b);
    for (std::int32_t s : segmentsAt(lo)) {
        const Segment& segment = _segments[idx(s)];
        if (segment.a == lo && segment.b == hi) {
            return s;
        }
    }

    return -1;
}

Vec3
Remesher::onSegment(const Vec3& p,
                    std::int32_t segment,
                    double* t) const
{
    const Segment& s = _segments[idx(segment)];
    const Vec3& a = _srcPos[idx(s.a)];
    const Vec3& b = _srcPos[idx(s.b)];
    const Vec3 ab = sub(b, a);
    const double length2 = dot(ab, ab);
    *t = length2 > 0. ? std::clamp(dot(sub(p, a), ab) / length2, 0., 1.) : 0.;

    return lerp(a, b, *t);
}

Vec3
Remesher::slide(const Vec3& p,
                std::int32_t* segment,
                double* t) const
{
    Vec3 q = onSegment(p, *segment, t);
    double best = distance2(p, q);
    for (std::size_t steps = 0; steps < _segments.size(); ++steps) {
        const Segment& s = _segments[idx(*segment)];
        const GeoOffset end = *t <= 0. ? s.a : (*t >= 1. ? s.b : -1);
        if (end < 0 || _srcKind[idx(end)] == kFixed) {
            break;
        }
        const std::span<const std::int32_t> around = segmentsAt(end);
        if (around.size() != 2) {
            break;
        }
        const std::int32_t other = around[0] == *segment ? around[1] : around[0];
        double otherT = 0.;
        const Vec3 otherQ = onSegment(p, other, &otherT);
        const double d = distance2(p, otherQ);
        if (!(d < best)) {
            break;
        }
        best = d;
        q = otherQ;
        *t = otherT;
        *segment = other;
    }

    return q;
}

std::int32_t
Remesher::segmentNear(std::int32_t u,
                      std::int32_t v,
                      const Vec3& p) const
{
    std::int32_t best = -1;
    double bestDistance = std::numeric_limits<double>::infinity();
    auto consider = [&](std::int32_t s) {
        double t = 0.;
        const double d = distance2(p, onSegment(p, s, &t));
        if (d < bestDistance) {
            bestDistance = d;
            best = s;
        }
    };
    for (std::int32_t w : { u, v }) {
        if (_kind[idx(w)] == kFeature && _seg[idx(w)] >= 0) {
            consider(_seg[idx(w)]);
        } else if (_origin[idx(w)] >= 0) {
            for (std::int32_t s : segmentsAt(_origin[idx(w)])) {
                consider(s);
            }
        }
    }

    return best;
}

bool
Remesher::sampleSurface(const GeoBVH::Hit& hit,
                        Vec3* lpos,
                        double* size) const
{
    std::array<GeoOffset, 3> vertices;
    std::array<double, 3> weights;
    if (hit.primitive < 0 || !_bvh->vertexWeights(hit.primitive, hit.uv, vertices, weights)) {
        return false;
    }
    Vec3 l { 0., 0., 0. };
    double s = 0.;
    for (std::size_t k = 0; k < 3; ++k) {
        if (vertices[k] < 0 || weights[k] == 0.) {
            continue;
        }
        const GeoOffset point = _src.vertexPoint(vertices[k]);
        l = add(l, scale(_restPos[idx(point)], weights[k]));
        s += weights[k] * _srcSize[idx(point)];
    }
    *lpos = _rest ? l : hit.position;
    *size = s;

    return true;
}

bool
Remesher::analyse(std::string* error)
{
    const std::size_t pointSize = _src.elementOffsetSize(eGeoAttribClassPoint);
    const std::size_t primSize = _src.elementOffsetSize(eGeoAttribClassPrimitive);
    GeoElementMask selected;
    if (!geoSelectGroupAs(_src, _p.group, eGeoSelectionClassPrimitives, &selected, error)) {
        return false;
    }
    _inGroup.assign(primSize, 0);
    _groupPoint.assign(pointSize, 0);
    _usedByOther.assign(pointSize, 0);
    bool everyPolygon = true;
    _src.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = _src.primitiveVertices(prim);
        const bool polygon = _src.primitiveType(prim) == eGeoPrimitivePolygon && range.count >= 3;
        const bool member = polygon && idx(prim) < selected.size() && selected[idx(prim)];
        if (polygon && !member) {
            everyPolygon = false;
        }
        if (member) {
            _inGroup[idx(prim)] = 1;
            _groupPrims.push_back(prim);
        }
        std::vector<char>& used = member ? _groupPoint : _usedByOther;
        for (GeoOffset c = 0; c < range.count; ++c) {
            used[idx(_src.vertexPoint(range.start + c))] = 1;
        }
    });
    if (_groupPrims.empty()) {
        return true;
    }
    if (!everyPolygon) {
        _filter.add(std::span<const GeoOffset>(_groupPrims));
        _useFilter = true;
    }
    _bvh = _src.bvh();

    _srcPos.assign(pointSize, Vec3 { 0., 0., 0. });
    _src.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) { _srcPos[idx(point)] = _src.pointPosition(point); });
    _restPos = _srcPos;
    if (_rest) {
        if (_rest->pointCount() != _src.pointCount()) {
            if (error) {
                *error = "GeoRemesh: the Rest input has " + std::to_string(static_cast<long long>(_rest->pointCount())) + " points but the Source has "
                    + std::to_string(static_cast<long long>(_src.pointCount())) + ".";
            }

            return false;
        }
        _src.pointMap().forEachLive([&](GeoIndex index, GeoOffset point) { _restPos[idx(point)] = _rest->pointPosition(_rest->pointMap().offsetFromIndex(index)); });
    }

    GeoElementMask hardPoints;
    if (!isBlank(_p.hardPointsGroup) && !geoSelectGroupAs(_src, _p.hardPointsGroup, eGeoSelectionClassPoints, &hardPoints, error)) {
        return false;
    }
    std::set<GeoEdge> hardEdges;
    if (!isBlank(_p.hardEdgesGroup)) {
        GeoGroupSelection selection;
        if (!geoResolveGroupSelection(_src, _p.hardEdgesGroup, eGeoSelectionClassEdges, { { eGeoSelectionClassEdges }, eGeoSelectionClassEdges },
                                      &selection, error)) {
            return false;
        }
        const std::vector<GeoEdge> edges = selection.edges(_src);
        hardEdges.insert(edges.begin(), edges.end());
    }
    const GeoAttribute* uv = nullptr;
    if (_p.uvSeams == eGeoRemeshUVSeamsHarden) {
        uv = _src.findAttribute(eGeoAttribClassVertex, _p.uvAttribute);
        if (!uv && !_src.findAttribute(eGeoAttribClassPoint, _p.uvAttribute)) {
            if (error) {
                *error = "GeoRemesh: UV Seams needs the attribute \"" + _p.uvAttribute + "\", which the input does not have.";
            }

            return false;
        }
    }
    std::vector<const GeoEdgeGroup*> edgeGroups;
    for (const std::string& name : _src.edgeGroupNames()) {
        if (const GeoEdgeGroup* group = _src.findEdgeGroup(name)) {
            edgeGroups.push_back(group);
        }
    }
    std::vector<const GeoAttribute*> vertexAttributes;
    for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassVertex); ++i) {
        vertexAttributes.push_back(&_src.attribute(eGeoAttribClassVertex, i));
    }

    _primNormal.assign(primSize, Vec3 { 0., 0., 0. });
    std::vector<Vec3> corners;
    for (GeoOffset prim : _groupPrims) {
        const GeoVertexRange range = _src.primitiveVertices(prim);
        corners.clear();
        for (GeoOffset c = 0; c < range.count; ++c) {
            corners.push_back(_srcPos[idx(_src.vertexPoint(range.start + c))]);
        }
        _primNormal[idx(prim)] = newellNormal(corners);
    }

    std::vector<SourceEdge> edges;
    _src.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (_src.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = _src.primitiveVertices(prim);
        if (range.count < 3) {
            return;
        }
        const bool member = _inGroup[idx(prim)] != 0;
        for (GeoOffset c = 0; c < range.count; ++c) {
            const GeoOffset from = range.start + c;
            const GeoOffset to = range.start + (c + 1) % range.count;
            const GeoOffset a = _src.vertexPoint(from);
            const GeoOffset b = _src.vertexPoint(to);
            if (a == b || (!member && !(_groupPoint[idx(a)] && _groupPoint[idx(b)]))) {
                continue;
            }
            SourceEdge e;
            e.lo = std::min(a, b);
            e.hi = std::max(a, b);
            e.primitive = prim;
            e.from = from;
            e.to = to;
            e.forward = a < b;
            e.member = member;
            edges.push_back(e);
        }
    });
    std::sort(edges.begin(), edges.end(), [](const SourceEdge& l, const SourceEdge& r) { return std::tie(l.lo, l.hi, l.primitive, l.from) < std::tie(r.lo, r.hi, r.primitive, r.from); });

    const double hardAngle = _p.hardAngle * kPi / 180.;
    auto differs = [](const GeoAttribute& attribute, GeoOffset va, GeoOffset vb) {
        return !geoElementsEqual(attribute, idx(va), idx(vb), kSeamTolerance);
    };
    for (std::size_t i = 0; i < edges.size();) {
        std::size_t j = i;
        while (j < edges.size() && edges[j].lo == edges[i].lo && edges[j].hi == edges[i].hi) {
            ++j;
        }
        const SourceEdge* uses[2] = { nullptr, nullptr };
        int memberUses = 0;
        bool other = false;
        for (std::size_t k = i; k < j; ++k) {
            if (edges[k].member) {
                if (memberUses < 2) {
                    uses[memberUses] = &edges[k];
                }
                ++memberUses;
            } else {
                other = true;
            }
        }
        const std::size_t total = j - i;
        if (memberUses > 0 && (total > 2 || (total == 2 && edges[i].forward == edges[i + 1].forward))) {
            if (error) {
                *error = nonManifold(edges[i].lo);
            }

            return false;
        }
        if (memberUses > 0) {
            const GeoOffset lo = edges[i].lo;
            const GeoOffset hi = edges[i].hi;
            _edgeEnds.push_back({ lo, hi });
            bool feature = hardEdges.count(GeoEdge(lo, hi)) != 0;
            // A grouped edge stays a line of the output so the group can follow it.
            for (const GeoEdgeGroup* group : edgeGroups) {
                feature = feature || group->contains(lo, hi);
            }
            bool locked = false;
            const bool border = memberUses == 1 && other;
            if (memberUses == 1) {
                feature = feature || _p.preserveBoundary || (border && !_p.detachFromNongroupGeometry);
            } else {
                if (_p.hardenByAngle && angleBetween(_primNormal[idx(uses[0]->primitive)], _primNormal[idx(uses[1]->primitive)]) > hardAngle) {
                    feature = true;
                }
                for (const GeoAttribute* attribute : vertexAttributes) {
                    if (differs(*attribute, uses[0]->from, uses[1]->to) || differs(*attribute, uses[0]->to, uses[1]->from)) {
                        feature = true;
                        locked = locked || attribute == uv;
                    }
                }
                if (!feature) {
                    _interiorEdges.push_back({ lo, hi, uses[0]->primitive, uses[1]->primitive });
                }
            }
            if (feature) {
                Segment segment;
                segment.a = lo;
                segment.b = hi;
                segment.locked = locked;
                segment.border = border;
                _segments.push_back(segment);
            }
        }
        i = j;
    }

    _segStart.assign(pointSize + 1, 0);
    for (const Segment& s : _segments) {
        ++_segStart[idx(s.a) + 1];
        ++_segStart[idx(s.b) + 1];
    }
    for (std::size_t p = 0; p < pointSize; ++p) {
        _segStart[p + 1] += _segStart[p];
    }
    _segList.assign(idx(_segStart[pointSize]), -1);
    {
        std::vector<std::int64_t> cursor(_segStart.begin(), _segStart.end() - 1);
        for (std::size_t s = 0; s < _segments.size(); ++s) {
            _segList[idx(cursor[idx(_segments[s].a)]++)] = static_cast<std::int32_t>(s);
            _segList[idx(cursor[idx(_segments[s].b)]++)] = static_cast<std::int32_t>(s);
        }
    }

    _srcKind.assign(pointSize, kInterior);
    _turn.assign(pointSize, 0.);
    auto otherEnd = [this](std::int32_t s, GeoOffset p) {
        const Segment& segment = _segments[idx(s)];

        return segment.a == p ? segment.b : segment.a;
    };
    for (std::size_t p = 0; p < pointSize; ++p) {
        if (!_groupPoint[p]) {
            continue;
        }
        const GeoOffset point = static_cast<GeoOffset>(p);
        const std::span<const std::int32_t> around = segmentsAt(point);
        std::uint8_t kind = around.empty() ? kInterior : (around.size() == 2 ? kFeature : kFixed);
        if ((p < hardPoints.size() && hardPoints[p]) || (_usedByOther[p] && !_p.detachFromNongroupGeometry)) {
            kind = kFixed;
        }
        for (std::int32_t s : around) {
            if (_segments[idx(s)].locked) {
                kind = kFixed;
            }
        }
        if (around.size() == 2) {
            const Vec3& x = _srcPos[idx(otherEnd(around[0], point))];
            const Vec3& y = _srcPos[idx(otherEnd(around[1], point))];
            _turn[p] = angleBetween(sub(_srcPos[p], x), sub(y, _srcPos[p]));
            if (_turn[p] > hardAngle) {
                kind = kFixed;
            }
        }
        _srcKind[p] = kind;
    }

    const GeoAttribute* deviationAttribute = nullptr;
    if (_p.boundaryDeviationMode == eGeoRemeshBoundaryDeviationScaleByAttribute) {
        if (isBlank(_p.boundaryDeviationAttribute)) {
            if (error) {
                *error = "GeoRemesh: Boundary Deviation Mode is Scale By Attribute but Boundary Deviation Attribute is empty.";
            }

            return false;
        }
        if (!numericPointAttribute(_p.boundaryDeviationAttribute, "Boundary Deviation Attribute", &deviationAttribute, error)) {
            return false;
        }
    }
    {
        GeoDisjointSets<GeoOffset> features(pointSize);
        for (const Segment& s : _segments) {
            if (_srcKind[idx(s.a)] == kFeature && _srcKind[idx(s.b)] == kFeature) {
                features.unite(s.a, s.b);
            }
        }
        std::vector<double> turnSum(pointSize, 0.);
        std::vector<int> turnCount(pointSize, 0);
        for (std::size_t p = 0; p < pointSize; ++p) {
            if (_groupPoint[p] && _srcKind[p] == kFeature) {
                const GeoOffset root = features.find(static_cast<GeoOffset>(p));
                turnSum[idx(root)] += _turn[p];
                ++turnCount[idx(root)];
            }
        }
        std::vector<GeoOffset> pinned;
        double value[GeoAttribute::kMaxTupleSize];
        for (std::size_t p = 0; p < pointSize; ++p) {
            if (!_groupPoint[p] || _srcKind[p] != kFeature) {
                continue;
            }
            const GeoOffset root = features.find(static_cast<GeoOffset>(p));
            const double mean = turnSum[idx(root)] / std::max(1, turnCount[idx(root)]);
            double deviation = _p.boundaryDeviation;
            if (deviationAttribute) {
                geoReadNumeric(*deviationAttribute, p, std::span<double>(value, idx(deviationAttribute->tupleSize())));
                deviation *= value[0];
            }
            if (_turn[p] > std::max(deviation * mean, kMinPinTurn)) {
                pinned.push_back(static_cast<GeoOffset>(p));
            }
        }
        for (GeoOffset p : pinned) {
            _srcKind[idx(p)] = kFixed;
        }
    }

    return computeSizes(error);
} // Remesher::analyse

bool
Remesher::computeSizes(std::string* error)
{
    const std::size_t pointSize = _srcPos.size();
    double total = 0.;
    for (const std::array<GeoOffset, 2>& e : _edgeEnds) {
        total += norm(sub(_restPos[idx(e[0])], _restPos[idx(e[1])]));
    }
    Vec3 lo { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    Vec3 hi { -lo[0], -lo[1], -lo[2] };
    for (std::size_t p = 0; p < pointSize; ++p) {
        if (_groupPoint[p]) {
            for (std::size_t k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], _restPos[p][k]);
                hi[k] = std::max(hi[k], _restPos[p][k]);
            }
        }
    }
    _diag = norm(sub(hi, lo));
    if (!(_diag > 0.) || !std::isfinite(_diag)) {
        _diag = 1.;
    }
    _meanEdge = _edgeEnds.empty() ? 0. : total / static_cast<double>(_edgeEnds.size());
    if (!(_meanEdge > 0.) || !std::isfinite(_meanEdge)) {
        _meanEdge = _diag;
    }
    const double unit = _p.sizeRelativeToMean ? _meanEdge : 1.;
    _srcSize.assign(pointSize, 0.);
    bool grade = false;
    if (_p.edgeLengths == eGeoRemeshEdgeLengthsUniform) {
        if (!(_p.targetSize > 0.)) {
            if (error) {
                *error = "GeoRemesh: Target Size must be above zero.";
            }

            return false;
        }
        for (std::size_t p = 0; p < pointSize; ++p) {
            if (_groupPoint[p]) {
                _srcSize[p] = _p.targetSize * unit;
            }
        }
    } else {
        if (!(_p.relativeDensity > 0.)) {
            if (error) {
                *error = "GeoRemesh: Relative Density must be above zero.";
            }

            return false;
        }
        std::vector<Vec3> restNormal(_primNormal.size(), Vec3 { 0., 0., 0. });
        std::vector<Vec3> restCentroid(_primNormal.size(), Vec3 { 0., 0., 0. });
        std::vector<Vec3> corners;
        for (GeoOffset prim : _groupPrims) {
            const GeoVertexRange range = _src.primitiveVertices(prim);
            corners.clear();
            Vec3 centroid { 0., 0., 0. };
            for (GeoOffset c = 0; c < range.count; ++c) {
                corners.push_back(_restPos[idx(_src.vertexPoint(range.start + c))]);
                centroid = add(centroid, corners.back());
            }
            restNormal[idx(prim)] = newellNormal(corners);
            restCentroid[idx(prim)] = scale(centroid, 1. / static_cast<double>(range.count));
        }
        std::vector<double> curvature(pointSize, 0.);
        for (const InteriorEdge& e : _interiorEdges) {
            const double d = norm(sub(restCentroid[idx(e.primitive0)], restCentroid[idx(e.primitive1)]));
            if (d > 0.) {
                const double k = angleBetween(restNormal[idx(e.primitive0)], restNormal[idx(e.primitive1)]) / d;
                curvature[idx(e.lo)] = std::max(curvature[idx(e.lo)], k);
                curvature[idx(e.hi)] = std::max(curvature[idx(e.hi)], k);
            }
        }
        for (std::size_t p = 0; p < pointSize; ++p) {
            const std::span<const std::int32_t> around = _groupPoint[p] ? segmentsAt(static_cast<GeoOffset>(p)) : std::span<const std::int32_t>();
            if (around.size() != 2) {
                continue;
            }
            const Segment& s0 = _segments[idx(around[0])];
            const Segment& s1 = _segments[idx(around[1])];
            const Vec3& x = _restPos[idx(s0.a == static_cast<GeoOffset>(p) ? s0.b : s0.a)];
            const Vec3& y = _restPos[idx(s1.a == static_cast<GeoOffset>(p) ? s1.b : s1.a)];
            const double length = 0.5 * (norm(sub(_restPos[p], x)) + norm(sub(y, _restPos[p])));
            if (length > 0.) {
                curvature[p] = std::max(curvature[p], angleBetween(sub(_restPos[p], x), sub(y, _restPos[p])) / length);
            }
        }
        const double maxSize = _p.useMaxSize ? _p.maxSize * unit : _diag;
        const double minSize = _p.useMinSize ? _p.minSize * unit : 0.;
        const double density = std::sqrt(_p.relativeDensity);
        for (std::size_t p = 0; p < pointSize; ++p) {
            if (_groupPoint[p]) {
                const double s = curvature[p] > 0. ? kSixteenPointEdge / (curvature[p] * density) : maxSize;
                _srcSize[p] = std::min(std::max(s, minSize), maxSize);
            }
        }
        grade = true;
    }

    const GeoAttribute* meshSize = nullptr;
    const GeoAttribute* minAttribute = nullptr;
    const GeoAttribute* maxAttribute = nullptr;
    if (!numericPointAttribute(_p.meshSizeAttribute, "Mesh Size Attribute", &meshSize, error)
        || !numericPointAttribute(_p.minSizeAttribute, "Min Size Attribute", &minAttribute, error)
        || !numericPointAttribute(_p.maxSizeAttribute, "Max Size Attribute", &maxAttribute, error)) {
        return false;
    }
    double value[GeoAttribute::kMaxTupleSize];
    auto first = [&value](const GeoAttribute* attribute, std::size_t p) {
        geoReadNumeric(*attribute, p, std::span<double>(value, idx(attribute->tupleSize())));

        return value[0];
    };
    for (std::size_t p = 0; p < pointSize; ++p) {
        if (!_groupPoint[p]) {
            continue;
        }
        if (meshSize) {
            _srcSize[p] = first(meshSize, p);
        }
        if (minAttribute) {
            _srcSize[p] = std::max(_srcSize[p], first(minAttribute, p));
        }
        if (maxAttribute) {
            _srcSize[p] = std::min(_srcSize[p], first(maxAttribute, p));
        }
    }
    grade = grade || meshSize != nullptr;

    // Keeps a zero, negative or NaN size from asking for endless splits.
    const double floor = _diag * 1e-9;
    for (std::size_t p = 0; p < pointSize; ++p) {
        if (_groupPoint[p] && (!(_srcSize[p] > floor) || !std::isfinite(_srcSize[p]))) {
            _srcSize[p] = std::isinf(_srcSize[p]) && _srcSize[p] > 0. ? _diag : floor;
        }
    }

    if (grade && _p.gradation >= 0.) {
        std::vector<std::int64_t> start(pointSize + 1, 0);
        for (const std::array<GeoOffset, 2>& e : _edgeEnds) {
            ++start[idx(e[0]) + 1];
            ++start[idx(e[1]) + 1];
        }
        for (std::size_t p = 0; p < pointSize; ++p) {
            start[p + 1] += start[p];
        }
        std::vector<GeoOffset> adjacent(idx(start[pointSize]));
        std::vector<std::int64_t> cursor(start.begin(), start.end() - 1);
        for (const std::array<GeoOffset, 2>& e : _edgeEnds) {
            adjacent[idx(cursor[idx(e[0])]++)] = e[1];
            adjacent[idx(cursor[idx(e[1])]++)] = e[0];
        }
        typedef std::pair<double, GeoOffset> Entry;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
        for (std::size_t p = 0; p < pointSize; ++p) {
            if (_groupPoint[p]) {
                queue.push({ _srcSize[p], static_cast<GeoOffset>(p) });
            }
        }
        while (!queue.empty()) {
            const Entry top = queue.top();
            queue.pop();
            const std::size_t p = idx(top.second);
            if (top.first > _srcSize[p]) {
                continue;
            }
            for (std::int64_t k = start[p]; k < start[p + 1]; ++k) {
                const std::size_t q = idx(adjacent[idx(k)]);
                const double candidate = _srcSize[p] + _p.gradation * norm(sub(_restPos[p], _restPos[q]));
                if (candidate < _srcSize[q]) {
                    _srcSize[q] = candidate;
                    queue.push({ candidate, static_cast<GeoOffset>(q) });
                }
            }
        }
    }

    return true;
} // Remesher::computeSizes

std::int32_t
Remesher::addVertex(const Vec3& pos,
                    const Vec3& lpos,
                    double size,
                    std::uint8_t kind,
                    std::int32_t segment,
                    GeoOffset origin)
{
    _pos.push_back(pos);
    _lpos.push_back(lpos);
    _size.push_back(size);
    _kind.push_back(kind);
    _seg.push_back(segment);
    _origin.push_back(origin);
    _vout.push_back(-1);
    _alive.push_back(1);

    return static_cast<std::int32_t>(_pos.size() - 1);
}

std::int32_t
Remesher::addFace(std::int32_t a,
                  std::int32_t b,
                  std::int32_t c)
{
    const std::int32_t first = static_cast<std::int32_t>(_fv.size());
    for (std::int32_t v : { a, b, c }) {
        _fv.push_back(v);
        _twin.push_back(-1);
        _flag.push_back(0);
    }
    _faceAlive.push_back(1);

    return first;
}

bool
Remesher::build(std::string* error)
{
    const std::size_t pointSize = _srcPos.size();
    std::vector<std::int32_t> working(pointSize, -1);
    for (std::size_t p = 0; p < pointSize; ++p) {
        if (_groupPoint[p]) {
            const std::span<const std::int32_t> around = segmentsAt(static_cast<GeoOffset>(p));
            const std::int32_t segment = _srcKind[p] == kFeature ? around[0] : -1;
            working[p] = addVertex(_srcPos[p], _restPos[p], _srcSize[p], _srcKind[p], segment, static_cast<GeoOffset>(p));
        }
    }
    std::vector<Vec3> polygon;
    std::vector<GeoOffset> points;
    std::vector<std::uint32_t> scratch;
    std::vector<std::array<std::uint32_t, 3>> triangles;
    for (GeoOffset prim : _groupPrims) {
        const GeoVertexRange range = _src.primitiveVertices(prim);
        polygon.clear();
        points.clear();
        for (GeoOffset c = 0; c < range.count; ++c) {
            points.push_back(_src.vertexPoint(range.start + c));
            polygon.push_back(_srcPos[idx(points.back())]);
        }
        geoTriangulatePolygon(polygon, scratch, triangles);
        const int n = static_cast<int>(points.size());
        for (const std::array<std::uint32_t, 3>& tri : triangles) {
            const GeoOffset p0 = points[idx(tri[0])];
            const GeoOffset p1 = points[idx(tri[1])];
            const GeoOffset p2 = points[idx(tri[2])];
            if (p0 == p1 || p1 == p2 || p2 == p0) {
                continue;
            }
            const std::int32_t first = addFace(working[idx(p0)], working[idx(p1)], working[idx(p2)]);
            for (std::size_t k = 0; k < 3; ++k) {
                const int i = static_cast<int>(tri[k]);
                const int j = static_cast<int>(tri[(k + 1) % 3]);
                if ((i + 1) % n != j) {
                    continue;
                }
                const std::int32_t s = findSegment(points[idx(i)], points[idx(j)]);
                if (s >= 0) {
                    _flag[idx(first) + k] = static_cast<std::uint8_t>(kEdgeFeature | (_segments[idx(s)].locked ? kEdgeLocked : 0));
                }
            }
        }
    }

    typedef std::array<std::int32_t, 3> Key;
    std::vector<Key> keys;
    keys.reserve(_fv.size());
    for (std::size_t h = 0; h < _fv.size(); ++h) {
        const std::int32_t a = _fv[h];
        const std::int32_t b = _fv[idx(nextHalfEdge(static_cast<std::int32_t>(h)))];
        keys.push_back({ std::min(a, b), std::max(a, b), static_cast<std::int32_t>(h) });
    }
    std::sort(keys.begin(), keys.end());
    for (std::size_t i = 0; i < keys.size();) {
        std::size_t j = i;
        while (j < keys.size() && keys[j][0] == keys[i][0] && keys[j][1] == keys[i][1]) {
            ++j;
        }
        if (j - i == 2) {
            const std::int32_t h0 = keys[i][2];
            const std::int32_t h1 = keys[i + 1][2];
            if (_fv[idx(h0)] == _fv[idx(h1)]) {
                if (error) {
                    *error = nonManifold(_origin[idx(_fv[idx(h0)])]);
                }

                return false;
            }
            const std::uint8_t flag = _flag[idx(h0)] | _flag[idx(h1)];
            link(h0, h1, flag);
            _flag[idx(h1)] = flag;
        } else if (j - i > 2) {
            if (error) {
                *error = nonManifold(_origin[idx(keys[i][0])]);
            }

            return false;
        }
        i = j;
    }

    std::vector<std::int32_t> uses(_pos.size(), 0);
    for (std::size_t h = 0; h < _fv.size(); ++h) {
        const std::size_t v = idx(_fv[h]);
        ++uses[v];
        if (_vout[v] < 0) {
            _vout[v] = static_cast<std::int32_t>(h);
        }
    }
    std::vector<std::int32_t> around;
    for (std::size_t v = 0; v < _pos.size(); ++v) {
        if (uses[v] == 0) {
            _alive[v] = 0;
            continue;
        }
        ring(static_cast<std::int32_t>(v), around);
        if (static_cast<std::int32_t>(around.size()) != uses[v]) {
            if (error) {
                *error = nonManifold(_origin[v]);
            }

            return false;
        }
    }

    return true;
} // Remesher::build

bool
Remesher::ring(std::int32_t v,
               std::vector<std::int32_t>& out) const
{
    out.clear();
    const std::int32_t start = _vout[idx(v)];
    if (start < 0) {
        return false;
    }
    // A vertex has fewer outgoing half-edges than the mesh has half-edges, so a walk that has not
    // closed by then is following broken twin links.
    const std::size_t limit = _fv.size();
    std::int32_t h = start;
    bool boundary = false;
    bool closed = false;
    for (std::size_t step = 0; step < limit; ++step) {
        const std::int32_t t = _twin[idx(h)];
        if (t < 0) {
            boundary = true;
            closed = true;
            break;
        }
        const std::int32_t n = nextHalfEdge(t);
        if (n == start) {
            closed = true;
            break;
        }
        h = n;
    }
    if (!closed) {
        _topologyError = true;
        out.push_back(start);

        return false;
    }
    const std::int32_t first = h;
    closed = false;
    for (std::size_t step = 0; step < limit; ++step) {
        out.push_back(h);
        const std::int32_t t = _twin[idx(prevHalfEdge(h))];
        if (t < 0 || t == first) {
            closed = true;
            break;
        }
        h = t;
    }
    if (!closed) {
        _topologyError = true;
    }

    return boundary;
}

void
Remesher::neighbours(std::int32_t v,
                     std::vector<std::int32_t>& ringOut,
                     std::vector<std::int32_t>& out,
                     bool* boundary) const
{
    *boundary = ring(v, ringOut);
    out.clear();
    for (std::int32_t h : ringOut) {
        out.push_back(_fv[idx(nextHalfEdge(h))]);
    }
    if (*boundary) {
        out.push_back(_fv[idx(prevHalfEdge(ringOut.back()))]);
    }
}

int
Remesher::valence(std::int32_t v,
                  bool* boundary) const
{
    std::vector<std::int32_t> around;
    *boundary = ring(v, around);

    return static_cast<int>(around.size()) + (*boundary ? 1 : 0);
}

void
Remesher::featureNeighbours(std::int32_t /*v*/,
                            const std::vector<std::int32_t>& ringOut,
                            bool boundary,
                            std::vector<std::int32_t>& out) const
{
    out.clear();
    for (std::int32_t h : ringOut) {
        if (_flag[idx(h)] & kEdgeFeature) {
            out.push_back(_fv[idx(nextHalfEdge(h))]);
        }
    }
    if (boundary) {
        const std::int32_t incoming = prevHalfEdge(ringOut.back());
        if (_flag[idx(incoming)] & kEdgeFeature) {
            out.push_back(_fv[idx(incoming)]);
        }
    }
}

void
Remesher::link(std::int32_t h,
               std::int32_t twin,
               std::uint8_t flag)
{
    _twin[idx(h)] = twin;
    _flag[idx(h)] = flag;
    if (twin >= 0) {
        _twin[idx(twin)] = h;
        _flag[idx(twin)] = flag;
    }
}

void
Remesher::splitPass()
{
    // Only edges long at the start of the pass are split, longest first. Splitting new edges in
    // the same pass never ends on slivers: each split adds a median towards the far corner that
    // is nearly as long as the sides, and those medians spawn more. Later iterations pick up what
    // is still long once collapses, flips and relaxation have reshaped the triangles.
    std::vector<std::pair<double, std::array<std::int32_t, 2>>> candidates;
    for (std::int32_t h = 0; h < static_cast<std::int32_t>(_fv.size()); ++h) {
        if (!_faceAlive[idx(h / 3)]) {
            continue;
        }
        const std::int32_t t = _twin[idx(h)];
        if ((t >= 0 && t < h) || (_flag[idx(h)] & kEdgeLocked)) {
            continue;
        }
        const std::int32_t a = _fv[idx(h)];
        const std::int32_t b = _fv[idx(nextHalfEdge(h))];
        const double ratio = lengthRatio(a, b);
        if (ratio > kSplitLength) {
            candidates.push_back({ -ratio, { a, b } });
        }
    }
    std::sort(candidates.begin(), candidates.end());
    // A split renumbers the half-edges next to it, so each candidate is found again by its ends;
    // one whose ends a split has since separated is gone.
    std::vector<std::int32_t> around;
    for (const std::pair<double, std::array<std::int32_t, 2>>& candidate : candidates) {
        const std::int32_t a = candidate.second[0];
        const std::int32_t b = candidate.second[1];
        const std::int32_t h = halfEdgeBetween(a, b, around);
        if (h >= 0 && !(_flag[idx(h)] & kEdgeLocked) && lengthRatio(a, b) > kSplitLength) {
            split(h);
        }
    }
}

std::int32_t
Remesher::halfEdgeBetween(std::int32_t a,
                          std::int32_t b,
                          std::vector<std::int32_t>& scratch) const
{
    for (const std::array<std::int32_t, 2>& ends : { std::array<std::int32_t, 2> { a, b }, std::array<std::int32_t, 2> { b, a } }) {
        if (!_alive[idx(ends[0])]) {
            return -1;
        }
        ring(ends[0], scratch);
        for (std::int32_t h : scratch) {
            if (_faceAlive[idx(h / 3)] && _fv[idx(h)] == ends[0] && _fv[idx(nextHalfEdge(h))] == ends[1]) {
                return h;
            }
        }
    }

    return -1;
}

void
Remesher::split(std::int32_t h)
{
    const std::int32_t h1 = nextHalfEdge(h);
    const std::int32_t h2 = prevHalfEdge(h);
    const std::int32_t t = _twin[idx(h)];
    const std::int32_t a = _fv[idx(h)];
    const std::int32_t b = _fv[idx(h1)];
    const std::int32_t c = _fv[idx(h2)];
    const std::uint8_t flag = _flag[idx(h)];

    Vec3 pos = lerp(_pos[idx(a)], _pos[idx(b)], 0.5);
    Vec3 lpos = lerp(_lpos[idx(a)], _lpos[idx(b)], 0.5);
    double size = 0.5 * (_size[idx(a)] + _size[idx(b)]);
    std::uint8_t kind = kInterior;
    std::int32_t segment = -1;
    if (flag & kEdgeFeature) {
        segment = segmentNear(a, b, pos);
        if (segment >= 0) {
            kind = kFeature;
            double s = 0.;
            pos = slide(pos, &segment, &s);
            const Segment& line = _segments[idx(segment)];
            lpos = lerp(_restPos[idx(line.a)], _restPos[idx(line.b)], s);
            size = (1. - s) * _srcSize[idx(line.a)] + s * _srcSize[idx(line.b)];
        }
    }
    const std::int32_t m = addVertex(pos, lpos, size, kind, segment, -1);

    const std::int32_t g0 = addFace(m, b, c);
    const std::int32_t g1 = g0 + 1;
    const std::int32_t g2 = g0 + 2;
    const std::int32_t outerB = _twin[idx(h1)];
    const std::uint8_t flagB = _flag[idx(h1)];
    _fv[idx(h1)] = m;
    link(g1, outerB, flagB);
    link(h1, g2, 0);
    _flag[idx(g0)] = flag;
    if (_vout[idx(b)] == h1) {
        _vout[idx(b)] = g1;
    }
    _vout[idx(m)] = h1;
    if (t >= 0) {
        const std::int32_t t1 = nextHalfEdge(t);
        const std::int32_t t2 = prevHalfEdge(t);
        const std::int32_t d = _fv[idx(t2)];
        const std::int32_t k0 = addFace(m, a, d);
        const std::int32_t k1 = k0 + 1;
        const std::int32_t k2 = k0 + 2;
        const std::int32_t outerA = _twin[idx(t1)];
        const std::uint8_t flagA = _flag[idx(t1)];
        _fv[idx(t1)] = m;
        link(k1, outerA, flagA);
        link(t1, k2, 0);
        if (_vout[idx(a)] == t1) {
            _vout[idx(a)] = k1;
        }
        link(h, k0, flag);
        link(g0, t, flag);
    } else {
        _twin[idx(h)] = -1;
        _twin[idx(g0)] = -1;
    }
} // Remesher::split

void
Remesher::collapsePass()
{
    for (std::int32_t h = 0; h < static_cast<std::int32_t>(_fv.size()); ++h) {
        if (!_faceAlive[idx(h / 3)]) {
            continue;
        }
        const std::int32_t t = _twin[idx(h)];
        if ((t >= 0 && t < h) || (_flag[idx(h)] & kEdgeLocked)) {
            continue;
        }
        if (lengthRatio(_fv[idx(h)], _fv[idx(nextHalfEdge(h))]) < kCollapseLength) {
            tryCollapse(h);
        }
    }
}

bool
Remesher::tryCollapse(std::int32_t h)
{
    const std::int32_t a = _fv[idx(h)];
    const std::int32_t b = _fv[idx(nextHalfEdge(h))];
    const bool feature = (_flag[idx(h)] & kEdgeFeature) != 0;
    const bool boundaryEdge = _twin[idx(h)] < 0;
    std::vector<std::int32_t> around;
    const bool boundaryA = ring(a, around);
    const bool boundaryB = ring(b, around);
    auto removable = [&](std::int32_t r, bool rBoundary, std::int32_t k) {
        if (_kind[idx(r)] == kFixed) {
            return false;
        }
        if (_kind[idx(r)] == kFeature && (!feature || _kind[idx(k)] == kInterior)) {
            return false;
        }

        return !(rBoundary && !boundaryEdge);
    };
    if (_kind[idx(a)] == kInterior && _kind[idx(b)] == kInterior && !_p.useInputPointsOnly && boundaryA == boundaryB && removable(a, boundaryA, b)) {
        const Vec3 pos = lerp(_pos[idx(a)], _pos[idx(b)], 0.5);
        const Vec3 lpos = lerp(_lpos[idx(a)], _lpos[idx(b)], 0.5);
        const double size = 0.5 * (_size[idx(a)] + _size[idx(b)]);
        if (collapseAllowed(h, a, b, pos, lpos, size, true)) {
            collapse(h, a, b, pos, lpos, size);

            return true;
        }
    }
    if (removable(a, boundaryA, b) && collapseAllowed(h, a, b, _pos[idx(b)], _lpos[idx(b)], _size[idx(b)], false)) {
        collapse(h, a, b, _pos[idx(b)], _lpos[idx(b)], _size[idx(b)]);

        return true;
    }
    if (removable(b, boundaryB, a) && collapseAllowed(h, b, a, _pos[idx(a)], _lpos[idx(a)], _size[idx(a)], false)) {
        collapse(h, b, a, _pos[idx(a)], _lpos[idx(a)], _size[idx(a)]);

        return true;
    }

    return false;
}

bool
Remesher::collapseAllowed(std::int32_t h,
                          std::int32_t r,
                          std::int32_t k,
                          const Vec3& pos,
                          const Vec3& lpos,
                          double size,
                          bool moveKept)
{
    const std::int32_t t = _twin[idx(h)];
    const std::int32_t c = _fv[idx(prevHalfEdge(h))];
    const std::int32_t d = t >= 0 ? _fv[idx(prevHalfEdge(t))] : -1;
    const std::int32_t f0 = h / 3;
    const std::int32_t f1 = t >= 0 ? t / 3 : -1;

    std::vector<std::int32_t> ringR, ringK, nearR, nearK;
    bool boundaryR = false;
    bool boundaryK = false;
    neighbours(r, ringR, nearR, &boundaryR);
    neighbours(k, ringK, nearK, &boundaryK);
    std::sort(nearR.begin(), nearR.end());
    std::sort(nearK.begin(), nearK.end());
    std::vector<std::int32_t> common;
    std::set_intersection(nearR.begin(), nearR.end(), nearK.begin(), nearK.end(), std::back_inserter(common));
    if (common.size() != (d >= 0 ? 2u : 1u)) {
        return false;
    }
    for (std::int32_t o : { c, d }) {
        if (o < 0) {
            continue;
        }
        if (std::find(common.begin(), common.end(), o) == common.end()) {
            return false;
        }
        bool boundaryO = false;
        if (valence(o, &boundaryO) <= (boundaryO ? 2 : 3)) {
            return false;
        }
    }

    if (_kind[idx(r)] == kFeature && _kind[idx(k)] == kFeature) {
        std::vector<std::int32_t> lineR, lineK;
        featureNeighbours(r, ringR, boundaryR, lineR);
        featureNeighbours(k, ringK, boundaryK, lineK);
        for (std::int32_t x : lineR) {
            if (x != k && std::find(lineK.begin(), lineK.end(), x) != lineK.end()) {
                return false;
            }
        }
    }

    auto facesHold = [&](std::int32_t v, const std::vector<std::int32_t>& around) {
        for (std::int32_t e : around) {
            const std::int32_t f = e / 3;
            if (f == f0 || f == f1) {
                continue;
            }
            const std::int32_t u = _fv[idx(nextHalfEdge(e))];
            const std::int32_t w = _fv[idx(prevHalfEdge(e))];
            const Vec3 before = triangleNormal(_pos[idx(v)], _pos[idx(u)], _pos[idx(w)]);
            const Vec3 after = triangleNormal(pos, _pos[idx(u)], _pos[idx(w)]);
            const double afterNorm = norm(after);
            if (!(afterNorm > 0.)) {
                return false;
            }
            const double beforeNorm = norm(before);
            if (beforeNorm > 0. && dot(before, after) / (beforeNorm * afterNorm) <= kCollapseNormalCos) {
                return false;
            }
            for (std::int32_t x : { u, w }) {
                if (x == r || x == k) {
                    continue;
                }
                if (norm(sub(lpos, _lpos[idx(x)])) / (0.5 * (size + _size[idx(x)])) > kSplitLength) {
                    return false;
                }
            }
        }

        return true;
    };
    if (!facesHold(r, ringR)) {
        return false;
    }

    return !moveKept || facesHold(k, ringK);
} // Remesher::collapseAllowed

void
Remesher::collapse(std::int32_t h,
                   std::int32_t r,
                   std::int32_t k,
                   const Vec3& pos,
                   const Vec3& lpos,
                   double size)
{
    std::vector<std::int32_t> ringR;
    ring(r, ringR);
    for (std::int32_t e : ringR) {
        _fv[idx(e)] = k;
    }
    std::vector<std::int32_t> candidates(ringR);
    const std::int32_t faces[2] = { h, _twin[idx(h)] };
    std::int32_t opposite[2] = { -1, -1 };
    for (std::size_t i = 0; i < 2; ++i) {
        const std::int32_t e = faces[i];
        if (e < 0) {
            continue;
        }
        const std::int32_t e1 = nextHalfEdge(e);
        const std::int32_t e2 = prevHalfEdge(e);
        opposite[i] = _fv[idx(e2)];
        const std::int32_t x1 = _twin[idx(e1)];
        const std::int32_t x2 = _twin[idx(e2)];
        const std::uint8_t merged = _flag[idx(e1)] | _flag[idx(e2)];
        if (x1 >= 0) {
            link(x1, x2, merged);
            candidates.push_back(x1);
            candidates.push_back(nextHalfEdge(x1));
        } else if (x2 >= 0) {
            link(x2, -1, merged);
        }
        if (x2 >= 0) {
            candidates.push_back(x2);
            candidates.push_back(nextHalfEdge(x2));
        }
        _faceAlive[idx(e / 3)] = 0;
    }
    _alive[idx(r)] = 0;
    _pos[idx(k)] = pos;
    _lpos[idx(k)] = lpos;
    _size[idx(k)] = size;
    for (std::int32_t x : { k, opposite[0], opposite[1] }) {
        if (x < 0) {
            continue;
        }
        const std::int32_t current = _vout[idx(x)];
        if (current >= 0 && _faceAlive[idx(current / 3)] && _fv[idx(current)] == x) {
            continue;
        }
        for (std::int32_t e : candidates) {
            if (e >= 0 && _faceAlive[idx(e / 3)] && _fv[idx(e)] == x) {
                _vout[idx(x)] = e;
                break;
            }
        }
    }
} // Remesher::collapse

bool
Remesher::flipPass(bool delaunay)
{
    bool flipped = false;
    for (std::int32_t h = 0; h < static_cast<std::int32_t>(_fv.size()); ++h) {
        if (!_faceAlive[idx(h / 3)] || _twin[idx(h)] < h || _flag[idx(h)] != 0) {
            continue;
        }
        if (tryFlip(h, delaunay)) {
            flipped = true;
        }
    }

    return flipped;
}

bool
Remesher::tryFlip(std::int32_t h,
                  bool delaunay)
{
    const std::int32_t t = _twin[idx(h)];
    const std::int32_t a = _fv[idx(h)];
    const std::int32_t b = _fv[idx(nextHalfEdge(h))];
    const std::int32_t c = _fv[idx(prevHalfEdge(h))];
    const std::int32_t d = _fv[idx(prevHalfEdge(t))];
    if (c == d) {
        return false;
    }
    const Vec3& pa = _pos[idx(a)];
    const Vec3& pb = _pos[idx(b)];
    const Vec3& pc = _pos[idx(c)];
    const Vec3& pd = _pos[idx(d)];
    const Vec3 n0 = triangleNormal(pa, pb, pc);
    const Vec3 n1 = triangleNormal(pb, pa, pd);
    if (delaunay) {
        if (!(angleBetween(sub(pa, pc), sub(pb, pc)) + angleBetween(sub(pa, pd), sub(pb, pd)) > kPi + 1e-9)) {
            return false;
        }
        if (!(dot(normalized(n0), normalized(n1)) > kDelaunayFlatCos)) {
            return false;
        }
    }

    bool boundaryA = false;
    bool boundaryB = false;
    bool boundaryC = false;
    bool boundaryD = false;
    const int valenceA = valence(a, &boundaryA);
    const int valenceB = valence(b, &boundaryB);
    if (valenceA - 1 < (boundaryA ? 2 : 3) || valenceB - 1 < (boundaryB ? 2 : 3)) {
        return false;
    }
    std::vector<std::int32_t> ringC, nearC;
    neighbours(c, ringC, nearC, &boundaryC);
    if (std::find(nearC.begin(), nearC.end(), d) != nearC.end()) {
        return false;
    }
    if (!delaunay) {
        const int valenceC = static_cast<int>(nearC.size());
        const int valenceD = valence(d, &boundaryD);
        auto deviation = [this](std::int32_t v, int count, bool boundary) {
            return _kind[idx(v)] == kFixed ? 0 : std::abs(count - (boundary ? 4 : 6));
        };
        const int before = deviation(a, valenceA, boundaryA) + deviation(b, valenceB, boundaryB) + deviation(c, valenceC, boundaryC) + deviation(d, valenceD, boundaryD);
        const int after = deviation(a, valenceA - 1, boundaryA) + deviation(b, valenceB - 1, boundaryB) + deviation(c, valenceC + 1, boundaryC)
            + deviation(d, valenceD + 1, boundaryD);
        if (!(after < before)) {
            return false;
        }
    }

    const Vec3 reference = normalized(add(normalized(n0), normalized(n1)));
    const Vec3 m0 = normalized(triangleNormal(pc, pa, pd));
    const Vec3 m1 = normalized(triangleNormal(pd, pb, pc));
    if (!(dot(m0, reference) > kCollapseNormalCos) || !(dot(m1, reference) > kCollapseNormalCos) || !(dot(m0, m1) > 0.)) {
        return false;
    }
    flip(h);

    return true;
} // Remesher::tryFlip

void
Remesher::flip(std::int32_t h)
{
    const std::int32_t t = _twin[idx(h)];
    const std::int32_t h1 = nextHalfEdge(h);
    const std::int32_t h2 = prevHalfEdge(h);
    const std::int32_t t1 = nextHalfEdge(t);
    const std::int32_t t2 = prevHalfEdge(t);
    const std::int32_t a = _fv[idx(h)];
    const std::int32_t b = _fv[idx(h1)];
    const std::int32_t c = _fv[idx(h2)];
    const std::int32_t d = _fv[idx(t2)];
    const std::int32_t outerBC = _twin[idx(h1)];
    const std::int32_t outerCA = _twin[idx(h2)];
    const std::int32_t outerAD = _twin[idx(t1)];
    const std::int32_t outerDB = _twin[idx(t2)];
    const std::uint8_t flagBC = _flag[idx(h1)];
    const std::uint8_t flagCA = _flag[idx(h2)];
    const std::uint8_t flagAD = _flag[idx(t1)];
    const std::uint8_t flagDB = _flag[idx(t2)];
    _fv[idx(h)] = d;
    _fv[idx(h1)] = c;
    _fv[idx(h2)] = a;
    _fv[idx(t)] = c;
    _fv[idx(t1)] = d;
    _fv[idx(t2)] = b;
    link(h1, outerCA, flagCA);
    link(h2, outerAD, flagAD);
    link(t1, outerDB, flagDB);
    link(t2, outerBC, flagBC);
    link(h, t, 0);
    _vout[idx(a)] = h2;
    _vout[idx(b)] = t2;
    _vout[idx(c)] = h1;
    _vout[idx(d)] = t1;
}

void
Remesher::relaxPass()
{
    const double lambda = std::clamp(_p.smoothing, 0., 1.);
    std::vector<Vec3> nextPos(_pos);
    std::vector<Vec3> nextLpos(_lpos);
    std::vector<double> nextSize(_size);
    std::vector<std::int32_t> nextSeg(_seg);
    geoParallelFor(_pos.size(), [&](std::size_t v) {
        if (!_alive[v] || _kind[v] == kFixed) {
            return;
        }
        std::vector<std::int32_t> around;
        const bool boundary = ring(static_cast<std::int32_t>(v), around);
        const Vec3& p = _pos[v];
        if (_kind[v] == kFeature) {
            std::vector<std::int32_t> line;
            featureNeighbours(static_cast<std::int32_t>(v), around, boundary, line);
            if (line.size() != 2) {
                return;
            }
            const Vec3 target = lerp(p, lerp(_pos[idx(line[0])], _pos[idx(line[1])], 0.5), lambda);
            std::int32_t segment = _seg[v];
            double s = 0.;
            nextPos[v] = slide(target, &segment, &s);
            nextSeg[v] = segment;
            const Segment& l = _segments[idx(segment)];
            nextLpos[v] = lerp(_restPos[idx(l.a)], _restPos[idx(l.b)], s);
            nextSize[v] = (1. - s) * _srcSize[idx(l.a)] + s * _srcSize[idx(l.b)];

            return;
        }
        Vec3 target = p;
        if (boundary) {
            const Vec3& x = _pos[idx(_fv[idx(nextHalfEdge(around.front()))])];
            const Vec3& y = _pos[idx(_fv[idx(prevHalfEdge(around.back()))])];
            target = lerp(p, lerp(x, y, 0.5), lambda);
        } else {
            Vec3 weighted { 0., 0., 0. };
            Vec3 normal { 0., 0., 0. };
            double area = 0.;
            for (std::int32_t e : around) {
                const Vec3& q1 = _pos[idx(_fv[idx(nextHalfEdge(e))])];
                const Vec3& q2 = _pos[idx(_fv[idx(prevHalfEdge(e))])];
                const Vec3 n = triangleNormal(p, q1, q2);
                const double a = 0.5 * norm(n);
                normal = add(normal, n);
                area += a;
                weighted = add(weighted, scale(add(add(p, q1), q2), a / 3.));
            }
            if (area > 0.) {
                const Vec3 unit = normalized(normal);
                Vec3 move = sub(scale(weighted, 1. / area), p);
                move = sub(move, scale(unit, dot(move, unit)));
                target = add(p, scale(move, lambda));
            }
        }
        const GeoBVH::Hit hit = _bvh->closest(target, std::numeric_limits<double>::infinity(), filter());
        Vec3 lpos;
        double size = 0.;
        if (hit.primitive >= 0 && sampleSurface(hit, &lpos, &size)) {
            nextPos[v] = hit.position;
            nextLpos[v] = lpos;
            nextSize[v] = size;
        }
    });
    _pos.swap(nextPos);
    _lpos.swap(nextLpos);
    _size.swap(nextSize);
    _seg.swap(nextSeg);
} // Remesher::relaxPass

double
Remesher::ringMinAngle(std::int32_t v,
                       const std::vector<std::int32_t>& around,
                       const Vec3& p) const
{
    double worst = kPi;
    for (std::int32_t e : around) {
        const Vec3& q1 = _pos[idx(_fv[idx(nextHalfEdge(e))])];
        const Vec3& q2 = _pos[idx(_fv[idx(prevHalfEdge(e))])];
        const Vec3 before = triangleNormal(_pos[idx(v)], q1, q2);
        const Vec3 after = triangleNormal(p, q1, q2);
        if (!(dot(normalized(after), normalized(before)) > kCollapseNormalCos)) {
            return -1.;
        }
        worst = std::min({ worst, angleBetween(sub(q1, p), sub(q2, p)), angleBetween(sub(p, q1), sub(q2, q1)), angleBetween(sub(p, q2), sub(q1, q2)) });
    }

    return worst;
}

void
Remesher::shapePass()
{
    // Centroid relaxation settles on even spacing, not on good angles: near a pinned boundary it
    // can rest with a corner well under 30 degrees. Each interior point is pulled towards the
    // average of the apexes of equilateral triangles raised on its opposite edges, and the move is
    // kept only if the worst angle around the point improves.
    const double lambda = std::clamp(_p.smoothing, 0., 1.);
    if (!(lambda > 0.)) {
        return;
    }
    const double apexHeight = std::sqrt(3.) / 2.;
    std::vector<Vec3> candPos(_pos);
    std::vector<Vec3> candLpos(_lpos);
    std::vector<double> candSize(_size);
    std::vector<char> moved(_pos.size(), 0);
    geoParallelFor(_pos.size(), [&](std::size_t v) {
        if (!_alive[v] || _kind[v] != kInterior) {
            return;
        }
        std::vector<std::int32_t> around;
        if (ring(static_cast<std::int32_t>(v), around) || around.empty()) {
            return;
        }
        const Vec3& p = _pos[v];
        Vec3 sum { 0., 0., 0. };
        for (std::int32_t e : around) {
            const Vec3& q1 = _pos[idx(_fv[idx(nextHalfEdge(e))])];
            const Vec3& q2 = _pos[idx(_fv[idx(prevHalfEdge(e))])];
            const Vec3 edge = sub(q2, q1);
            const Vec3 mid = lerp(q1, q2, 0.5);
            Vec3 up = normalized(cross(triangleNormal(p, q1, q2), edge));
            if (dot(up, sub(p, mid)) < 0.) {
                up = scale(up, -1.);
            }
            sum = add(sum, add(mid, scale(up, apexHeight * norm(edge))));
        }
        const Vec3 target = lerp(p, scale(sum, 1. / static_cast<double>(around.size())), lambda);
        const GeoBVH::Hit hit = _bvh->closest(target, std::numeric_limits<double>::infinity(), filter());
        Vec3 lpos;
        double size = 0.;
        if (hit.primitive >= 0 && sampleSurface(hit, &lpos, &size)) {
            candPos[v] = hit.position;
            candLpos[v] = lpos;
            candSize[v] = size;
            moved[v] = 1;
        }
    });
    // Accepting in index order against the positions already accepted keeps every ring's worst
    // angle from getting worse, which a simultaneous move of neighbours cannot promise.
    std::vector<std::int32_t> around;
    for (std::size_t v = 0; v < _pos.size(); ++v) {
        if (!moved[v]) {
            continue;
        }
        ring(static_cast<std::int32_t>(v), around);
        const std::int32_t vertex = static_cast<std::int32_t>(v);
        if (ringMinAngle(vertex, around, candPos[v]) > ringMinAngle(vertex, around, _pos[v])) {
            _pos[v] = candPos[v];
            _lpos[v] = candLpos[v];
            _size[v] = candSize[v];
        }
    }
} // Remesher::shapePass

void
Remesher::remesh()
{
    for (int i = 0; i < _p.iterations && !_topologyError; ++i) {
        if (!_p.useInputPointsOnly) {
            splitPass();
        }
        collapsePass();
        flipPass(false);
        if (!_p.useInputPointsOnly) {
            relaxPass();
        }
    }
    if (_p.iterations > 0 && !_p.useInputPointsOnly) {
        // Splits and collapses keep reshaping the mesh until the last round, so the angles are
        // only settled here, with the point count fixed: as many rounds again as the user asked for.
        for (int round = 0; round < _p.iterations && !_topologyError; ++round) {
            for (int pass = 0; pass < kDelaunayPasses && !_topologyError && flipPass(true); ++pass) {
            }
            relaxPass();
            shapePass();
        }
    }
    if (_p.iterations > 0) {
        for (int pass = 0; pass < kDelaunayPasses && !_topologyError && flipPass(true); ++pass) {
        }
    }
}

bool
Remesher::write(GeoDetailBuilder& builder,
                std::string* error)
{
    if (_topologyError) {
        if (error) {
            *error = "GeoRemesh: the working mesh lost its connectivity around a point, which happens on input whose polygons overlap "
                     "or fold onto each other. Clean the input with GeoClean first.";
        }

        return false;
    }
    const GeoDetail& src = _src;
    const bool attached = !_p.detachFromNongroupGeometry;

    std::vector<GeoOffset> outPoint(_pos.size(), -1);
    std::vector<std::int32_t> fresh;
    for (std::size_t v = 0; v < _pos.size(); ++v) {
        if (!_alive[v]) {
            continue;
        }
        const GeoOffset origin = _origin[v];
        if (origin >= 0 && attached && _usedByOther[idx(origin)]) {
            outPoint[v] = origin;
        } else {
            fresh.push_back(static_cast<std::int32_t>(v));
        }
    }
    const GeoOffset firstPoint = fresh.empty() ? GeoOffset(-1) : builder.appendPoints(static_cast<GeoIndex>(fresh.size()));
    std::vector<char> exact(fresh.size(), 0);
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        const std::size_t v = idx(fresh[i]);
        outPoint[v] = firstPoint + static_cast<GeoOffset>(i);
        builder.setPointPosition(outPoint[v], _pos[v][0], _pos[v][1], _pos[v][2]);
        exact[i] = _origin[v] >= 0 && _pos[v] == _srcPos[idx(_origin[v])];
    }

    const std::string normalName = "N";
    const bool skipNormals = _p.recomputeNormals;
    auto skipped = [&](const std::string& name) {
        return (skipNormals && name == normalName) || (_p.outputMeshSize && name == _p.meshSizeName) || (_p.outputMeshQuality && name == _p.meshQualityName);
    };

    std::vector<PointSample> pointSamples(fresh.size());
    geoParallelFor(fresh.size(), [&](std::size_t i) {
        if (exact[i]) {
            return;
        }
        const GeoBVH::Hit hit = _bvh->closest(_pos[idx(fresh[i])], std::numeric_limits<double>::infinity(), filter());
        PointSample& sample = pointSamples[i];
        if (hit.primitive >= 0 && _bvh->vertexWeights(hit.primitive, hit.uv, sample.elements, sample.weights)) {
            const GeoOffset fallback = src.vertexPoint(sample.elements[0]);
            for (GeoOffset& e : sample.elements) {
                e = e >= 0 ? src.vertexPoint(e) : fallback;
            }
            sample.valid = true;
        }
    });
    for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassPoint); ++a) {
        const GeoAttribute& from = src.attribute(eGeoAttribClassPoint, a);
        if (from.name() == GeoDetail::kPositionName || skipped(from.name())) {
            continue;
        }
        GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPoint, from.name());
        if (!to) {
            continue;
        }
        for (std::size_t i = 0; i < fresh.size(); ++i) {
            const std::size_t out = idx(outPoint[idx(fresh[i])]);
            if (exact[i]) {
                geoCopyElement(*to, out, from, idx(_origin[idx(fresh[i])]));
            } else if (pointSamples[i].valid) {
                geoBlendElement(*to, out, from, pointSamples[i].elements, pointSamples[i].weights);
            }
        }
    }
    for (const std::string& name : src.groupNames(eGeoAttribClassPoint)) {
        const GeoElementGroup* from = src.findGroup(eGeoAttribClassPoint, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPoint, name);
        if (!from || !to) {
            continue;
        }
        for (std::size_t i = 0; i < fresh.size(); ++i) {
            const GeoOffset best = exact[i] ? _origin[idx(fresh[i])] : largestOf(pointSamples[i]);
            to->set(outPoint[idx(fresh[i])], best >= 0 && from->contains(best));
        }
    }

    std::vector<std::int32_t> faces;
    for (std::size_t f = 0; f < _faceAlive.size(); ++f) {
        if (_faceAlive[f]) {
            faces.push_back(static_cast<std::int32_t>(f));
        }
    }
    _outputTriangles = faces.size();
    const std::vector<std::int32_t> counts(faces.size(), 3);
    std::vector<GeoOffset> corners;
    corners.reserve(faces.size() * 3);
    for (std::int32_t f : faces) {
        for (std::size_t k = 0; k < 3; ++k) {
            corners.push_back(outPoint[idx(_fv[idx(f) * 3 + k])]);
        }
    }
    const GeoOffset firstPrim = faces.empty() ? GeoOffset(-1) : builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    auto centroidOf = [this](std::int32_t f) {
        const std::size_t base = idx(f) * 3;

        return scale(add(add(_pos[idx(_fv[base])], _pos[idx(_fv[base + 1])]), _pos[idx(_fv[base + 2])]), 1. / 3.);
    };

    if (!faces.empty()) {
        std::vector<GeoOffset> facePrim(faces.size(), -1);
        geoParallelFor(faces.size(), [&](std::size_t i) {
            const GeoBVH::Hit hit = _bvh->closest(centroidOf(faces[i]), std::numeric_limits<double>::infinity(), filter());
            if (hit.primitive >= 0) {
                facePrim[i] = src.primitiveMap().offsetFromIndex(hit.primitive);
            }
        });
        for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassPrimitive); ++a) {
            const GeoAttribute& from = src.attribute(eGeoAttribClassPrimitive, a);
            if (skipped(from.name())) {
                continue;
            }
            GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPrimitive, from.name());
            if (!to) {
                continue;
            }
            for (std::size_t i = 0; i < faces.size(); ++i) {
                if (facePrim[i] >= 0) {
                    geoCopyElement(*to, idx(firstPrim) + i, from, idx(facePrim[i]));
                }
            }
        }
        for (const std::string& name : src.groupNames(eGeoAttribClassPrimitive)) {
            const GeoElementGroup* from = src.findGroup(eGeoAttribClassPrimitive, name);
            GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPrimitive, name);
            if (!from || !to) {
                continue;
            }
            for (std::size_t i = 0; i < faces.size(); ++i) {
                to->set(firstPrim + static_cast<GeoOffset>(i), facePrim[i] >= 0 && from->contains(facePrim[i]));
            }
        }

        bool vertexData = !src.groupNames(eGeoAttribClassVertex).empty();
        for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassVertex); ++a) {
            vertexData = vertexData || !skipped(src.attribute(eGeoAttribClassVertex, a).name());
        }
        if (vertexData) {
            std::vector<PointSample> cornerSamples(faces.size() * 3);
            geoParallelFor(faces.size(), [&](std::size_t i) {
                const Vec3 centroid = centroidOf(faces[i]);
                for (std::size_t k = 0; k < 3; ++k) {
                    const Vec3& p = _pos[idx(_fv[idx(faces[i]) * 3 + k])];
                    const GeoBVH::Hit hit = _bvh->closest(lerp(p, centroid, kCornerNudge), std::numeric_limits<double>::infinity(), filter());
                    PointSample& sample = cornerSamples[i * 3 + k];
                    if (hit.primitive >= 0 && _bvh->vertexWeights(hit.primitive, hit.uv, sample.elements, sample.weights)) {
                        for (GeoOffset& e : sample.elements) {
                            if (e < 0) {
                                e = sample.elements[0];
                            }
                        }
                        sample.valid = true;
                    }
                }
            });
            const GeoDetail& out = builder.detail();
            std::vector<GeoOffset> outVertices(faces.size() * 3);
            for (std::size_t i = 0; i < faces.size(); ++i) {
                const GeoVertexRange range = out.primitiveVertices(firstPrim + static_cast<GeoOffset>(i));
                for (std::size_t k = 0; k < 3; ++k) {
                    outVertices[i * 3 + k] = range.start + static_cast<GeoOffset>(k);
                }
            }
            for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassVertex); ++a) {
                const GeoAttribute& from = src.attribute(eGeoAttribClassVertex, a);
                if (skipped(from.name())) {
                    continue;
                }
                GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassVertex, from.name());
                if (!to) {
                    continue;
                }
                for (std::size_t i = 0; i < outVertices.size(); ++i) {
                    if (cornerSamples[i].valid) {
                        geoBlendElement(*to, idx(outVertices[i]), from, cornerSamples[i].elements, cornerSamples[i].weights);
                    }
                }
            }
            for (const std::string& name : src.groupNames(eGeoAttribClassVertex)) {
                const GeoElementGroup* from = src.findGroup(eGeoAttribClassVertex, name);
                GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassVertex, name);
                if (!from || !to) {
                    continue;
                }
                for (std::size_t i = 0; i < outVertices.size(); ++i) {
                    const GeoOffset best = largestOf(cornerSamples[i]);
                    to->set(outVertices[i], best >= 0 && from->contains(best));
                }
            }
        }
    }

    if (_p.outputMeshSize && !isBlank(_p.meshSizeName)) {
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { _p.meshSizeName, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
        for (std::size_t v = 0; v < _pos.size(); ++v) {
            if (outPoint[v] >= 0) {
                const double size = _size[v];
                geoWriteNumeric(attribute, idx(outPoint[v]), std::span<const double>(&size, 1));
            }
        }
    }
    if (_p.outputMeshQuality && !isBlank(_p.meshQualityName) && !faces.empty()) {
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { _p.meshQualityName, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
        for (std::size_t i = 0; i < faces.size(); ++i) {
            const std::size_t base = idx(faces[i]) * 3;
            const Vec3& p0 = _pos[idx(_fv[base])];
            const Vec3& p1 = _pos[idx(_fv[base + 1])];
            const Vec3& p2 = _pos[idx(_fv[base + 2])];
            const double lengths = distance2(p0, p1) + distance2(p1, p2) + distance2(p2, p0);
            const double quality = lengths > 0. ? 2. * std::sqrt(3.) * norm(triangleNormal(p0, p1, p2)) / lengths : 0.;
            geoWriteNumeric(attribute, idx(firstPrim) + i, std::span<const double>(&quality, 1));
        }
    }

    std::vector<std::array<std::int32_t, 2>> featureEdges;
    for (std::int32_t f : faces) {
        for (std::int32_t k = 0; k < 3; ++k) {
            const std::int32_t h = f * 3 + k;
            const std::int32_t t = _twin[idx(h)];
            if ((_flag[idx(h)] & kEdgeFeature) && (t < 0 || t > h)) {
                featureEdges.push_back({ _fv[idx(h)], _fv[idx(nextHalfEdge(h))] });
            }
        }
    }
    if (_p.outputHardEdges && !isBlank(_p.hardEdgesName)) {
        GeoEdgeGroup& group = builder.addEdgeGroup(_p.hardEdgesName);
        for (const std::array<std::int32_t, 2>& e : featureEdges) {
            group.add(outPoint[idx(e[0])], outPoint[idx(e[1])]);
        }
    }
    std::vector<std::pair<GeoEdge, GeoEdge>> lineage;
    if (!src.edgeGroupNames().empty()) {
        for (const std::array<std::int32_t, 2>& e : featureEdges) {
            const std::int32_t segment = segmentNear(e[0], e[1], lerp(_pos[idx(e[0])], _pos[idx(e[1])], 0.5));
            if (segment >= 0) {
                const Segment& line = _segments[idx(segment)];
                lineage.push_back({ GeoEdge(line.a, line.b), GeoEdge(outPoint[idx(e[0])], outPoint[idx(e[1])]) });
            }
        }
    }

    std::vector<GeoOffset> removed(_groupPrims);
    if (attached) {
        struct Inserted {
            std::int32_t segment;
            double t;
            GeoOffset point;
        };
        std::vector<Inserted> inserted;
        for (std::size_t v = 0; v < _pos.size(); ++v) {
            if (_alive[v] && _kind[v] == kFeature && _seg[v] >= 0 && _segments[idx(_seg[v])].border) {
                double t = 0.;
                onSegment(_pos[v], _seg[v], &t);
                inserted.push_back({ _seg[v], t, outPoint[v] });
            }
        }
        if (!inserted.empty()) {
            std::sort(inserted.begin(), inserted.end(), [](const Inserted& l, const Inserted& r) { return std::tie(l.segment, l.t, l.point) < std::tie(r.segment, r.t, r.point); });
            struct Corner {
                GeoOffset point;
                GeoOffset v0;
                GeoOffset v1;
                double t;
            };
            std::vector<GeoOffset> rebuilt;
            std::vector<std::vector<Corner>> rebuiltCorners;
            src.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                if (_inGroup[idx(prim)] || src.primitiveType(prim) != eGeoPrimitivePolygon) {
                    return;
                }
                const GeoVertexRange range = src.primitiveVertices(prim);
                if (range.count < 3) {
                    return;
                }
                std::vector<Corner> list;
                bool changed = false;
                for (GeoOffset c = 0; c < range.count; ++c) {
                    const GeoOffset v0 = range.start + c;
                    const GeoOffset v1 = range.start + (c + 1) % range.count;
                    const GeoOffset a = src.vertexPoint(v0);
                    const GeoOffset b = src.vertexPoint(v1);
                    list.push_back({ a, v0, v0, 0. });
                    if (a == b || !_groupPoint[idx(a)] || !_groupPoint[idx(b)]) {
                        continue;
                    }
                    const std::int32_t s = findSegment(a, b);
                    if (s < 0 || !_segments[idx(s)].border) {
                        continue;
                    }
                    auto lower = std::lower_bound(inserted.begin(), inserted.end(), s, [](const Inserted& e, std::int32_t key) { return e.segment < key; });
                    auto upper = lower;
                    while (upper != inserted.end() && upper->segment == s) {
                        ++upper;
                    }
                    if (lower == upper) {
                        continue;
                    }
                    changed = true;
                    const bool reversed = a != _segments[idx(s)].a;
                    std::vector<Corner> run;
                    for (auto it = lower; it != upper; ++it) {
                        run.push_back({ it->point, v0, v1, reversed ? 1. - it->t : it->t });
                    }
                    if (reversed) {
                        std::reverse(run.begin(), run.end());
                    }
                    list.insert(list.end(), run.begin(), run.end());
                }
                if (changed) {
                    rebuilt.push_back(prim);
                    rebuiltCorners.push_back(std::move(list));
                }
            });
            if (!rebuilt.empty()) {
                std::vector<std::int32_t> rebuiltCounts;
                std::vector<GeoOffset> rebuiltPoints;
                for (const std::vector<Corner>& list : rebuiltCorners) {
                    rebuiltCounts.push_back(static_cast<std::int32_t>(list.size()));
                    for (const Corner& c : list) {
                        rebuiltPoints.push_back(c.point);
                    }
                }
                const GeoOffset first = builder.appendPrimitives(eGeoPrimitivePolygon, rebuiltCounts, rebuiltPoints);
                for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassPrimitive); ++a) {
                    const GeoAttribute& from = src.attribute(eGeoAttribClassPrimitive, a);
                    GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPrimitive, from.name());
                    if (!to) {
                        continue;
                    }
                    for (std::size_t i = 0; i < rebuilt.size(); ++i) {
                        geoCopyElement(*to, idx(first) + i, from, idx(rebuilt[i]));
                    }
                }
                for (const std::string& name : src.groupNames(eGeoAttribClassPrimitive)) {
                    const GeoElementGroup* from = src.findGroup(eGeoAttribClassPrimitive, name);
                    GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPrimitive, name);
                    if (!from || !to) {
                        continue;
                    }
                    for (std::size_t i = 0; i < rebuilt.size(); ++i) {
                        to->set(first + static_cast<GeoOffset>(i), from->contains(rebuilt[i]));
                    }
                }
                const GeoDetail& out = builder.detail();
                std::vector<GeoOffset> targets;
                std::vector<const Corner*> sources;
                for (std::size_t i = 0; i < rebuilt.size(); ++i) {
                    const GeoVertexRange range = out.primitiveVertices(first + static_cast<GeoOffset>(i));
                    for (GeoOffset c = 0; c < range.count; ++c) {
                        targets.push_back(range.start + c);
                        sources.push_back(&rebuiltCorners[i][idx(c)]);
                    }
                }
                for (std::size_t a = 0; a < src.attributeCount(eGeoAttribClassVertex); ++a) {
                    const GeoAttribute& from = src.attribute(eGeoAttribClassVertex, a);
                    GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassVertex, from.name());
                    if (!to) {
                        continue;
                    }
                    for (std::size_t i = 0; i < targets.size(); ++i) {
                        const Corner& c = *sources[i];
                        const std::array<GeoOffset, 2> offsets { c.v0, c.v1 };
                        const std::array<double, 2> weights { 1. - c.t, c.t };
                        geoBlendElement(*to, idx(targets[i]), from, offsets, weights);
                    }
                }
                for (const std::string& name : src.groupNames(eGeoAttribClassVertex)) {
                    const GeoElementGroup* from = src.findGroup(eGeoAttribClassVertex, name);
                    GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassVertex, name);
                    if (!from || !to) {
                        continue;
                    }
                    for (std::size_t i = 0; i < targets.size(); ++i) {
                        const Corner& c = *sources[i];
                        to->set(targets[i], from->contains(c.t < 0.5 ? c.v0 : c.v1));
                    }
                }
                removed.insert(removed.end(), rebuilt.begin(), rebuilt.end());
            }
        }
    }

    if (_p.recomputeNormals && !faces.empty()) {
        GeoNormalsParams normals;
        if (src.findAttribute(eGeoAttribClassPoint, normalName)) {
            normals.target = eGeoNormalsTargetPoints;
        } else if (src.findAttribute(eGeoAttribClassPrimitive, normalName)) {
            normals.target = eGeoNormalsTargetPrimitives;
        } else {
            normals.target = eGeoNormalsTargetVertices;
        }
        normals.weighting = eGeoNormalsWeightingArea;
        normals.cuspAngleDegrees = _p.hardenByAngle ? _p.hardAngle : 180.;
        const long long first = static_cast<long long>(builder.detail().primitiveMap().indexFromOffset(firstPrim));
        const long long last = first + static_cast<long long>(faces.size()) - 1;
        normals.group = last > first ? std::to_string(first) + "-" + std::to_string(last) : std::to_string(first);
        if (!GeoNormals::computeNormals(builder, normals, error)) {
            return false;
        }
    }

    builder.deletePrimitives(removed, false);
    std::vector<GeoOffset> unused;
    for (std::size_t p = 0; p < _groupPoint.size(); ++p) {
        if (_groupPoint[p] && !_usedByOther[p]) {
            unused.push_back(static_cast<GeoOffset>(p));
        }
    }
    if (!unused.empty()) {
        builder.deletePoints(unused, eGeoPointDeleteDegenerate);
    }
    geoRemapEdgeGroups(builder, src, _groupPoint, lineage);

    return true;
} // Remesher::write
} // namespace

bool
geoRemesh(GeoDetailBuilder& detail,
          const GeoDetail* rest,
          const GeoRemeshParams& params,
          std::string* errorMessage,
          std::string* infoMessage)
{
    if (infoMessage) {
        infoMessage->clear();
    }
    if (params.iterations < 0) {
        if (errorMessage) {
            *errorMessage = "GeoRemesh: Iterations must not be negative.";
        }

        return false;
    }
    const GeoDetail source = detail.detail();
    Remesher remesher(source, rest, params);
    if (!remesher.analyse(errorMessage)) {
        return false;
    }
    if (remesher.empty()) {
        if (infoMessage) {
            *infoMessage = "No polygons to remesh.";
        }

        return true;
    }
    if (!remesher.build(errorMessage)) {
        return false;
    }
    remesher.remesh();
    if (!remesher.write(detail, errorMessage)) {
        return false;
    }
    if (infoMessage) {
        *infoMessage = "Remeshed " + std::to_string(remesher.inputPolygonCount()) + " polygons into " + std::to_string(remesher.outputTriangleCount()) + " triangles.";
    }

    return true;
}

GeoRemesh::GeoRemesh(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoRemesh::~GeoRemesh()
{
}

const NodeSpec*
GeoRemesh::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoRemesh::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    GeoAttribOps::GeoOpsKnobParent parent = page;

    auto makeString = [this, &parent](const QString& label, const char* name, const QString& toolTip, const std::string& defaultValue) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
    auto makeToggle = [this, &parent](const QString& label, const char* name, const QString& toolTip, bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
    auto makeDouble = [this, &parent](const QString& label, const char* name, const QString& toolTip, double defaultValue, double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(displayMaximum);
        parent.addKnob(knob);

        return knob;
    };
    auto makeChoice = [this, &parent](const QString& label, const char* name, const QString& toolTip, const std::vector<ChoiceOption>& options, int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };

    _group.declare(this, parent, kGeoRemeshParamGroup, nullptr, { { eGeoSelectionClassPrimitives }, eGeoSelectionClassPrimitives },
                   tr("The polygons to remesh."));

    GeoAttribOps::geoOpsAddSeparator(this, page, "iterationsSeparator");
    {
        KnobIntPtr knob = createKnob<KnobInt>(tr("Iterations").toStdString());
        knob->setName(kGeoRemeshParamIterations);
        knob->setHintToolTip(tr("How many rounds of splitting, collapsing, flipping and smoothing to run. More rounds give more even triangles; "
                                "the first few matter most. 0 only triangulates the polygons, which is useful to measure them with Output "
                                "Mesh Size and Output Mesh Quality.")
                                 .toStdString());
        knob->setDefaultValue(3);
        knob->setMinimum(0);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(10);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
        _iterations = knob;
    }
    _smoothing = makeDouble(tr("Smoothing"), kGeoRemeshParamSmoothing,
                            tr("How far each round moves points towards the middle of their neighbours, along the surface. Higher gives "
                               "more equilateral triangles and smoother attributes."),
                            0.5, 1.);
    if (const KnobDoublePtr knob = _smoothing.lock()) {
        knob->setMaximum(1.);
    }

    const KnobGroupPtr elementSizeGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Element Size"), "elementSize", true);
    parent = elementSizeGroup;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Aim for Target Size everywhere.").toStdString()));
        options.push_back(ChoiceOption("adaptive", tr("Adaptive").toStdString(),
                                       tr("Use shorter edges where the surface curves more, set by Relative Density.").toStdString()));
        _edgeLengths = makeChoice(tr("Edge Lengths"), kGeoRemeshParamEdgeLengths, tr("How the target edge length is chosen."), options,
                                  static_cast<int>(eGeoRemeshEdgeLengthsUniform));
    }
    _sizeRelativeToMean = makeToggle(tr("Size Relative To Mean"), kGeoRemeshParamSizeRelativeToMean,
                                     tr("Read Target Size, Min Size and Max Size as multiples of the input's mean edge length. Off reads them as "
                                        "lengths."),
                                     true);
    _targetSize = makeDouble(tr("Target Size"), kGeoRemeshParamTargetSize, tr("The edge length to aim for in Uniform mode."), 1., 10.);
    _useMaxSize = makeToggle(tr("Use Max Size"), kGeoRemeshParamUseMaxSize, tr("In Adaptive mode, limit how long edges get."), false);
    _maxSize = makeDouble(tr("Max Size"), kGeoRemeshParamMaxSize, tr("The longest edge length allowed in Adaptive mode."), 4., 10.);
    _useMinSize = makeToggle(tr("Use Min Size"), kGeoRemeshParamUseMinSize, tr("In Adaptive mode, limit how short edges get."), false);
    _minSize = makeDouble(tr("Min Size"), kGeoRemeshParamMinSize, tr("The shortest edge length allowed in Adaptive mode."), 0.25, 10.);
    _relativeDensity = makeDouble(tr("Relative Density"), kGeoRemeshParamRelativeDensity,
                                  tr("In Adaptive mode, how densely curved areas are sampled. At 1 a sphere gets about 16 points, at 2 about "
                                     "32, whatever its size."),
                                  1., 10.);
    _gradation = makeDouble(tr("Gradation"), kGeoRemeshParamGradation,
                            tr("How quickly edge lengths may grow from one triangle to the next, in Adaptive mode or with Mesh Size "
                               "Attribute. Small sizes spread out to their neighbours to honour it; 0 makes every edge as short as the "
                               "shortest."),
                            0.25, 1.);

    const KnobGroupPtr sizeAttributesGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Size Attributes"), "sizeAttributes", false);
    parent = sizeAttributesGroup;
    _meshSizeAttribute = makeString(tr("Mesh Size Attribute"), kGeoRemeshParamMeshSizeAttribute,
                                    tr("A numeric point attribute giving the edge length wanted at each input point, in place of Target Size "
                                       "or the curvature. Empty uses none."),
                                    std::string());
    _minSizeAttribute = makeString(tr("Min Size Attribute"), kGeoRemeshParamMinSizeAttribute,
                                   tr("A numeric point attribute giving the shortest edge length allowed at each input point."), std::string());
    _maxSizeAttribute = makeString(tr("Max Size Attribute"), kGeoRemeshParamMaxSizeAttribute,
                                   tr("A numeric point attribute giving the longest edge length allowed at each input point."), std::string());

    const KnobGroupPtr constraintsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Constraints"), "constraints", false);
    parent = constraintsGroup;
    _hardEdgesGroup = makeString(tr("Hard Edges Group"), kGeoRemeshParamHardEdgesGroup,
                                 tr("Edges kept as lines in the output, as an edge pattern (point paths such as p3-4-5, edge groups). They may "
                                    "be split into shorter edges but their shape stays. Empty hardens none."),
                                 std::string());
    _hardPointsGroup = makeString(tr("Hard Points Group"), kGeoRemeshParamHardPointsGroup,
                                  tr("Points kept exactly where they are in the output, as a point group pattern. Empty keeps none."), std::string());
    _hardenByAngle = makeToggle(tr("Harden By Angle"), kGeoRemeshParamHardenByAngle,
                                tr("Also harden every edge whose two polygons meet at more than Hard Angle."), true);
    _hardAngle = makeDouble(tr("Hard Angle"), kGeoRemeshParamHardAngle,
                            tr("In degrees. With Harden By Angle, edges whose polygons turn by more than this are hard. A point where a "
                               "boundary or a line of hard edges turns by more than this stays where it is, as a corner."),
                            60., 180.);
    if (const KnobDoublePtr knob = _hardAngle.lock()) {
        knob->setMaximum(180.);
    }
    GeoAttribOps::geoOpsAddSeparator(this, constraintsGroup, "boundarySeparator");
    _preserveBoundary = makeToggle(tr("Preserve Boundary"), kGeoRemeshParamPreserveBoundary,
                                   tr("Keep unshared edges as lines the new points slide along. Off lets the boundary move and smooth with the "
                                      "rest of the surface."),
                                   true);
    _boundaryDeviation = makeDouble(tr("Boundary Deviation"), kGeoRemeshParamBoundaryDeviation,
                                    tr("How much detail of boundaries and hard edge lines to keep. A point whose line turns by more than this "
                                       "times the line's average turn stays where it is. Lower keeps more detail."),
                                    2., 10.);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Use Boundary Deviation everywhere.").toStdString()));
        options.push_back(ChoiceOption("scaleByAttribute", tr("Scale By Attribute").toStdString(),
                                       tr("Multiply Boundary Deviation by Boundary Deviation Attribute at each point.").toStdString()));
        _boundaryDeviationMode = makeChoice(tr("Boundary Deviation Mode"), kGeoRemeshParamBoundaryDeviationMode,
                                            tr("Whether Boundary Deviation is the same everywhere or scaled per point."), options,
                                            static_cast<int>(eGeoRemeshBoundaryDeviationUniform));
    }
    _boundaryDeviationAttribute = makeString(tr("Boundary Deviation Attribute"), kGeoRemeshParamBoundaryDeviationAttribute,
                                             tr("A numeric point attribute whose first component scales Boundary Deviation."), std::string());
    GeoAttribOps::geoOpsAddSeparator(this, constraintsGroup, "uvSeamsSeparator");
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("resample", tr("Resample").toStdString(),
                                       tr("Keep uv seams as hard lines, resampled into edges of the target size.").toStdString()));
        options.push_back(ChoiceOption("harden", tr("Harden").toStdString(),
                                       tr("Keep the edges of uv seams exactly as they are: they are not split and their points do not move.").toStdString()));
        _uvSeams = makeChoice(tr("UV Seams"), kGeoRemeshParamUVSeams,
                              tr("What to do with uv seams, edges where UV Attribute differs between the polygons on either side. A seam "
                                 "in any other vertex attribute is always kept as a hard line and resampled."),
                              options, static_cast<int>(eGeoRemeshUVSeamsResample));
    }
    _uvAttribute = makeString(tr("UV Attribute"), kGeoRemeshParamUVAttribute, tr("The vertex attribute whose seams Harden keeps exactly."), "uv");
    GeoAttribOps::geoOpsAddSeparator(this, constraintsGroup, "inputPointsSeparator");
    _useInputPointsOnly = makeToggle(tr("Use Input Points Only"), kGeoRemeshParamUseInputPointsOnly,
                                     tr("Only remove points and flip edges: every output point is an input point, unmoved. This limits how good "
                                        "the triangles can get."),
                                     false);
    _detachFromNongroupGeometry = makeToggle(tr("Detach From Nongroup Geometry"), kGeoRemeshParamDetachFromNongroupGeometry,
                                             tr("Cut the remeshed polygons free of the polygons outside the group. Off keeps them connected: the "
                                                "points they share stay put, and polygons outside the group gain the points added along their "
                                                "shared edges."),
                                             false);

    const KnobGroupPtr outputGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Output"), "output", false);
    parent = outputGroup;
    _recomputeNormals = makeToggle(tr("Recompute Normals"), kGeoRemeshParamRecomputeNormals,
                                   tr("Compute new normals N for the remeshed triangles, on the class the input's N is on (vertices when it "
                                      "has none), keeping edges sharper than Hard Angle hard. Off interpolates N like any other attribute."),
                                   true);
    GeoAttribOps::geoOpsAddSeparator(this, outputGroup, "outputNamesSeparator");
    _outputHardEdges = makeToggle(tr("Output Hard Edges"), kGeoRemeshParamOutputHardEdges,
                                  tr("Write the hard edges of the output, boundaries and hardened uv seams included, to an edge group."),
                                  false);
    _hardEdgesName = makeString(tr("Hard Edges Name"), kGeoRemeshParamHardEdgesName, tr("The edge group Output Hard Edges writes."), "hardedges");
    _outputMeshSize = makeToggle(tr("Output Mesh Size"), kGeoRemeshParamOutputMeshSize,
                                 tr("Write the target edge length at each output point, after Gradation, to a point attribute."), false);
    _meshSizeName = makeString(tr("Mesh Size Name"), kGeoRemeshParamMeshSizeName, tr("The point attribute Output Mesh Size writes."), "meshsize");
    _outputMeshQuality = makeToggle(tr("Output Mesh Quality"), kGeoRemeshParamOutputMeshQuality,
                                    tr("Write the quality of each triangle to a primitive attribute: 1 for equilateral, towards 0 for long thin "
                                       "triangles."),
                                    false);
    _meshQualityName = makeString(tr("Mesh Quality Name"), kGeoRemeshParamMeshQualityName, tr("The primitive attribute Output Mesh Quality writes."),
                                  "quality");

    updateEnabled();
} // GeoRemesh::initializeKnobs

void
GeoRemesh::updateEnabled()
{
    auto on = [](const KnobBoolWPtr& weak) {
        const KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    auto choice = [](const KnobChoiceWPtr& weak) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValue() : 0;
    };
    auto enable = [](const auto& weak, bool enabled) {
        if (const auto knob = weak.lock()) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    const bool adaptive = choice(_edgeLengths) == static_cast<int>(eGeoRemeshEdgeLengthsAdaptive);
    enable(_uvAttribute, choice(_uvSeams) == static_cast<int>(eGeoRemeshUVSeamsHarden));
    enable(_boundaryDeviationAttribute, choice(_boundaryDeviationMode) == static_cast<int>(eGeoRemeshBoundaryDeviationScaleByAttribute));
    enable(_hardAngle, on(_hardenByAngle));
    enable(_smoothing, !on(_useInputPointsOnly));
    enable(_targetSize, !adaptive);
    enable(_useMaxSize, adaptive);
    enable(_maxSize, adaptive && on(_useMaxSize));
    enable(_useMinSize, adaptive);
    enable(_minSize, adaptive && on(_useMinSize));
    enable(_relativeDensity, adaptive);
    enable(_hardEdgesName, on(_outputHardEdges));
    enable(_meshSizeName, on(_outputMeshSize));
    enable(_meshQualityName, on(_outputMeshQuality));
}

void
GeoRemesh::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoRemesh::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    for (const KnobChoiceWPtr& weak : { _uvSeams, _boundaryDeviationMode, _edgeLengths }) {
        const KnobChoicePtr knob = weak.lock();
        if (knob && k == knob.get()) {
            updateEnabled();

            return true;
        }
    }
    for (const KnobBoolWPtr& weak : { _hardenByAngle, _useInputPointsOnly, _useMaxSize, _useMinSize, _outputHardEdges, _outputMeshSize, _outputMeshQuality }) {
        const KnobBoolPtr knob = weak.lock();
        if (knob && k == knob.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoRemeshParams
GeoRemesh::readParams(double time,
                      ViewSpec view) const
{
    GeoRemeshParams p;
    auto text = [time, view](const KnobStringWPtr& weak, std::string* out) {
        if (const KnobStringPtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    auto flag = [time, view](const KnobBoolWPtr& weak, bool* out) {
        if (const KnobBoolPtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    auto number = [time, view](const KnobDoubleWPtr& weak, double* out) {
        if (const KnobDoublePtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    auto choice = [time, view](const KnobChoiceWPtr& weak, int count, int fallback) {
        if (const KnobChoicePtr knob = weak.lock()) {
            const int value = knob->getValueAtTime(time, 0, view);
            if (value >= 0 && value < count) {
                return value;
            }
        }

        return fallback;
    };
    p.group = _group.pattern(time, view);
    text(_hardEdgesGroup, &p.hardEdgesGroup);
    text(_hardPointsGroup, &p.hardPointsGroup);
    flag(_hardenByAngle, &p.hardenByAngle);
    number(_hardAngle, &p.hardAngle);
    flag(_preserveBoundary, &p.preserveBoundary);
    p.uvSeams = static_cast<GeoRemeshUVSeamsEnum>(choice(_uvSeams, 2, static_cast<int>(eGeoRemeshUVSeamsResample)));
    text(_uvAttribute, &p.uvAttribute);
    if (const KnobIntPtr knob = _iterations.lock()) {
        p.iterations = knob->getValueAtTime(time, 0, view);
    }
    number(_smoothing, &p.smoothing);
    number(_boundaryDeviation, &p.boundaryDeviation);
    p.boundaryDeviationMode = static_cast<GeoRemeshBoundaryDeviationModeEnum>(choice(_boundaryDeviationMode, 2, static_cast<int>(eGeoRemeshBoundaryDeviationUniform)));
    text(_boundaryDeviationAttribute, &p.boundaryDeviationAttribute);
    flag(_useInputPointsOnly, &p.useInputPointsOnly);
    flag(_detachFromNongroupGeometry, &p.detachFromNongroupGeometry);
    flag(_recomputeNormals, &p.recomputeNormals);
    p.edgeLengths = static_cast<GeoRemeshEdgeLengthsEnum>(choice(_edgeLengths, 2, static_cast<int>(eGeoRemeshEdgeLengthsUniform)));
    flag(_sizeRelativeToMean, &p.sizeRelativeToMean);
    number(_targetSize, &p.targetSize);
    flag(_useMaxSize, &p.useMaxSize);
    number(_maxSize, &p.maxSize);
    flag(_useMinSize, &p.useMinSize);
    number(_minSize, &p.minSize);
    number(_relativeDensity, &p.relativeDensity);
    number(_gradation, &p.gradation);
    text(_meshSizeAttribute, &p.meshSizeAttribute);
    text(_minSizeAttribute, &p.minSizeAttribute);
    text(_maxSizeAttribute, &p.maxSizeAttribute);
    flag(_outputHardEdges, &p.outputHardEdges);
    text(_hardEdgesName, &p.hardEdgesName);
    flag(_outputMeshSize, &p.outputMeshSize);
    text(_meshSizeName, &p.meshSizeName);
    flag(_outputMeshQuality, &p.outputMeshQuality);
    text(_meshQualityName, &p.meshQualityName);

    return p;
} // GeoRemesh::readParams

StatusEnum
GeoRemesh::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    const GeoRemeshParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr rest = args.getInputDetail(1);
    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&params, &rest, &info](GeoDetailBuilder& detail, std::string* error) { return geoRemesh(detail, rest.get(), params, error, &info) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (info.empty()) {
            clearPersistentMessage(false);
        } else {
            if (const NodePtr infoNode = getNode()) {
                infoNode->setQuietInfoMessage(info);
            }
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
