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

#include "GeoPlanarSurface.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <limits>

#include "libtess.h"

NATRON_NAMESPACE_ENTER

namespace {

struct TessRun {
    // libtess keeps the pointers it is handed, so every vertex lives here until the run ends.
    std::deque<std::array<double, 3>> vertices;
    std::vector<GeoPlanarRing> rings;
    GeoPlanarRing current;
    bool failed = false;
};

void
tessBegin(unsigned int /*which*/, void* data)
{
    static_cast<TessRun*>(data)->current.clear();
}

void
tessVertex(void* vertex, void* data)
{
    const std::array<double, 3>& p = *static_cast<const std::array<double, 3>*>(vertex);
    static_cast<TessRun*>(data)->current.push_back(GeoPlanarPoint { p[0], p[1] });
}

void
tessEnd(void* data)
{
    TessRun* run = static_cast<TessRun*>(data);
    run->rings.push_back(std::move(run->current));
    run->current.clear();
}

void
tessError(unsigned int /*error*/, void* data)
{
    static_cast<TessRun*>(data)->failed = true;
}

void
tessCombine(double coords[3], void* /*vertexData*/[4], double /*weight*/[4], void** outData, void* data)
{
    TessRun* run = static_cast<TessRun*>(data);
    run->vertices.push_back(std::array<double, 3> { coords[0], coords[1], 0. });
    *outData = &run->vertices.back();
}

bool
ringContains(const GeoPlanarRing& ring, const GeoPlanarPoint& p)
{
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const GeoPlanarPoint& a = ring[i];
        const GeoPlanarPoint& b = ring[j];
        if ((a[1] > p[1]) != (b[1] > p[1])) {
            const double x = a[0] + (p[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
            if (p[0] < x) {
                inside = !inside;
            }
        }
    }

    return inside;
}

struct Box {
    double minX = std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();

    void add(const GeoPlanarPoint& p)
    {
        minX = std::min(minX, p[0]);
        minY = std::min(minY, p[1]);
        maxX = std::max(maxX, p[0]);
        maxY = std::max(maxY, p[1]);
    }

    bool contains(const Box& b) const
    {
        return (b.minX >= minX) && (b.maxX <= maxX) && (b.minY >= minY) && (b.maxY <= maxY);
    }
};

Box
ringBox(const GeoPlanarRing& ring)
{
    Box box;
    for (const GeoPlanarPoint& p : ring) {
        box.add(p);
    }

    return box;
}

// A point just outside the hole, beside the middle of its longest edge, so it lies in whatever
// outer boundary holds the hole even where the hole touches that boundary at a corner.
GeoPlanarPoint
probeOutsideHole(const GeoPlanarRing& hole)
{
    std::size_t best = 0;
    double bestLength = -1.;
    for (std::size_t i = 0; i < hole.size(); ++i) {
        const GeoPlanarPoint& a = hole[i];
        const GeoPlanarPoint& b = hole[(i + 1) % hole.size()];
        const double length = std::hypot(b[0] - a[0], b[1] - a[1]);
        if (length > bestLength) {
            bestLength = length;
            best = i;
        }
    }
    const GeoPlanarPoint& a = hole[best];
    const GeoPlanarPoint& b = hole[(best + 1) % hole.size()];
    const double dx = b[0] - a[0];
    const double dy = b[1] - a[1];
    const double nudge = 1e-6;

    // A hole turns clockwise, so the filled side is on the left of its edges.
    return GeoPlanarPoint { 0.5 * (a[0] + b[0]) - dy * nudge, 0.5 * (a[1] + b[1]) + dx * nudge };
}

GeoPlanarRegion
assemble(std::vector<GeoPlanarRing>&& rings)
{
    double extent = 0.;
    for (const GeoPlanarRing& ring : rings) {
        for (const GeoPlanarPoint& p : ring) {
            extent = std::max({ extent, std::fabs(p[0]), std::fabs(p[1]) });
        }
    }
    // Sweeping leaves zero-area slivers where edges run along each other.
    const double minArea = 1e-14 * std::max(extent * extent, 1e-300);

    GeoPlanarRegion region;
    std::vector<double> outerAreas;
    std::vector<Box> outerBoxes;
    std::vector<GeoPlanarRing> holes;
    for (GeoPlanarRing& ring : rings) {
        GeoPlanarRing clean;
        clean.reserve(ring.size());
        for (const GeoPlanarPoint& p : ring) {
            if (clean.empty() || (clean.back() != p)) {
                clean.push_back(p);
            }
        }
        while ((clean.size() > 1) && (clean.front() == clean.back())) {
            clean.pop_back();
        }
        if (clean.size() < 3) {
            continue;
        }
        const double area = geoPlanarRingArea(clean);
        if (std::fabs(area) <= minArea) {
            continue;
        }
        if (area > 0.) {
            outerAreas.push_back(area);
            outerBoxes.push_back(ringBox(clean));
            GeoPlanarPolygon polygon;
            polygon.outer = std::move(clean);
            region.push_back(std::move(polygon));
        } else {
            holes.push_back(std::move(clean));
        }
    }
    for (GeoPlanarRing& hole : holes) {
        const GeoPlanarPoint probe = probeOutsideHole(hole);
        const Box box = ringBox(hole);
        std::size_t owner = region.size();
        for (std::size_t i = 0; i < region.size(); ++i) {
            if (!outerBoxes[i].contains(box) || ((owner < region.size()) && (outerAreas[i] >= outerAreas[owner]))) {
                continue;
            }
            if (ringContains(region[i].outer, probe)) {
                owner = i;
            }
        }
        if (owner < region.size()) {
            region[owner].holes.push_back(std::move(hole));
        }
    }

    return region;
}

enum class RingSense {
    eAsIs,
    eReversed
};

struct TessInput {
    const GeoPlanarRing* ring;
    RingSense sense;
};

GeoPlanarRegion
tessellate(const std::vector<TessInput>& inputs,
           double windingRule,
           bool* ok)
{
    if (ok) {
        *ok = false;
    }
    TessRun run;
    libtess_GLUtesselator* tess = libtess_gluNewTess();
    if (!tess) {
        return GeoPlanarRegion();
    }
    libtess_gluTessCallback(tess, LIBTESS_GLU_TESS_BEGIN_DATA, (void (*)())tessBegin);
    libtess_gluTessCallback(tess, LIBTESS_GLU_TESS_VERTEX_DATA, (void (*)())tessVertex);
    libtess_gluTessCallback(tess, LIBTESS_GLU_TESS_END_DATA, (void (*)())tessEnd);
    libtess_gluTessCallback(tess, LIBTESS_GLU_TESS_ERROR_DATA, (void (*)())tessError);
    libtess_gluTessCallback(tess, LIBTESS_GLU_TESS_COMBINE_DATA, (void (*)())tessCombine);
    libtess_gluTessProperty(tess, LIBTESS_GLU_TESS_WINDING_RULE, windingRule);
    libtess_gluTessProperty(tess, LIBTESS_GLU_TESS_BOUNDARY_ONLY, 1.);
    libtess_gluTessNormal(tess, 0., 0., 1.);
    libtess_gluTessBeginPolygon(tess, &run);
    for (const TessInput& input : inputs) {
        const GeoPlanarRing& ring = *input.ring;
        if (ring.size() < 3) {
            continue;
        }
        libtess_gluTessBeginContour(tess);
        const std::size_t n = ring.size();
        for (std::size_t k = 0; k < n; ++k) {
            const GeoPlanarPoint& p = ring[(input.sense == RingSense::eAsIs) ? k : (n - 1 - k)];
            run.vertices.push_back(std::array<double, 3> { p[0], p[1], 0. });
            libtess_gluTessVertex(tess, run.vertices.back().data(), &run.vertices.back());
        }
        libtess_gluTessEndContour(tess);
    }
    libtess_gluTessEndPolygon(tess);
    libtess_gluDeleteTess(tess);
    if (run.failed) {
        return GeoPlanarRegion();
    }
    if (ok) {
        *ok = true;
    }

    return assemble(std::move(run.rings));
}

void
appendRegion(const GeoPlanarRegion& region,
             RingSense sense,
             std::vector<TessInput>* inputs)
{
    for (const GeoPlanarPolygon& polygon : region) {
        inputs->push_back(TessInput { &polygon.outer, sense });
        for (const GeoPlanarRing& hole : polygon.holes) {
            inputs->push_back(TessInput { &hole, sense });
        }
    }
}

// Signed double area of the triangle, positive for a right turn at q going from p to r.
double
turn(const GeoPlanarPoint& p, const GeoPlanarPoint& q, const GeoPlanarPoint& r)
{
    return (q[1] - p[1]) * (r[0] - q[0]) - (q[0] - p[0]) * (r[1] - q[1]);
}

struct BridgeNode {
    GeoPlanarPoint p;
    std::size_t prev;
    std::size_t next;
};

class BridgeList {
public:
    std::size_t addRing(const GeoPlanarRing& ring)
    {
        const std::size_t first = nodes.size();
        const std::size_t n = ring.size();
        for (std::size_t i = 0; i < n; ++i) {
            nodes.push_back(BridgeNode { ring[i], first + ((i + n - 1) % n), first + ((i + 1) % n) });
        }

        return first;
    }

    bool locallyInside(std::size_t a, std::size_t b) const
    {
        const BridgeNode& na = nodes[a];
        const GeoPlanarPoint& prev = nodes[na.prev].p;
        const GeoPlanarPoint& next = nodes[na.next].p;
        const GeoPlanarPoint& pb = nodes[b].p;
        if (turn(prev, na.p, next) < 0.) {
            return (turn(na.p, pb, next) >= 0.) && (turn(na.p, prev, pb) >= 0.);
        }

        return (turn(na.p, pb, prev) < 0.) || (turn(na.p, next, pb) < 0.);
    }

    bool sectorContainsSector(std::size_t m, std::size_t p) const
    {
        return (turn(nodes[nodes[m].prev].p, nodes[m].p, nodes[nodes[p].prev].p) < 0.)
            && (turn(nodes[nodes[p].next].p, nodes[m].p, nodes[nodes[m].next].p) < 0.);
    }

    static bool inTriangle(const GeoPlanarPoint& a, const GeoPlanarPoint& b, const GeoPlanarPoint& c, const GeoPlanarPoint& p)
    {
        return ((c[0] - p[0]) * (a[1] - p[1]) >= (a[0] - p[0]) * (c[1] - p[1]))
            && ((a[0] - p[0]) * (b[1] - p[1]) >= (b[0] - p[0]) * (a[1] - p[1]))
            && ((b[0] - p[0]) * (c[1] - p[1]) >= (c[0] - p[0]) * (b[1] - p[1]));
    }

    // The outer vertex the hole's leftmost vertex can see along a ray to the left, or npos.
    std::size_t findBridge(std::size_t hole, std::size_t outer) const
    {
        const double hx = nodes[hole].p[0];
        const double hy = nodes[hole].p[1];
        double qx = -std::numeric_limits<double>::infinity();
        std::size_t m = npos;
        std::size_t p = outer;
        do {
            const BridgeNode& np = nodes[p];
            const BridgeNode& nn = nodes[np.next];
            if ((hy <= np.p[1]) && (hy >= nn.p[1]) && (nn.p[1] != np.p[1])) {
                const double x = np.p[0] + (hy - np.p[1]) * (nn.p[0] - np.p[0]) / (nn.p[1] - np.p[1]);
                if ((x <= hx) && (x > qx)) {
                    qx = x;
                    m = (np.p[0] < nn.p[0]) ? p : np.next;
                    if (x == hx) {
                        return m;
                    }
                }
            }
            p = np.next;
        } while (p != outer);
        if (m == npos) {
            return npos;
        }
        const std::size_t stop = m;
        const double mx = nodes[m].p[0];
        const double my = nodes[m].p[1];
        double tanMin = std::numeric_limits<double>::infinity();
        p = m;
        do {
            const GeoPlanarPoint& pp = nodes[p].p;
            if ((hx >= pp[0]) && (pp[0] >= mx) && (hx != pp[0])
                && inTriangle(GeoPlanarPoint { (hy < my) ? hx : qx, hy }, GeoPlanarPoint { mx, my }, GeoPlanarPoint { (hy < my) ? qx : hx, hy }, pp)) {
                const double tan = std::fabs(hy - pp[1]) / (hx - pp[0]);
                if (locallyInside(p, hole)
                    && ((tan < tanMin) || ((tan == tanMin) && ((pp[0] > nodes[m].p[0]) || ((pp[0] == nodes[m].p[0]) && sectorContainsSector(m, p)))))) {
                    m = p;
                    tanMin = tan;
                }
            }
            p = nodes[p].next;
        } while (p != stop);

        return m;
    }

    // The vertex of the ring through start closest to p.
    std::size_t nearest(const GeoPlanarPoint& p, std::size_t start) const
    {
        std::size_t best = start;
        double bestDistance = std::numeric_limits<double>::infinity();
        std::size_t q = start;
        do {
            const double dx = nodes[q].p[0] - p[0];
            const double dy = nodes[q].p[1] - p[1];
            const double distance = dx * dx + dy * dy;
            if (distance < bestDistance) {
                bestDistance = distance;
                best = q;
            }
            q = nodes[q].next;
        } while (q != start);

        return best;
    }

    // Joins the hole into the ring at a by a cut from a to b and back, duplicating both ends.
    void split(std::size_t a, std::size_t b)
    {
        const std::size_t a2 = nodes.size();
        nodes.push_back(BridgeNode { nodes[a].p, npos, npos });
        const std::size_t b2 = nodes.size();
        nodes.push_back(BridgeNode { nodes[b].p, npos, npos });
        const std::size_t an = nodes[a].next;
        const std::size_t bp = nodes[b].prev;
        nodes[a].next = b;
        nodes[b].prev = a;
        nodes[a2].next = an;
        nodes[an].prev = a2;
        nodes[b2].next = a2;
        nodes[a2].prev = b2;
        nodes[bp].next = b2;
        nodes[b2].prev = bp;
    }

    static constexpr std::size_t npos = std::numeric_limits<std::size_t>::max();

    std::vector<BridgeNode> nodes;
};

} // anonymous namespace

std::vector<GeoPlanarPoint>
geoPlanarStrokeThin(std::span<const GeoPlanarPoint> points,
                    double radius)
{
    std::vector<GeoPlanarPoint> kept;
    if (points.empty()) {
        return kept;
    }
    const double spacing = std::max(radius, 0.) / 10.;
    kept.push_back(points[0]);
    for (std::size_t i = 1; i < points.size(); ++i) {
        const GeoPlanarPoint& p = points[i];
        const GeoPlanarPoint& last = kept.back();
        if (std::hypot(p[0] - last[0], p[1] - last[1]) >= spacing) {
            kept.push_back(p);
        }
    }
    // The stroke still ends where it was drawn to, the end taking the place of the last kept point.
    const GeoPlanarPoint& end = points.back();
    if ((kept.size() > 1) && (kept.back() != end)) {
        kept.back() = end;
        if (kept[kept.size() - 2] == end) {
            kept.pop_back();
        }
    }

    return kept;
}

std::vector<GeoPlanarRing>
geoPlanarStrokePieces(std::span<const GeoPlanarPoint> points,
                      double radius,
                      int resolution)
{
    std::vector<GeoPlanarRing> pieces;
    if (!(radius > 0.) || points.empty()) {
        return pieces;
    }
    const int res = std::max(resolution, 2);
    const std::vector<GeoPlanarPoint> kept = geoPlanarStrokeThin(points, radius);
    if (kept.size() == 1) {
        GeoPlanarRing disc;
        disc.reserve(2 * res);
        for (int k = 0; k < 2 * res; ++k) {
            const double angle = M_PI * k / res;
            disc.push_back(GeoPlanarPoint { kept[0][0] + radius * std::cos(angle), kept[0][1] + radius * std::sin(angle) });
        }
        pieces.push_back(std::move(disc));

        return pieces;
    }
    pieces.reserve(kept.size() - 1);
    for (std::size_t i = 0; i + 1 < kept.size(); ++i) {
        const GeoPlanarPoint& a = kept[i];
        const GeoPlanarPoint& b = kept[i + 1];
        const double heading = std::atan2(b[1] - a[1], b[0] - a[0]);
        GeoPlanarRing piece;
        piece.reserve(2 * (res + 1));
        for (int k = 0; k <= res; ++k) {
            const double angle = heading - M_PI_2 + M_PI * k / res;
            piece.push_back(GeoPlanarPoint { b[0] + radius * std::cos(angle), b[1] + radius * std::sin(angle) });
        }
        for (int k = 0; k <= res; ++k) {
            const double angle = heading + M_PI_2 + M_PI * k / res;
            piece.push_back(GeoPlanarPoint { a[0] + radius * std::cos(angle), a[1] + radius * std::sin(angle) });
        }
        pieces.push_back(std::move(piece));
    }

    return pieces;
}

GeoPlanarRegion
geoPlanarStrokeOutline(std::span<const GeoPlanarPoint> points,
                       double radius,
                       int resolution,
                       bool* ok)
{
    const std::vector<GeoPlanarRing> pieces = geoPlanarStrokePieces(points, radius, resolution);

    return geoPlanarFromRings(pieces, ok);
}

GeoPlanarRegion
geoPlanarFromRings(std::span<const GeoPlanarRing> rings,
                   bool* ok)
{
    std::vector<TessInput> inputs;
    inputs.reserve(rings.size());
    for (const GeoPlanarRing& ring : rings) {
        inputs.push_back(TessInput { &ring, RingSense::eAsIs });
    }

    return tessellate(inputs, LIBTESS_GLU_TESS_WINDING_NONZERO, ok);
}

GeoPlanarRegion
geoPlanarUnion(const GeoPlanarRegion& a,
               const GeoPlanarRegion& b,
               bool* ok)
{
    if (ok) {
        *ok = true;
    }
    if (b.empty()) {
        return a;
    }
    if (a.empty()) {
        return b;
    }
    std::vector<TessInput> inputs;
    appendRegion(a, RingSense::eAsIs, &inputs);
    appendRegion(b, RingSense::eAsIs, &inputs);

    return tessellate(inputs, LIBTESS_GLU_TESS_WINDING_POSITIVE, ok);
}

GeoPlanarRegion
geoPlanarSubtract(const GeoPlanarRegion& a,
                  const GeoPlanarRegion& b,
                  bool* ok)
{
    if (ok) {
        *ok = true;
    }
    if (a.empty() || b.empty()) {
        return a;
    }
    std::vector<TessInput> inputs;
    appendRegion(a, RingSense::eAsIs, &inputs);
    appendRegion(b, RingSense::eReversed, &inputs);

    return tessellate(inputs, LIBTESS_GLU_TESS_WINDING_POSITIVE, ok);
}

double
geoPlanarRingArea(const GeoPlanarRing& ring)
{
    double twice = 0.;
    const std::size_t n = ring.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        twice += (ring[j][0] - ring[i][0]) * (ring[j][1] + ring[i][1]);
    }

    return 0.5 * twice;
}

double
geoPlanarRegionArea(const GeoPlanarRegion& region)
{
    double area = 0.;
    for (const GeoPlanarPolygon& polygon : region) {
        area += std::fabs(geoPlanarRingArea(polygon.outer));
        for (const GeoPlanarRing& hole : polygon.holes) {
            area -= std::fabs(geoPlanarRingArea(hole));
        }
    }

    return area;
}

bool
geoPlanarRegionContains(const GeoPlanarRegion& region,
                        const GeoPlanarPoint& point)
{
    for (const GeoPlanarPolygon& polygon : region) {
        if (!ringContains(polygon.outer, point)) {
            continue;
        }
        bool inHole = false;
        for (const GeoPlanarRing& hole : polygon.holes) {
            if (ringContains(hole, point)) {
                inHole = true;
                break;
            }
        }
        if (!inHole) {
            return true;
        }
    }

    return false;
}

GeoPlanarRing
geoPlanarBridgeHoles(const GeoPlanarPolygon& polygon)
{
    if (polygon.outer.size() < 3) {
        return GeoPlanarRing();
    }
    BridgeList list;
    GeoPlanarRing outer = polygon.outer;
    if (geoPlanarRingArea(outer) < 0.) {
        std::reverse(outer.begin(), outer.end());
    }
    const std::size_t start = list.addRing(outer);

    std::vector<std::size_t> leftmost;
    for (const GeoPlanarRing& source : polygon.holes) {
        if (source.size() < 3) {
            continue;
        }
        GeoPlanarRing hole = source;
        if (geoPlanarRingArea(hole) > 0.) {
            std::reverse(hole.begin(), hole.end());
        }
        const std::size_t first = list.addRing(hole);
        std::size_t best = first;
        for (std::size_t i = first; i < first + hole.size(); ++i) {
            const GeoPlanarPoint& p = list.nodes[i].p;
            const GeoPlanarPoint& b = list.nodes[best].p;
            if ((p[0] < b[0]) || ((p[0] == b[0]) && (p[1] < b[1]))) {
                best = i;
            }
        }
        leftmost.push_back(best);
    }
    std::sort(leftmost.begin(), leftmost.end(), [&list](std::size_t a, std::size_t b) {
        const GeoPlanarPoint& pa = list.nodes[a].p;
        const GeoPlanarPoint& pb = list.nodes[b].p;
        if (pa[0] != pb[0]) {
            return pa[0] < pb[0];
        }

        return pa[1] < pb[1];
    });
    for (std::size_t hole : leftmost) {
        std::size_t bridge = list.findBridge(hole, start);
        if (bridge == BridgeList::npos) {
            // A cut to the nearest vertex may cross an edge, but its two sides still cancel under
            // the nonzero rule the ring is read back with, whereas dropping the hole would fill it.
            bridge = list.nearest(list.nodes[hole].p, start);
        }
        list.split(bridge, hole);
    }

    GeoPlanarRing ring;
    std::size_t p = start;
    do {
        ring.push_back(list.nodes[p].p);
        p = list.nodes[p].next;
    } while ((p != start) && (ring.size() <= list.nodes.size()));

    return ring;
}

bool
geoPlanarFrame(const std::array<double, 3>& normal,
               std::array<double, 3>* unitNormal,
               std::array<double, 3>* u,
               std::array<double, 3>* v)
{
    const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    const std::array<double, 3> n { normal[0] / length, normal[1] / length, normal[2] / length };
    const std::array<double, 3> helper = (std::fabs(n[0]) < 0.9) ? std::array<double, 3> { 1., 0., 0. } : std::array<double, 3> { 0., 0., 1. };
    const double along = helper[0] * n[0] + helper[1] * n[1] + helper[2] * n[2];
    std::array<double, 3> uu { helper[0] - n[0] * along, helper[1] - n[1] * along, helper[2] - n[2] * along };
    const double uLength = std::sqrt(uu[0] * uu[0] + uu[1] * uu[1] + uu[2] * uu[2]);
    for (double& c : uu) {
        c /= uLength;
    }
    const std::array<double, 3> vv { n[1] * uu[2] - n[2] * uu[1], n[2] * uu[0] - n[0] * uu[2], n[0] * uu[1] - n[1] * uu[0] };
    if (unitNormal) {
        *unitNormal = n;
    }
    if (u) {
        *u = uu;
    }
    if (v) {
        *v = vv;
    }

    return true;
}

NATRON_NAMESPACE_EXIT
