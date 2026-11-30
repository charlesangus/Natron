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

#include "GeoWindingLabels.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <utility>

#include <QtCore/QThreadPool>

#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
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
normalized(const Vec3& a)
{
    const double l = length(a);

    return l > 0. ? Vec3 { a[0] / l, a[1] / l, a[2] / l } : Vec3 { 0., 0., 0. };
}

/** @brief Union-find that also keeps, for every element, a parity bit relative to its root. */
class ParityUnionFind {
public:
    explicit ParityUnionFind(std::size_t size)
        : _parent(size)
        , _parity(size, 0)
    {
        std::iota(_parent.begin(), _parent.end(), 0);
    }

    std::pair<std::int32_t, int> find(std::int32_t x)
    {
        std::int32_t root = x;
        int parity = 0;
        while (_parent[std::size_t(root)] != root) {
            parity ^= _parity[std::size_t(root)];
            root = _parent[std::size_t(root)];
        }
        std::int32_t y = x;
        int py = parity;
        while (_parent[std::size_t(y)] != y) {
            const std::int32_t next = _parent[std::size_t(y)];
            const int pn = py ^ _parity[std::size_t(y)];
            _parent[std::size_t(y)] = root;
            _parity[std::size_t(y)] = std::int8_t(py);
            y = next;
            py = pn;
        }

        return { root, parity };
    }

    // The smaller root wins so the result does not depend on the order of the unions. False when
    // a and b are already joined with the other parity.
    bool unite(std::int32_t a,
               std::int32_t b,
               int relative)
    {
        auto [ra, pa] = find(a);
        auto [rb, pb] = find(b);
        if (ra == rb) {
            return (pa ^ pb) == relative;
        }
        if (rb < ra) {
            std::swap(ra, rb);
            std::swap(pa, pb);
        }
        _parent[std::size_t(rb)] = ra;
        _parity[std::size_t(rb)] = std::int8_t(pa ^ pb ^ relative);

        return true;
    }

private:
    std::vector<std::int32_t> _parent;
    std::vector<std::int8_t> _parity;
};

int
edgeDirection(const GeoMeshArrangement& arr,
              std::int32_t triangle,
              std::int32_t edge)
{
    const GeoMeshArrangement::Triangle& t = arr.triangles[std::size_t(triangle)];
    for (int c = 0; c < 3; ++c) {
        if (arr.triangleEdges[std::size_t(triangle)][std::size_t(c)] == edge) {
            return t.points[std::size_t(c)] == arr.edges[std::size_t(edge)].points[0] ? 1 : -1;
        }
    }

    return 0;
}

struct FanEntry {
    std::int32_t triangle = 0;
    double angle = 0.;
    // The triangle's front faces the side of increasing angle.
    bool facesIncreasing = false;
};

typedef std::vector<std::vector<FanEntry>> Fan;

// Below this, two half-planes around an edge are taken to lie on top of each other.
constexpr double kStackAngle = 1e-9;

Fan
buildFan(const GeoMeshArrangement& arr,
         std::int32_t edgeId)
{
    const GeoMeshArrangement::Edge& edge = arr.edges[std::size_t(edgeId)];
    const Vec3& u = arr.points[std::size_t(edge.points[0])];
    const Vec3 d = sub(arr.points[std::size_t(edge.points[1])], u);
    Fan fan;
    if (length(d) <= 0.) {
        return fan;
    }
    int axis = 0;
    for (int k = 1; k < 3; ++k) {
        if (std::fabs(d[std::size_t(k)]) < std::fabs(d[std::size_t(axis)])) {
            axis = k;
        }
    }
    Vec3 a = { 0., 0., 0. };
    a[std::size_t(axis)] = 1.;
    const Vec3 e1 = normalized(cross(d, a));
    const Vec3 e2 = cross(normalized(d), e1);

    std::vector<FanEntry> entries;
    for (std::int32_t i = 0; i < edge.triangleCount; ++i) {
        const std::int32_t t = arr.edgeTriangles[std::size_t(edge.firstTriangle + i)];
        const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(t)];
        std::int32_t w = -1;
        for (std::int32_t p : tri.points) {
            if (p != edge.points[0] && p != edge.points[1]) {
                w = p;
            }
        }
        if (w < 0) {
            continue;
        }
        const Vec3 r = sub(arr.points[std::size_t(w)], u);
        FanEntry entry;
        entry.triangle = t;
        entry.angle = std::atan2(dot(r, e2), dot(r, e1));
        entry.facesIncreasing = edgeDirection(arr, t, edgeId) > 0;
        entries.push_back(entry);
    }
    std::sort(entries.begin(), entries.end(), [](const FanEntry& x, const FanEntry& y) {
        if (x.angle != y.angle) {
            return x.angle < y.angle;
        }

        return x.triangle < y.triangle;
    });
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i == 0 || entries[i].angle - entries[i - 1].angle > kStackAngle) {
            fan.emplace_back();
        }
        fan.back().push_back(entries[i]);
    }
    if (fan.size() > 1 && fan.front().front().angle + 2. * M_PI - fan.back().back().angle <= kStackAngle) {
        fan.front().insert(fan.front().end(), fan.back().begin(), fan.back().end());
        fan.pop_back();
    }

    return fan;
}

// The sum of the signed solid angles the triangles of each operand subtend at q, over 4 pi.
std::array<double, 2>
generalizedWinding(const GeoMeshArrangement& arr,
                   const std::vector<std::int32_t>& triangles,
                   const Vec3& q)
{
    std::array<double, 2> sum = { 0., 0. };
    for (std::int32_t t : triangles) {
        const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(t)];
        if (tri.operand != 0 && tri.operand != 1) {
            continue;
        }
        const Vec3 a = sub(arr.points[std::size_t(tri.points[0])], q);
        const Vec3 b = sub(arr.points[std::size_t(tri.points[1])], q);
        const Vec3 c = sub(arr.points[std::size_t(tri.points[2])], q);
        const double la = length(a);
        const double lb = length(b);
        const double lc = length(c);
        const double numerator = dot(a, cross(b, c));
        const double denominator = la * lb * lc + dot(a, b) * lc + dot(a, c) * lb + dot(b, c) * la;
        sum[std::size_t(tri.operand)] += 2. * std::atan2(numerator, denominator);
    }

    return { sum[0] / (4. * M_PI), sum[1] / (4. * M_PI) };
}

} // namespace

GeoWindingLabels
geoWindingLabels(const GeoMeshArrangement& arr,
                 int maxThreads)
{
    GeoWindingLabels out;
    const std::size_t triangleCount = arr.triangles.size();
    out.triangleCells.assign(triangleCount, { -1, -1 });
    out.triangleSheets.assign(triangleCount, -1);
    if (triangleCount == 0) {
        return out;
    }
    const int threads = maxThreads > 0 ? maxThreads : std::max(1, QThreadPool::globalInstance()->maxThreadCount());
    const std::size_t patchCount = std::size_t(std::max<std::int32_t>(arr.patchCount, 0));

    // flip[t] is whether t faces against its patch's first triangle.
    std::vector<std::int8_t> flip(triangleCount, -1);
    {
        std::vector<std::int32_t> queue;
        for (std::size_t start = 0; start < triangleCount; ++start) {
            if (flip[start] >= 0) {
                continue;
            }
            flip[start] = 0;
            queue.assign(1, std::int32_t(start));
            for (std::size_t qi = 0; qi < queue.size(); ++qi) {
                const std::int32_t t = queue[qi];
                for (int c = 0; c < 3; ++c) {
                    const std::int32_t e = arr.triangleEdges[std::size_t(t)][std::size_t(c)];
                    if (e < 0) {
                        continue;
                    }
                    const GeoMeshArrangement::Edge& edge = arr.edges[std::size_t(e)];
                    if (edge.seam || edge.triangleCount != 2) {
                        continue;
                    }
                    const std::int32_t t0 = arr.edgeTriangles[std::size_t(edge.firstTriangle)];
                    const std::int32_t other = t0 == t ? arr.edgeTriangles[std::size_t(edge.firstTriangle + 1)] : t0;
                    if (arr.patches[std::size_t(other)] != arr.patches[std::size_t(t)]) {
                        continue;
                    }
                    const int want = flip[std::size_t(t)] ^ (edgeDirection(arr, t, e) == edgeDirection(arr, other, e) ? 1 : 0);
                    if (flip[std::size_t(other)] < 0) {
                        flip[std::size_t(other)] = std::int8_t(want);
                        queue.push_back(other);
                    } else if (flip[std::size_t(other)] != want) {
                        ++out.conflicts;
                    }
                }
            }
        }
    }

    std::vector<std::int32_t> fanEdges;
    for (std::size_t e = 0; e < arr.edges.size(); ++e) {
        const GeoMeshArrangement::Edge& edge = arr.edges[e];
        if (edge.triangleCount <= 0) {
            continue;
        }
        if (!edge.seam && edge.triangleCount == 2) {
            const std::int32_t t0 = arr.edgeTriangles[std::size_t(edge.firstTriangle)];
            const std::int32_t t1 = arr.edgeTriangles[std::size_t(edge.firstTriangle + 1)];
            if (arr.patches[std::size_t(t0)] == arr.patches[std::size_t(t1)]) {
                continue;
            }
        }
        fanEdges.push_back(std::int32_t(e));
    }
    std::vector<Fan> fans(fanEdges.size());
    parallelForOnGlobalPool(int(fanEdges.size()), threads, [&](int i) {
        fans[std::size_t(i)] = buildFan(arr, fanEdges[std::size_t(i)]);
    });

    auto patchOf = [&](std::int32_t t) {
        return arr.patches[std::size_t(t)];
    };
    auto patchFacing = [&](const FanEntry& e) {
        return int(e.facesIncreasing) ^ flip[std::size_t(e.triangle)];
    };

    ParityUnionFind sheetSets(patchCount);
    for (const Fan& fan : fans) {
        for (const std::vector<FanEntry>& stack : fan) {
            for (std::size_t i = 1; i < stack.size(); ++i) {
                if (!sheetSets.unite(patchOf(stack[0].triangle), patchOf(stack[i].triangle), patchFacing(stack[0]) ^ patchFacing(stack[i]))) {
                    ++out.conflicts;
                }
            }
        }
    }
    std::vector<std::int32_t> sheetOfPatch(patchCount, -1);
    std::vector<std::int8_t> patchParity(patchCount, 0);
    {
        std::vector<std::int32_t> sheetOfRoot(patchCount, -1);
        for (std::size_t p = 0; p < patchCount; ++p) {
            const auto [root, parity] = sheetSets.find(std::int32_t(p));
            if (sheetOfRoot[std::size_t(root)] < 0) {
                sheetOfRoot[std::size_t(root)] = out.sheetCount++;
            }
            sheetOfPatch[p] = sheetOfRoot[std::size_t(root)];
            patchParity[p] = std::int8_t(parity);
        }
    }
    const std::size_t sheetCount = std::size_t(out.sheetCount);
    // Whether t faces against its sheet's reference.
    auto sheetFlip = [&](std::int32_t t) {
        return int(flip[std::size_t(t)]) ^ patchParity[std::size_t(patchOf(t))];
    };
    auto node = [](std::int32_t sheet, int side) {
        return 2 * sheet + side;
    };

    ParityUnionFind cellSets(2 * sheetCount);
    for (const Fan& fan : fans) {
        const std::size_t n = fan.size();
        for (std::size_t i = 0; i < n; ++i) {
            const FanEntry& a = fan[i].front();
            const FanEntry& b = fan[(i + 1) % n].front();
            const int aIncreasingSide = int(a.facesIncreasing) ^ int(flip[std::size_t(a.triangle)]) ^ patchParity[std::size_t(patchOf(a.triangle))] ? 0 : 1;
            const int bIncreasingSide = int(b.facesIncreasing) ^ int(flip[std::size_t(b.triangle)]) ^ patchParity[std::size_t(patchOf(b.triangle))] ? 0 : 1;
            cellSets.unite(node(sheetOfPatch[std::size_t(patchOf(a.triangle))], aIncreasingSide),
                           node(sheetOfPatch[std::size_t(patchOf(b.triangle))], 1 - bIncreasingSide),
                           0);
        }
    }
    std::vector<std::int32_t> cellOfNode(2 * sheetCount, -1);
    {
        std::vector<std::int32_t> cellOfRoot(2 * sheetCount, -1);
        for (std::size_t v = 0; v < 2 * sheetCount; ++v) {
            const std::int32_t root = cellSets.find(std::int32_t(v)).first;
            if (cellOfRoot[std::size_t(root)] < 0) {
                cellOfRoot[std::size_t(root)] = out.cellCount++;
            }
            cellOfNode[v] = cellOfRoot[std::size_t(root)];
        }
    }
    const std::size_t cellCount = std::size_t(out.cellCount);

    std::vector<std::array<std::int32_t, 2>> delta(sheetCount, { 0, 0 });
    {
        std::vector<std::int32_t> patchOperand(patchCount, -1);
        for (std::size_t t = 0; t < triangleCount; ++t) {
            patchOperand[std::size_t(patchOf(std::int32_t(t)))] = arr.triangles[t].operand;
        }
        for (std::size_t p = 0; p < patchCount; ++p) {
            const std::int32_t k = patchOperand[p];
            if (k == 0 || k == 1) {
                delta[std::size_t(sheetOfPatch[p])][std::size_t(k)] += patchParity[p] ? -1 : 1;
            }
        }
    }

    struct Crossing {
        std::int32_t to;
        std::int32_t sheet;
        int sign;
    };
    std::vector<std::vector<Crossing>> adjacency(cellCount);
    for (std::size_t s = 0; s < sheetCount; ++s) {
        const std::int32_t front = cellOfNode[std::size_t(node(std::int32_t(s), 0))];
        const std::int32_t back = cellOfNode[std::size_t(node(std::int32_t(s), 1))];
        adjacency[std::size_t(front)].push_back({ back, std::int32_t(s), 1 });
        adjacency[std::size_t(back)].push_back({ front, std::int32_t(s), -1 });
    }

    std::vector<std::int32_t> componentOfCell(cellCount, -1);
    std::int32_t componentCount = 0;
    {
        std::vector<std::int32_t> queue;
        for (std::size_t c = 0; c < cellCount; ++c) {
            if (componentOfCell[c] >= 0) {
                continue;
            }
            componentOfCell[c] = componentCount;
            queue.assign(1, std::int32_t(c));
            for (std::size_t qi = 0; qi < queue.size(); ++qi) {
                for (const Crossing& x : adjacency[std::size_t(queue[qi])]) {
                    if (componentOfCell[std::size_t(x.to)] < 0) {
                        componentOfCell[std::size_t(x.to)] = componentCount;
                        queue.push_back(x.to);
                    }
                }
            }
            ++componentCount;
        }
    }

    for (std::size_t t = 0; t < triangleCount; ++t) {
        const std::int32_t s = sheetOfPatch[std::size_t(patchOf(std::int32_t(t)))];
        const int side = sheetFlip(std::int32_t(t));
        out.triangleSheets[t] = s;
        out.triangleCells[t] = { cellOfNode[std::size_t(node(s, side))], cellOfNode[std::size_t(node(s, 1 - side))] };
    }

    struct Component {
        std::vector<std::int32_t> triangles;
        Vec3 lo = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
        Vec3 hi = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
        std::int32_t seed = -1;
        double seedQuality = -1.;
    };
    std::vector<Component> components(static_cast<std::size_t>(componentCount));
    for (std::size_t t = 0; t < triangleCount; ++t) {
        Component& comp = components[std::size_t(componentOfCell[std::size_t(out.triangleCells[t][0])])];
        comp.triangles.push_back(std::int32_t(t));
        const GeoMeshArrangement::Triangle& tri = arr.triangles[t];
        double perimeter = 0.;
        for (int c = 0; c < 3; ++c) {
            const Vec3& p = arr.points[std::size_t(tri.points[std::size_t(c)])];
            for (int k = 0; k < 3; ++k) {
                comp.lo[std::size_t(k)] = std::min(comp.lo[std::size_t(k)], p[std::size_t(k)]);
                comp.hi[std::size_t(k)] = std::max(comp.hi[std::size_t(k)], p[std::size_t(k)]);
            }
            perimeter += length(sub(arr.points[std::size_t(tri.points[std::size_t((c + 1) % 3)])], p));
        }
        const double inradius = perimeter > 0. ? 2. * arr.triangleArea(std::int32_t(t)) / perimeter : 0.;
        if (std::isfinite(inradius) && inradius > comp.seedQuality) {
            comp.seedQuality = inradius;
            comp.seed = std::int32_t(t);
        }
    }

    std::vector<std::array<std::int32_t, 2>> seedWinding(static_cast<std::size_t>(componentCount), { 0, 0 });
    parallelForOnGlobalPool(componentCount, threads, [&](int ci) {
        const Component& comp = components[std::size_t(ci)];
        if (comp.seed < 0) {
            return;
        }
        const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(comp.seed)];
        Vec3 q = { 0., 0., 0. };
        for (std::int32_t p : tri.points) {
            for (int k = 0; k < 3; ++k) {
                q[std::size_t(k)] += arr.points[std::size_t(p)][std::size_t(k)] / 3.;
            }
        }
        const Vec3 n = normalized(arr.triangleNormal(comp.seed));
        // Close enough to the triangle that no other surface of its group passes in between,
        // far enough that the solid angles stay well conditioned.
        const double offset = 1e-3 * comp.seedQuality;
        for (int k = 0; k < 3; ++k) {
            q[std::size_t(k)] += n[std::size_t(k)] * offset;
        }
        std::array<double, 2> sum = { 0., 0. };
        for (std::size_t other = 0; other < components.size(); ++other) {
            const Component& o = components[other];
            bool contains = int(other) == ci;
            if (!contains) {
                contains = true;
                for (int k = 0; k < 3; ++k) {
                    if (q[std::size_t(k)] < o.lo[std::size_t(k)] || q[std::size_t(k)] > o.hi[std::size_t(k)]) {
                        contains = false;
                    }
                }
            }
            // A closed group adds nothing outside its bounds; an open one has no winding number
            // worth keeping anyway.
            if (!contains) {
                continue;
            }
            const std::array<double, 2> w = generalizedWinding(arr, o.triangles, q);
            sum[0] += w[0];
            sum[1] += w[1];
        }
        seedWinding[std::size_t(ci)] = { std::int32_t(std::llround(sum[0])), std::int32_t(std::llround(sum[1])) };
    });

    out.cellWindings.assign(cellCount, { 0, 0 });
    std::vector<char> assigned(cellCount, 0);
    std::vector<std::int32_t> queue;
    for (std::size_t ci = 0; ci < components.size(); ++ci) {
        const Component& comp = components[ci];
        if (comp.seed < 0) {
            continue;
        }
        const std::int32_t seedCell = out.triangleCells[std::size_t(comp.seed)][0];
        out.cellWindings[std::size_t(seedCell)] = seedWinding[ci];
        assigned[std::size_t(seedCell)] = 1;
        queue.assign(1, seedCell);
        for (std::size_t qi = 0; qi < queue.size(); ++qi) {
            const std::int32_t c = queue[qi];
            const std::array<std::int32_t, 2> w = out.cellWindings[std::size_t(c)];
            for (const Crossing& x : adjacency[std::size_t(c)]) {
                const std::array<std::int32_t, 2>& d = delta[std::size_t(x.sheet)];
                const std::array<std::int32_t, 2> next = { w[0] + x.sign * d[0], w[1] + x.sign * d[1] };
                if (!assigned[std::size_t(x.to)]) {
                    assigned[std::size_t(x.to)] = 1;
                    out.cellWindings[std::size_t(x.to)] = next;
                    queue.push_back(x.to);
                } else if (out.cellWindings[std::size_t(x.to)] != next) {
                    ++out.conflicts;
                }
            }
        }
    }

    return out;
}

NATRON_NAMESPACE_EXIT
