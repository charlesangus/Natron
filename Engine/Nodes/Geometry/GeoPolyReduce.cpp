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

#include "GeoPolyReduce.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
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
#include "Engine/Geo/GeoHalfEdge.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoQuadric.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

// A collapse may tilt a neighbouring triangle by up to about 87 degrees; beyond that it is
// treated as a flip, which also keeps near-degenerate slivers out.
constexpr double kFlipCos = 0.05;
constexpr double kQuadPlanarCos = 0.9;
constexpr double kQuadMinCornerSin = 0.05;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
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

Vec3
triangleNormal(const Vec3& a,
               const Vec3& b,
               const Vec3& c)
{
    return cross(sub(b, a), sub(c, a));
}

bool
isBlank(const std::string& pattern)
{
    return geoSplitPattern(pattern).empty();
}

/** Ear clipping in the plane of the polygon's Newell normal; falls back to a fan when no ear is found. */
void
triangulatePolygon(const std::vector<Vec3>& points,
                   std::vector<std::array<int, 3>>& out)
{
    out.clear();
    const int n = static_cast<int>(points.size());
    if (n == 3) {
        out.push_back({ 0, 1, 2 });

        return;
    }
    Vec3 normal { 0., 0., 0. };
    for (int i = 0; i < n; ++i) {
        const Vec3& c = points[static_cast<std::size_t>(i)];
        const Vec3& x = points[static_cast<std::size_t>((i + 1) % n)];
        normal[0] += (c[1] - x[1]) * (c[2] + x[2]);
        normal[1] += (c[2] - x[2]) * (c[0] + x[0]);
        normal[2] += (c[0] - x[0]) * (c[1] + x[1]);
    }
    int axis = 0;
    for (int a = 1; a < 3; ++a) {
        if (std::abs(normal[static_cast<std::size_t>(a)]) > std::abs(normal[static_cast<std::size_t>(axis)])) {
            axis = a;
        }
    }
    std::size_t u = static_cast<std::size_t>((axis + 1) % 3);
    std::size_t v = static_cast<std::size_t>((axis + 2) % 3);
    if (normal[static_cast<std::size_t>(axis)] < 0.) {
        std::swap(u, v);
    }
    std::vector<std::array<double, 2>> q(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        q[static_cast<std::size_t>(i)] = { points[static_cast<std::size_t>(i)][u], points[static_cast<std::size_t>(i)][v] };
    }
    auto turn = [&q](int a, int b, int c) {
        const std::array<double, 2>& pa = q[static_cast<std::size_t>(a)];
        const std::array<double, 2>& pb = q[static_cast<std::size_t>(b)];
        const std::array<double, 2>& pc = q[static_cast<std::size_t>(c)];

        return (pb[0] - pa[0]) * (pc[1] - pa[1]) - (pb[1] - pa[1]) * (pc[0] - pa[0]);
    };
    std::vector<int> remaining(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        remaining[static_cast<std::size_t>(i)] = i;
    }
    while (remaining.size() > 3) {
        const std::size_t m = remaining.size();
        bool clipped = false;
        for (std::size_t i = 0; i < m && !clipped; ++i) {
            const int ip = remaining[(i + m - 1) % m];
            const int ic = remaining[i];
            const int in = remaining[(i + 1) % m];
            if (!(turn(ip, ic, in) > 0.)) {
                continue;
            }
            bool blocked = false;
            for (int r : remaining) {
                if (r == ip || r == ic || r == in || q[static_cast<std::size_t>(r)] == q[static_cast<std::size_t>(ip)]
                    || q[static_cast<std::size_t>(r)] == q[static_cast<std::size_t>(ic)] || q[static_cast<std::size_t>(r)] == q[static_cast<std::size_t>(in)]) {
                    continue;
                }
                if (turn(ip, ic, r) >= 0. && turn(ic, in, r) >= 0. && turn(in, ip, r) >= 0.) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) {
                continue;
            }
            out.push_back({ ip, ic, in });
            remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
        }
        if (!clipped) {
            for (std::size_t k = 1; k + 1 < remaining.size(); ++k) {
                out.push_back({ remaining[0], remaining[k], remaining[k + 1] });
            }

            return;
        }
    }
    out.push_back({ remaining[0], remaining[1], remaining[2] });
}

struct NumericColumn {
    const GeoAttribute* attribute = nullptr;
    int column = 0;
    int size = 0;
    bool unitLength = false;
};

struct WeightedComponent {
    int column = 0;
    double weight = 0.;
};

struct Tri {
    std::array<int, 3> p {};
    std::array<int, 3> w {};
    GeoOffset primitive = -1;
    Vec3 originalNormal { 0., 0., 0. };
    bool alive = true;
};

struct Collapse {
    double cost = 0.;
    int remove = -1;
    int keep = -1;
    Vec3 position { 0., 0., 0. };
};

struct QueueEntry {
    double cost;
    int lo;
    int hi;
    std::uint32_t versionLo;
    std::uint32_t versionHi;
};

struct QueueOrder {
    bool operator()(const QueueEntry& a,
                    const QueueEntry& b) const
    {
        if (a.cost != b.cost) {
            return a.cost > b.cost;
        }
        if (a.lo != b.lo) {
            return a.lo > b.lo;
        }

        return a.hi > b.hi;
    }
};

typedef std::vector<std::pair<int, int>> WedgeMap;

class Reducer {
public:
    Reducer(const GeoDetail& source,
            const GeoDetail* rest,
            const GeoDetail* view,
            const GeoPolyReduceParams& params)
        : _src(source)
        , _rest(rest)
        , _view(view)
        , _params(params)
    {
    }

    bool run(GeoDetailBuilder& builder,
             std::string* errorMessage,
             std::string* infoMessage);

private:
    bool collect(std::string* errorMessage);
    bool selectFeatures(std::string* errorMessage);
    void classify();
    void buildWedges();
    void buildAttributes(std::vector<std::string>* notes);
    void buildQuadrics();
    void buildView();
    void reduce();
    bool reached() const;
    void pairQuads();
    void write(GeoDetailBuilder& builder);

    void neighbours(int p,
                    std::vector<int>& out) const;
    void edgeTris(int a,
                  int b,
                  std::vector<int>& out) const;
    void wedgesOf(int p,
                  std::vector<int>& out) const;
    bool mapWedges(int remove,
                   int keep,
                   const std::vector<int>& shared,
                   WedgeMap* map) const;
    bool geometryValid(int remove,
                       int keep,
                       const Vec3& position) const;
    double cost(int remove,
                int keep,
                const Vec3& position,
                const WedgeMap& map) const;
    double blendFactor(int remove,
                       int keep,
                       const Vec3& position) const;
    Vec3 freePosition(int a,
                      int b) const;
    bool evaluate(int a,
                  int b,
                  Collapse* out);
    void apply(const Collapse& c);
    void push(int a,
              int b);
    void pushAround(int p);

    int corner(const Tri& t,
               int p) const
    {
        for (int i = 0; i < 3; ++i) {
            if (t.p[static_cast<std::size_t>(i)] == p) {
                return i;
            }
        }

        return -1;
    }

    static bool hasDirectedEdge(const Tri& t,
                                int a,
                                int b)
    {
        for (std::size_t i = 0; i < 3; ++i) {
            if (t.p[i] == a && t.p[(i + 1) % 3] == b) {
                return true;
            }
        }

        return false;
    }

    double* pointRow(int p)
    {
        return _pointData.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(_pointStride);
    }

    const double* pointRow(int p) const
    {
        return _pointData.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(_pointStride);
    }

    double* wedgeRow(int w)
    {
        return _wedgeData.data() + static_cast<std::size_t>(w) * static_cast<std::size_t>(_vertexStride);
    }

    const double* wedgeRow(int w) const
    {
        return _wedgeData.data() + static_cast<std::size_t>(w) * static_cast<std::size_t>(_vertexStride);
    }

    const GeoDetail& _src;
    const GeoDetail* _rest;
    const GeoDetail* _view;
    const GeoPolyReduceParams& _params;

    std::vector<GeoOffset> _faces;
    std::vector<char> _processed;
    std::vector<int> _localOf;
    std::vector<GeoOffset> _pointOffset;
    // With a rest detail, _pos holds the normalized rest positions the reduction measures and
    // _outPos the source positions written out.
    std::vector<Vec3> _pos;
    std::vector<Vec3> _outPos;
    std::vector<char> _alive;
    std::vector<char> _locked;
    std::vector<char> _soft;
    std::vector<char> _boundary;
    std::vector<char> _moved;
    std::vector<char> _touched;
    std::vector<std::uint32_t> _version;
    std::vector<std::vector<int>> _pointTris;
    std::vector<Tri> _tris;
    std::vector<GeoOffset> _cornerVertex;
    std::set<std::pair<int, int>> _hardEdges;
    std::set<std::pair<int, int>> _softEdges;
    Vec3 _center { 0., 0., 0. };
    double _scale = 1.;
    double _totalArea = 0.;
    double _cosDeviation = -1.;

    std::vector<NumericColumn> _pointColumns;
    std::vector<NumericColumn> _vertexColumns;
    std::vector<int> _seamColumns;
    int _pointStride = 0;
    int _vertexStride = 0;
    std::vector<double> _pointData;
    std::vector<double> _wedgeData;
    std::vector<GeoOffset> _wedgeVertex;
    std::vector<WeightedComponent> _pointWeighted;
    std::vector<WeightedComponent> _wedgeWeighted;
    std::vector<double> _retain;
    bool _hasRetain = false;
    std::vector<double> _viewWeight;
    bool _hasView = false;

    std::vector<GeoQuadric> _quadrics;
    std::vector<GeoAttributeQuadric> _pointAttribQuadrics;
    std::vector<GeoAttributeQuadric> _wedgeAttribQuadrics;

    std::size_t _liveTris = 0;
    std::size_t _livePoints = 0;
    std::size_t _targetTris = 0;
    std::size_t _targetPoints = 0;
    bool _countPoints = false;

    std::priority_queue<QueueEntry, std::vector<QueueEntry>, QueueOrder> _queue;

    struct OutputPolygon {
        std::array<int, 4> p {};
        std::array<int, 4> w {};
        int count = 3;
        GeoOffset primitive = -1;
    };
    std::vector<OutputPolygon> _output;

    mutable std::vector<int> _scratchShared;
    mutable std::vector<int> _scratchA;
    mutable std::vector<int> _scratchB;
    mutable std::vector<int> _scratchCommon;
    mutable std::vector<int> _scratchOpposite;
    mutable std::vector<int> _scratchWedges;
};

bool
Reducer::collect(std::string* errorMessage)
{
    if (_rest && _rest->pointCount() != _src.pointCount()) {
        if (errorMessage) {
            *errorMessage = "GeoPolyReduce: the Rest input has " + std::to_string(static_cast<long long>(_rest->pointCount())) + " points but the Source has "
                + std::to_string(static_cast<long long>(_src.pointCount())) + "; the rest geometry must be the Source's own points in other positions.";
        }

        return false;
    }
    GeoElementMask selected;
    if (!geoSelectElements(_src, eGeoAttribClassPrimitive, _params.group, &selected, errorMessage)) {
        return false;
    }
    _processed.assign(_src.elementOffsetSize(eGeoAttribClassPrimitive), 0);
    _src.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (selected[static_cast<std::size_t>(prim)] && _src.primitiveType(prim) == eGeoPrimitivePolygon && _src.primitiveVertices(prim).count >= 3) {
            _faces.push_back(prim);
            _processed[static_cast<std::size_t>(prim)] = 1;
        }
    });

    _localOf.assign(_src.elementOffsetSize(eGeoAttribClassPoint), -1);
    std::vector<Vec3> polygon;
    std::vector<int> locals;
    std::vector<GeoOffset> vertices;
    std::vector<std::array<int, 3>> ears;
    for (GeoOffset prim : _faces) {
        const GeoVertexRange range = _src.primitiveVertices(prim);
        polygon.clear();
        locals.clear();
        vertices.clear();
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset vertex = range.start + i;
            const GeoOffset point = _src.vertexPoint(vertex);
            int& local = _localOf[static_cast<std::size_t>(point)];
            if (local < 0) {
                local = static_cast<int>(_pointOffset.size());
                _pointOffset.push_back(point);
                if (_rest) {
                    _pos.push_back(_rest->pointPosition(_rest->pointMap().offsetFromIndex(_src.pointMap().indexFromOffset(point))));
                    _outPos.push_back(_src.pointPosition(point));
                } else {
                    _pos.push_back(_src.pointPosition(point));
                }
            }
            polygon.push_back(_pos[static_cast<std::size_t>(local)]);
            locals.push_back(local);
            vertices.push_back(vertex);
        }
        triangulatePolygon(polygon, ears);
        for (const std::array<int, 3>& ear : ears) {
            Tri t;
            for (std::size_t c = 0; c < 3; ++c) {
                t.p[c] = locals[static_cast<std::size_t>(ear[c])];
            }
            if (t.p[0] == t.p[1] || t.p[1] == t.p[2] || t.p[0] == t.p[2]) {
                continue;
            }
            t.primitive = prim;
            _tris.push_back(t);
            for (std::size_t c = 0; c < 3; ++c) {
                _cornerVertex.push_back(vertices[static_cast<std::size_t>(ear[c])]);
            }
        }
    }

    const std::size_t n = _pointOffset.size();
    if (n > 0) {
        Vec3 lo = _pos[0];
        Vec3 hi = _pos[0];
        for (const Vec3& p : _pos) {
            for (std::size_t a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
        double extent = 0.;
        for (std::size_t a = 0; a < 3; ++a) {
            _center[a] = 0.5 * (lo[a] + hi[a]);
            extent = std::max(extent, hi[a] - lo[a]);
        }
        _scale = extent > 0. && std::isfinite(extent) ? extent : 1.;
        for (Vec3& p : _pos) {
            for (std::size_t a = 0; a < 3; ++a) {
                p[a] = (p[a] - _center[a]) / _scale;
            }
        }
    }
    _alive.assign(n, 1);
    _locked.assign(n, 0);
    _soft.assign(n, 0);
    _boundary.assign(n, 0);
    _moved.assign(n, 0);
    _touched.assign(n, 0);
    _version.assign(n, 0);
    _pointTris.assign(n, std::vector<int>());
    for (std::size_t i = 0; i < _tris.size(); ++i) {
        Tri& t = _tris[i];
        t.originalNormal = triangleNormal(_pos[static_cast<std::size_t>(t.p[0])], _pos[static_cast<std::size_t>(t.p[1])], _pos[static_cast<std::size_t>(t.p[2])]);
        const double length = norm(t.originalNormal);
        if (length > 0.) {
            for (double& c : t.originalNormal) {
                c /= length;
            }
        }
        _totalArea += 0.5 * length;
        for (int p : t.p) {
            _pointTris[static_cast<std::size_t>(p)].push_back(static_cast<int>(i));
        }
    }
    _liveTris = _tris.size();
    _livePoints = n;

    return true;
} // Reducer::collect

bool
Reducer::selectFeatures(std::string* errorMessage)
{
    _src.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        const GeoOffset prim = _src.vertexPrimitive(vertex);
        if (prim >= 0 && _processed[static_cast<std::size_t>(prim)]) {
            return;
        }
        const int local = _localOf[static_cast<std::size_t>(_src.vertexPoint(vertex))];
        if (local >= 0) {
            _locked[static_cast<std::size_t>(local)] = 1;
        }
    });

    auto selectPoints = [&](const std::string& pattern, std::vector<char>& flags) {
        if (isBlank(pattern)) {
            return true;
        }
        GeoElementMask mask;
        if (!geoSelectElements(_src, eGeoAttribClassPoint, pattern, &mask, errorMessage)) {
            return false;
        }
        for (std::size_t i = 0; i < _pointOffset.size(); ++i) {
            if (mask[static_cast<std::size_t>(_pointOffset[i])]) {
                flags[i] = 1;
            }
        }

        return true;
    };
    auto selectEdges = [&](const std::string& pattern, std::set<std::pair<int, int>>& edges) {
        if (isBlank(pattern)) {
            return true;
        }
        std::set<GeoEdge> selectedEdges;
        if (!geoSelectEdges(_src, pattern, &selectedEdges, errorMessage)) {
            return false;
        }
        for (const GeoEdge& e : selectedEdges) {
            if (e.p0 < 0 || e.p1 < 0 || static_cast<std::size_t>(std::max(e.p0, e.p1)) >= _localOf.size()) {
                continue;
            }
            const int a = _localOf[static_cast<std::size_t>(e.p0)];
            const int b = _localOf[static_cast<std::size_t>(e.p1)];
            if (a >= 0 && b >= 0) {
                edges.insert({ std::min(a, b), std::max(a, b) });
            }
        }

        return true;
    };
    if (!selectPoints(_params.lockPoints, _locked) || !selectPoints(_params.softPoints, _soft)) {
        return false;
    }
    if (!selectEdges(_params.lockEdges, _hardEdges) || !selectEdges(_params.softEdges, _softEdges)) {
        return false;
    }
    for (const std::pair<int, int>& e : _hardEdges) {
        _locked[static_cast<std::size_t>(e.first)] = 1;
        _locked[static_cast<std::size_t>(e.second)] = 1;
    }

    const std::shared_ptr<const GeoHalfEdge> halfEdges = _src.halfEdges();
    if (halfEdges && halfEdges->hasNonManifold()) {
        for (const GeoHalfEdge::HalfEdge& h : halfEdges->halfEdges()) {
            if (!h.isNonManifold() || h.primitive < 0 || !_processed[static_cast<std::size_t>(h.primitive)]) {
                continue;
            }
            for (GeoOffset point : { h.source, h.target }) {
                const int local = point >= 0 ? _localOf[static_cast<std::size_t>(point)] : -1;
                if (local >= 0) {
                    _locked[static_cast<std::size_t>(local)] = 1;
                }
            }
        }
    }

    return true;
} // Reducer::selectFeatures

void
Reducer::classify()
{
    struct EdgeUse {
        int lo;
        int hi;
        int tri;
        bool forward;
    };
    std::vector<EdgeUse> uses;
    uses.reserve(_tris.size() * 3);
    for (std::size_t i = 0; i < _tris.size(); ++i) {
        const Tri& t = _tris[i];
        for (std::size_t c = 0; c < 3; ++c) {
            const int a = t.p[c];
            const int b = t.p[(c + 1) % 3];
            uses.push_back({ std::min(a, b), std::max(a, b), static_cast<int>(i), a < b });
        }
    }
    std::sort(uses.begin(), uses.end(), [](const EdgeUse& x, const EdgeUse& y) {
        return std::tie(x.lo, x.hi, x.tri) < std::tie(y.lo, y.hi, y.tri);
    });
    for (std::size_t begin = 0; begin < uses.size();) {
        std::size_t end = begin + 1;
        while (end < uses.size() && uses[end].lo == uses[begin].lo && uses[end].hi == uses[begin].hi) {
            ++end;
        }
        const std::size_t count = end - begin;
        const int lo = uses[begin].lo;
        const int hi = uses[begin].hi;
        if (count == 1) {
            _boundary[static_cast<std::size_t>(lo)] = 1;
            _boundary[static_cast<std::size_t>(hi)] = 1;
        } else if (count > 2 || uses[begin].forward == uses[begin + 1].forward) {
            _locked[static_cast<std::size_t>(lo)] = 1;
            _locked[static_cast<std::size_t>(hi)] = 1;
        }
        begin = end;
    }

    // A point whose triangles form more than one fan (a bowtie) cannot be collapsed safely.
    std::vector<int> parent;
    std::vector<std::pair<int, int>> spokes;
    for (std::size_t p = 0; p < _pointTris.size(); ++p) {
        const std::vector<int>& tris = _pointTris[p];
        if (tris.size() < 2) {
            continue;
        }
        parent.resize(tris.size());
        for (std::size_t i = 0; i < tris.size(); ++i) {
            parent[i] = static_cast<int>(i);
        }
        auto find = [&parent](int x) {
            while (parent[static_cast<std::size_t>(x)] != x) {
                parent[static_cast<std::size_t>(x)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(x)])];
                x = parent[static_cast<std::size_t>(x)];
            }

            return x;
        };
        spokes.clear();
        for (std::size_t i = 0; i < tris.size(); ++i) {
            const Tri& t = _tris[static_cast<std::size_t>(tris[i])];
            for (int q : t.p) {
                if (q != static_cast<int>(p)) {
                    spokes.push_back({ q, static_cast<int>(i) });
                }
            }
        }
        std::sort(spokes.begin(), spokes.end());
        for (std::size_t i = 1; i < spokes.size(); ++i) {
            if (spokes[i].first == spokes[i - 1].first) {
                parent[static_cast<std::size_t>(find(spokes[i].second))] = find(spokes[i - 1].second);
            }
        }
        const int root = find(0);
        for (std::size_t i = 1; i < tris.size(); ++i) {
            if (find(static_cast<int>(i)) != root) {
                _locked[p] = 1;
                break;
            }
        }
    }

    if (_params.lockBoundary) {
        for (std::size_t p = 0; p < _boundary.size(); ++p) {
            if (_boundary[p]) {
                _locked[p] = 1;
            }
        }
    }
} // Reducer::classify

void
Reducer::buildAttributes(std::vector<std::string>* notes)
{
    for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& a = _src.attribute(eGeoAttribClassPoint, i);
        if (a.name() == GeoDetail::kPositionName || !geoIsNumeric(a)) {
            continue;
        }
        _pointColumns.push_back({ &a, _pointStride, a.tupleSize(), a.typeInfo() == eGeoTypeInfoNormal || a.typeInfo() == eGeoTypeInfoQuaternion });
        _pointStride += a.tupleSize();
    }
    for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassVertex); ++i) {
        const GeoAttribute& a = _src.attribute(eGeoAttribClassVertex, i);
        if (!geoIsNumeric(a)) {
            continue;
        }
        const NumericColumn column { &a, _vertexStride, a.tupleSize(), a.typeInfo() == eGeoTypeInfoNormal || a.typeInfo() == eGeoTypeInfoQuaternion };
        if (geoNameMatchesPattern(_params.seamAttributes, a.name())) {
            for (int c = 0; c < column.size; ++c) {
                _seamColumns.push_back(column.column + c);
            }
        }
        _vertexColumns.push_back(column);
        _vertexStride += a.tupleSize();
    }

    _pointData.assign(_pointOffset.size() * static_cast<std::size_t>(_pointStride), 0.);
    for (std::size_t p = 0; p < _pointOffset.size(); ++p) {
        for (const NumericColumn& column : _pointColumns) {
            geoReadNumeric(*column.attribute, static_cast<std::size_t>(_pointOffset[p]),
                           std::span<double>(pointRow(static_cast<int>(p)) + column.column, static_cast<std::size_t>(column.size)));
        }
    }

    std::set<std::pair<int, std::string>> weighted;
    auto addWeighted = [&](const std::string& name, double weight) {
        if (!(weight > 0.)) {
            return;
        }
        for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint }) {
            const std::vector<NumericColumn>& columns = cls == eGeoAttribClassVertex ? _vertexColumns : _pointColumns;
            for (const NumericColumn& column : columns) {
                if (column.attribute->name() != name) {
                    continue;
                }
                if (!weighted.insert({ static_cast<int>(cls), name }).second) {
                    return;
                }
                std::vector<WeightedComponent>& out = cls == eGeoAttribClassVertex ? _wedgeWeighted : _pointWeighted;
                for (int c = 0; c < column.size; ++c) {
                    out.push_back({ column.column + c, weight });
                }

                return;
            }
        }
    };
    if (_params.useUV) {
        addWeighted("uv", _params.uvWeight);
    }
    if (_params.useN) {
        addWeighted("N", _params.nWeight);
    }
    if (_params.useCd) {
        addWeighted("Cd", _params.cdWeight);
    }
    if (!isBlank(_params.attributes)) {
        for (const std::vector<NumericColumn>* columns : { &_vertexColumns, &_pointColumns }) {
            for (const NumericColumn& column : *columns) {
                if (geoNameMatchesPattern(_params.attributes, column.attribute->name())) {
                    addWeighted(column.attribute->name(), _params.attributeWeight);
                }
            }
        }
    }

    _retain.assign(_pointOffset.size(), 0.);
    if (!isBlank(_params.retainAttribute)) {
        const std::string name = std::string(geoSplitPattern(_params.retainAttribute).front());
        const GeoAttribute* pointAttribute = _src.findAttribute(eGeoAttribClassPoint, name);
        const GeoAttribute* vertexAttribute = _src.findAttribute(eGeoAttribClassVertex, name);
        std::array<double, GeoAttribute::kMaxTupleSize> value {};
        if (pointAttribute && geoIsNumeric(*pointAttribute)) {
            for (std::size_t p = 0; p < _pointOffset.size(); ++p) {
                geoReadNumeric(*pointAttribute, static_cast<std::size_t>(_pointOffset[p]),
                               std::span<double>(value.data(), static_cast<std::size_t>(pointAttribute->tupleSize())));
                _retain[p] = std::max(0., value[0]);
            }
            _hasRetain = true;
        } else if (vertexAttribute && geoIsNumeric(*vertexAttribute)) {
            std::vector<int> counts(_pointOffset.size(), 0);
            for (std::size_t t = 0; t < _tris.size(); ++t) {
                for (std::size_t c = 0; c < 3; ++c) {
                    geoReadNumeric(*vertexAttribute, static_cast<std::size_t>(_cornerVertex[t * 3 + c]),
                                   std::span<double>(value.data(), static_cast<std::size_t>(vertexAttribute->tupleSize())));
                    const std::size_t p = static_cast<std::size_t>(_tris[t].p[c]);
                    _retain[p] += std::max(0., value[0]);
                    ++counts[p];
                }
            }
            for (std::size_t p = 0; p < _retain.size(); ++p) {
                if (counts[p] > 0) {
                    _retain[p] /= counts[p];
                }
            }
            _hasRetain = true;
        } else {
            notes->push_back("The Retain Attribute \"" + name + "\" is not a numeric point or vertex attribute and is ignored.");
        }
    }
} // Reducer::buildAttributes

void
Reducer::buildWedges()
{
    const std::size_t stride = static_cast<std::size_t>(_vertexStride);
    std::vector<double> corners(_tris.size() * 3 * stride, 0.);
    for (std::size_t k = 0; k < _cornerVertex.size(); ++k) {
        for (const NumericColumn& column : _vertexColumns) {
            geoReadNumeric(*column.attribute, static_cast<std::size_t>(_cornerVertex[k]),
                           std::span<double>(corners.data() + k * stride + static_cast<std::size_t>(column.column), static_cast<std::size_t>(column.size)));
        }
    }
    auto sameSeamValues = [&](std::size_t x, std::size_t y) {
        for (int c : _seamColumns) {
            if (corners[x * stride + static_cast<std::size_t>(c)] != corners[y * stride + static_cast<std::size_t>(c)]) {
                return false;
            }
        }

        return true;
    };

    std::vector<std::size_t> firstCorner;
    std::vector<int> cornerCount;
    for (std::size_t p = 0; p < _pointTris.size(); ++p) {
        const std::size_t firstWedge = _wedgeVertex.size();
        for (int t : _pointTris[p]) {
            const int c = corner(_tris[static_cast<std::size_t>(t)], static_cast<int>(p));
            const std::size_t k = static_cast<std::size_t>(t) * 3 + static_cast<std::size_t>(c);
            int wedge = -1;
            for (std::size_t w = firstWedge; w < _wedgeVertex.size(); ++w) {
                if (sameSeamValues(firstCorner[w], k)) {
                    wedge = static_cast<int>(w);
                    break;
                }
            }
            if (wedge < 0) {
                wedge = static_cast<int>(_wedgeVertex.size());
                _wedgeVertex.push_back(_cornerVertex[k]);
                firstCorner.push_back(k);
                cornerCount.push_back(0);
                _wedgeData.resize(_wedgeData.size() + stride, 0.);
            }
            double* row = wedgeRow(wedge);
            for (std::size_t i = 0; i < stride; ++i) {
                row[i] += corners[k * stride + i];
            }
            ++cornerCount[static_cast<std::size_t>(wedge)];
            _tris[static_cast<std::size_t>(t)].w[static_cast<std::size_t>(c)] = wedge;
        }
    }
    for (std::size_t w = 0; w < _wedgeVertex.size(); ++w) {
        double* row = wedgeRow(static_cast<int>(w));
        for (std::size_t i = 0; i < stride; ++i) {
            row[i] /= cornerCount[w];
        }
    }
} // Reducer::buildWedges

void
Reducer::buildQuadrics()
{
    const std::size_t pointWeighted = _pointWeighted.size();
    const std::size_t wedgeWeighted = _wedgeWeighted.size();
    _quadrics.assign(_pointOffset.size(), GeoQuadric());
    _pointAttribQuadrics.assign(_pointOffset.size() * pointWeighted, GeoAttributeQuadric());
    _wedgeAttribQuadrics.assign(_wedgeVertex.size() * wedgeWeighted, GeoAttributeQuadric());

    for (const Tri& t : _tris) {
        const Vec3& p0 = _pos[static_cast<std::size_t>(t.p[0])];
        const Vec3& p1 = _pos[static_cast<std::size_t>(t.p[1])];
        const Vec3& p2 = _pos[static_cast<std::size_t>(t.p[2])];
        const Vec3 n = triangleNormal(p0, p1, p2);
        const double length = norm(n);
        if (!(length > 0.)) {
            continue;
        }
        const double area = 0.5 * length;
        const Vec3 unit { n[0] / length, n[1] / length, n[2] / length };
        const GeoQuadric plane = GeoQuadric::fromPlane(unit, -dot(unit, p0), area);
        for (int p : t.p) {
            _quadrics[static_cast<std::size_t>(p)] += plane;
        }
        for (std::size_t j = 0; j < pointWeighted; ++j) {
            const WeightedComponent& wc = _pointWeighted[j];
            const GeoAttributeQuadric q = GeoAttributeQuadric::fromTriangle(p0, p1, p2, pointRow(t.p[0])[wc.column], pointRow(t.p[1])[wc.column],
                                                                            pointRow(t.p[2])[wc.column], area * wc.weight);
            for (int p : t.p) {
                _pointAttribQuadrics[static_cast<std::size_t>(p) * pointWeighted + j] += q;
            }
        }
        for (std::size_t j = 0; j < wedgeWeighted; ++j) {
            const WeightedComponent& wc = _wedgeWeighted[j];
            const GeoAttributeQuadric q = GeoAttributeQuadric::fromTriangle(p0, p1, p2, wedgeRow(t.w[0])[wc.column], wedgeRow(t.w[1])[wc.column],
                                                                            wedgeRow(t.w[2])[wc.column], area * wc.weight);
            for (int w : t.w) {
                _wedgeAttribQuadrics[static_cast<std::size_t>(w) * wedgeWeighted + j] += q;
            }
        }
    }

    std::vector<int> shared;
    auto constrainEdge = [&](int a, int b, const Vec3& surfaceNormal, double weight) {
        if (!(weight > 0.)) {
            return;
        }
        const Vec3 e = sub(_pos[static_cast<std::size_t>(b)], _pos[static_cast<std::size_t>(a)]);
        const Vec3 m = cross(e, surfaceNormal);
        const double length = norm(m);
        if (!(length > 0.)) {
            return;
        }
        const Vec3 unit { m[0] / length, m[1] / length, m[2] / length };
        const GeoQuadric q = GeoQuadric::fromPlane(unit, -dot(unit, _pos[static_cast<std::size_t>(a)]), weight * dot(e, e));
        _quadrics[static_cast<std::size_t>(a)] += q;
        _quadrics[static_cast<std::size_t>(b)] += q;
    };
    for (std::size_t a = 0; a < _pointTris.size(); ++a) {
        std::vector<int> around;
        neighbours(static_cast<int>(a), around);
        for (int b : around) {
            if (b <= static_cast<int>(a)) {
                continue;
            }
            edgeTris(static_cast<int>(a), b, shared);
            if (shared.empty() || shared.size() > 2) {
                continue;
            }
            Vec3 normal { 0., 0., 0. };
            for (int t : shared) {
                const Tri& tri = _tris[static_cast<std::size_t>(t)];
                const Vec3 n = triangleNormal(_pos[static_cast<std::size_t>(tri.p[0])], _pos[static_cast<std::size_t>(tri.p[1])], _pos[static_cast<std::size_t>(tri.p[2])]);
                const double length = norm(n);
                if (length > 0.) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        normal[c] += n[c] / length;
                    }
                }
            }
            if (shared.size() == 1) {
                constrainEdge(static_cast<int>(a), b, normal, _params.boundaryWeight);
            } else {
                const Tri& t0 = _tris[static_cast<std::size_t>(shared[0])];
                const Tri& t1 = _tris[static_cast<std::size_t>(shared[1])];
                const bool seam = t0.w[static_cast<std::size_t>(corner(t0, static_cast<int>(a)))] != t1.w[static_cast<std::size_t>(corner(t1, static_cast<int>(a)))]
                    || t0.w[static_cast<std::size_t>(corner(t0, b))] != t1.w[static_cast<std::size_t>(corner(t1, b))];
                if (seam) {
                    constrainEdge(static_cast<int>(a), b, normal, _params.seamWeight);
                }
            }
            if (_softEdges.count({ static_cast<int>(a), b })) {
                constrainEdge(static_cast<int>(a), b, normal, _params.softEdgeWeight);
            }
        }
    }

    if (_params.softPointWeight > 0. && !_tris.empty()) {
        const double meanArea = _totalArea / static_cast<double>(_tris.size());
        for (std::size_t p = 0; p < _soft.size(); ++p) {
            if (_soft[p]) {
                _quadrics[p] += GeoQuadric::fromPoint(_pos[p], _params.softPointWeight * meanArea);
            }
        }
    }
} // Reducer::buildQuadrics

void
Reducer::buildView()
{
    const double silhouetteWeight = std::max(0., _params.silhouetteWeight);
    const double frontWeight = std::max(0., _params.frontFacingWeight);
    if (!_view || !(silhouetteWeight > 0. || frontWeight > 0.)) {
        return;
    }
    std::vector<Vec3> eyes;
    _view->pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        eyes.push_back(_view->pointPosition(point));
    });
    if (eyes.empty()) {
        return;
    }
    std::set<std::pair<GeoOffset, GeoOffset>> segmentPoints;
    _view->primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const GeoVertexRange range = _view->primitiveVertices(prim);
        if (range.count < 2) {
            return;
        }
        const bool closed = _view->primitiveType(prim) == eGeoPrimitivePolygon && range.count > 2;
        const GeoOffset segments = closed ? range.count : range.count - 1;
        for (GeoOffset i = 0; i < segments; ++i) {
            const GeoOffset a = _view->vertexPoint(range.start + i);
            const GeoOffset b = _view->vertexPoint(range.start + (i + 1) % range.count);
            if (a != b) {
                segmentPoints.insert({ std::min(a, b), std::max(a, b) });
            }
        }
    });
    std::vector<std::pair<Vec3, Vec3>> segments;
    segments.reserve(segmentPoints.size());
    for (const std::pair<GeoOffset, GeoOffset>& e : segmentPoints) {
        segments.push_back({ _view->pointPosition(e.first), _view->pointPosition(e.second) });
    }

    struct Plane {
        Vec3 n;
        double d;
    };
    std::vector<Plane> planes(_tris.size());
    std::vector<char> front(_tris.size(), 0);
    for (std::size_t i = 0; i < _tris.size(); ++i) {
        const Tri& t = _tris[i];
        const Vec3 p0 = _src.pointPosition(_pointOffset[static_cast<std::size_t>(t.p[0])]);
        const Vec3 n = triangleNormal(p0, _src.pointPosition(_pointOffset[static_cast<std::size_t>(t.p[1])]), _src.pointPosition(_pointOffset[static_cast<std::size_t>(t.p[2])]));
        planes[i] = { n, -dot(n, p0) };
        for (const Vec3& eye : eyes) {
            if (dot(n, eye) + planes[i].d > 0.) {
                front[i] = 1;
                break;
            }
        }
    }

    auto opposite = [](double x, double y) {
        return (x > 0. && y < 0.) || (x < 0. && y > 0.);
    };
    // Along a segment the product of the two planes' signed distances is a quadratic; its ends are
    // already tested as points, so only an interior minimum can add a place where they disagree.
    auto silhouetteSeen = [&](const Plane& f, const Plane& g) {
        for (const Vec3& eye : eyes) {
            if (opposite(dot(f.n, eye) + f.d, dot(g.n, eye) + g.d)) {
                return true;
            }
        }
        for (const std::pair<Vec3, Vec3>& segment : segments) {
            const double fa = dot(f.n, segment.first) + f.d;
            const double ga = dot(g.n, segment.first) + g.d;
            const double df = dot(f.n, segment.second) + f.d - fa;
            const double dg = dot(g.n, segment.second) + g.d - ga;
            const double curvature = df * dg;
            if (!(curvature > 0.)) {
                continue;
            }
            const double t = -(fa * dg + ga * df) / (2. * curvature);
            if (t > 0. && t < 1. && (fa + t * df) * (ga + t * dg) < 0.) {
                return true;
            }
        }

        return false;
    };

    std::vector<char> onSilhouette(_pointOffset.size(), 0);
    if (silhouetteWeight > 0.) {
        std::vector<int> around;
        std::vector<int> shared;
        for (std::size_t a = 0; a < _pointTris.size(); ++a) {
            neighbours(static_cast<int>(a), around);
            for (int b : around) {
                if (b <= static_cast<int>(a)) {
                    continue;
                }
                edgeTris(static_cast<int>(a), b, shared);
                if (shared.size() != 2
                    || hasDirectedEdge(_tris[static_cast<std::size_t>(shared[0])], static_cast<int>(a), b) == hasDirectedEdge(_tris[static_cast<std::size_t>(shared[1])], static_cast<int>(a), b)) {
                    continue;
                }
                if (silhouetteSeen(planes[static_cast<std::size_t>(shared[0])], planes[static_cast<std::size_t>(shared[1])])) {
                    onSilhouette[a] = 1;
                    onSilhouette[static_cast<std::size_t>(b)] = 1;
                }
            }
        }
    }
    std::vector<char> onFront(_pointOffset.size(), 0);
    for (std::size_t i = 0; i < _tris.size(); ++i) {
        if (front[i]) {
            for (int p : _tris[i].p) {
                onFront[static_cast<std::size_t>(p)] = 1;
            }
        }
    }
    _viewWeight.assign(_pointOffset.size(), 0.);
    for (std::size_t p = 0; p < _viewWeight.size(); ++p) {
        _viewWeight[p] = (onSilhouette[p] ? silhouetteWeight : 0.) + (onFront[p] ? frontWeight : 0.);
    }
    _hasView = true;
} // Reducer::buildView

void
Reducer::neighbours(int p,
                    std::vector<int>& out) const
{
    out.clear();
    for (int t : _pointTris[static_cast<std::size_t>(p)]) {
        for (int q : _tris[static_cast<std::size_t>(t)].p) {
            if (q != p) {
                out.push_back(q);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

void
Reducer::edgeTris(int a,
                  int b,
                  std::vector<int>& out) const
{
    out.clear();
    for (int t : _pointTris[static_cast<std::size_t>(a)]) {
        if (corner(_tris[static_cast<std::size_t>(t)], b) >= 0) {
            out.push_back(t);
        }
    }
}

void
Reducer::wedgesOf(int p,
                  std::vector<int>& out) const
{
    out.clear();
    for (int t : _pointTris[static_cast<std::size_t>(p)]) {
        const Tri& tri = _tris[static_cast<std::size_t>(t)];
        out.push_back(tri.w[static_cast<std::size_t>(corner(tri, p))]);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

// Each wedge of the removed point must follow the triangles on the collapsed edge into exactly
// one wedge of the kept point, and two wedges never merge: a seam is only ever shortened along
// itself, never crossed.
bool
Reducer::mapWedges(int remove,
                   int keep,
                   const std::vector<int>& shared,
                   WedgeMap* map) const
{
    map->clear();
    for (int t : shared) {
        const Tri& tri = _tris[static_cast<std::size_t>(t)];
        const int from = tri.w[static_cast<std::size_t>(corner(tri, remove))];
        const int to = tri.w[static_cast<std::size_t>(corner(tri, keep))];
        bool known = false;
        for (const std::pair<int, int>& m : *map) {
            if (m.first == from) {
                if (m.second != to) {
                    return false;
                }
                known = true;
            } else if (m.second == to) {
                return false;
            }
        }
        if (!known) {
            map->push_back({ from, to });
        }
    }
    wedgesOf(remove, _scratchWedges);
    for (int w : _scratchWedges) {
        bool mapped = false;
        for (const std::pair<int, int>& m : *map) {
            mapped = mapped || m.first == w;
        }
        if (!mapped) {
            return false;
        }
    }

    return true;
}

bool
Reducer::geometryValid(int remove,
                       int keep,
                       const Vec3& position) const
{
    auto check = [&](const Tri& t, int moving) {
        std::array<Vec3, 3> before;
        std::array<Vec3, 3> after;
        for (std::size_t c = 0; c < 3; ++c) {
            before[c] = _pos[static_cast<std::size_t>(t.p[c])];
            after[c] = t.p[c] == moving ? position : before[c];
        }
        const Vec3 nOld = triangleNormal(before[0], before[1], before[2]);
        const Vec3 nNew = triangleNormal(after[0], after[1], after[2]);
        const double lOld = norm(nOld);
        const double lNew = norm(nNew);
        if (!(lOld > 0.)) {
            return true;
        }
        if (!(lNew > 1e-6 * lOld) || dot(nOld, nNew) <= kFlipCos * lOld * lNew) {
            return false;
        }
        if (_params.useNormalDeviation && dot(t.originalNormal, t.originalNormal) > 0. && dot(nNew, t.originalNormal) < _cosDeviation * lNew) {
            return false;
        }

        return true;
    };
    for (int ti : _pointTris[static_cast<std::size_t>(remove)]) {
        const Tri& t = _tris[static_cast<std::size_t>(ti)];
        if (corner(t, keep) >= 0) {
            continue;
        }
        if (!check(t, remove)) {
            return false;
        }
        int x = -1;
        int y = -1;
        for (int q : t.p) {
            if (q != remove) {
                (x < 0 ? x : y) = q;
            }
        }
        for (int tk : _pointTris[static_cast<std::size_t>(keep)]) {
            const Tri& other = _tris[static_cast<std::size_t>(tk)];
            if (corner(other, x) >= 0 && corner(other, y) >= 0) {
                return false;
            }
        }
    }
    if (position != _pos[static_cast<std::size_t>(keep)]) {
        for (int ti : _pointTris[static_cast<std::size_t>(keep)]) {
            const Tri& t = _tris[static_cast<std::size_t>(ti)];
            if (corner(t, remove) < 0 && !check(t, keep)) {
                return false;
            }
        }
    }

    return true;
} // Reducer::geometryValid

double
Reducer::blendFactor(int remove,
                     int keep,
                     const Vec3& position) const
{
    const Vec3& pk = _pos[static_cast<std::size_t>(keep)];
    const Vec3 d = sub(_pos[static_cast<std::size_t>(remove)], pk);
    const double length2 = dot(d, d);
    if (!(length2 > 0.)) {
        return 0.5;
    }

    return std::clamp(dot(sub(position, pk), d) / length2, 0., 1.);
}

double
Reducer::cost(int remove,
              int keep,
              const Vec3& position,
              const WedgeMap& map) const
{
    const double s = blendFactor(remove, keep, position);
    double total = std::max(0., _quadrics[static_cast<std::size_t>(remove)].evaluate(position) + _quadrics[static_cast<std::size_t>(keep)].evaluate(position));

    const std::size_t pointWeighted = _pointWeighted.size();
    for (std::size_t j = 0; j < pointWeighted; ++j) {
        const int column = _pointWeighted[j].column;
        const double value = pointRow(keep)[column] + s * (pointRow(remove)[column] - pointRow(keep)[column]);
        total += _pointAttribQuadrics[static_cast<std::size_t>(keep) * pointWeighted + j].evaluate(position, value)
            + _pointAttribQuadrics[static_cast<std::size_t>(remove) * pointWeighted + j].evaluate(position, value);
    }

    const std::size_t wedgeWeighted = _wedgeWeighted.size();
    if (wedgeWeighted > 0) {
        for (const std::pair<int, int>& m : map) {
            for (std::size_t j = 0; j < wedgeWeighted; ++j) {
                const int column = _wedgeWeighted[j].column;
                const double value = wedgeRow(m.second)[column] + s * (wedgeRow(m.first)[column] - wedgeRow(m.second)[column]);
                total += _wedgeAttribQuadrics[static_cast<std::size_t>(m.second) * wedgeWeighted + j].evaluate(position, value)
                    + _wedgeAttribQuadrics[static_cast<std::size_t>(m.first) * wedgeWeighted + j].evaluate(position, value);
            }
        }
        if (position != _pos[static_cast<std::size_t>(keep)]) {
            wedgesOf(keep, _scratchWedges);
            for (int w : _scratchWedges) {
                bool mapped = false;
                for (const std::pair<int, int>& m : map) {
                    mapped = mapped || m.second == w;
                }
                if (mapped) {
                    continue;
                }
                for (std::size_t j = 0; j < wedgeWeighted; ++j) {
                    total += _wedgeAttribQuadrics[static_cast<std::size_t>(w) * wedgeWeighted + j].evaluate(position, wedgeRow(w)[_wedgeWeighted[j].column]);
                }
            }
        }
    }

    const Vec3 e = sub(_pos[static_cast<std::size_t>(remove)], _pos[static_cast<std::size_t>(keep)]);
    const double length2 = dot(e, e);
    total += std::max(0., _params.equalizeLengths) * length2;
    if (_hasRetain && _params.retainWeight > 0.) {
        const double r = _params.retainWeight * std::max(_retain[static_cast<std::size_t>(remove)], _retain[static_cast<std::size_t>(keep)]);
        total = total * (1. + r) + r * length2;
    }
    if (_hasView) {
        const double v = std::max(_viewWeight[static_cast<std::size_t>(remove)], _viewWeight[static_cast<std::size_t>(keep)]);
        if (v > 0.) {
            total = total * (1. + v) + v * length2;
        }
    }

    return total;
} // Reducer::cost

Vec3
Reducer::freePosition(int a,
                      int b) const
{
    GeoQuadric q = _quadrics[static_cast<std::size_t>(a)];
    q += _quadrics[static_cast<std::size_t>(b)];
    const Vec3& pa = _pos[static_cast<std::size_t>(a)];
    const Vec3& pb = _pos[static_cast<std::size_t>(b)];
    const Vec3 mid = lerp(pa, pb, 0.5);
    const double length = norm(sub(pb, pa));
    Vec3 p;
    if (q.minimize(&p) && norm(sub(p, mid)) <= length) {
        return p;
    }

    return lerp(pa, pb, q.minimizeOnSegment(pa, pb));
}

bool
Reducer::evaluate(int a,
                  int b,
                  Collapse* out)
{
    const std::size_t ia = static_cast<std::size_t>(a);
    const std::size_t ib = static_cast<std::size_t>(b);
    if (!_alive[ia] || !_alive[ib] || (_locked[ia] && _locked[ib])) {
        return false;
    }
    std::vector<int>& shared = _scratchShared;
    edgeTris(a, b, shared);
    if (shared.empty() || shared.size() > 2) {
        return false;
    }
    if (shared.size() == 2) {
        if (hasDirectedEdge(_tris[static_cast<std::size_t>(shared[0])], a, b) == hasDirectedEdge(_tris[static_cast<std::size_t>(shared[1])], a, b)) {
            return false;
        }
        if (_boundary[ia] && _boundary[ib]) {
            return false;
        }
    }
    neighbours(a, _scratchA);
    neighbours(b, _scratchB);
    _scratchCommon.clear();
    std::set_intersection(_scratchA.begin(), _scratchA.end(), _scratchB.begin(), _scratchB.end(), std::back_inserter(_scratchCommon));
    _scratchOpposite.clear();
    for (int t : shared) {
        for (int q : _tris[static_cast<std::size_t>(t)].p) {
            if (q != a && q != b) {
                _scratchOpposite.push_back(q);
            }
        }
    }
    std::sort(_scratchOpposite.begin(), _scratchOpposite.end());
    if (_scratchCommon != _scratchOpposite) {
        return false;
    }
    for (int x : _scratchOpposite) {
        if (_pointTris[static_cast<std::size_t>(x)].size() <= 1) {
            return false;
        }
    }
    if (_pointTris[ia].size() + _pointTris[ib].size() <= 2 * shared.size()) {
        return false;
    }

    bool found = false;
    bool freeComputed = false;
    Vec3 free { 0., 0., 0. };
    WedgeMap map;
    for (int direction = 0; direction < 2; ++direction) {
        const int remove = direction == 0 ? a : b;
        const int keep = direction == 0 ? b : a;
        if (_locked[static_cast<std::size_t>(remove)] || (_boundary[static_cast<std::size_t>(remove)] && !_boundary[static_cast<std::size_t>(keep)])) {
            continue;
        }
        if (!mapWedges(remove, keep, shared, &map)) {
            continue;
        }
        const Vec3& kept = _pos[static_cast<std::size_t>(keep)];
        std::array<Vec3, 2> candidates { kept, kept };
        int candidateCount = 1;
        if (!_locked[static_cast<std::size_t>(keep)] && !_params.useOriginalPositions) {
            if (!freeComputed) {
                free = freePosition(a, b);
                freeComputed = true;
            }
            candidates[0] = free;
            candidateCount = free == kept ? 1 : 2;
        }
        for (int c = 0; c < candidateCount; ++c) {
            const Vec3& position = candidates[static_cast<std::size_t>(c)];
            if (!geometryValid(remove, keep, position)) {
                continue;
            }
            const double value = cost(remove, keep, position, map);
            if (!found || value < out->cost) {
                out->cost = value;
                out->remove = remove;
                out->keep = keep;
                out->position = position;
                found = true;
            }
            break;
        }
    }

    return found;
} // Reducer::evaluate

void
Reducer::apply(const Collapse& c)
{
    const int remove = c.remove;
    const int keep = c.keep;
    const std::size_t ir = static_cast<std::size_t>(remove);
    const std::size_t ik = static_cast<std::size_t>(keep);
    std::vector<int> shared;
    edgeTris(remove, keep, shared);
    WedgeMap map;
    mapWedges(remove, keep, shared, &map);
    const double s = blendFactor(remove, keep, c.position);

    const std::vector<int> tris = _pointTris[ir];
    for (int ti : tris) {
        Tri& t = _tris[static_cast<std::size_t>(ti)];
        const int cr = corner(t, remove);
        if (corner(t, keep) >= 0) {
            t.alive = false;
            --_liveTris;
            for (int q : t.p) {
                if (q == remove) {
                    continue;
                }
                std::vector<int>& list = _pointTris[static_cast<std::size_t>(q)];
                list.erase(std::remove(list.begin(), list.end(), ti), list.end());
            }
            continue;
        }
        t.p[static_cast<std::size_t>(cr)] = keep;
        const int from = t.w[static_cast<std::size_t>(cr)];
        for (const std::pair<int, int>& m : map) {
            if (m.first == from) {
                t.w[static_cast<std::size_t>(cr)] = m.second;
            }
        }
        _pointTris[ik].push_back(ti);
    }
    _pointTris[ir].clear();
    _alive[ir] = 0;
    --_livePoints;

    for (int k = 0; k < _pointStride; ++k) {
        pointRow(keep)[k] += s * (pointRow(remove)[k] - pointRow(keep)[k]);
    }
    const std::size_t pointWeighted = _pointWeighted.size();
    for (std::size_t j = 0; j < pointWeighted; ++j) {
        _pointAttribQuadrics[ik * pointWeighted + j] += _pointAttribQuadrics[ir * pointWeighted + j];
    }
    const std::size_t wedgeWeighted = _wedgeWeighted.size();
    for (const std::pair<int, int>& m : map) {
        double* to = wedgeRow(m.second);
        const double* from = wedgeRow(m.first);
        for (int k = 0; k < _vertexStride; ++k) {
            to[k] += s * (from[k] - to[k]);
        }
        if (s > 0.5) {
            _wedgeVertex[static_cast<std::size_t>(m.second)] = _wedgeVertex[static_cast<std::size_t>(m.first)];
        }
        for (std::size_t j = 0; j < wedgeWeighted; ++j) {
            _wedgeAttribQuadrics[static_cast<std::size_t>(m.second) * wedgeWeighted + j] += _wedgeAttribQuadrics[static_cast<std::size_t>(m.first) * wedgeWeighted + j];
        }
    }
    _quadrics[ik] += _quadrics[ir];
    _retain[ik] += s * (_retain[ir] - _retain[ik]);
    if (_hasView) {
        _viewWeight[ik] = std::max(_viewWeight[ik], _viewWeight[ir]);
    }
    _boundary[ik] = _boundary[ik] || _boundary[ir];
    _soft[ik] = _soft[ik] || _soft[ir];
    if (c.position != _pos[ik]) {
        _pos[ik] = c.position;
        _moved[ik] = 1;
    }
    if (_rest && s > 0.) {
        _outPos[ik] = lerp(_outPos[ik], _outPos[ir], s);
        _moved[ik] = 1;
    }
    _touched[ik] = 1;
    ++_version[ik];
    ++_version[ir];
} // Reducer::apply

void
Reducer::push(int a,
              int b)
{
    Collapse c;
    if (!evaluate(a, b, &c)) {
        return;
    }
    const int lo = std::min(a, b);
    const int hi = std::max(a, b);
    _queue.push({ c.cost, lo, hi, _version[static_cast<std::size_t>(lo)], _version[static_cast<std::size_t>(hi)] });
}

void
Reducer::pushAround(int p)
{
    std::vector<int> around;
    neighbours(p, around);
    for (int q : around) {
        push(p, q);
    }
}

bool
Reducer::reached() const
{
    return _countPoints ? _livePoints <= _targetPoints : _liveTris <= _targetTris;
}

void
Reducer::reduce()
{
    const double tolerance = std::max(0., _params.tolerance);
    const double continueBelow = tolerance * tolerance * _totalArea;
    for (;;) {
        if (reached() && !_params.continueReducing) {
            return;
        }
        _queue = decltype(_queue)();
        for (std::size_t a = 0; a < _pointTris.size(); ++a) {
            if (!_alive[a]) {
                continue;
            }
            std::vector<int> around;
            neighbours(static_cast<int>(a), around);
            for (int b : around) {
                if (b > static_cast<int>(a)) {
                    push(static_cast<int>(a), b);
                }
            }
        }
        bool progress = false;
        while (!_queue.empty()) {
            const QueueEntry entry = _queue.top();
            _queue.pop();
            if (_version[static_cast<std::size_t>(entry.lo)] != entry.versionLo || _version[static_cast<std::size_t>(entry.hi)] != entry.versionHi) {
                continue;
            }
            if (reached() && !(_params.continueReducing && entry.cost <= continueBelow)) {
                return;
            }
            Collapse c;
            if (!evaluate(entry.lo, entry.hi, &c)) {
                continue;
            }
            if (c.cost > entry.cost) {
                _queue.push({ c.cost, entry.lo, entry.hi, entry.versionLo, entry.versionHi });
                continue;
            }
            apply(c);
            progress = true;
            pushAround(c.keep);
        }
        if (!progress) {
            return;
        }
    }
} // Reducer::reduce

void
Reducer::pairQuads()
{
    _output.clear();
    std::vector<char> paired(_tris.size(), 0);
    std::vector<int> partner(_tris.size(), -1);
    std::vector<std::array<int, 4>> quadCorners(_tris.size());
    std::vector<std::array<int, 4>> quadWedges(_tris.size());

    if (_params.keepQuads) {
        std::map<std::pair<GeoOffset, GeoOffset>, bool> compatible;
        const std::vector<std::string> primitiveGroups = _src.groupNames(eGeoAttribClassPrimitive);
        auto primitivesMatch = [&](GeoOffset x, GeoOffset y) {
            if (x == y) {
                return true;
            }
            const std::pair<GeoOffset, GeoOffset> key { std::min(x, y), std::max(x, y) };
            const auto found = compatible.find(key);
            if (found != compatible.end()) {
                return found->second;
            }
            bool same = true;
            std::array<double, GeoAttribute::kMaxTupleSize> vx {};
            std::array<double, GeoAttribute::kMaxTupleSize> vy {};
            for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassPrimitive) && same; ++i) {
                const GeoAttribute& a = _src.attribute(eGeoAttribClassPrimitive, i);
                if (a.isArray()) {
                    same = false;
                } else if (geoIsNumeric(a)) {
                    const std::size_t n = static_cast<std::size_t>(a.tupleSize());
                    geoReadNumeric(a, static_cast<std::size_t>(x), std::span<double>(vx.data(), n));
                    geoReadNumeric(a, static_cast<std::size_t>(y), std::span<double>(vy.data(), n));
                    same = std::equal(vx.begin(), vx.begin() + static_cast<std::ptrdiff_t>(n), vy.begin());
                } else if (a.storage() == eGeoStorageString) {
                    for (int c = 0; c < a.tupleSize() && same; ++c) {
                        same = a.getString(static_cast<std::size_t>(x), c) == a.getString(static_cast<std::size_t>(y), c);
                    }
                }
            }
            for (const std::string& name : primitiveGroups) {
                const GeoElementGroup* g = _src.findGroup(eGeoAttribClassPrimitive, name);
                if (same && g && g->contains(x) != g->contains(y)) {
                    same = false;
                }
            }
            compatible[key] = same;

            return same;
        };

        struct Candidate {
            int sameSource;
            double deviation;
            int lo;
            int hi;
            int first;
            int second;
            std::array<int, 4> p;
            std::array<int, 4> w;
        };
        std::vector<Candidate> candidates;
        std::vector<int> shared;
        for (std::size_t a = 0; a < _pointTris.size(); ++a) {
            if (!_alive[a]) {
                continue;
            }
            std::vector<int> around;
            neighbours(static_cast<int>(a), around);
            for (int b : around) {
                if (b <= static_cast<int>(a) || _hardEdges.count({ static_cast<int>(a), b })) {
                    continue;
                }
                edgeTris(static_cast<int>(a), b, shared);
                if (shared.size() != 2) {
                    continue;
                }
                const Tri& tA = _tris[static_cast<std::size_t>(shared[0])];
                const Tri& tB = _tris[static_cast<std::size_t>(shared[1])];
                std::size_t i = 0;
                while (i < 3 && !((tA.p[i] == static_cast<int>(a) && tA.p[(i + 1) % 3] == b) || (tA.p[i] == b && tA.p[(i + 1) % 3] == static_cast<int>(a)))) {
                    ++i;
                }
                const int x = tA.p[i];
                const int y = tA.p[(i + 1) % 3];
                const int z = tA.p[(i + 2) % 3];
                if (!hasDirectedEdge(tB, y, x)) {
                    continue;
                }
                int d = -1;
                for (int q : tB.p) {
                    if (q != x && q != y) {
                        d = q;
                    }
                }
                const std::size_t bx = static_cast<std::size_t>(corner(tB, x));
                const std::size_t by = static_cast<std::size_t>(corner(tB, y));
                if (tA.w[i] != tB.w[bx] || tA.w[(i + 1) % 3] != tB.w[by] || !primitivesMatch(tA.primitive, tB.primitive)) {
                    continue;
                }
                const Vec3 nA = triangleNormal(_pos[static_cast<std::size_t>(tA.p[0])], _pos[static_cast<std::size_t>(tA.p[1])], _pos[static_cast<std::size_t>(tA.p[2])]);
                const Vec3 nB = triangleNormal(_pos[static_cast<std::size_t>(tB.p[0])], _pos[static_cast<std::size_t>(tB.p[1])], _pos[static_cast<std::size_t>(tB.p[2])]);
                const double lA = norm(nA);
                const double lB = norm(nB);
                if (!(lA > 0.) || !(lB > 0.) || dot(nA, nB) < kQuadPlanarCos * lA * lB) {
                    continue;
                }
                const Vec3 n { nA[0] / lA + nB[0] / lB, nA[1] / lA + nB[1] / lB, nA[2] / lA + nB[2] / lB };
                const double ln = norm(n);
                const std::array<int, 4> quad { x, d, y, z };
                const std::array<int, 4> wedges { tA.w[i], tB.w[static_cast<std::size_t>(corner(tB, d))], tA.w[(i + 1) % 3], tA.w[(i + 2) % 3] };
                bool convex = ln > 0.;
                double deviation = 0.;
                for (std::size_t k = 0; k < 4 && convex; ++k) {
                    const Vec3& prev = _pos[static_cast<std::size_t>(quad[(k + 3) % 4])];
                    const Vec3& here = _pos[static_cast<std::size_t>(quad[k])];
                    const Vec3& next = _pos[static_cast<std::size_t>(quad[(k + 1) % 4])];
                    const Vec3 e0 = sub(here, prev);
                    const Vec3 e1 = sub(next, here);
                    const double l = norm(e0) * norm(e1);
                    if (!(l > 0.)) {
                        convex = false;
                        break;
                    }
                    convex = dot(cross(e0, e1), n) / (ln * l) > kQuadMinCornerSin;
                    deviation = std::max(deviation, std::abs(dot(e0, e1)) / l);
                }
                if (!convex) {
                    continue;
                }
                candidates.push_back({ tA.primitive == tB.primitive ? 0 : 1, deviation, static_cast<int>(a), b, shared[0], shared[1], quad, wedges });
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& l, const Candidate& r) {
            return std::tie(l.sameSource, l.deviation, l.lo, l.hi) < std::tie(r.sameSource, r.deviation, r.lo, r.hi);
        });
        for (const Candidate& c : candidates) {
            if (paired[static_cast<std::size_t>(c.first)] || paired[static_cast<std::size_t>(c.second)]) {
                continue;
            }
            paired[static_cast<std::size_t>(c.first)] = 1;
            paired[static_cast<std::size_t>(c.second)] = 1;
            const int lead = std::min(c.first, c.second);
            partner[static_cast<std::size_t>(lead)] = std::max(c.first, c.second);
            quadCorners[static_cast<std::size_t>(lead)] = c.p;
            quadWedges[static_cast<std::size_t>(lead)] = c.w;
        }
    }

    for (std::size_t i = 0; i < _tris.size(); ++i) {
        const Tri& t = _tris[i];
        if (!t.alive) {
            continue;
        }
        OutputPolygon polygon;
        polygon.primitive = t.primitive;
        if (partner[i] >= 0) {
            polygon.count = 4;
            polygon.p = quadCorners[i];
            polygon.w = quadWedges[i];
        } else if (paired[i]) {
            continue;
        } else {
            for (std::size_t c = 0; c < 3; ++c) {
                polygon.p[c] = t.p[c];
                polygon.w[c] = t.w[c];
            }
        }
        _output.push_back(polygon);
    }
} // Reducer::pairQuads

void
Reducer::write(GeoDetailBuilder& builder)
{
    for (std::size_t p = 0; p < _pos.size(); ++p) {
        if (!_alive[p] || !_moved[p]) {
            continue;
        }
        if (_rest) {
            const Vec3& q = _outPos[p];
            builder.setPointPosition(_pointOffset[p], q[0], q[1], q[2]);
        } else {
            const Vec3& q = _pos[p];
            builder.setPointPosition(_pointOffset[p], q[0] * _scale + _center[0], q[1] * _scale + _center[1], q[2] * _scale + _center[2]);
        }
    }

    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    counts.reserve(_output.size());
    for (const OutputPolygon& polygon : _output) {
        counts.push_back(polygon.count);
        for (int c = 0; c < polygon.count; ++c) {
            corners.push_back(_pointOffset[static_cast<std::size_t>(polygon.p[static_cast<std::size_t>(c)])]);
        }
    }
    const GeoOffset firstPrimitive = counts.empty() ? GeoOffset(-1) : builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    builder.deletePrimitives(_faces, true);

    std::array<double, GeoAttribute::kMaxTupleSize> value {};
    auto writeValues = [&value](GeoAttribute& attribute, std::size_t offset, const double* row, const NumericColumn& column) {
        const std::size_t n = static_cast<std::size_t>(column.size);
        std::copy(row + column.column, row + column.column + column.size, value.begin());
        if (column.unitLength) {
            double length2 = 0.;
            for (std::size_t c = 0; c < n; ++c) {
                length2 += value[c] * value[c];
            }
            if (length2 > 0.) {
                const double inv = 1. / std::sqrt(length2);
                for (std::size_t c = 0; c < n; ++c) {
                    value[c] *= inv;
                }
            }
        }
        geoWriteNumeric(attribute, offset, std::span<const double>(value.data(), n));
    };

    for (const NumericColumn& column : _pointColumns) {
        GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPoint, column.attribute->name());
        if (!to) {
            continue;
        }
        for (std::size_t p = 0; p < _pos.size(); ++p) {
            if (_alive[p] && _touched[p]) {
                writeValues(*to, static_cast<std::size_t>(_pointOffset[p]), pointRow(static_cast<int>(p)), column);
            }
        }
    }
    if (firstPrimitive < 0) {
        return;
    }

    std::vector<GeoOffset> newVertices;
    std::vector<int> newWedges;
    for (std::size_t i = 0; i < _output.size(); ++i) {
        const GeoVertexRange range = builder.detail().primitiveVertices(firstPrimitive + static_cast<GeoOffset>(i));
        for (GeoOffset c = 0; c < range.count; ++c) {
            newVertices.push_back(range.start + c);
            newWedges.push_back(_output[i].w[static_cast<std::size_t>(c)]);
        }
    }
    for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassVertex); ++i) {
        const GeoAttribute& from = _src.attribute(eGeoAttribClassVertex, i);
        GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassVertex, from.name());
        if (!to) {
            continue;
        }
        const NumericColumn* column = nullptr;
        for (const NumericColumn& candidate : _vertexColumns) {
            if (candidate.attribute == &from) {
                column = &candidate;
            }
        }
        for (std::size_t v = 0; v < newVertices.size(); ++v) {
            if (column) {
                writeValues(*to, static_cast<std::size_t>(newVertices[v]), wedgeRow(newWedges[v]), *column);
            } else {
                geoCopyElement(*to, static_cast<std::size_t>(newVertices[v]), from, static_cast<std::size_t>(_wedgeVertex[static_cast<std::size_t>(newWedges[v])]));
            }
        }
    }
    for (const std::string& name : _src.groupNames(eGeoAttribClassVertex)) {
        const GeoElementGroup* from = _src.findGroup(eGeoAttribClassVertex, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassVertex, name);
        if (!from || !to) {
            continue;
        }
        for (std::size_t v = 0; v < newVertices.size(); ++v) {
            to->set(newVertices[v], from->contains(_wedgeVertex[static_cast<std::size_t>(newWedges[v])]));
        }
    }

    for (std::size_t i = 0; i < _src.attributeCount(eGeoAttribClassPrimitive); ++i) {
        const GeoAttribute& from = _src.attribute(eGeoAttribClassPrimitive, i);
        GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPrimitive, from.name());
        if (!to) {
            continue;
        }
        for (std::size_t k = 0; k < _output.size(); ++k) {
            geoCopyElement(*to, static_cast<std::size_t>(firstPrimitive + static_cast<GeoOffset>(k)), from, static_cast<std::size_t>(_output[k].primitive));
        }
    }
    for (const std::string& name : _src.groupNames(eGeoAttribClassPrimitive)) {
        const GeoElementGroup* from = _src.findGroup(eGeoAttribClassPrimitive, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPrimitive, name);
        if (!from || !to) {
            continue;
        }
        for (std::size_t k = 0; k < _output.size(); ++k) {
            to->set(firstPrimitive + static_cast<GeoOffset>(k), from->contains(_output[k].primitive));
        }
    }
} // Reducer::write

bool
Reducer::run(GeoDetailBuilder& builder,
             std::string* errorMessage,
             std::string* infoMessage)
{
    if (!collect(errorMessage) || !selectFeatures(errorMessage)) {
        return false;
    }
    if (_tris.empty()) {
        return true;
    }
    classify();
    std::vector<std::string> notes;
    buildAttributes(&notes);
    buildWedges();
    buildQuadrics();
    buildView();
    _cosDeviation = std::cos(std::clamp(_params.normalDeviation, 0., 180.) * M_PI / 180.);

    const double fraction = std::clamp(_params.percentage, 0., 100.) / 100.;
    const double count = static_cast<double>(std::max(0, _params.finalCount));
    // Without Keep Quads every output polygon is a triangle; with it, the input's mix of
    // triangles per polygon is assumed to come back.
    const double trianglesPerPolygon = _params.keepQuads ? static_cast<double>(_tris.size()) / static_cast<double>(_faces.size()) : 1.;
    switch (_params.target) {
    case eGeoPolyReduceTargetPercentPolygons:
        _targetTris = static_cast<std::size_t>(std::llround(std::floor(fraction * static_cast<double>(_faces.size())) * trianglesPerPolygon));
        break;
    case eGeoPolyReduceTargetPolygonCount:
        _targetTris = static_cast<std::size_t>(std::llround(count * trianglesPerPolygon));
        break;
    case eGeoPolyReduceTargetPercentPoints:
        _countPoints = true;
        _targetPoints = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(_pointOffset.size())));
        break;
    case eGeoPolyReduceTargetPointCount:
        _countPoints = true;
        _targetPoints = static_cast<std::size_t>(count);
        break;
    }

    reduce();
    const bool targetMet = reached();
    pairQuads();
    write(builder);

    if (!targetMet) {
        notes.push_back("Stopped at " + std::to_string(_output.size()) + " polygons and " + std::to_string(_livePoints)
                        + " points, short of the target: locked points and edges, seams, boundaries and the mesh's topology allow no further reduction.");
    }
    if (infoMessage && !notes.empty()) {
        std::string joined;
        for (const std::string& note : notes) {
            joined += (joined.empty() ? "" : " ") + note;
        }
        *infoMessage = joined;
    }

    return true;
} // Reducer::run
} // anonymous namespace

bool
geoPolyReduce(GeoDetailBuilder& detail,
              const GeoPolyReduceParams& params,
              std::string* errorMessage,
              std::string* infoMessage)
{
    return geoPolyReduce(detail, nullptr, nullptr, params, errorMessage, infoMessage);
}

bool
geoPolyReduce(GeoDetailBuilder& detail,
              const GeoDetail* rest,
              const GeoDetail* view,
              const GeoPolyReduceParams& params,
              std::string* errorMessage,
              std::string* infoMessage)
{
    const GeoDetail source = detail.detail();
    Reducer reducer(source, rest, view, params);

    return reducer.run(detail, errorMessage, infoMessage);
}

GeoPolyReduce::GeoPolyReduce(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPolyReduce::~GeoPolyReduce()
{
}

const NodeSpec*
GeoPolyReduce::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPolyReduce::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    auto makeString = [this, &page](const QString& label, const char* name, const QString& toolTip, const std::string& defaultValue) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto makeToggle = [this, &page](const QString& label, const char* name, const QString& toolTip, bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto makeDouble = [this, &page](const QString& label, const char* name, const QString& toolTip, double defaultValue, double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };
    const QString weightHelp = tr(" Weights have no fixed range: raise one until it has the effect you want.");

    _group = makeString(tr("Group"), kGeoPolyReduceParamGroup,
                        tr("The polygons to reduce, as a group pattern: group names, element numbers, @attribute comparisons, ! and ^. "
                           "Empty reduces every polygon. Points shared with polygons outside the group do not move."),
                        std::string());
    {
        KnobChoicePtr target = createKnob<KnobChoice>(tr("Target").toStdString());
        target->setName(kGeoPolyReduceParamTarget);
        target->setHintToolTip(tr("How the number of polygons or points to keep is given.").toStdString());
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("percentPolygons", tr("Percent Polygons").toStdString(), tr("Keep Percentage of the polygons.").toStdString()));
        options.push_back(ChoiceOption("percentPoints", tr("Percent Points").toStdString(), tr("Keep Percentage of the points.").toStdString()));
        options.push_back(ChoiceOption("polygonCount", tr("Polygon Count").toStdString(), tr("Keep Final Count polygons.").toStdString()));
        options.push_back(ChoiceOption("pointCount", tr("Point Count").toStdString(), tr("Keep Final Count points.").toStdString()));
        target->populateChoices(options);
        target->setDefaultValue(static_cast<int>(eGeoPolyReduceTargetPercentPolygons));
        target->setAnimationEnabled(false);
        page->addKnob(target);
        _target = target;
    }
    _percentage = makeDouble(tr("Percentage"), kGeoPolyReduceParamPercentage, tr("The percentage of polygons or points to keep."), 25., 100.);
    if (const KnobDoublePtr percentage = _percentage.lock()) {
        percentage->setMaximum(100.);
    }
    {
        KnobIntPtr count = createKnob<KnobInt>(tr("Final Count").toStdString());
        count->setName(kGeoPolyReduceParamFinalCount);
        count->setHintToolTip(tr("The number of polygons or points to keep. With Keep Quads, the triangle count aimed for assumes the input's own "
                                 "mix of triangles and larger polygons comes back.")
                                  .toStdString());
        count->setDefaultValue(1000);
        count->setMinimum(0);
        count->setDisplayMinimum(0);
        count->setDisplayMaximum(100000);
        count->setAnimationEnabled(false);
        page->addKnob(count);
        _finalCount = count;
    }
    _continueReducing = makeToggle(tr("Continue Reducing"), kGeoPolyReduceParamContinueReducing,
                                   tr("Past the target, keep reducing while each collapse stays within Tolerance."), false);
    _tolerance = makeDouble(tr("Tolerance"), kGeoPolyReduceParamTolerance,
                            tr("How far, relative to the size of the geometry, the surface may move per collapse when Continue Reducing is on."),
                            1e-5, 0.01);
    if (const KnobDoublePtr tolerance = _tolerance.lock()) {
        tolerance->setDecimals(7);
    }
    _useNormalDeviation = makeToggle(tr("Use Normal Deviation"), kGeoPolyReduceParamUseNormalDeviation,
                                     tr("Refuse collapses that turn a triangle further than Normal Deviation from its direction in the input."), false);
    _normalDeviation = makeDouble(tr("Normal Deviation"), kGeoPolyReduceParamNormalDeviation,
                                  tr("The largest angle, in degrees, a triangle may turn from its input direction."), 30., 180.);
    if (const KnobDoublePtr deviation = _normalDeviation.lock()) {
        deviation->setMaximum(180.);
    }
    _useOriginalPositions = makeToggle(tr("Use Original Positions"), kGeoPolyReduceParamUseOriginalPositions,
                                       tr("Never move points: each collapse keeps one of the edge's two points where it is. Lower quality, but the "
                                          "remaining points line up with the input."),
                                       false);
    _keepQuads = makeToggle(tr("Keep Quads"), kGeoPolyReduceParamKeepQuads,
                            tr("Pair the reduced triangles back into planar, convex quads, first those that came from the same input polygon. "
                               "An edge in Lock Edges or across a seam is never removed by pairing."),
                            false);
    _equalizeLengths = makeDouble(tr("Equalize Lengths"), kGeoPolyReduceParamEqualizeLengths,
                                  tr("How much to favour evenly sized polygons over matching the input's shape.") + weightHelp, 1e-10, 0.01);
    if (const KnobDoublePtr equalize = _equalizeLengths.lock()) {
        equalize->setDecimals(12);
    }
    _boundaryWeight = makeDouble(tr("Boundary Weight"), kGeoPolyReduceParamBoundaryWeight,
                                 tr("How strongly unshared edges keep their shape.") + weightHelp, 1., 100.);
    _lockBoundary = makeToggle(tr("Lock Boundary"), kGeoPolyReduceParamLockBoundary, tr("Never move or remove a point on an unshared edge."), false);
    _seamWeight = makeDouble(tr("Seam Weight"), kGeoPolyReduceParamSeamWeight,
                             tr("How strongly seams, edges where Seam Attributes differ on either side, keep their shape. Seams are never "
                                "crossed whatever the weight; points on them only collapse along them.")
                                 + weightHelp,
                             1., 100.);
    _seamAttributes = makeString(tr("Seam Attributes"), kGeoPolyReduceParamSeamAttributes,
                                 tr("The vertex attributes whose differing values across an edge make it a seam, as names separated by spaces "
                                    "(* and ? wildcards, ^ to leave out). Other vertex attributes are averaged at each point."),
                                 "* ^N");
    _lockPoints = makeString(tr("Lock Points"), kGeoPolyReduceParamLockPoints,
                             tr("Points never moved or removed, as a point group pattern. Empty locks none."), std::string());
    _lockEdges = makeString(tr("Lock Edges"), kGeoPolyReduceParamLockEdges,
                            tr("Edges whose points are never moved or removed, as an edge pattern (point paths such as p3-4-5, edge groups). "
                               "Empty locks none."),
                            std::string());
    _softPoints = makeString(tr("Soft Points"), kGeoPolyReduceParamSoftPoints,
                             tr("Points that resist moving by Soft Point Weight, as a point group pattern."), std::string());
    _softPointWeight = makeDouble(tr("Soft Point Weight"), kGeoPolyReduceParamSoftPointWeight,
                                  tr("How strongly Soft Points stay where they are.") + weightHelp, 1., 100.);
    _softEdges = makeString(tr("Soft Edges"), kGeoPolyReduceParamSoftEdges,
                            tr("Edges that resist moving by Soft Edge Weight, as an edge pattern."), std::string());
    _softEdgeWeight = makeDouble(tr("Soft Edge Weight"), kGeoPolyReduceParamSoftEdgeWeight,
                                 tr("How strongly Soft Edges keep their shape.") + weightHelp, 1., 100.);
    _retainAttribute = makeString(tr("Retain Attribute"), kGeoPolyReduceParamRetainAttribute,
                                  tr("A numeric point or vertex attribute: more polygons are kept where its first component is high."), std::string());
    _retainWeight = makeDouble(tr("Retain Weight"), kGeoPolyReduceParamRetainWeight,
                               tr("A multiplier on Retain Attribute.") + weightHelp, 1., 100.);
    _useUV = makeToggle(tr("Use UV"), kGeoPolyReduceParamUseUV, tr("Keep polygons where uv changes unevenly."), true);
    _uvWeight = makeDouble(tr("UV Weight"), kGeoPolyReduceParamUVWeight, tr("How strongly uv is kept.") + weightHelp, 1., 100.);
    _useN = makeToggle(tr("Use N"), kGeoPolyReduceParamUseN, tr("Keep polygons where the normals N change."), false);
    _nWeight = makeDouble(tr("N Weight"), kGeoPolyReduceParamNWeight, tr("How strongly N is kept.") + weightHelp, 1., 100.);
    _useCd = makeToggle(tr("Use Cd"), kGeoPolyReduceParamUseCd, tr("Keep polygons where the colour Cd changes."), false);
    _cdWeight = makeDouble(tr("Cd Weight"), kGeoPolyReduceParamCdWeight, tr("How strongly Cd is kept.") + weightHelp, 1., 100.);
    _attributes = makeString(tr("Attributes"), kGeoPolyReduceParamAttributes,
                             tr("Further numeric point or vertex attributes to keep where they change, as names separated by spaces (* and ? "
                                "wildcards, ^ to leave out)."),
                             std::string());
    _attributeWeight = makeDouble(tr("Attribute Weight"), kGeoPolyReduceParamAttributeWeight,
                                  tr("How strongly Attributes are kept.") + weightHelp, 1., 100.);
    _silhouetteWeight = makeDouble(tr("Silhouette Weight"), kGeoPolyReduceParamSilhouetteWeight,
                                   tr("With geometry in the View input, how strongly the outline is kept as seen from its points, from anywhere "
                                      "along its curves and from anywhere inside its closed surfaces: where a face turned toward the view meets "
                                      "one turned away.")
                                       + weightHelp,
                                   1., 100.);
    _frontFacingWeight = makeDouble(tr("Front Facing Weight"), kGeoPolyReduceParamFrontFacingWeight,
                                    tr("With geometry in the View input, how strongly polygons turned toward it are kept. Occlusion is not tested.")
                                        + weightHelp,
                                    0., 100.);

    updateEnabled();
} // GeoPolyReduce::initializeKnobs

void
GeoPolyReduce::updateEnabled()
{
    auto on = [](const KnobBoolWPtr& weak) {
        const KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    auto enable = [](const auto& weak, bool enabled) {
        if (const auto knob = weak.lock()) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    int target = static_cast<int>(eGeoPolyReduceTargetPercentPolygons);
    if (const KnobChoicePtr knob = _target.lock()) {
        target = knob->getValue();
    }
    const bool percent = target == static_cast<int>(eGeoPolyReduceTargetPercentPolygons) || target == static_cast<int>(eGeoPolyReduceTargetPercentPoints);
    enable(_percentage, percent);
    enable(_finalCount, !percent);
    enable(_tolerance, on(_continueReducing));
    enable(_normalDeviation, on(_useNormalDeviation));
    enable(_boundaryWeight, !on(_lockBoundary));
    enable(_uvWeight, on(_useUV));
    enable(_nWeight, on(_useN));
    enable(_cdWeight, on(_useCd));
}

void
GeoPolyReduce::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoPolyReduce::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr target = _target.lock();
    if (target && k == target.get()) {
        updateEnabled();

        return true;
    }
    for (const KnobBoolWPtr& weak : { _continueReducing, _useNormalDeviation, _lockBoundary, _useUV, _useN, _useCd }) {
        const KnobBoolPtr toggle = weak.lock();
        if (toggle && k == toggle.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoPolyReduceParams
GeoPolyReduce::readParams(double time,
                          ViewSpec view) const
{
    GeoPolyReduceParams p;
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
    text(_group, &p.group);
    if (const KnobChoicePtr knob = _target.lock()) {
        const int value = knob->getValueAtTime(time, 0, view);
        if (value >= static_cast<int>(eGeoPolyReduceTargetPercentPolygons) && value <= static_cast<int>(eGeoPolyReduceTargetPointCount)) {
            p.target = static_cast<GeoPolyReduceTargetEnum>(value);
        }
    }
    number(_percentage, &p.percentage);
    if (const KnobIntPtr knob = _finalCount.lock()) {
        p.finalCount = knob->getValueAtTime(time, 0, view);
    }
    flag(_continueReducing, &p.continueReducing);
    number(_tolerance, &p.tolerance);
    flag(_useNormalDeviation, &p.useNormalDeviation);
    number(_normalDeviation, &p.normalDeviation);
    flag(_useOriginalPositions, &p.useOriginalPositions);
    flag(_keepQuads, &p.keepQuads);
    number(_equalizeLengths, &p.equalizeLengths);
    number(_boundaryWeight, &p.boundaryWeight);
    flag(_lockBoundary, &p.lockBoundary);
    number(_seamWeight, &p.seamWeight);
    text(_seamAttributes, &p.seamAttributes);
    text(_lockPoints, &p.lockPoints);
    text(_lockEdges, &p.lockEdges);
    text(_softPoints, &p.softPoints);
    number(_softPointWeight, &p.softPointWeight);
    text(_softEdges, &p.softEdges);
    number(_softEdgeWeight, &p.softEdgeWeight);
    text(_retainAttribute, &p.retainAttribute);
    number(_retainWeight, &p.retainWeight);
    flag(_useUV, &p.useUV);
    number(_uvWeight, &p.uvWeight);
    flag(_useN, &p.useN);
    number(_nWeight, &p.nWeight);
    flag(_useCd, &p.useCd);
    number(_cdWeight, &p.cdWeight);
    text(_attributes, &p.attributes);
    number(_attributeWeight, &p.attributeWeight);
    number(_silhouetteWeight, &p.silhouetteWeight);
    number(_frontFacingWeight, &p.frontFacingWeight);

    return p;
} // GeoPolyReduce::readParams

StatusEnum
GeoPolyReduce::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const GeoPolyReduceParams params = readParams(args.time, args.view);
    const GeoDetailConstPtr rest = args.getInputDetail(1);
    const GeoDetailConstPtr view = args.getInputDetail(2);
    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&params, &rest, &view, &info](GeoDetailBuilder& detail, std::string* error) { return geoPolyReduce(detail, rest.get(), view.get(), params, error, &info) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (info.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeInfo, info);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
