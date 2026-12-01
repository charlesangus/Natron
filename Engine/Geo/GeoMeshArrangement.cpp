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

#include "GeoMeshArrangement.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <unordered_map>
#include <utility>

#include <QtCore/QThreadPool>

#include <CDT.h>
#include <exact_predicates.h>

#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;
typedef std::array<double, 2> Vec2;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
add(const Vec3& a,
    const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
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
distance(const Vec3& a,
         const Vec3& b)
{
    const Vec3 d = sub(a, b);

    return std::sqrt(dot(d, d));
}

int
signOf(double v)
{
    return (v > 0.) - (v < 0.);
}

// Dropping the axis keeps the remaining two in cyclic order, so a triangle whose normal points
// along +axis stays counterclockwise.
Vec2
project(const Vec3& p,
        int axis)
{
    switch (axis) {
    case 0:
        return { p[1], p[2] };
    case 1:
        return { p[2], p[0] };
    default:
        return { p[0], p[1] };
    }
}

int
orient2dSign(const Vec2& a,
             const Vec2& b,
             const Vec2& c)
{
    return signOf(pred_orient2d(a.data(), b.data(), c.data()));
}

int
orient3dSign(const Vec3& a,
             const Vec3& b,
             const Vec3& c,
             const Vec3& d)
{
    return signOf(pred_orient3d(a.data(), b.data(), c.data(), d.data()));
}

class MinUnionFind {
public:
    explicit MinUnionFind(std::size_t size)
        : _parent(size)
    {
        std::iota(_parent.begin(), _parent.end(), 0);
    }

    std::int32_t find(std::int32_t x)
    {
        while (_parent[std::size_t(x)] != x) {
            _parent[std::size_t(x)] = _parent[std::size_t(_parent[std::size_t(x)])];
            x = _parent[std::size_t(x)];
        }

        return x;
    }

    // The smaller root wins so representatives do not depend on the order of the unions.
    void unite(std::int32_t a,
               std::int32_t b)
    {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (b < a) {
            std::swap(a, b);
        }
        _parent[std::size_t(b)] = a;
    }

private:
    std::vector<std::int32_t> _parent;
};

void
parallelFor(int threads,
            std::size_t count,
            const std::function<void(std::size_t)>& body)
{
    if (threads <= 1 || count < 2) {
        for (std::size_t i = 0; i < count; ++i) {
            body(i);
        }

        return;
    }
    const std::size_t chunks = std::min<std::size_t>(count, std::size_t(threads) * 8);
    const std::size_t perChunk = (count + chunks - 1) / chunks;
    const int chunkCount = int((count + perChunk - 1) / perChunk);
    parallelForOnGlobalPool(chunkCount, threads, [&](int c) {
        const std::size_t begin = std::size_t(c) * perChunk;
        const std::size_t end = std::min(count, begin + perChunk);
        for (std::size_t i = begin; i < end; ++i) {
            body(i);
        }
    });
}

void
sortUnique(std::vector<std::int32_t>& v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

bool
containsSorted(const std::vector<std::int32_t>& v,
               std::int32_t x)
{
    return std::binary_search(v.begin(), v.end(), x);
}

std::uint64_t
pairKey(std::int32_t a,
        std::int32_t b)
{
    if (b < a) {
        std::swap(a, b);
    }

    return (std::uint64_t(std::uint32_t(a)) << 32) | std::uint64_t(std::uint32_t(b));
}

struct Tri {
    std::array<std::int32_t, 3> v = { 0, 0, 0 };
    std::array<std::int32_t, 3> e = { -1, -1, -1 };
    int axis = 2;
    // Sign of the triangle's orientation in its projection.
    int orient = 0;
    bool degenerate = true;
};

struct EdgeRec {
    std::int32_t a = 0;
    std::int32_t b = 0;
    std::vector<std::int32_t> triangles;
};

enum LocKindEnum : std::int8_t {
    eLocVertex = 0,
    eLocEdge,
    eLocInterior,
};

struct Loc {
    LocKindEnum kind = eLocInterior;
    std::int8_t index = 0;
};

enum KeyKindEnum : std::int8_t {
    eKeyVertex = 0,
    eKeyEdgePlane,
    eKeyEdgeEdge,
    eKeyPlanes,
};

struct Key {
    KeyKindEnum kind = eKeyVertex;
    std::array<std::int32_t, 3> ids = { -1, -1, -1 };

    bool operator==(const Key& o) const
    {
        return kind == o.kind && ids == o.ids;
    }

    bool operator<(const Key& o) const
    {
        if (kind != o.kind) {
            return kind < o.kind;
        }

        return ids < o.ids;
    }
};

enum CarrierKindEnum : std::int8_t {
    eCarrierEdge = 0,
    eCarrierPlanes,
};

struct Carrier {
    CarrierKindEnum kind = eCarrierEdge;
    std::int32_t a = -1;
    std::int32_t b = -1;

    bool operator==(const Carrier& o) const
    {
        return kind == o.kind && a == o.a && b == o.b;
    }
};

struct PairPoint {
    Key key;
    Loc locA;
    Loc locB;
    Vec3 approx = { 0., 0., 0. };
};

struct PairSegment {
    std::int32_t p = 0;
    std::int32_t q = 0;
    Carrier carrier;
};

struct PairResult {
    std::int32_t a = -1;
    std::int32_t b = -1;
    bool coplanar = false;
    std::vector<PairPoint> points;
    std::vector<PairSegment> segments;
};

struct Segment {
    std::int32_t p = 0;
    std::int32_t q = 0;
    Carrier carrier;
    std::array<std::int32_t, 2> tris = { -1, -1 };
    std::vector<std::int32_t> splits;
};

struct Context {
    std::vector<Vec3> pos;
    // Index of the first input position of each welded point.
    std::vector<std::int32_t> weldSource;
    std::vector<Tri> tris;
    std::vector<EdgeRec> edges;
    std::vector<Vec3> triNormal;
    // Plane representative of each triangle: the smallest triangle exactly coplanar with it
    // through a chain of overlapping coplanar pairs.
    std::vector<std::int32_t> planeRep;

    const Vec3& corner(std::int32_t t,
                       int c) const
    {
        return pos[std::size_t(tris[std::size_t(t)].v[std::size_t(c)])];
    }
};

void
weld(const GeoMeshArrangementInput& input,
     Context& ctx,
     std::vector<std::int32_t>& welded)
{
    const std::size_t n = input.positions.size();
    std::vector<std::int32_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::int32_t a, std::int32_t b) {
        const Vec3& pa = input.positions[std::size_t(a)];
        const Vec3& pb = input.positions[std::size_t(b)];
        if (pa != pb) {
            return pa < pb;
        }

        return a < b;
    });
    std::vector<std::int32_t> groupRep(n, -1);
    for (std::size_t i = 0; i < n;) {
        std::size_t j = i + 1;
        while (j < n && input.positions[std::size_t(order[j])] == input.positions[std::size_t(order[i])]) {
            ++j;
        }
        for (std::size_t k = i; k < j; ++k) {
            groupRep[std::size_t(order[k])] = order[i];
        }
        i = j;
    }
    welded.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        const std::int32_t rep = groupRep[i];
        if (welded[std::size_t(rep)] < 0) {
            welded[std::size_t(rep)] = std::int32_t(ctx.pos.size());
            ctx.pos.push_back(input.positions[std::size_t(rep)]);
            ctx.weldSource.push_back(rep);
        }
        welded[i] = welded[std::size_t(rep)];
    }
}

void
prepareTriangles(const GeoMeshArrangementInput& input,
                 const std::vector<std::int32_t>& welded,
                 Context& ctx)
{
    const std::size_t n = input.triangles.size();
    ctx.tris.resize(n);
    ctx.triNormal.resize(n);
    std::unordered_map<std::uint64_t, std::int32_t> edgeIds;
    for (std::size_t t = 0; t < n; ++t) {
        Tri& tri = ctx.tris[t];
        bool valid = true;
        for (int c = 0; c < 3; ++c) {
            const std::int32_t p = input.triangles[t].points[std::size_t(c)];
            if (p < 0 || std::size_t(p) >= welded.size()) {
                valid = false;
                break;
            }
            tri.v[std::size_t(c)] = welded[std::size_t(p)];
        }
        if (!valid) {
            tri.v = { 0, 0, 0 };
            continue;
        }
        const Vec3& a = ctx.pos[std::size_t(tri.v[0])];
        const Vec3& b = ctx.pos[std::size_t(tri.v[1])];
        const Vec3& c = ctx.pos[std::size_t(tri.v[2])];
        bool finite = true;
        for (int k = 0; k < 3; ++k) {
            finite = finite && std::isfinite(a[std::size_t(k)]) && std::isfinite(b[std::size_t(k)]) && std::isfinite(c[std::size_t(k)]);
        }
        const Vec3 normal = cross(sub(b, a), sub(c, a));
        ctx.triNormal[t] = normal;
        if (!finite || tri.v[0] == tri.v[1] || tri.v[1] == tri.v[2] || tri.v[2] == tri.v[0]) {
            continue;
        }
        std::array<int, 3> axes = { 0, 1, 2 };
        std::stable_sort(axes.begin(), axes.end(), [&](int x, int y) {
            return std::fabs(normal[std::size_t(x)]) > std::fabs(normal[std::size_t(y)]);
        });
        for (int axis : axes) {
            const int o = orient2dSign(project(a, axis), project(b, axis), project(c, axis));
            if (o != 0) {
                tri.axis = axis;
                tri.orient = o;
                tri.degenerate = false;
                break;
            }
        }
        if (tri.degenerate) {
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            const std::int32_t va = tri.v[std::size_t(k)];
            const std::int32_t vb = tri.v[std::size_t((k + 1) % 3)];
            const std::uint64_t key = pairKey(va, vb);
            auto it = edgeIds.find(key);
            if (it == edgeIds.end()) {
                it = edgeIds.emplace(key, std::int32_t(ctx.edges.size())).first;
                EdgeRec rec;
                rec.a = std::min(va, vb);
                rec.b = std::max(va, vb);
                ctx.edges.push_back(rec);
            }
            tri.e[std::size_t(k)] = it->second;
            ctx.edges[std::size_t(it->second)].triangles.push_back(std::int32_t(t));
        }
    }
}

struct Box {
    Vec3 lo = { 0., 0., 0. };
    Vec3 hi = { 0., 0., 0. };
};

bool
overlaps(const Box& a,
         const Box& b)
{
    for (int k = 0; k < 3; ++k) {
        if (a.hi[std::size_t(k)] < b.lo[std::size_t(k)] || b.hi[std::size_t(k)] < a.lo[std::size_t(k)]) {
            return false;
        }
    }

    return true;
}

Box
merged(const Box& a,
       const Box& b)
{
    Box r;
    for (int k = 0; k < 3; ++k) {
        r.lo[std::size_t(k)] = std::min(a.lo[std::size_t(k)], b.lo[std::size_t(k)]);
        r.hi[std::size_t(k)] = std::max(a.hi[std::size_t(k)], b.hi[std::size_t(k)]);
    }

    return r;
}

class Bvh {
public:
    Bvh(const std::vector<Box>& boxes,
        const std::vector<std::int32_t>& items)
        : _boxes(boxes)
        , _items(items)
    {
        if (_items.empty()) {
            return;
        }
        std::vector<Vec3> centre(boxes.size());
        for (std::int32_t i : _items) {
            centre[std::size_t(i)] = scale(add(boxes[std::size_t(i)].lo, boxes[std::size_t(i)].hi), 0.5);
        }
        struct Task {
            std::int32_t node;
            std::int32_t begin;
            std::int32_t end;
        };
        std::vector<Task> stack;
        _nodes.push_back(Node());
        stack.push_back({ 0, 0, std::int32_t(_items.size()) });
        while (!stack.empty()) {
            const Task task = stack.back();
            stack.pop_back();
            Box box = boxes[std::size_t(_items[std::size_t(task.begin)])];
            Box centres = { centre[std::size_t(_items[std::size_t(task.begin)])], centre[std::size_t(_items[std::size_t(task.begin)])] };
            for (std::int32_t i = task.begin + 1; i < task.end; ++i) {
                const std::int32_t item = _items[std::size_t(i)];
                box = merged(box, boxes[std::size_t(item)]);
                centres = merged(centres, Box { centre[std::size_t(item)], centre[std::size_t(item)] });
            }
            _nodes[std::size_t(task.node)].box = box;
            if (task.end - task.begin <= kLeafSize) {
                _nodes[std::size_t(task.node)].begin = task.begin;
                _nodes[std::size_t(task.node)].end = task.end;
                continue;
            }
            int axis = 0;
            for (int k = 1; k < 3; ++k) {
                if (centres.hi[std::size_t(k)] - centres.lo[std::size_t(k)] > centres.hi[std::size_t(axis)] - centres.lo[std::size_t(axis)]) {
                    axis = k;
                }
            }
            const std::int32_t mid = (task.begin + task.end) / 2;
            std::nth_element(_items.begin() + task.begin, _items.begin() + mid, _items.begin() + task.end, [&](std::int32_t x, std::int32_t y) {
                const double cx = centre[std::size_t(x)][std::size_t(axis)];
                const double cy = centre[std::size_t(y)][std::size_t(axis)];
                if (cx != cy) {
                    return cx < cy;
                }

                return x < y;
            });
            const std::int32_t left = std::int32_t(_nodes.size());
            _nodes.push_back(Node());
            _nodes.push_back(Node());
            _nodes[std::size_t(task.node)].left = left;
            stack.push_back({ left, task.begin, mid });
            stack.push_back({ left + 1, mid, task.end });
        }
    }

    void query(const Box& box,
               std::vector<std::int32_t>& out) const
    {
        if (_nodes.empty()) {
            return;
        }
        std::vector<std::int32_t> stack(1, 0);
        while (!stack.empty()) {
            const Node& node = _nodes[std::size_t(stack.back())];
            stack.pop_back();
            if (!overlaps(node.box, box)) {
                continue;
            }
            if (node.left < 0) {
                for (std::int32_t i = node.begin; i < node.end; ++i) {
                    const std::int32_t item = _items[std::size_t(i)];
                    if (overlaps(_boxes[std::size_t(item)], box)) {
                        out.push_back(item);
                    }
                }
                continue;
            }
            stack.push_back(node.left);
            stack.push_back(node.left + 1);
        }
    }

private:
    static constexpr std::int32_t kLeafSize = 4;

    struct Node {
        Box box;
        std::int32_t left = -1;
        std::int32_t begin = 0;
        std::int32_t end = 0;
    };

    const std::vector<Box>& _boxes;
    std::vector<std::int32_t> _items;
    std::vector<Node> _nodes;
};

std::vector<std::pair<std::int32_t, std::int32_t>>
candidatePairs(const Context& ctx,
               bool bruteForce,
               int threads)
{
    const std::size_t n = ctx.tris.size();
    std::vector<Box> boxes(n);
    std::vector<std::int32_t> live;
    for (std::size_t t = 0; t < n; ++t) {
        if (ctx.tris[t].degenerate) {
            continue;
        }
        live.push_back(std::int32_t(t));
        Box b { ctx.corner(std::int32_t(t), 0), ctx.corner(std::int32_t(t), 0) };
        for (int c = 1; c < 3; ++c) {
            b = merged(b, Box { ctx.corner(std::int32_t(t), c), ctx.corner(std::int32_t(t), c) });
        }
        boxes[t] = b;
    }
    std::vector<std::vector<std::int32_t>> perTri(live.size());
    if (bruteForce) {
        parallelFor(threads, live.size(), [&](std::size_t i) {
            for (std::size_t j = i + 1; j < live.size(); ++j) {
                if (overlaps(boxes[std::size_t(live[i])], boxes[std::size_t(live[j])])) {
                    perTri[i].push_back(live[j]);
                }
            }
        });
    } else {
        const Bvh bvh(boxes, live);
        parallelFor(threads, live.size(), [&](std::size_t i) {
            std::vector<std::int32_t> hits;
            bvh.query(boxes[std::size_t(live[i])], hits);
            for (std::int32_t h : hits) {
                if (h > live[i]) {
                    perTri[i].push_back(h);
                }
            }
            std::sort(perTri[i].begin(), perTri[i].end());
        });
    }
    std::vector<std::pair<std::int32_t, std::int32_t>> pairs;
    for (std::size_t i = 0; i < live.size(); ++i) {
        for (std::int32_t j : perTri[i]) {
            pairs.emplace_back(live[i], j);
        }
    }

    return pairs;
}

Vec3
edgePlanePoint(const Context& ctx,
               std::int32_t edge,
               std::int32_t tri)
{
    const Vec3& p = ctx.pos[std::size_t(ctx.edges[std::size_t(edge)].a)];
    const Vec3& q = ctx.pos[std::size_t(ctx.edges[std::size_t(edge)].b)];
    const Vec3& a = ctx.corner(tri, 0);
    const Vec3& b = ctx.corner(tri, 1);
    const Vec3& c = ctx.corner(tri, 2);
    const double op = pred_orient3d(a.data(), b.data(), c.data(), p.data());
    const double oq = pred_orient3d(a.data(), b.data(), c.data(), q.data());
    const double denom = op - oq;
    double t = denom != 0. ? op / denom : 0.5;
    t = std::clamp(t, 0., 1.);

    return add(p, scale(sub(q, p), t));
}

Vec3
edgeEdgePoint(const Context& ctx,
              std::int32_t e1,
              std::int32_t e2)
{
    const Vec3& p = ctx.pos[std::size_t(ctx.edges[std::size_t(e1)].a)];
    const Vec3& q = ctx.pos[std::size_t(ctx.edges[std::size_t(e1)].b)];
    const Vec3& r = ctx.pos[std::size_t(ctx.edges[std::size_t(e2)].a)];
    const Vec3& s = ctx.pos[std::size_t(ctx.edges[std::size_t(e2)].b)];
    const Vec3 d1 = sub(q, p);
    const Vec3 d2 = sub(s, r);
    const Vec3 n = cross(d1, d2);
    const double nn = dot(n, n);
    if (!(nn > 0.)) {
        return scale(add(p, q), 0.5);
    }
    double t = dot(cross(sub(r, p), d2), n) / nn;
    t = std::clamp(t, 0., 1.);

    return add(p, scale(d1, t));
}

Vec3
threePlanePoint(const Context& ctx,
                std::int32_t t1,
                std::int32_t t2,
                std::int32_t t3)
{
    const Vec3& n1 = ctx.triNormal[std::size_t(t1)];
    const Vec3& n2 = ctx.triNormal[std::size_t(t2)];
    const Vec3& n3 = ctx.triNormal[std::size_t(t3)];
    const double d1 = dot(n1, ctx.corner(t1, 0));
    const double d2 = dot(n2, ctx.corner(t2, 0));
    const double d3 = dot(n3, ctx.corner(t3, 0));
    const Vec3 c23 = cross(n2, n3);
    const double det = dot(n1, c23);
    if (det == 0.) {
        return ctx.corner(t1, 0);
    }
    const Vec3 num = add(add(scale(c23, d1), scale(cross(n3, n1), d2)), scale(cross(n1, n2), d3));

    return scale(num, 1. / det);
}

Vec3
evaluateKey(const Context& ctx,
            const Key& key)
{
    switch (key.kind) {
    case eKeyVertex:
        return ctx.pos[std::size_t(key.ids[0])];
    case eKeyEdgePlane:
        return edgePlanePoint(ctx, key.ids[0], key.ids[1]);
    case eKeyEdgeEdge:
        return edgeEdgePoint(ctx, key.ids[0], key.ids[1]);
    case eKeyPlanes:
        return threePlanePoint(ctx, key.ids[0], key.ids[1], key.ids[2]);
    }

    return { 0., 0., 0. };
}

Key
vertexKey(std::int32_t v)
{
    Key k;
    k.kind = eKeyVertex;
    k.ids = { v, -1, -1 };

    return k;
}

Key
edgePlaneKey(std::int32_t edge,
             std::int32_t tri)
{
    Key k;
    k.kind = eKeyEdgePlane;
    k.ids = { edge, tri, -1 };

    return k;
}

Key
edgeEdgeKey(std::int32_t e1,
            std::int32_t e2)
{
    Key k;
    k.kind = eKeyEdgeEdge;
    k.ids = { std::min(e1, e2), std::max(e1, e2), -1 };

    return k;
}

Key
planesKey(std::int32_t a,
          std::int32_t b,
          std::int32_t c)
{
    Key k;
    k.kind = eKeyPlanes;
    std::array<std::int32_t, 3> ids = { a, b, c };
    std::sort(ids.begin(), ids.end());
    k.ids = ids;

    return k;
}

// Whether p lies in the closed triangle c (counterclockwise when orient > 0), and where.
bool
classify2d(const Vec2& p,
           const std::array<Vec2, 3>& c,
           int orient,
           Loc& loc)
{
    std::array<int, 3> o;
    int zeros = 0;
    for (int k = 0; k < 3; ++k) {
        o[std::size_t(k)] = orient * orient2dSign(c[std::size_t(k)], c[std::size_t((k + 1) % 3)], p);
        if (o[std::size_t(k)] < 0) {
            return false;
        }
        zeros += o[std::size_t(k)] == 0;
    }
    if (zeros == 0) {
        loc = { eLocInterior, 0 };
    } else if (zeros == 1) {
        for (int k = 0; k < 3; ++k) {
            if (o[std::size_t(k)] == 0) {
                loc = { eLocEdge, std::int8_t(k) };
            }
        }
    } else if (zeros == 2) {
        for (int k = 0; k < 3; ++k) {
            if (o[std::size_t(k)] == 0 && o[std::size_t((k + 1) % 3)] == 0) {
                loc = { eLocVertex, std::int8_t((k + 1) % 3) };
            }
        }
    } else {
        return false;
    }

    return true;
}

bool
locOnEdge(const Loc& loc,
          int edge)
{
    if (loc.kind == eLocEdge) {
        return loc.index == edge;
    }
    if (loc.kind == eLocVertex) {
        return loc.index == edge || loc.index == (edge + 1) % 3;
    }

    return false;
}

class PairBuilder {
public:
    PairBuilder(const Context& ctx,
                std::int32_t a,
                std::int32_t b)
        : _ctx(ctx)
    {
        _r.a = a;
        _r.b = b;
    }

    PairResult run()
    {
        const Tri& A = _ctx.tris[std::size_t(_r.a)];
        const Tri& B = _ctx.tris[std::size_t(_r.b)];
        std::array<int, 3> sA, sB;
        bool allZero = true;
        for (int i = 0; i < 3; ++i) {
            sA[std::size_t(i)] = orient3dSign(_ctx.corner(_r.b, 0), _ctx.corner(_r.b, 1), _ctx.corner(_r.b, 2), _ctx.corner(_r.a, i));
            sB[std::size_t(i)] = orient3dSign(_ctx.corner(_r.a, 0), _ctx.corner(_r.a, 1), _ctx.corner(_r.a, 2), _ctx.corner(_r.b, i));
            allZero = allZero && sA[std::size_t(i)] == 0;
        }
        _r.coplanar = allZero;
        if ((sA[0] == sA[1] && sA[1] == sA[2] && sA[0] != 0) || (sB[0] == sB[1] && sB[1] == sB[2] && sB[0] != 0)) {
            return std::move(_r);
        }
        int shared = 0;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                shared += A.v[std::size_t(i)] == B.v[std::size_t(j)];
            }
        }
        if (shared == 2) {
            if (!_r.coplanar) {
                return std::move(_r);
            }
            if (sharedEdgeOppositeSides(A, B)) {
                return std::move(_r);
            }
        }
        if (_r.coplanar) {
            coplanar(A, B);
        } else {
            transverse(sA, sB);
        }

        return std::move(_r);
    }

private:
    bool sharedEdgeOppositeSides(const Tri& A,
                                 const Tri& B) const
    {
        std::int32_t otherA = -1, otherB = -1;
        std::vector<std::int32_t> common;
        for (int i = 0; i < 3; ++i) {
            const std::int32_t v = A.v[std::size_t(i)];
            if (std::find(B.v.begin(), B.v.end(), v) != B.v.end()) {
                common.push_back(v);
            } else {
                otherA = v;
            }
        }
        for (int j = 0; j < 3; ++j) {
            if (std::find(A.v.begin(), A.v.end(), B.v[std::size_t(j)]) == A.v.end()) {
                otherB = B.v[std::size_t(j)];
            }
        }
        const int axis = A.axis;
        const Vec2 u = project(_ctx.pos[std::size_t(common[0])], axis);
        const Vec2 w = project(_ctx.pos[std::size_t(common[1])], axis);
        const int oa = orient2dSign(u, w, project(_ctx.pos[std::size_t(otherA)], axis));
        const int ob = orient2dSign(u, w, project(_ctx.pos[std::size_t(otherB)], axis));

        return oa * ob < 0;
    }

    std::int32_t addPoint(const Key& key,
                          Loc locA,
                          Loc locB)
    {
        for (std::size_t i = 0; i < _r.points.size(); ++i) {
            if (_r.points[i].key == key) {
                return std::int32_t(i);
            }
        }
        PairPoint p;
        p.key = key;
        p.locA = locA;
        p.locB = locB;
        p.approx = evaluateKey(_ctx, key);
        _r.points.push_back(p);

        return std::int32_t(_r.points.size() - 1);
    }

    void addSegment(std::int32_t p,
                    std::int32_t q,
                    const Carrier& carrier)
    {
        if (p == q) {
            return;
        }
        for (const PairSegment& s : _r.segments) {
            if ((s.p == p && s.q == q) || (s.p == q && s.q == p)) {
                return;
            }
        }
        _r.segments.push_back({ p, q, carrier });
    }

    // Edge k of `self` crossing the plane of `other` strictly; isA tells which side of the pair self is.
    void edgeThroughTriangle(std::int32_t selfIndex,
                             std::int32_t otherIndex,
                             const std::array<int, 3>& s,
                             bool isA)
    {
        const Tri& self = _ctx.tris[std::size_t(selfIndex)];
        const Tri& other = _ctx.tris[std::size_t(otherIndex)];
        for (int k = 0; k < 3; ++k) {
            if (s[std::size_t(k)] * s[std::size_t((k + 1) % 3)] >= 0) {
                continue;
            }
            const Vec3& p = _ctx.corner(selfIndex, k);
            const Vec3& q = _ctx.corner(selfIndex, (k + 1) % 3);
            std::array<int, 3> o;
            bool pos = false, neg = false;
            int zeros = 0;
            for (int j = 0; j < 3; ++j) {
                o[std::size_t(j)] = orient3dSign(p, q, _ctx.corner(otherIndex, j), _ctx.corner(otherIndex, (j + 1) % 3));
                pos = pos || o[std::size_t(j)] > 0;
                neg = neg || o[std::size_t(j)] < 0;
                zeros += o[std::size_t(j)] == 0;
            }
            if (pos && neg) {
                continue;
            }
            const Loc selfLoc = { eLocEdge, std::int8_t(k) };
            Key key;
            Loc otherLoc;
            if (zeros == 0) {
                key = edgePlaneKey(self.e[std::size_t(k)], otherIndex);
                otherLoc = { eLocInterior, 0 };
            } else if (zeros == 1) {
                int j = 0;
                while (o[std::size_t(j)] != 0) {
                    ++j;
                }
                key = edgeEdgeKey(self.e[std::size_t(k)], other.e[std::size_t(j)]);
                otherLoc = { eLocEdge, std::int8_t(j) };
            } else if (zeros == 2) {
                int m = 0;
                for (int j = 0; j < 3; ++j) {
                    if (o[std::size_t(j)] == 0 && o[std::size_t((j + 1) % 3)] == 0) {
                        m = (j + 1) % 3;
                    }
                }
                key = vertexKey(other.v[std::size_t(m)]);
                otherLoc = { eLocVertex, std::int8_t(m) };
            } else {
                continue;
            }
            if (isA) {
                addPoint(key, selfLoc, otherLoc);
            } else {
                addPoint(key, otherLoc, selfLoc);
            }
        }
    }

    void vertexInPlane(std::int32_t selfIndex,
                       std::int32_t otherIndex,
                       const std::array<int, 3>& s,
                       bool isA)
    {
        const Tri& self = _ctx.tris[std::size_t(selfIndex)];
        const Tri& other = _ctx.tris[std::size_t(otherIndex)];
        std::array<Vec2, 3> c;
        for (int j = 0; j < 3; ++j) {
            c[std::size_t(j)] = project(_ctx.corner(otherIndex, j), other.axis);
        }
        for (int i = 0; i < 3; ++i) {
            if (s[std::size_t(i)] != 0) {
                continue;
            }
            Loc otherLoc;
            if (!classify2d(project(_ctx.corner(selfIndex, i), other.axis), c, other.orient, otherLoc)) {
                continue;
            }
            const Loc selfLoc = { eLocVertex, std::int8_t(i) };
            const Key key = vertexKey(self.v[std::size_t(i)]);
            if (isA) {
                addPoint(key, selfLoc, otherLoc);
            } else {
                addPoint(key, otherLoc, selfLoc);
            }
        }
    }

    Carrier edgeCarrier(bool forA) const
    {
        const Tri& T = _ctx.tris[std::size_t(forA ? _r.a : _r.b)];
        for (int k = 0; k < 3; ++k) {
            bool all = true;
            for (const PairPoint& p : _r.points) {
                all = all && locOnEdge(forA ? p.locA : p.locB, k);
            }
            if (all) {
                return { eCarrierEdge, T.e[std::size_t(k)], -1 };
            }
        }

        return { eCarrierPlanes, -1, -1 };
    }

    void transverse(const std::array<int, 3>& sA,
                    const std::array<int, 3>& sB)
    {
        vertexInPlane(_r.a, _r.b, sA, true);
        vertexInPlane(_r.b, _r.a, sB, false);
        edgeThroughTriangle(_r.a, _r.b, sA, true);
        edgeThroughTriangle(_r.b, _r.a, sB, false);
        if (_r.points.size() < 2) {
            return;
        }
        const Vec3 dir = cross(_ctx.triNormal[std::size_t(_r.a)], _ctx.triNormal[std::size_t(_r.b)]);
        std::vector<std::int32_t> order(_r.points.size());
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](std::int32_t x, std::int32_t y) {
            const double dx = dot(dir, _r.points[std::size_t(x)].approx);
            const double dy = dot(dir, _r.points[std::size_t(y)].approx);
            if (dx != dy) {
                return dx < dy;
            }

            return _r.points[std::size_t(x)].key < _r.points[std::size_t(y)].key;
        });
        Carrier carrier = edgeCarrier(true);
        if (carrier.kind != eCarrierEdge) {
            carrier = edgeCarrier(false);
        }
        if (carrier.kind != eCarrierEdge) {
            carrier = { eCarrierPlanes, _r.a, _r.b };
        }
        for (std::size_t i = 0; i + 1 < order.size(); ++i) {
            addSegment(order[i], order[i + 1], carrier);
        }
    }

    void coplanarEdgePieces(bool forA,
                            const std::array<Vec2, 3>& otherCorners,
                            int otherOrient,
                            int axis)
    {
        const std::int32_t selfIndex = forA ? _r.a : _r.b;
        const Tri& self = _ctx.tris[std::size_t(selfIndex)];
        for (int k = 0; k < 3; ++k) {
            const Vec3& a = _ctx.corner(selfIndex, k);
            const Vec3 d = sub(_ctx.corner(selfIndex, (k + 1) % 3), a);
            std::vector<std::pair<double, std::int32_t>> along;
            for (std::size_t i = 0; i < _r.points.size(); ++i) {
                if (locOnEdge(forA ? _r.points[i].locA : _r.points[i].locB, k)) {
                    along.emplace_back(dot(sub(_r.points[i].approx, a), d), std::int32_t(i));
                }
            }
            std::sort(along.begin(), along.end());
            for (std::size_t i = 0; i + 1 < along.size(); ++i) {
                const Vec3 mid = scale(add(_r.points[std::size_t(along[i].second)].approx, _r.points[std::size_t(along[i + 1].second)].approx), 0.5);
                Loc unused;
                if (classify2d(project(mid, axis), otherCorners, otherOrient, unused)) {
                    addSegment(along[i].second, along[i + 1].second, { eCarrierEdge, self.e[std::size_t(k)], -1 });
                }
            }
        }
    }

    void coplanar(const Tri& A,
                  const Tri& B)
    {
        const int axis = A.axis;
        std::array<Vec2, 3> ca, cb;
        for (int k = 0; k < 3; ++k) {
            ca[std::size_t(k)] = project(_ctx.corner(_r.a, k), axis);
            cb[std::size_t(k)] = project(_ctx.corner(_r.b, k), axis);
        }
        const int orientA = A.orient;
        const int orientB = orient2dSign(cb[0], cb[1], cb[2]);
        if (orientB == 0) {
            return;
        }
        for (int i = 0; i < 3; ++i) {
            Loc loc;
            if (classify2d(ca[std::size_t(i)], cb, orientB, loc)) {
                addPoint(vertexKey(A.v[std::size_t(i)]), { eLocVertex, std::int8_t(i) }, loc);
            }
        }
        for (int j = 0; j < 3; ++j) {
            Loc loc;
            if (classify2d(cb[std::size_t(j)], ca, orientA, loc)) {
                addPoint(vertexKey(B.v[std::size_t(j)]), loc, { eLocVertex, std::int8_t(j) });
            }
        }
        for (int i = 0; i < 3; ++i) {
            const Vec2& p = ca[std::size_t(i)];
            const Vec2& q = ca[std::size_t((i + 1) % 3)];
            for (int j = 0; j < 3; ++j) {
                const Vec2& r = cb[std::size_t(j)];
                const Vec2& s = cb[std::size_t((j + 1) % 3)];
                if (orient2dSign(p, q, r) * orient2dSign(p, q, s) < 0 && orient2dSign(r, s, p) * orient2dSign(r, s, q) < 0) {
                    addPoint(edgeEdgeKey(A.e[std::size_t(i)], B.e[std::size_t(j)]), { eLocEdge, std::int8_t(i) }, { eLocEdge, std::int8_t(j) });
                }
            }
        }
        coplanarEdgePieces(true, cb, orientB, axis);
        coplanarEdgePieces(false, ca, orientA, axis);
    }

    const Context& _ctx;
    PairResult _r;
};

struct Arrangement {
    std::vector<Vec3> points;
    std::vector<Key> keys;
    std::map<Key, std::int32_t> keyIndex;
    std::vector<std::vector<std::int32_t>> edgePoints;
    std::vector<std::vector<std::int32_t>> interior;
    std::vector<std::vector<std::int32_t>> triSegments;
    std::vector<Segment> segments;
};

Key
canonicalKey(const Context& ctx,
             const Key& key)
{
    switch (key.kind) {
    case eKeyVertex:
    case eKeyEdgeEdge:
        return key;
    case eKeyEdgePlane:
        return edgePlaneKey(key.ids[0], ctx.planeRep[std::size_t(key.ids[1])]);
    case eKeyPlanes:
        return planesKey(ctx.planeRep[std::size_t(key.ids[0])], ctx.planeRep[std::size_t(key.ids[1])], ctx.planeRep[std::size_t(key.ids[2])]);
    }

    return key;
}

std::int32_t
intern(const Context& ctx,
       Arrangement& arr,
       const Key& rawKey)
{
    const Key key = canonicalKey(ctx, rawKey);
    if (key.kind == eKeyVertex) {
        return key.ids[0];
    }
    const auto it = arr.keyIndex.find(key);
    if (it != arr.keyIndex.end()) {
        return it->second;
    }
    const std::int32_t id = std::int32_t(arr.points.size());
    arr.points.push_back(evaluateKey(ctx, key));
    arr.keys.push_back(key);
    arr.keyIndex.emplace(key, id);

    return id;
}

void
registerPoint(const Context& ctx,
              Arrangement& arr,
              std::int32_t tri,
              const Loc& loc,
              std::int32_t point)
{
    const Tri& T = ctx.tris[std::size_t(tri)];
    if (loc.kind == eLocVertex) {
        if (T.v[std::size_t(loc.index)] != point) {
            arr.interior[std::size_t(tri)].push_back(point);
        }
    } else if (loc.kind == eLocEdge) {
        arr.edgePoints[std::size_t(T.e[std::size_t(loc.index)])].push_back(point);
    } else {
        arr.interior[std::size_t(tri)].push_back(point);
    }
}

Carrier
canonicalCarrier(const Context& ctx,
                 const Carrier& c)
{
    if (c.kind == eCarrierEdge) {
        return c;
    }
    const std::int32_t a = ctx.planeRep[std::size_t(c.a)];
    const std::int32_t b = ctx.planeRep[std::size_t(c.b)];

    return { eCarrierPlanes, std::min(a, b), std::max(a, b) };
}

// The key of the crossing of two constraint segments inside triangle tri, or false when their
// carriers cannot cross at a single point.
bool
crossingKey(const Context& ctx,
            std::int32_t tri,
            const Carrier& c1,
            const Carrier& c2,
            Key& key)
{
    const std::int32_t g = ctx.planeRep[std::size_t(tri)];
    if (c1.kind == eCarrierEdge && c2.kind == eCarrierEdge) {
        if (c1.a == c2.a) {
            return false;
        }
        key = edgeEdgeKey(c1.a, c2.a);

        return true;
    }
    if (c1.kind == eCarrierEdge || c2.kind == eCarrierEdge) {
        const Carrier& e = c1.kind == eCarrierEdge ? c1 : c2;
        const Carrier& p = c1.kind == eCarrierEdge ? c2 : c1;
        const std::int32_t other = p.a == g ? p.b : (p.b == g ? p.a : -1);
        if (other < 0) {
            return false;
        }
        key = edgePlaneKey(e.a, other);

        return true;
    }
    const std::int32_t u = c1.a == g ? c1.b : (c1.b == g ? c1.a : -1);
    const std::int32_t v = c2.a == g ? c2.b : (c2.b == g ? c2.a : -1);
    if (u < 0 || v < 0 || u == v) {
        return false;
    }
    key = planesKey(g, u, v);

    return true;
}

struct Crossing {
    std::int32_t s1 = -1;
    std::int32_t s2 = -1;
    Key key;
};

std::vector<Crossing>
segmentCrossings(const Context& ctx,
                 const Arrangement& arr,
                 std::int32_t tri)
{
    std::vector<Crossing> out;
    const std::vector<std::int32_t>& segs = arr.triSegments[std::size_t(tri)];
    const int axis = ctx.tris[std::size_t(tri)].axis;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const Segment& s1 = arr.segments[std::size_t(segs[i])];
        for (std::size_t j = i + 1; j < segs.size(); ++j) {
            const Segment& s2 = arr.segments[std::size_t(segs[j])];
            if (s1.carrier == s2.carrier || s1.p == s2.p || s1.p == s2.q || s1.q == s2.p || s1.q == s2.q) {
                continue;
            }
            const Vec2 p = project(arr.points[std::size_t(s1.p)], axis);
            const Vec2 q = project(arr.points[std::size_t(s1.q)], axis);
            const Vec2 r = project(arr.points[std::size_t(s2.p)], axis);
            const Vec2 s = project(arr.points[std::size_t(s2.q)], axis);
            if (orient2dSign(p, q, r) * orient2dSign(p, q, s) >= 0 || orient2dSign(r, s, p) * orient2dSign(r, s, q) >= 0) {
                continue;
            }
            Crossing c;
            if (!crossingKey(ctx, tri, s1.carrier, s2.carrier, c.key)) {
                continue;
            }
            c.s1 = segs[i];
            c.s2 = segs[j];
            out.push_back(c);
        }
    }

    return out;
}

// Input points are never merged with each other: the triangles' corners and edges stay as given,
// and only intersection points move onto them.
std::vector<std::int32_t>
snapCanonical(const std::vector<Vec3>& points,
              std::int32_t fixedCount,
              double tol)
{
    const std::size_t n = points.size();
    MinUnionFind uf(n);
    if (tol > 0.) {
        struct CellHash {
            std::size_t operator()(const std::array<std::int64_t, 3>& c) const
            {
                std::uint64_t h = 1469598103934665603ULL;
                for (std::int64_t v : c) {
                    h = (h ^ std::uint64_t(v)) * 1099511628211ULL;
                }

                return std::size_t(h);
            }
        };
        std::unordered_map<std::array<std::int64_t, 3>, std::vector<std::int32_t>, CellHash> grid;
        const double limit = double(std::numeric_limits<std::int64_t>::max() / 4);
        auto cellOf = [&](const Vec3& p) {
            std::array<std::int64_t, 3> c;
            for (int k = 0; k < 3; ++k) {
                c[std::size_t(k)] = std::int64_t(std::clamp(std::floor(p[std::size_t(k)] / tol), -limit, limit));
            }

            return c;
        };
        for (std::size_t i = 0; i < n; ++i) {
            const std::array<std::int64_t, 3> c = cellOf(points[i]);
            for (std::int64_t dx = -1; dx <= 1; ++dx) {
                for (std::int64_t dy = -1; dy <= 1; ++dy) {
                    for (std::int64_t dz = -1; dz <= 1; ++dz) {
                        const auto it = grid.find({ c[0] + dx, c[1] + dy, c[2] + dz });
                        if (it == grid.end()) {
                            continue;
                        }
                        for (std::int32_t j : it->second) {
                            if (distance(points[i], points[std::size_t(j)]) > tol) {
                                continue;
                            }
                            if (uf.find(std::int32_t(i)) < fixedCount && uf.find(j) < fixedCount) {
                                continue;
                            }
                            uf.unite(std::int32_t(i), j);
                        }
                    }
                }
            }
            grid[c].push_back(std::int32_t(i));
        }
    }
    std::vector<std::int32_t> canonical(n);
    for (std::size_t i = 0; i < n; ++i) {
        canonical[i] = uf.find(std::int32_t(i));
    }

    return canonical;
}

bool
nearSegmentInterior(const Vec3& p,
                    const Vec3& a,
                    const Vec3& b,
                    double tol)
{
    const Vec3 d = sub(b, a);
    const double len2 = dot(d, d);
    if (!(len2 > 0.)) {
        return false;
    }
    const double len = std::sqrt(len2);
    const double t = dot(sub(p, a), d) / len2;
    if (t * len <= tol || (1. - t) * len <= tol) {
        return false;
    }

    return distance(p, add(a, scale(d, t))) <= tol;
}

std::vector<std::int32_t>
trianglePointSet(const Context& ctx,
                 const Arrangement& arr,
                 std::int32_t tri)
{
    const Tri& T = ctx.tris[std::size_t(tri)];
    std::vector<std::int32_t> set(T.v.begin(), T.v.end());
    for (int k = 0; k < 3; ++k) {
        const std::vector<std::int32_t>& e = arr.edgePoints[std::size_t(T.e[std::size_t(k)])];
        set.insert(set.end(), e.begin(), e.end());
    }
    set.insert(set.end(), arr.interior[std::size_t(tri)].begin(), arr.interior[std::size_t(tri)].end());
    sortUnique(set);

    return set;
}

bool
isActive(const Context& ctx,
         const Arrangement& arr,
         std::int32_t tri)
{
    const Tri& T = ctx.tris[std::size_t(tri)];
    if (T.degenerate) {
        return false;
    }
    if (!arr.interior[std::size_t(tri)].empty() || !arr.triSegments[std::size_t(tri)].empty()) {
        return true;
    }
    for (int k = 0; k < 3; ++k) {
        if (!arr.edgePoints[std::size_t(T.e[std::size_t(k)])].empty()) {
            return true;
        }
    }

    return false;
}

struct ConformProposal {
    std::vector<std::pair<std::int32_t, int>> moves;
    std::vector<std::pair<std::int32_t, std::int32_t>> splits;
    std::vector<std::int32_t> missing;
};

// A point within the tolerance of an edge or constraint must split it in every triangle that
// shares it, or neighbouring triangulations would not meet along whole edges.
void
conform(const Context& ctx,
        Arrangement& arr,
        double tol,
        int threads)
{
    const std::size_t triCount = ctx.tris.size();
    // Runs to a fixed point without an iteration cap: every change adds a point to an edge or a
    // segment's splits, or adds a point to a triangle interior that does not yet hold it (where it
    // can only leave by moving onto one of that triangle's edges, after which it is never missing
    // again), so the number of changes is bounded by the points times the triangles and segments.
    for (;;) {
        std::vector<std::int32_t> active;
        for (std::size_t t = 0; t < triCount; ++t) {
            if (isActive(ctx, arr, std::int32_t(t))) {
                active.push_back(std::int32_t(t));
            }
        }
        std::vector<ConformProposal> proposals(active.size());
        parallelFor(threads, active.size(), [&](std::size_t i) {
            const std::int32_t tri = active[i];
            ConformProposal& prop = proposals[i];
            const std::vector<std::int32_t> set = trianglePointSet(ctx, arr, tri);
            for (std::int32_t p : arr.interior[std::size_t(tri)]) {
                for (int k = 0; k < 3; ++k) {
                    if (nearSegmentInterior(arr.points[std::size_t(p)], ctx.corner(tri, k), ctx.corner(tri, (k + 1) % 3), tol)) {
                        prop.moves.emplace_back(p, k);
                        break;
                    }
                }
            }
            for (std::int32_t sid : arr.triSegments[std::size_t(tri)]) {
                const Segment& s = arr.segments[std::size_t(sid)];
                if (s.p == s.q) {
                    continue;
                }
                if (!containsSorted(set, s.p)) {
                    prop.missing.push_back(s.p);
                }
                if (!containsSorted(set, s.q)) {
                    prop.missing.push_back(s.q);
                }
                for (std::int32_t x : s.splits) {
                    if (!containsSorted(set, x)) {
                        prop.missing.push_back(x);
                    }
                }
                for (std::int32_t p : set) {
                    if (p == s.p || p == s.q || std::find(s.splits.begin(), s.splits.end(), p) != s.splits.end()) {
                        continue;
                    }
                    if (nearSegmentInterior(arr.points[std::size_t(p)], arr.points[std::size_t(s.p)], arr.points[std::size_t(s.q)], tol)) {
                        prop.splits.emplace_back(sid, p);
                    }
                }
            }
            sortUnique(prop.missing);
        });
        bool changed = false;
        for (std::size_t i = 0; i < active.size(); ++i) {
            const std::int32_t tri = active[i];
            const Tri& T = ctx.tris[std::size_t(tri)];
            const ConformProposal& prop = proposals[i];
            for (const auto& move : prop.moves) {
                std::vector<std::int32_t>& in = arr.interior[std::size_t(tri)];
                in.erase(std::remove(in.begin(), in.end(), move.first), in.end());
                arr.edgePoints[std::size_t(T.e[std::size_t(move.second)])].push_back(move.first);
                changed = true;
            }
            for (const auto& split : prop.splits) {
                std::vector<std::int32_t>& splits = arr.segments[std::size_t(split.first)].splits;
                if (std::find(splits.begin(), splits.end(), split.second) == splits.end()) {
                    splits.push_back(split.second);
                    changed = true;
                }
            }
            for (std::int32_t p : prop.missing) {
                arr.interior[std::size_t(tri)].push_back(p);
                changed = true;
            }
        }
        for (std::vector<std::int32_t>& e : arr.edgePoints) {
            sortUnique(e);
        }
        for (std::vector<std::int32_t>& in : arr.interior) {
            sortUnique(in);
        }
        for (Segment& s : arr.segments) {
            sortUnique(s.splits);
        }
        if (!changed) {
            break;
        }
    }
}

struct TriOutput {
    // Point ids; a negative value -k - 1 is the triangle's k-th Steiner point.
    std::vector<std::array<std::int32_t, 3>> triangles;
    std::vector<std::array<Vec3, 3>> weights;
    std::vector<Vec3> steiner;
    std::vector<std::pair<std::int32_t, std::int32_t>> seams;
    bool failed = false;
};

Vec3
liftToPlane(const Context& ctx,
            std::int32_t tri,
            const Vec2& uv)
{
    const Tri& T = ctx.tris[std::size_t(tri)];
    const Vec3& n = ctx.triNormal[std::size_t(tri)];
    const Vec3& a = ctx.corner(tri, 0);
    const int axis = T.axis;
    const int iu = (axis + 1) % 3;
    const int iv = (axis + 2) % 3;
    Vec3 p;
    p[std::size_t(iu)] = uv[0];
    p[std::size_t(iv)] = uv[1];
    p[std::size_t(axis)] = a[std::size_t(axis)]
        - (n[std::size_t(iu)] * (uv[0] - a[std::size_t(iu)]) + n[std::size_t(iv)] * (uv[1] - a[std::size_t(iv)])) / n[std::size_t(axis)];

    return p;
}

void
sortAlong(const Arrangement& arr,
          const Vec3& a,
          const Vec3& b,
          std::vector<std::int32_t>& ids)
{
    const Vec3 d = sub(b, a);
    std::sort(ids.begin(), ids.end(), [&](std::int32_t x, std::int32_t y) {
        const double tx = dot(sub(arr.points[std::size_t(x)], a), d);
        const double ty = dot(sub(arr.points[std::size_t(y)], a), d);
        if (tx != ty) {
            return tx < ty;
        }

        return x < y;
    });
}

TriOutput
retriangulate(const Context& ctx,
              const Arrangement& arr,
              std::int32_t tri)
{
    TriOutput out;
    const Tri& T = ctx.tris[std::size_t(tri)];
    const std::vector<std::int32_t> set = trianglePointSet(ctx, arr, tri);

    std::vector<std::int32_t> ids;
    ids.insert(ids.end(), T.v.begin(), T.v.end());
    for (std::int32_t p : set) {
        if (p != T.v[0] && p != T.v[1] && p != T.v[2]) {
            ids.push_back(p);
        }
    }
    std::vector<CDT::V2d<double>> verts;
    std::vector<CDT::VertInd> cdtIndexOfLocal(ids.size());
    std::vector<std::int32_t> idOfCdt;
    std::map<std::pair<double, double>, CDT::VertInd> seen;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const Vec2 uv = project(arr.points[std::size_t(ids[i])], T.axis);
        const auto ins = seen.emplace(std::make_pair(uv[0], uv[1]), CDT::VertInd(verts.size()));
        if (ins.second) {
            verts.push_back(CDT::V2d<double>(uv[0], uv[1]));
            idOfCdt.push_back(ids[i]);
        }
        cdtIndexOfLocal[i] = ins.first->second;
    }
    std::unordered_map<std::int32_t, CDT::VertInd> cdtOfId;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        cdtOfId.emplace(ids[i], cdtIndexOfLocal[i]);
    }

    std::vector<CDT::Edge> edges;
    std::vector<std::uint64_t> seamOriginals;
    auto addChain = [&](std::int32_t from, std::int32_t to, std::vector<std::int32_t> inner, bool seam) {
        sortAlong(arr, arr.points[std::size_t(from)], arr.points[std::size_t(to)], inner);
        std::vector<std::int32_t> chain;
        chain.push_back(from);
        chain.insert(chain.end(), inner.begin(), inner.end());
        chain.push_back(to);
        for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
            const auto a = cdtOfId.find(chain[i]);
            const auto b = cdtOfId.find(chain[i + 1]);
            if (a == cdtOfId.end() || b == cdtOfId.end() || a->second == b->second) {
                continue;
            }
            edges.push_back(CDT::Edge(a->second, b->second));
            if (seam) {
                seamOriginals.push_back(pairKey(std::int32_t(a->second), std::int32_t(b->second)));
            }
        }
    };
    for (int k = 0; k < 3; ++k) {
        addChain(T.v[std::size_t(k)], T.v[std::size_t((k + 1) % 3)], arr.edgePoints[std::size_t(T.e[std::size_t(k)])], false);
    }
    for (std::int32_t sid : arr.triSegments[std::size_t(tri)]) {
        const Segment& s = arr.segments[std::size_t(sid)];
        if (s.p != s.q) {
            addChain(s.p, s.q, s.splits, true);
        }
    }
    std::sort(seamOriginals.begin(), seamOriginals.end());
    seamOriginals.erase(std::unique(seamOriginals.begin(), seamOriginals.end()), seamOriginals.end());
    auto isSeamEdge = [&](const CDT::Edge& e) {
        return std::binary_search(seamOriginals.begin(), seamOriginals.end(), pairKey(std::int32_t(e.v1()), std::int32_t(e.v2())));
    };

    CDT::Triangulation<double> cdt(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::TryResolve, 0.);
    cdt.insertVertices(verts);
    cdt.insertEdges(edges);
    cdt.eraseOuterTriangles();

    const std::size_t inputCount = verts.size();
    auto localId = [&](CDT::VertInd v) -> std::int32_t {
        if (std::size_t(v) < inputCount) {
            return idOfCdt[std::size_t(v)];
        }

        return -std::int32_t(std::size_t(v) - inputCount) - 1;
    };
    for (std::size_t v = inputCount; v < cdt.vertices.size(); ++v) {
        out.steiner.push_back(liftToPlane(ctx, tri, { cdt.vertices[v].x, cdt.vertices[v].y }));
    }

    std::array<Vec2, 3> c2;
    for (int k = 0; k < 3; ++k) {
        c2[std::size_t(k)] = project(ctx.corner(tri, k), T.axis);
    }
    const double area = (c2[1][0] - c2[0][0]) * (c2[2][1] - c2[0][1]) - (c2[1][1] - c2[0][1]) * (c2[2][0] - c2[0][0]);
    auto weightsOf = [&](std::int32_t id, const Vec2& uv) -> Vec3 {
        for (int k = 0; k < 3; ++k) {
            if (id == T.v[std::size_t(k)]) {
                Vec3 w = { 0., 0., 0. };
                w[std::size_t(k)] = 1.;

                return w;
            }
        }
        Vec3 w;
        for (int k = 0; k < 3; ++k) {
            const Vec2& a = c2[std::size_t((k + 1) % 3)];
            const Vec2& b = c2[std::size_t((k + 2) % 3)];
            w[std::size_t(k)] = ((b[0] - a[0]) * (uv[1] - a[1]) - (b[1] - a[1]) * (uv[0] - a[0])) / area;
        }

        return w;
    };

    for (const CDT::Triangle& t : cdt.triangles) {
        // Resolving crossing constraints adds rounded Steiner points, which can fold or flatten
        // triangles without CDT noticing; projection only drops an axis, so this check is exact.
        std::array<Vec2, 3> corners;
        for (int k = 0; k < 3; ++k) {
            const CDT::V2d<double>& v = cdt.vertices[std::size_t(t.vertices[std::size_t(k)])];
            corners[std::size_t(k)] = { v.x, v.y };
        }
        if (orient2dSign(corners[0], corners[1], corners[2]) <= 0) {
            out = TriOutput();
            out.failed = true;

            return out;
        }
        std::array<std::int32_t, 3> ids3;
        std::array<Vec3, 3> w3;
        for (int k = 0; k < 3; ++k) {
            const CDT::VertInd v = t.vertices[std::size_t(k)];
            ids3[std::size_t(k)] = localId(v);
            w3[std::size_t(k)] = weightsOf(ids3[std::size_t(k)], { cdt.vertices[std::size_t(v)].x, cdt.vertices[std::size_t(v)].y });
        }
        if (ids3[0] == ids3[1] || ids3[1] == ids3[2] || ids3[2] == ids3[0]) {
            continue;
        }
        if (T.orient < 0) {
            std::swap(ids3[1], ids3[2]);
            std::swap(w3[1], w3[2]);
        }
        out.triangles.push_back(ids3);
        out.weights.push_back(w3);
    }
    for (const CDT::Edge& e : cdt.fixedEdges) {
        bool seam = isSeamEdge(e);
        if (!seam) {
            const auto it = cdt.pieceToOriginals.find(e);
            if (it != cdt.pieceToOriginals.end()) {
                for (const CDT::Edge& original : it->second) {
                    seam = seam || isSeamEdge(original);
                }
            }
        }
        if (seam) {
            out.seams.emplace_back(localId(e.v1()), localId(e.v2()));
        }
    }

    return out;
}

GeoMeshArrangement::PointSource
pointSource(const Context& ctx,
            const Key& key)
{
    GeoMeshArrangement::PointSource s;
    switch (key.kind) {
    case eKeyVertex:
        s.kind = GeoMeshArrangement::ePointKindInput;
        s.ids[0] = ctx.weldSource[std::size_t(key.ids[0])];
        break;
    case eKeyEdgePlane: {
        const EdgeRec& e = ctx.edges[std::size_t(key.ids[0])];
        s.kind = GeoMeshArrangement::ePointKindEdgePlane;
        s.ids = { ctx.weldSource[std::size_t(e.a)], ctx.weldSource[std::size_t(e.b)], key.ids[1], -1 };
        break;
    }
    case eKeyEdgeEdge: {
        const EdgeRec& e1 = ctx.edges[std::size_t(key.ids[0])];
        const EdgeRec& e2 = ctx.edges[std::size_t(key.ids[1])];
        s.kind = GeoMeshArrangement::ePointKindEdgeEdge;
        s.ids = { ctx.weldSource[std::size_t(e1.a)], ctx.weldSource[std::size_t(e1.b)], ctx.weldSource[std::size_t(e2.a)], ctx.weldSource[std::size_t(e2.b)] };
        break;
    }
    case eKeyPlanes:
        s.kind = GeoMeshArrangement::ePointKindThreePlanes;
        s.ids = { key.ids[0], key.ids[1], key.ids[2], -1 };
        break;
    }

    return s;
}

double
defaultSnapTolerance(const GeoMeshArrangementInput& input,
                     const GeoMeshArrangementOptions& options)
{
    if (options.snapTolerance > 0.) {
        return options.snapTolerance;
    }
    Vec3 lo = { 0., 0., 0. }, hi = { 0., 0., 0. };
    bool any = false;
    for (const Vec3& p : input.positions) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            lo[std::size_t(k)] = any ? std::min(lo[std::size_t(k)], p[std::size_t(k)]) : p[std::size_t(k)];
            hi[std::size_t(k)] = any ? std::max(hi[std::size_t(k)], p[std::size_t(k)]) : p[std::size_t(k)];
        }
        any = true;
    }
    const double tol = options.relativeSnapTolerance * distance(lo, hi);

    return tol > 0. ? tol : 0.;
}

} // namespace

std::array<double, 3>
GeoMeshArrangement::triangleNormal(std::int32_t triangle) const
{
    const Triangle& t = triangles[std::size_t(triangle)];
    const Vec3& a = points[std::size_t(t.points[0])];
    const Vec3& b = points[std::size_t(t.points[1])];
    const Vec3& c = points[std::size_t(t.points[2])];

    return cross(sub(b, a), sub(c, a));
}

double
GeoMeshArrangement::triangleArea(std::int32_t triangle) const
{
    const Vec3 n = triangleNormal(triangle);

    return 0.5 * std::sqrt(dot(n, n));
}

GeoMeshArrangement
geoMeshArrangement(const GeoMeshArrangementInput& input,
                   const GeoMeshArrangementOptions& options)
{
    GeoMeshArrangement result;
    result.sourceTriangles = input.triangles;
    const int threads = options.maxThreads > 0 ? options.maxThreads : std::max(1, QThreadPool::globalInstance()->maxThreadCount());

    Context ctx;
    std::vector<std::int32_t> welded;
    weld(input, ctx, welded);
    prepareTriangles(input, welded, ctx);
    const std::size_t triCount = ctx.tris.size();
    const std::int32_t weldedCount = std::int32_t(ctx.pos.size());
    for (const Tri& t : ctx.tris) {
        result.degenerateTriangles += t.degenerate ? 1 : 0;
    }

    const std::vector<std::pair<std::int32_t, std::int32_t>> pairs = candidatePairs(ctx, options.bruteForcePairs, threads);
    std::vector<PairResult> pairResults(pairs.size());
    parallelFor(threads, pairs.size(), [&](std::size_t i) {
        pairResults[i] = PairBuilder(ctx, pairs[i].first, pairs[i].second).run();
    });

    {
        MinUnionFind planes(triCount);
        for (const PairResult& r : pairResults) {
            if (r.coplanar) {
                planes.unite(r.a, r.b);
            }
        }
        ctx.planeRep.resize(triCount);
        for (std::size_t t = 0; t < triCount; ++t) {
            ctx.planeRep[t] = planes.find(std::int32_t(t));
        }
    }

    Arrangement arr;
    arr.points = ctx.pos;
    arr.keys.reserve(ctx.pos.size());
    for (std::int32_t v = 0; v < weldedCount; ++v) {
        arr.keys.push_back(vertexKey(v));
    }
    arr.edgePoints.resize(ctx.edges.size());
    arr.interior.resize(triCount);
    arr.triSegments.resize(triCount);
    for (const PairResult& r : pairResults) {
        std::vector<std::int32_t> ids(r.points.size());
        for (std::size_t i = 0; i < r.points.size(); ++i) {
            ids[i] = intern(ctx, arr, r.points[i].key);
            registerPoint(ctx, arr, r.a, r.points[i].locA, ids[i]);
            registerPoint(ctx, arr, r.b, r.points[i].locB, ids[i]);
        }
        for (const PairSegment& ps : r.segments) {
            Segment s;
            s.p = ids[std::size_t(ps.p)];
            s.q = ids[std::size_t(ps.q)];
            if (s.p == s.q) {
                continue;
            }
            s.carrier = canonicalCarrier(ctx, ps.carrier);
            s.tris = { r.a, r.b };
            const std::int32_t sid = std::int32_t(arr.segments.size());
            arr.segments.push_back(s);
            arr.triSegments[std::size_t(r.a)].push_back(sid);
            arr.triSegments[std::size_t(r.b)].push_back(sid);
        }
    }
    pairResults.clear();

    {
        std::vector<std::vector<Crossing>> crossings(triCount);
        parallelFor(threads, triCount, [&](std::size_t t) {
            if (!ctx.tris[t].degenerate && arr.triSegments[t].size() > 1) {
                crossings[t] = segmentCrossings(ctx, arr, std::int32_t(t));
            }
        });
        for (std::size_t t = 0; t < triCount; ++t) {
            for (const Crossing& c : crossings[t]) {
                const std::int32_t id = intern(ctx, arr, c.key);
                arr.interior[t].push_back(id);
                arr.segments[std::size_t(c.s1)].splits.push_back(id);
                arr.segments[std::size_t(c.s2)].splits.push_back(id);
            }
        }
    }

    const double tol = defaultSnapTolerance(input, options);
    result.snapTolerance = tol;
    const std::vector<std::int32_t> canonical = snapCanonical(arr.points, weldedCount, tol);
    auto remap = [&](std::vector<std::int32_t>& v) {
        for (std::int32_t& x : v) {
            x = canonical[std::size_t(x)];
        }
        sortUnique(v);
    };
    for (std::size_t e = 0; e < ctx.edges.size(); ++e) {
        std::vector<std::int32_t>& list = arr.edgePoints[e];
        remap(list);
        list.erase(std::remove_if(list.begin(), list.end(), [&](std::int32_t x) {
                       return x == ctx.edges[e].a || x == ctx.edges[e].b;
                   }),
                   list.end());
    }
    for (std::size_t t = 0; t < triCount; ++t) {
        std::vector<std::int32_t>& list = arr.interior[t];
        remap(list);
        const Tri& T = ctx.tris[t];
        list.erase(std::remove_if(list.begin(), list.end(), [&](std::int32_t x) {
                       return x == T.v[0] || x == T.v[1] || x == T.v[2];
                   }),
                   list.end());
    }
    for (Segment& s : arr.segments) {
        s.p = canonical[std::size_t(s.p)];
        s.q = canonical[std::size_t(s.q)];
        remap(s.splits);
        s.splits.erase(std::remove_if(s.splits.begin(), s.splits.end(), [&](std::int32_t x) {
                           return x == s.p || x == s.q;
                       }),
                       s.splits.end());
    }

    conform(ctx, arr, tol, threads);

    std::vector<std::int32_t> active;
    for (std::size_t t = 0; t < triCount; ++t) {
        if (isActive(ctx, arr, std::int32_t(t))) {
            active.push_back(std::int32_t(t));
        }
    }
    std::vector<TriOutput> outputs(active.size());
    parallelFor(threads, active.size(), [&](std::size_t i) {
        try {
            outputs[i] = retriangulate(ctx, arr, active[i]);
        } catch (const std::exception&) {
            outputs[i] = TriOutput();
            outputs[i].failed = true;
        }
    });

    // Points are numbered in id order and Steiner points in source triangle order so that the
    // output does not depend on the thread count.
    std::vector<std::int32_t> outputIndexOf(arr.points.size(), -1);
    std::vector<std::int32_t> activeIndex(triCount, -1);
    for (std::size_t i = 0; i < active.size(); ++i) {
        activeIndex[std::size_t(active[i])] = std::int32_t(i);
        if (outputs[i].failed) {
            ++result.failedTriangles;
        }
    }
    auto identityTriangle = [&](std::size_t t) {
        return !ctx.tris[t].degenerate && (activeIndex[t] < 0 || outputs[std::size_t(activeIndex[t])].failed);
    };
    for (std::size_t t = 0; t < triCount; ++t) {
        if (ctx.tris[t].degenerate) {
            continue;
        }
        if (identityTriangle(t)) {
            for (std::int32_t v : ctx.tris[t].v) {
                outputIndexOf[std::size_t(v)] = 0;
            }
            continue;
        }
        for (const auto& ids : outputs[std::size_t(activeIndex[t])].triangles) {
            for (std::int32_t v : ids) {
                if (v >= 0) {
                    outputIndexOf[std::size_t(v)] = 0;
                }
            }
        }
    }
    for (std::size_t p = 0; p < arr.points.size(); ++p) {
        if (outputIndexOf[p] < 0) {
            continue;
        }
        outputIndexOf[p] = std::int32_t(result.points.size());
        result.points.push_back(arr.points[p]);
        result.pointSources.push_back(pointSource(ctx, arr.keys[p]));
    }
    for (std::size_t p = 0; p < arr.points.size(); ++p) {
        const std::int32_t into = canonical[p];
        if (into == std::int32_t(p)) {
            continue;
        }
        GeoMeshArrangement::Snap snap;
        snap.merged = pointSource(ctx, arr.keys[p]);
        snap.into = outputIndexOf[std::size_t(into)];
        snap.distance = distance(arr.points[p], arr.points[std::size_t(into)]);
        result.snaps.push_back(snap);
    }

    std::vector<std::uint64_t> seamKeys;
    for (std::size_t t = 0; t < triCount; ++t) {
        const Tri& T = ctx.tris[t];
        if (T.degenerate) {
            continue;
        }
        const GeoMeshArrangementInput::Triangle& src = input.triangles[t];
        if (identityTriangle(t)) {
            GeoMeshArrangement::Triangle out;
            for (int k = 0; k < 3; ++k) {
                out.points[std::size_t(k)] = outputIndexOf[std::size_t(T.v[std::size_t(k)])];
                out.weights[std::size_t(k)][std::size_t(k)] = 1.;
            }
            out.sourceTriangle = std::int32_t(t);
            out.operand = src.operand;
            out.primitive = src.primitive;
            result.triangles.push_back(out);
            continue;
        }
        const TriOutput& o = outputs[std::size_t(activeIndex[t])];
        const std::int32_t steinerBase = std::int32_t(result.points.size());
        for (const Vec3& p : o.steiner) {
            result.points.push_back(p);
            GeoMeshArrangement::PointSource source;
            source.kind = GeoMeshArrangement::ePointKindSteiner;
            source.ids[0] = std::int32_t(t);
            result.pointSources.push_back(source);
        }
        auto resolve = [&](std::int32_t id) {
            return id >= 0 ? outputIndexOf[std::size_t(id)] : steinerBase + (-id - 1);
        };
        for (std::size_t i = 0; i < o.triangles.size(); ++i) {
            GeoMeshArrangement::Triangle out;
            for (int k = 0; k < 3; ++k) {
                out.points[std::size_t(k)] = resolve(o.triangles[i][std::size_t(k)]);
            }
            out.weights = o.weights[i];
            out.sourceTriangle = std::int32_t(t);
            out.operand = src.operand;
            out.primitive = src.primitive;
            result.triangles.push_back(out);
        }
        for (const auto& seam : o.seams) {
            seamKeys.push_back(pairKey(resolve(seam.first), resolve(seam.second)));
        }
    }
    std::sort(seamKeys.begin(), seamKeys.end());
    seamKeys.erase(std::unique(seamKeys.begin(), seamKeys.end()), seamKeys.end());

    struct EdgeUse {
        std::uint64_t key;
        std::int32_t triangle;
        std::int32_t corner;
    };
    std::vector<EdgeUse> uses;
    uses.reserve(result.triangles.size() * 3);
    for (std::size_t t = 0; t < result.triangles.size(); ++t) {
        const auto& p = result.triangles[t].points;
        for (int k = 0; k < 3; ++k) {
            uses.push_back({ pairKey(p[std::size_t(k)], p[std::size_t((k + 1) % 3)]), std::int32_t(t), k });
        }
    }
    std::sort(uses.begin(), uses.end(), [](const EdgeUse& x, const EdgeUse& y) {
        if (x.key != y.key) {
            return x.key < y.key;
        }
        if (x.triangle != y.triangle) {
            return x.triangle < y.triangle;
        }

        return x.corner < y.corner;
    });
    result.triangleEdges.assign(result.triangles.size(), { -1, -1, -1 });
    for (std::size_t i = 0; i < uses.size();) {
        std::size_t j = i;
        GeoMeshArrangement::Edge edge;
        edge.points = { std::int32_t(uses[i].key >> 32), std::int32_t(uses[i].key & 0xffffffffULL) };
        edge.firstTriangle = std::int32_t(result.edgeTriangles.size());
        edge.seam = std::binary_search(seamKeys.begin(), seamKeys.end(), uses[i].key);
        const std::int32_t edgeId = std::int32_t(result.edges.size());
        for (; j < uses.size() && uses[j].key == uses[i].key; ++j) {
            if (std::int32_t(result.edgeTriangles.size()) == edge.firstTriangle || result.edgeTriangles.back() != uses[j].triangle) {
                result.edgeTriangles.push_back(uses[j].triangle);
            }
            result.triangleEdges[std::size_t(uses[j].triangle)][std::size_t(uses[j].corner)] = edgeId;
        }
        edge.triangleCount = std::int32_t(result.edgeTriangles.size()) - edge.firstTriangle;
        result.edges.push_back(edge);
        i = j;
    }

    MinUnionFind patchSets(result.triangles.size());
    for (const GeoMeshArrangement::Edge& e : result.edges) {
        if (e.seam || e.triangleCount != 2) {
            continue;
        }
        const std::int32_t t0 = result.edgeTriangles[std::size_t(e.firstTriangle)];
        const std::int32_t t1 = result.edgeTriangles[std::size_t(e.firstTriangle + 1)];
        if (result.triangles[std::size_t(t0)].operand == result.triangles[std::size_t(t1)].operand) {
            patchSets.unite(t0, t1);
        }
    }
    result.patches.assign(result.triangles.size(), -1);
    std::vector<std::int32_t> patchOfRoot(result.triangles.size(), -1);
    for (std::size_t t = 0; t < result.triangles.size(); ++t) {
        const std::int32_t root = patchSets.find(std::int32_t(t));
        if (patchOfRoot[std::size_t(root)] < 0) {
            patchOfRoot[std::size_t(root)] = result.patchCount++;
        }
        result.patches[t] = patchOfRoot[std::size_t(root)];
    }

    return result;
}

GeoMeshArrangementInput
geoMeshArrangementInput(const GeoDetail& detail,
                        std::string_view operandAttribute)
{
    GeoMeshArrangementInput input;
    const GeoIndexMap& pointMap = detail.pointMap();
    std::vector<std::int32_t> pointIndex(std::size_t(std::max<GeoIndex>(pointMap.offsetSize(), 0)), -1);
    for (GeoOffset off = 0; off < pointMap.offsetSize(); ++off) {
        if (!pointMap.isLive(off)) {
            continue;
        }
        pointIndex[std::size_t(off)] = std::int32_t(input.positions.size());
        input.positions.push_back(detail.pointPosition(off));
    }
    const GeoAttribute* operandAttr = detail.findAttribute(eGeoAttribClassPrimitive, operandAttribute);
    if (operandAttr && operandAttr->storage() != eGeoStorageInt32 && operandAttr->storage() != eGeoStorageInt64) {
        operandAttr = nullptr;
    }

    const GeoIndexMap& primMap = detail.primitiveMap();
    std::vector<std::int32_t> corners;
    std::vector<GeoOffset> vertices;
    for (GeoOffset prim = 0; prim < primMap.offsetSize(); ++prim) {
        if (!primMap.isLive(prim) || detail.primitiveType(prim) != eGeoPrimitivePolygon) {
            continue;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        corners.clear();
        vertices.clear();
        for (GeoIndex i = 0; i < range.count; ++i) {
            const GeoOffset vtx = range.start + i;
            const GeoOffset pt = detail.vertexPoint(vtx);
            if (pt < 0 || std::size_t(pt) >= pointIndex.size() || pointIndex[std::size_t(pt)] < 0) {
                continue;
            }
            corners.push_back(pointIndex[std::size_t(pt)]);
            vertices.push_back(vtx);
        }
        const std::size_t n = corners.size();
        if (n < 3) {
            continue;
        }
        std::int32_t operand = 0;
        if (operandAttr) {
            operand = operandAttr->storage() == eGeoStorageInt32 ? operandAttr->get<std::int32_t>(std::size_t(prim)) : std::int32_t(operandAttr->get<std::int64_t>(std::size_t(prim)));
        }
        auto emit = [&](std::size_t a, std::size_t b, std::size_t c) {
            GeoMeshArrangementInput::Triangle t;
            t.points = { corners[a], corners[b], corners[c] };
            t.vertices = { vertices[a], vertices[b], vertices[c] };
            t.operand = operand;
            t.primitive = prim;
            input.triangles.push_back(t);
        };
        Vec3 normal = { 0., 0., 0. };
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3& p = input.positions[std::size_t(corners[i])];
            const Vec3& q = input.positions[std::size_t(corners[(i + 1) % n])];
            normal = add(normal, { (p[1] - q[1]) * (p[2] + q[2]), (p[2] - q[2]) * (p[0] + q[0]), (p[0] - q[0]) * (p[1] + q[1]) });
        }
        if (n == 3) {
            emit(0, 1, 2);
            continue;
        }
        auto agrees = [&](std::size_t a, std::size_t b, std::size_t c) {
            const Vec3& pa = input.positions[std::size_t(corners[a])];

            return dot(cross(sub(input.positions[std::size_t(corners[b])], pa), sub(input.positions[std::size_t(corners[c])], pa)), normal) > 0.;
        };
        if (n == 4) {
            if (agrees(0, 1, 2) && agrees(0, 2, 3)) {
                emit(0, 1, 2);
                emit(0, 2, 3);
            } else {
                emit(1, 2, 3);
                emit(1, 3, 0);
            }
            continue;
        }
        int axis = 2;
        if (std::fabs(normal[0]) >= std::fabs(normal[1]) && std::fabs(normal[0]) >= std::fabs(normal[2])) {
            axis = 0;
        } else if (std::fabs(normal[1]) >= std::fabs(normal[2])) {
            axis = 1;
        }
        const bool flipped = normal[std::size_t(axis)] < 0.;
        bool done = false;
        try {
            std::vector<CDT::V2d<double>> verts;
            std::vector<CDT::Edge> edges;
            for (std::size_t i = 0; i < n; ++i) {
                const Vec2 uv = project(input.positions[std::size_t(corners[i])], axis);
                verts.push_back(CDT::V2d<double>(uv[0], uv[1]));
                edges.push_back(CDT::Edge(CDT::VertInd(i), CDT::VertInd((i + 1) % n)));
            }
            CDT::Triangulation<double> cdt;
            cdt.insertVertices(verts);
            cdt.insertEdges(edges);
            cdt.eraseOuterTriangles();
            if (cdt.vertices.size() == n && cdt.triangles.size() == n - 2) {
                for (const CDT::Triangle& t : cdt.triangles) {
                    if (flipped) {
                        emit(t.vertices[0], t.vertices[2], t.vertices[1]);
                    } else {
                        emit(t.vertices[0], t.vertices[1], t.vertices[2]);
                    }
                }
                done = true;
            }
        } catch (const std::exception&) {
            done = false;
        }
        if (!done) {
            for (std::size_t i = 1; i + 1 < n; ++i) {
                emit(0, i, i + 1);
            }
        }
    }

    return input;
}

NATRON_NAMESPACE_EXIT
