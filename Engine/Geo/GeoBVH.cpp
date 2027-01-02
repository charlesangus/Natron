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

#include "GeoBVH.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

constexpr std::uint32_t kLeafSize = 4;
constexpr std::uint32_t kMaxLeafSize = 16;
constexpr int kBinCount = 16;
// Past this depth splits fall back to the median, which bounds the depth queries walk.
constexpr int kMaxSahDepth = 64;
constexpr int kStackSize = 256;
// Ranges this small are built as one task each once the top of the tree is split.
constexpr std::uint32_t kParallelGrain = 8192;
constexpr std::size_t kPrimitivesPerChunk = 256;
// Lets a ray along a shared edge or through a shared vertex hit, rather than slip between, the
// triangles meeting there.
constexpr double kBarycentricTolerance = 1e-10;

inline Vec3
sub(const Vec3& a, const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

inline double
dot(const Vec3& a, const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline Vec3
cross(const Vec3& a, const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

inline double
distance2(const Vec3& a, const Vec3& b)
{
    const Vec3 d = sub(a, b);
    return dot(d, d);
}

inline Vec3
interpolate(const std::array<Vec3, 3>& p, double b0, double b1, double b2)
{
    return { b0 * p[0][0] + b1 * p[1][0] + b2 * p[2][0],
             b0 * p[0][1] + b1 * p[1][1] + b2 * p[2][1],
             b0 * p[0][2] + b1 * p[1][2] + b2 * p[2][2] };
}

bool
hasNaN(const std::array<Vec3, 3>& p)
{
    for (const Vec3& v : p) {
        if (std::isnan(v[0]) || std::isnan(v[1]) || std::isnan(v[2])) {
            return true;
        }
    }
    return false;
}

/**
 * Two-sided ray-triangle test. On a hit, b1 and b2 are the barycentric weights of corners 1 and 2,
 * clamped into the triangle.
 **/
bool
rayTriangle(const std::array<Vec3, 3>& p, const Vec3& origin, const Vec3& direction, double& t, double& b1, double& b2)
{
    const Vec3 e1 = sub(p[1], p[0]);
    const Vec3 e2 = sub(p[2], p[0]);
    const Vec3 pv = cross(direction, e2);
    const double det = dot(e1, pv);
    if (det == 0. || !std::isfinite(det)) {
        return false;
    }
    const double inv = 1. / det;
    const Vec3 tv = sub(origin, p[0]);
    double u = dot(tv, pv) * inv;
    if (!(u >= -kBarycentricTolerance && u <= 1. + kBarycentricTolerance)) {
        return false;
    }
    const Vec3 qv = cross(tv, e1);
    double v = dot(direction, qv) * inv;
    if (!(v >= -kBarycentricTolerance && u + v <= 1. + kBarycentricTolerance)) {
        return false;
    }
    t = dot(e2, qv) * inv;
    u = std::max(0., u);
    v = std::max(0., v);
    const double s = u + v;
    if (s > 1.) {
        u /= s;
        v /= s;
    }
    b1 = u;
    b2 = v;
    return true;
}

Vec3
closestOnSegment(const Vec3& a, const Vec3& b, const Vec3& q, double& s)
{
    const Vec3 ab = sub(b, a);
    const double len2 = dot(ab, ab);
    s = len2 > 0. ? std::clamp(dot(sub(q, a), ab) / len2, 0., 1.) : 0.;
    return { a[0] + s * ab[0], a[1] + s * ab[1], a[2] + s * ab[2] };
}

/** The closest point of the triangle to q, with its barycentric weights for corners 1 and 2. */
Vec3
closestOnTriangle(const std::array<Vec3, 3>& p, const Vec3& q, double& b1, double& b2)
{
    const Vec3& a = p[0];
    const Vec3& b = p[1];
    const Vec3& c = p[2];
    const Vec3 ab = sub(b, a);
    const Vec3 ac = sub(c, a);
    const Vec3 ap = sub(q, a);
    const double d1 = dot(ab, ap);
    const double d2 = dot(ac, ap);
    if (d1 <= 0. && d2 <= 0.) {
        b1 = 0.;
        b2 = 0.;
        return a;
    }
    const Vec3 bp = sub(q, b);
    const double d3 = dot(ab, bp);
    const double d4 = dot(ac, bp);
    if (d3 >= 0. && d4 <= d3) {
        b1 = 1.;
        b2 = 0.;
        return b;
    }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0. && d1 >= 0. && d3 <= 0. && d1 - d3 > 0.) {
        const double v = d1 / (d1 - d3);
        b1 = v;
        b2 = 0.;
        return { a[0] + v * ab[0], a[1] + v * ab[1], a[2] + v * ab[2] };
    }
    const Vec3 cp = sub(q, c);
    const double d5 = dot(ab, cp);
    const double d6 = dot(ac, cp);
    if (d6 >= 0. && d5 <= d6) {
        b1 = 0.;
        b2 = 1.;
        return c;
    }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0. && d2 >= 0. && d6 <= 0. && d2 - d6 > 0.) {
        const double w = d2 / (d2 - d6);
        b1 = 0.;
        b2 = w;
        return { a[0] + w * ac[0], a[1] + w * ac[1], a[2] + w * ac[2] };
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0. && d4 - d3 >= 0. && d5 - d6 >= 0. && (d4 - d3) + (d5 - d6) > 0.) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        b1 = 1. - w;
        b2 = w;
        return { b[0] + w * (c[0] - b[0]), b[1] + w * (c[1] - b[1]), b[2] + w * (c[2] - b[2]) };
    }
    const double sum = va + vb + vc;
    if (sum > 0. && std::isfinite(sum)) {
        b1 = vb / sum;
        b2 = vc / sum;
        return interpolate(p, 1. - b1 - b2, b1, b2);
    }
    // A degenerate triangle: the closest point lies on one of its edges.
    double s;
    Vec3 best = closestOnSegment(a, b, q, s);
    double bestD2 = distance2(best, q);
    b1 = s;
    b2 = 0.;
    const Vec3 onAC = closestOnSegment(a, c, q, s);
    if (distance2(onAC, q) < bestD2) {
        best = onAC;
        bestD2 = distance2(onAC, q);
        b1 = 0.;
        b2 = s;
    }
    const Vec3 onBC = closestOnSegment(b, c, q, s);
    if (distance2(onBC, q) < bestD2) {
        best = onBC;
        b1 = 1. - s;
        b2 = s;
    }
    return best;
}

double
boxArea(const Vec3& lo, const Vec3& hi)
{
    const double x = hi[0] - lo[0];
    const double y = hi[1] - lo[1];
    const double z = hi[2] - lo[2];
    return x * y + y * z + z * x;
}

bool
barycentric2(const std::array<double, 2>& a, const std::array<double, 2>& b, const std::array<double, 2>& c,
             const std::array<double, 2>& q, std::array<double, 3>& w)
{
    const double det = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
    if (det == 0.) {
        return false;
    }
    w[1] = ((q[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (q[1] - a[1])) / det;
    w[2] = ((b[0] - a[0]) * (q[1] - a[1]) - (q[0] - a[0]) * (b[1] - a[1])) / det;
    w[0] = 1. - w[1] - w[2];
    return true;
}

} // namespace

void
geoTriangulatePolygon(const std::vector<std::array<double, 3>>& points,
                      std::vector<std::uint32_t>& remaining,
                      std::vector<std::array<std::uint32_t, 3>>& out)
{
    const std::size_t n = points.size();
    out.clear();
    if (n == 3) {
        out.push_back({ 0, 1, 2 });
        return;
    }
    Vec3 normal { 0., 0., 0. };
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& a = points[i];
        const Vec3& b = points[(i + 1) % n];
        normal[0] += (a[1] - b[1]) * (a[2] + b[2]);
        normal[1] += (a[2] - b[2]) * (a[0] + b[0]);
        normal[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    int drop = 0;
    for (int c = 1; c < 3; ++c) {
        if (std::abs(normal[c]) > std::abs(normal[drop])) {
            drop = c;
        }
    }
    // Cyclic axes keep the projection right-handed about the dropped axis; (x, z) when dropping y
    // would mirror it and invert every turn below.
    const int ax = (drop + 1) % 3;
    const int ay = (drop + 2) % 3;
    // Orients the projection counter-clockwise, so a convex corner has a positive turn.
    const double sign = normal[drop] < 0. ? -1. : 1.;
    const auto turn = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        const Vec3& pa = points[a];
        const Vec3& pb = points[b];
        const Vec3& pc = points[c];
        return sign * ((pb[ax] - pa[ax]) * (pc[ay] - pa[ay]) - (pb[ay] - pa[ay]) * (pc[ax] - pa[ax]));
    };
    remaining.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        remaining[i] = std::uint32_t(i);
    }
    std::size_t cursor = 0;
    while (remaining.size() > 3) {
        const std::size_t m = remaining.size();
        bool clipped = false;
        for (std::size_t step = 0; step < m && !clipped; ++step) {
            const std::size_t i = (cursor + step) % m;
            const std::uint32_t a = remaining[(i + m - 1) % m];
            const std::uint32_t b = remaining[i];
            const std::uint32_t c = remaining[(i + 1) % m];
            if (!(turn(a, b, c) > 0.)) {
                continue;
            }
            bool empty = true;
            for (std::size_t k = 0; k < m && empty; ++k) {
                const std::uint32_t o = remaining[k];
                // The copies of a corner a zero-width bridge to a hole leaves sit on the ear's
                // corner without being inside it.
                if (o == a || o == b || o == c || points[o] == points[a] || points[o] == points[b] || points[o] == points[c]) {
                    continue;
                }
                empty = !(turn(a, b, o) >= 0. && turn(b, c, o) >= 0. && turn(c, a, o) >= 0.);
            }
            if (!empty) {
                continue;
            }
            out.push_back({ a, b, c });
            remaining.erase(remaining.begin() + std::ptrdiff_t(i));
            cursor = i;
            clipped = true;
        }
        if (!clipped) {
            const std::size_t i = cursor % m;
            out.push_back({ remaining[(i + m - 1) % m], remaining[i], remaining[(i + 1) % m] });
            remaining.erase(remaining.begin() + std::ptrdiff_t(i));
        }
    }
    out.push_back({ remaining[0], remaining[1], remaining[2] });
}

struct GeoBVH::Build {
    struct Pending {
        std::int32_t node;
        std::uint32_t begin;
        std::uint32_t end;
        int depth;
    };

    GeoBVH& bvh;
    std::vector<Vec3> lo;
    std::vector<Vec3> hi;
    std::vector<Vec3> centroid;
    std::vector<Pending> pending;

    explicit Build(GeoBVH& b)
        : bvh(b)
    {
    }

    void bounds(std::uint32_t begin, std::uint32_t end, Node& node) const
    {
        const std::vector<std::uint32_t>& order = bvh._order;
        node.lo = lo[order[begin]];
        node.hi = hi[order[begin]];
        for (std::uint32_t k = begin + 1; k < end; ++k) {
            const std::uint32_t t = order[k];
            for (int c = 0; c < 3; ++c) {
                node.lo[c] = std::min(node.lo[c], lo[t][c]);
                node.hi[c] = std::max(node.hi[c], hi[t][c]);
            }
        }
        // Padding keeps a hit on a box face from being culled by the slab test's rounding.
        for (int c = 0; c < 3; ++c) {
            const double pad = 1e-9 * (node.hi[c] - node.lo[c] + std::max(std::abs(node.lo[c]), std::abs(node.hi[c]))) + 1e-300;
            node.lo[c] -= pad;
            node.hi[c] += pad;
        }
    }

    std::uint32_t medianSplit(std::uint32_t begin, std::uint32_t end, int axis)
    {
        std::vector<std::uint32_t>& order = bvh._order;
        const std::uint32_t mid = begin + (end - begin) / 2;
        std::nth_element(order.begin() + begin, order.begin() + mid, order.begin() + end,
                         [&](std::uint32_t a, std::uint32_t b) {
                             return centroid[a][axis] < centroid[b][axis] || (centroid[a][axis] == centroid[b][axis] && a < b);
                         });
        return mid;
    }

    /** Partitions [begin, end) and returns the split, or begin to make a leaf. */
    std::uint32_t split(std::uint32_t begin, std::uint32_t end, const Node& node, int depth)
    {
        const std::uint32_t count = end - begin;
        if (count <= kLeafSize) {
            return begin;
        }
        std::vector<std::uint32_t>& order = bvh._order;
        Vec3 cLo = centroid[order[begin]];
        Vec3 cHi = cLo;
        for (std::uint32_t k = begin + 1; k < end; ++k) {
            const Vec3& c = centroid[order[k]];
            for (int a = 0; a < 3; ++a) {
                cLo[a] = std::min(cLo[a], c[a]);
                cHi[a] = std::max(cHi[a], c[a]);
            }
        }
        int widest = 0;
        for (int a = 1; a < 3; ++a) {
            if (cHi[a] - cLo[a] > cHi[widest] - cLo[widest]) {
                widest = a;
            }
        }
        if (!(cHi[widest] > cLo[widest])) {
            return count <= kMaxLeafSize ? begin : begin + count / 2;
        }
        if (depth >= kMaxSahDepth) {
            return medianSplit(begin, end, widest);
        }

        struct Bin {
            Vec3 lo;
            Vec3 hi;
            std::uint32_t count = 0;
        };
        double bestCost = std::numeric_limits<double>::infinity();
        int bestAxis = -1;
        int bestBin = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const double extent = cHi[axis] - cLo[axis];
            if (!(extent > 0.)) {
                continue;
            }
            const double scale = double(kBinCount) / extent;
            std::array<Bin, kBinCount> bins;
            for (std::uint32_t k = begin; k < end; ++k) {
                const std::uint32_t t = order[k];
                const int b = std::min(kBinCount - 1, int((centroid[t][axis] - cLo[axis]) * scale));
                Bin& bin = bins[std::size_t(b)];
                if (bin.count == 0) {
                    bin.lo = lo[t];
                    bin.hi = hi[t];
                } else {
                    for (int c = 0; c < 3; ++c) {
                        bin.lo[c] = std::min(bin.lo[c], lo[t][c]);
                        bin.hi[c] = std::max(bin.hi[c], hi[t][c]);
                    }
                }
                ++bin.count;
            }
            std::array<double, kBinCount> rightCost {};
            Bin acc;
            for (int b = kBinCount - 1; b > 0; --b) {
                const Bin& bin = bins[std::size_t(b)];
                if (bin.count) {
                    if (acc.count == 0) {
                        acc.lo = bin.lo;
                        acc.hi = bin.hi;
                    } else {
                        for (int c = 0; c < 3; ++c) {
                            acc.lo[c] = std::min(acc.lo[c], bin.lo[c]);
                            acc.hi[c] = std::max(acc.hi[c], bin.hi[c]);
                        }
                    }
                    acc.count += bin.count;
                }
                rightCost[std::size_t(b)] = acc.count ? boxArea(acc.lo, acc.hi) * double(acc.count) : -1.;
            }
            acc = Bin();
            for (int b = 0; b < kBinCount - 1; ++b) {
                const Bin& bin = bins[std::size_t(b)];
                if (bin.count) {
                    if (acc.count == 0) {
                        acc.lo = bin.lo;
                        acc.hi = bin.hi;
                    } else {
                        for (int c = 0; c < 3; ++c) {
                            acc.lo[c] = std::min(acc.lo[c], bin.lo[c]);
                            acc.hi[c] = std::max(acc.hi[c], bin.hi[c]);
                        }
                    }
                    acc.count += bin.count;
                }
                const double right = rightCost[std::size_t(b + 1)];
                if (acc.count == 0 || right < 0.) {
                    continue;
                }
                const double cost = boxArea(acc.lo, acc.hi) * double(acc.count) + right;
                if (cost < bestCost) {
                    bestCost = cost;
                    bestAxis = axis;
                    bestBin = b;
                }
            }
        }
        if (bestAxis < 0) {
            return medianSplit(begin, end, widest);
        }
        const double area = boxArea(node.lo, node.hi);
        // Relative costs: one box test per split against one triangle test per leaf entry.
        if (count <= kMaxLeafSize && area > 0. && 1. + bestCost / area >= double(count)) {
            return begin;
        }
        const double scale = double(kBinCount) / (cHi[bestAxis] - cLo[bestAxis]);
        const double axisLo = cLo[bestAxis];
        const auto it = std::partition(order.begin() + begin, order.begin() + end, [&](std::uint32_t t) {
            return std::min(kBinCount - 1, int((centroid[t][bestAxis] - axisLo) * scale)) <= bestBin;
        });
        const std::uint32_t mid = std::uint32_t(it - order.begin());
        if (mid == begin || mid == end) {
            return medianSplit(begin, end, widest);
        }
        return mid;
    }

    std::int32_t buildSerial(std::vector<Node>& nodes, std::uint32_t begin, std::uint32_t end, int depth)
    {
        Node node;
        node.begin = begin;
        node.end = end;
        bounds(begin, end, node);
        const std::int32_t self = std::int32_t(nodes.size());
        nodes.push_back(node);
        const std::uint32_t mid = split(begin, end, node, depth);
        if (mid == begin) {
            return self;
        }
        const std::int32_t left = buildSerial(nodes, begin, mid, depth + 1);
        const std::int32_t right = buildSerial(nodes, mid, end, depth + 1);
        nodes[std::size_t(self)].left = left;
        nodes[std::size_t(self)].right = right;
        return self;
    }

    std::int32_t buildTop(std::uint32_t begin, std::uint32_t end, int depth)
    {
        std::vector<Node>& nodes = bvh._nodes;
        const std::int32_t self = std::int32_t(nodes.size());
        if (end - begin <= kParallelGrain) {
            nodes.emplace_back();
            pending.push_back(Pending { self, begin, end, depth });
            return self;
        }
        Node node;
        node.begin = begin;
        node.end = end;
        bounds(begin, end, node);
        nodes.push_back(node);
        const std::uint32_t mid = split(begin, end, node, depth);
        if (mid == begin) {
            return self;
        }
        const std::int32_t left = buildTop(begin, mid, depth + 1);
        const std::int32_t right = buildTop(mid, end, depth + 1);
        nodes[std::size_t(self)].left = left;
        nodes[std::size_t(self)].right = right;
        return self;
    }

    void run()
    {
        buildTop(0, std::uint32_t(bvh._order.size()), 0);
        std::vector<std::vector<Node>> subtrees(pending.size());
        geoParallelFor(pending.size(), [&](std::size_t i) {
            const Pending& p = pending[i];
            buildSerial(subtrees[i], p.begin, p.end, p.depth); }, 2);
        std::vector<Node>& nodes = bvh._nodes;
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const std::vector<Node>& local = subtrees[i];
            const std::int32_t base = std::int32_t(nodes.size()) - 1;
            const auto relocate = [&](std::int32_t n) {
                return n < 0 ? n : n == 0 ? pending[i].node
                                          : base + n;
            };
            for (std::size_t k = 0; k < local.size(); ++k) {
                Node n = local[k];
                n.left = relocate(n.left);
                n.right = relocate(n.right);
                if (k == 0) {
                    nodes[std::size_t(pending[i].node)] = n;
                } else {
                    nodes.push_back(n);
                }
            }
        }
    }
};

GeoBVH::GeoBVH(const GeoDetail& detail)
{
    const GeoIndex primitiveCount = detail.primitiveCount();
    if (std::uint64_t(primitiveCount) > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("GeoBVH: too many primitives");
    }
    _primitives.resize(std::size_t(primitiveCount));
    std::uint64_t triangles = 0;
    detail.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        Primitive& p = _primitives[std::size_t(index)];
        p.offset = offset;
        if (detail.primitiveType(offset) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(offset);
        if (range.count < 3) {
            return;
        }
        p.vertexStart = range.start;
        p.vertexCount = std::uint32_t(range.count);
        p.firstTriangle = std::uint32_t(triangles);
        p.triangleCount = std::uint32_t(range.count - 2);
        triangles += std::uint64_t(range.count - 2);
    });
    if (triangles > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("GeoBVH: too many triangles");
    }
    _triangles.resize(std::size_t(triangles));
    if (_triangles.empty()) {
        return;
    }

    Build build(*this);
    build.lo.resize(_triangles.size());
    build.hi.resize(_triangles.size());
    build.centroid.resize(_triangles.size());
    std::vector<std::uint8_t> valid(_triangles.size(), 0);
    const std::size_t chunks = (_primitives.size() + kPrimitivesPerChunk - 1) / kPrimitivesPerChunk;
    geoParallelFor(chunks, [&](std::size_t chunk) {
        std::vector<Vec3> points;
        std::vector<std::uint32_t> remaining;
        std::vector<std::array<std::uint32_t, 3>> ears;
        const std::size_t first = chunk * kPrimitivesPerChunk;
        const std::size_t last = std::min(_primitives.size(), first + kPrimitivesPerChunk);
        for (std::size_t i = first; i < last; ++i) {
            const Primitive& prim = _primitives[i];
            if (prim.triangleCount == 0) {
                continue;
            }
            points.resize(prim.vertexCount);
            for (std::uint32_t v = 0; v < prim.vertexCount; ++v) {
                points[v] = detail.pointPosition(detail.vertexPoint(prim.vertexStart + GeoOffset(v)));
            }
            geoTriangulatePolygon(points, remaining, ears);
            for (std::uint32_t k = 0; k < prim.triangleCount; ++k) {
                const std::size_t t = std::size_t(prim.firstTriangle) + k;
                Triangle& tri = _triangles[t];
                tri.corners = ears[k];
                tri.primitive = std::uint32_t(i);
                for (int c = 0; c < 3; ++c) {
                    tri.p[std::size_t(c)] = points[tri.corners[std::size_t(c)]];
                }
                if (hasNaN(tri.p)) {
                    continue;
                }
                valid[t] = 1;
                for (int a = 0; a < 3; ++a) {
                    build.lo[t][a] = std::min({ tri.p[0][a], tri.p[1][a], tri.p[2][a] });
                    build.hi[t][a] = std::max({ tri.p[0][a], tri.p[1][a], tri.p[2][a] });
                    build.centroid[t][a] = 0.5 * (build.lo[t][a] + build.hi[t][a]);
                }
            }
        } }, 4);
    _order.reserve(_triangles.size());
    for (std::size_t t = 0; t < _triangles.size(); ++t) {
        if (valid[t]) {
            _order.push_back(std::uint32_t(t));
        }
    }
    if (_order.empty()) {
        return;
    }
    _nodes.reserve(2 * (_order.size() / kLeafSize + 1));
    build.run();
}

std::shared_ptr<const GeoBVH>
GeoBVH::forDetail(const GeoDetail& detail)
{
    return detail.bvh();
}

std::array<double, 2>
GeoBVH::cornerUV(const Primitive& primitive, std::uint32_t corner) const
{
    if (primitive.vertexCount == 3) {
        return { corner == 1 ? 1. : 0., corner == 2 ? 1. : 0. };
    }
    if (primitive.vertexCount == 4) {
        return { corner == 1 || corner == 2 ? 1. : 0., corner >= 2 ? 1. : 0. };
    }
    const double angle = 2. * std::numbers::pi * double(corner) / double(primitive.vertexCount);
    return { 0.5 + 0.5 * std::cos(angle), 0.5 + 0.5 * std::sin(angle) };
}

std::array<double, 2>
GeoBVH::triangleUV(const Triangle& t, double b1, double b2) const
{
    const Primitive& prim = _primitives[t.primitive];
    const double b0 = 1. - b1 - b2;
    const std::array<double, 2> u0 = cornerUV(prim, t.corners[0]);
    const std::array<double, 2> u1 = cornerUV(prim, t.corners[1]);
    const std::array<double, 2> u2 = cornerUV(prim, t.corners[2]);
    return { b0 * u0[0] + b1 * u1[0] + b2 * u2[0], b0 * u0[1] + b1 * u1[1] + b2 * u2[1] };
}

bool
GeoBVH::included(const Triangle& t, const GeoElementGroup* group) const
{
    return !group || group->contains(_primitives[t.primitive].offset);
}

namespace {

/** The ray parameter where the ray enters the box, or a negative value when it misses [0, maxT]. */
double
rayBox(const std::array<double, 3>& lo, const std::array<double, 3>& hi, const Vec3& origin, const Vec3& inverse,
       const Vec3& direction, double maxT)
{
    double tNear = 0.;
    double tFar = maxT;
    for (int c = 0; c < 3; ++c) {
        if (direction[c] == 0.) {
            if (origin[c] < lo[c] || origin[c] > hi[c]) {
                return -1.;
            }
            continue;
        }
        double t0 = (lo[c] - origin[c]) * inverse[c];
        double t1 = (hi[c] - origin[c]) * inverse[c];
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        tNear = std::max(tNear, t0);
        tFar = std::min(tFar, t1);
        if (!(tNear <= tFar)) {
            return -1.;
        }
    }
    return tNear;
}

double
boxDistance2(const std::array<double, 3>& lo, const std::array<double, 3>& hi, const Vec3& q)
{
    double d2 = 0.;
    for (int c = 0; c < 3; ++c) {
        double d = 0.;
        if (q[c] < lo[c]) {
            d = lo[c] - q[c];
        } else if (q[c] > hi[c]) {
            d = q[c] - hi[c];
        }
        d2 += d * d;
    }
    return d2;
}

} // namespace

GeoBVH::Hit
GeoBVH::intersect(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maxT,
                  const GeoElementGroup* group) const
{
    Hit best;
    if (_nodes.empty() || !(maxT >= 0.)) {
        return best;
    }
    const Vec3 inverse { 1. / direction[0], 1. / direction[1], 1. / direction[2] };
    double bestT = maxT;
    std::int64_t bestPrim = -1;
    std::uint32_t bestTriangle = 0;
    double bestB1 = 0.;
    double bestB2 = 0.;
    std::int32_t stack[kStackSize];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[std::size_t(stack[--top])];
        // Equal parameters must still be visited: a lower primitive number may be hit there too.
        const double enter = rayBox(node.lo, node.hi, origin, inverse, direction, bestT);
        if (enter < 0.) {
            continue;
        }
        if (node.left < 0) {
            for (std::uint32_t k = node.begin; k < node.end; ++k) {
                const std::uint32_t ti = _order[k];
                const Triangle& tri = _triangles[ti];
                double t, b1, b2;
                if (!included(tri, group) || !rayTriangle(tri.p, origin, direction, t, b1, b2)) {
                    continue;
                }
                if (!(t >= 0. && t <= bestT)) {
                    continue;
                }
                if (bestPrim >= 0 && t == bestT && std::int64_t(tri.primitive) >= bestPrim) {
                    continue;
                }
                bestT = t;
                bestPrim = tri.primitive;
                bestTriangle = ti;
                bestB1 = b1;
                bestB2 = b2;
            }
            continue;
        }
        if (top + 2 > kStackSize) {
            throw std::runtime_error("GeoBVH: tree too deep");
        }
        const Node& l = _nodes[std::size_t(node.left)];
        const Node& r = _nodes[std::size_t(node.right)];
        const double tl = rayBox(l.lo, l.hi, origin, inverse, direction, bestT);
        const double tr = rayBox(r.lo, r.hi, origin, inverse, direction, bestT);
        if (tl <= tr) {
            stack[top++] = node.right;
            stack[top++] = node.left;
        } else {
            stack[top++] = node.left;
            stack[top++] = node.right;
        }
    }
    if (bestPrim < 0) {
        return best;
    }
    const Triangle& tri = _triangles[bestTriangle];
    best.primitive = bestPrim;
    best.distance = bestT;
    best.position = interpolate(tri.p, 1. - bestB1 - bestB2, bestB1, bestB2);
    best.uv = triangleUV(tri, bestB1, bestB2);
    return best;
}

void
GeoBVH::intersectAll(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maxT,
                     std::vector<Hit>& out, const GeoElementGroup* group) const
{
    intersectTriangles(origin, direction, maxT, out, group);
    std::sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) {
        return a.primitive < b.primitive || (a.primitive == b.primitive && a.distance < b.distance);
    });
    out.erase(std::unique(out.begin(), out.end(), [](const Hit& a, const Hit& b) { return a.primitive == b.primitive; }),
              out.end());
    std::sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) {
        return a.distance < b.distance || (a.distance == b.distance && a.primitive < b.primitive);
    });
}

void
GeoBVH::intersectTriangles(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maxT,
                           std::vector<Hit>& out, const GeoElementGroup* group) const
{
    out.clear();
    if (_nodes.empty() || !(maxT >= 0.)) {
        return;
    }
    const Vec3 inverse { 1. / direction[0], 1. / direction[1], 1. / direction[2] };
    std::int32_t stack[kStackSize];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[std::size_t(stack[--top])];
        if (rayBox(node.lo, node.hi, origin, inverse, direction, maxT) < 0.) {
            continue;
        }
        if (node.left < 0) {
            for (std::uint32_t k = node.begin; k < node.end; ++k) {
                const Triangle& tri = _triangles[_order[k]];
                double t, b1, b2;
                if (!included(tri, group) || !rayTriangle(tri.p, origin, direction, t, b1, b2)) {
                    continue;
                }
                if (!(t >= 0. && t <= maxT)) {
                    continue;
                }
                Hit h;
                h.primitive = tri.primitive;
                h.distance = t;
                h.position = interpolate(tri.p, 1. - b1 - b2, b1, b2);
                h.uv = triangleUV(tri, b1, b2);
                out.push_back(h);
            }
            continue;
        }
        if (top + 2 > kStackSize) {
            throw std::runtime_error("GeoBVH: tree too deep");
        }
        stack[top++] = node.left;
        stack[top++] = node.right;
    }
}

GeoBVH::Hit
GeoBVH::intersectFarthest(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double maxT,
                          const GeoElementGroup* group) const
{
    Hit best;
    if (_nodes.empty() || !(maxT >= 0.)) {
        return best;
    }
    const Vec3 inverse { 1. / direction[0], 1. / direction[1], 1. / direction[2] };
    std::int32_t stack[kStackSize];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[std::size_t(stack[--top])];
        if (rayBox(node.lo, node.hi, origin, inverse, direction, maxT) < 0.) {
            continue;
        }
        if (node.left < 0) {
            for (std::uint32_t k = node.begin; k < node.end; ++k) {
                const Triangle& tri = _triangles[_order[k]];
                double t, b1, b2;
                if (!included(tri, group) || !rayTriangle(tri.p, origin, direction, t, b1, b2)) {
                    continue;
                }
                if (!(t >= 0. && t <= maxT)) {
                    continue;
                }
                const bool farther = best.primitive < 0 || t > best.distance
                    || (t == best.distance && GeoIndex(tri.primitive) < best.primitive);
                if (farther) {
                    best.primitive = tri.primitive;
                    best.distance = t;
                    best.position = interpolate(tri.p, 1. - b1 - b2, b1, b2);
                    best.uv = triangleUV(tri, b1, b2);
                }
            }
            continue;
        }
        if (top + 2 > kStackSize) {
            throw std::runtime_error("GeoBVH: tree too deep");
        }
        stack[top++] = node.left;
        stack[top++] = node.right;
    }

    return best;
}

GeoBVH::Hit
GeoBVH::closest(const std::array<double, 3>& position, double maxDistance, const GeoElementGroup* group) const
{
    Hit best;
    if (_nodes.empty() || !(maxDistance >= 0.)) {
        return best;
    }
    double bestD2 = maxDistance * maxDistance;
    std::int64_t bestPrim = -1;
    std::uint32_t bestTriangle = 0;
    double bestB1 = 0.;
    double bestB2 = 0.;
    Vec3 bestPoint { 0., 0., 0. };
    std::int32_t stack[kStackSize];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[std::size_t(stack[--top])];
        // Equal distances must still be visited: a lower primitive number may sit on the boundary.
        if (boxDistance2(node.lo, node.hi, position) > bestD2) {
            continue;
        }
        if (node.left < 0) {
            for (std::uint32_t k = node.begin; k < node.end; ++k) {
                const std::uint32_t ti = _order[k];
                const Triangle& tri = _triangles[ti];
                if (!included(tri, group)) {
                    continue;
                }
                double b1, b2;
                const Vec3 p = closestOnTriangle(tri.p, position, b1, b2);
                const double d2 = distance2(p, position);
                if (!(d2 <= bestD2)) {
                    continue;
                }
                if (bestPrim >= 0 && d2 == bestD2 && std::int64_t(tri.primitive) >= bestPrim) {
                    continue;
                }
                bestD2 = d2;
                bestPrim = tri.primitive;
                bestTriangle = ti;
                bestB1 = b1;
                bestB2 = b2;
                bestPoint = p;
            }
            continue;
        }
        if (top + 2 > kStackSize) {
            throw std::runtime_error("GeoBVH: tree too deep");
        }
        const Node& l = _nodes[std::size_t(node.left)];
        const Node& r = _nodes[std::size_t(node.right)];
        if (boxDistance2(l.lo, l.hi, position) <= boxDistance2(r.lo, r.hi, position)) {
            stack[top++] = node.right;
            stack[top++] = node.left;
        } else {
            stack[top++] = node.left;
            stack[top++] = node.right;
        }
    }
    if (bestPrim < 0) {
        return best;
    }
    best.primitive = bestPrim;
    best.distance = std::sqrt(bestD2);
    best.position = bestPoint;
    best.uv = triangleUV(_triangles[bestTriangle], bestB1, bestB2);
    return best;
}

GeoBVH::Hit
GeoBVH::closestMapped(const std::array<std::array<double, 4>, 3>& toSpace, const std::array<double, 3>& position,
                      double maxDistance, const GeoElementGroup* group) const
{
    Hit best;
    if (_nodes.empty() || !(maxDistance >= 0.)) {
        return best;
    }
    auto map = [&toSpace](const Vec3& p) -> Vec3 {
        Vec3 out;
        for (int r = 0; r < 3; ++r) {
            out[r] = toSpace[r][0] * p[0] + toSpace[r][1] * p[1] + toSpace[r][2] * p[2] + toSpace[r][3];
        }
        return out;
    };
    // The mapped box lies inside the aligned box of its mapped corners, so this never exceeds
    // the true distance and pruning by it stays exact.
    auto nodeDistance2 = [&](const Node& node) {
        Vec3 lo { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
        Vec3 hi { -lo[0], -lo[1], -lo[2] };
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p = map({ (corner & 1) ? node.hi[0] : node.lo[0], (corner & 2) ? node.hi[1] : node.lo[1], (corner & 4) ? node.hi[2] : node.lo[2] });
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p[c]);
                hi[c] = std::max(hi[c], p[c]);
            }
        }
        return boxDistance2(lo, hi, position);
    };
    double bestD2 = maxDistance * maxDistance;
    std::int64_t bestPrim = -1;
    std::uint32_t bestTriangle = 0;
    double bestB1 = 0.;
    double bestB2 = 0.;
    std::int32_t stack[kStackSize];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = _nodes[std::size_t(stack[--top])];
        if (nodeDistance2(node) > bestD2) {
            continue;
        }
        if (node.left < 0) {
            for (std::uint32_t k = node.begin; k < node.end; ++k) {
                const std::uint32_t ti = _order[k];
                const Triangle& tri = _triangles[ti];
                if (!included(tri, group)) {
                    continue;
                }
                const std::array<Vec3, 3> mapped { map(tri.p[0]), map(tri.p[1]), map(tri.p[2]) };
                double b1, b2;
                const Vec3 p = closestOnTriangle(mapped, position, b1, b2);
                const double d2 = distance2(p, position);
                if (!(d2 <= bestD2)) {
                    continue;
                }
                if (bestPrim >= 0 && d2 == bestD2 && std::int64_t(tri.primitive) >= bestPrim) {
                    continue;
                }
                bestD2 = d2;
                bestPrim = tri.primitive;
                bestTriangle = ti;
                bestB1 = b1;
                bestB2 = b2;
            }
            continue;
        }
        if (top + 2 > kStackSize) {
            throw std::runtime_error("GeoBVH: tree too deep");
        }
        const double dl = nodeDistance2(_nodes[std::size_t(node.left)]);
        const double dr = nodeDistance2(_nodes[std::size_t(node.right)]);
        if (dl <= dr) {
            stack[top++] = node.right;
            stack[top++] = node.left;
        } else {
            stack[top++] = node.left;
            stack[top++] = node.right;
        }
    }
    if (bestPrim < 0) {
        return best;
    }
    const Triangle& tri = _triangles[bestTriangle];
    best.primitive = bestPrim;
    best.distance = std::sqrt(bestD2);
    // An affine map keeps barycentric weights, so the mapped point's weights place it here too.
    best.position = interpolate(tri.p, 1. - bestB1 - bestB2, bestB1, bestB2);
    best.uv = triangleUV(tri, bestB1, bestB2);
    return best;
}

bool
GeoBVH::locate(GeoIndex primitive, const std::array<double, 2>& uv, std::uint32_t& triangle,
               std::array<double, 3>& weights) const
{
    if (primitive < 0 || std::size_t(primitive) >= _primitives.size()) {
        return false;
    }
    const Primitive& prim = _primitives[std::size_t(primitive)];
    if (prim.triangleCount == 0) {
        return false;
    }
    double bestScore = -std::numeric_limits<double>::infinity();
    for (std::uint32_t k = 0; k < prim.triangleCount; ++k) {
        const std::uint32_t t = prim.firstTriangle + k;
        const Triangle& tri = _triangles[t];
        std::array<double, 3> w;
        if (!barycentric2(cornerUV(prim, tri.corners[0]), cornerUV(prim, tri.corners[1]), cornerUV(prim, tri.corners[2]), uv, w)) {
            continue;
        }
        const double score = std::min({ w[0], w[1], w[2] });
        if (score > bestScore) {
            bestScore = score;
            triangle = t;
            weights = w;
            if (score >= 0.) {
                break;
            }
        }
    }
    if (bestScore == -std::numeric_limits<double>::infinity()) {
        return false;
    }
    if (bestScore < 0.) {
        double sum = 0.;
        for (double& w : weights) {
            w = std::max(0., w);
            sum += w;
        }
        for (double& w : weights) {
            w /= sum;
        }
    }
    return true;
}

bool
GeoBVH::vertexWeights(GeoIndex primitive, const std::array<double, 2>& uv, std::array<GeoOffset, 3>& vertices,
                      std::array<double, 3>& weights) const
{
    std::uint32_t t = 0;
    if (!locate(primitive, uv, t, weights)) {
        return false;
    }
    const Primitive& prim = _primitives[std::size_t(primitive)];
    for (int c = 0; c < 3; ++c) {
        vertices[std::size_t(c)] = prim.vertexStart + GeoOffset(_triangles[t].corners[std::size_t(c)]);
    }
    return true;
}

bool
GeoBVH::position(GeoIndex primitive, const std::array<double, 2>& uv, std::array<double, 3>& out) const
{
    std::uint32_t t = 0;
    std::array<double, 3> w;
    if (!locate(primitive, uv, t, w)) {
        return false;
    }
    out = interpolate(_triangles[t].p, w[0], w[1], w[2]);
    return true;
}

NATRON_NAMESPACE_EXIT
