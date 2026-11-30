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

#include "GeoDivide.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, 0, view);
    }

    return fallback;
}

typedef std::array<double, 3> Vec3;
typedef std::vector<int> Piece;

/** A polygon corner: a source corner as is, or a blend of source corners where a brick plane cut an edge. */
struct Corner {
    Vec3 pos {};
    std::vector<std::pair<int, double>> weights;
    int original = -1;
    int newPoint = -1;
};

struct NewPoint {
    Vec3 pos {};
    std::vector<GeoOffset> points;
    std::vector<double> weights;
};

struct Plan {
    GeoOffset prim = -1;
    GeoVertexRange range;
    std::vector<GeoOffset> sourcePoints;
    std::vector<Corner> corners;
    std::vector<Piece> pieces;
    std::map<std::array<std::int64_t, 4>, int> cutCorners;
};

struct Context {
    std::vector<NewPoint> newPoints;
    std::map<std::array<GeoOffset, 4>, int> cutPoints;
};

double
vecDot(const Vec3& a,
       const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
vecCross(const Vec3& a,
         const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

Vec3
vecSub(const Vec3& a,
       const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

/** The polygon's Newell normal and its largest bounding box side, the scales every tolerance here is relative to. */
struct Frame {
    Vec3 normal {};
    double length = 0.;
    double extent = 0.;
};

Frame
makeFrame(const std::vector<Corner>& corners,
          const Piece& piece)
{
    Frame frame;
    Vec3 lo = corners[std::size_t(piece[0])].pos;
    Vec3 hi = lo;
    for (std::size_t i = 0; i < piece.size(); ++i) {
        const Vec3& a = corners[std::size_t(piece[i])].pos;
        const Vec3& b = corners[std::size_t(piece[(i + 1) % piece.size()])].pos;
        const Vec3 c = vecCross(a, b);
        for (std::size_t k = 0; k < 3; ++k) {
            frame.normal[k] += c[k];
            lo[k] = std::min(lo[k], a[k]);
            hi[k] = std::max(hi[k], a[k]);
        }
    }
    frame.length = std::sqrt(vecDot(frame.normal, frame.normal));
    for (std::size_t k = 0; k < 3; ++k) {
        frame.extent = std::max(frame.extent, hi[k] - lo[k]);
    }

    return frame;
}

bool
convexAt(const std::vector<Corner>& corners,
         int prev,
         int cur,
         int next,
         const Frame& frame)
{
    const Vec3& a = corners[std::size_t(prev)].pos;
    const Vec3& b = corners[std::size_t(cur)].pos;
    const Vec3& c = corners[std::size_t(next)].pos;

    return vecDot(vecCross(vecSub(b, a), vecSub(c, b)), frame.normal) >= -1e-9 * frame.length * frame.extent * frame.extent;
}

bool
isConvex(const std::vector<Corner>& corners,
         const Piece& piece,
         const Frame& frame)
{
    if (frame.length <= 0.) {
        return true;
    }
    const std::size_t n = piece.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (!convexAt(corners, piece[(i + n - 1) % n], piece[i], piece[(i + 1) % n], frame)) {
            return false;
        }
    }

    return true;
}

std::vector<Piece>
fan(const Piece& piece)
{
    std::vector<Piece> out;
    for (std::size_t k = 1; k + 1 < piece.size(); ++k) {
        out.push_back({ piece[0], piece[k], piece[k + 1] });
    }

    return out;
}

/**
 * Ear clipping in the plane the Newell normal picks: the polygon is projected along its dominant
 * axis, so non-planar polygons triangulate by their best-fit plane. A polygon with no ear left
 * (self-touching input) finishes as a fan.
 **/
std::vector<Piece>
earClip(const std::vector<Corner>& corners,
        const Piece& piece)
{
    const std::size_t n = piece.size();
    if (n <= 3) {
        return { piece };
    }
    const Frame frame = makeFrame(corners, piece);
    if (frame.length <= 0.) {
        return fan(piece);
    }
    std::size_t axis = 0;
    for (std::size_t k = 1; k < 3; ++k) {
        if (std::abs(frame.normal[k]) > std::abs(frame.normal[axis])) {
            axis = k;
        }
    }
    const double sign = frame.normal[axis] >= 0. ? 1. : -1.;
    const std::size_t u = (axis + 1) % 3;
    const std::size_t v = (axis + 2) % 3;
    std::vector<std::array<double, 2>> q(n);
    for (std::size_t i = 0; i < n; ++i) {
        q[i] = { corners[std::size_t(piece[i])].pos[u], corners[std::size_t(piece[i])].pos[v] };
    }
    const double eps = 1e-12 * frame.extent * frame.extent;
    const double same = 1e-12 * frame.extent;
    auto turn = [&](std::size_t a, std::size_t b, std::size_t c) {
        return sign * ((q[b][0] - q[a][0]) * (q[c][1] - q[a][1]) - (q[b][1] - q[a][1]) * (q[c][0] - q[a][0]));
    };
    auto coincident = [&](std::size_t a, std::size_t b) {
        return std::abs(q[a][0] - q[b][0]) <= same && std::abs(q[a][1] - q[b][1]) <= same;
    };

    std::vector<std::size_t> rest(n);
    std::iota(rest.begin(), rest.end(), std::size_t(0));
    std::vector<Piece> out;
    std::size_t at = 0;
    while (rest.size() > 3) {
        const std::size_t m = rest.size();
        bool clipped = false;
        for (std::size_t tries = 0; tries < m; ++tries) {
            const std::size_t a = rest[(at + m - 1) % m];
            const std::size_t b = rest[at];
            const std::size_t c = rest[(at + 1) % m];
            bool ear = turn(a, b, c) > eps;
            for (std::size_t i = 0; ear && i < m; ++i) {
                const std::size_t r = rest[i];
                if (r == a || r == b || r == c || coincident(r, a) || coincident(r, b) || coincident(r, c)) {
                    continue;
                }
                if (turn(a, b, r) >= -eps && turn(b, c, r) >= -eps && turn(c, a, r) >= -eps) {
                    ear = false;
                }
            }
            if (ear) {
                out.push_back({ piece[a], piece[b], piece[c] });
                rest.erase(rest.begin() + std::ptrdiff_t(at));
                at = (at + rest.size() - 1) % rest.size();
                clipped = true;
                break;
            }
            at = (at + 1) % m;
        }
        if (clipped) {
            continue;
        }
        bool removed = false;
        for (std::size_t i = 0; i < m && !removed; ++i) {
            const std::size_t a = rest[(i + m - 1) % m];
            const std::size_t b = rest[i];
            const std::size_t c = rest[(i + 1) % m];
            if (std::abs(turn(a, b, c)) <= eps) {
                out.push_back({ piece[a], piece[b], piece[c] });
                rest.erase(rest.begin() + std::ptrdiff_t(i));
                at = 0;
                removed = true;
            }
        }
        if (!removed) {
            for (std::size_t k = 1; k + 1 < m; ++k) {
                out.push_back({ piece[rest[0]], piece[rest[k]], piece[rest[k + 1]] });
            }
            rest.clear();
        }
    }
    if (rest.size() == 3) {
        out.push_back({ piece[rest[0]], piece[rest[1]], piece[rest[2]] });
    }

    return out;
}

/** Ear-clips the polygon, then merges neighbouring pieces across their shared diagonal while the result stays convex and within @p maxEdges. */
std::vector<Piece>
convexPieces(const std::vector<Corner>& corners,
             const Piece& piece,
             std::size_t maxEdges)
{
    const Frame frame = makeFrame(corners, piece);
    if (frame.length <= 0. || (isConvex(corners, piece, frame) && piece.size() <= maxEdges)) {
        return { piece };
    }
    std::vector<Piece> pieces = earClip(corners, piece);
    bool merged = true;
    while (merged) {
        merged = false;
        std::map<std::pair<int, int>, std::size_t> owner;
        for (std::size_t pi = 0; pi < pieces.size(); ++pi) {
            const Piece& p = pieces[pi];
            for (std::size_t k = 0; k < p.size(); ++k) {
                owner[{ p[k], p[(k + 1) % p.size()] }] = pi;
            }
        }
        for (std::size_t pi = 0; pi < pieces.size() && !merged; ++pi) {
            const Piece& p = pieces[pi];
            const std::size_t psize = p.size();
            for (std::size_t k = 0; k < psize && !merged; ++k) {
                const int a = p[k];
                const int b = p[(k + 1) % psize];
                const auto it = owner.find({ b, a });
                if (it == owner.end() || it->second == pi) {
                    continue;
                }
                const std::size_t pj = it->second;
                const Piece& other = pieces[pj];
                const std::size_t qsize = other.size();
                if (psize + qsize - 2 > maxEdges) {
                    continue;
                }
                Piece first(psize);
                for (std::size_t i = 0; i < psize; ++i) {
                    first[i] = p[(k + 1 + i) % psize];
                }
                const std::size_t ka = std::size_t(std::find(other.begin(), other.end(), a) - other.begin());
                Piece second(qsize);
                for (std::size_t i = 0; i < qsize; ++i) {
                    second[i] = other[(ka + i) % qsize];
                }
                if (!convexAt(corners, first[psize - 2], a, second[1], frame) || !convexAt(corners, second[qsize - 2], b, first[1], frame)) {
                    continue;
                }
                Piece joined = first;
                joined.insert(joined.end(), second.begin() + 1, second.end() - 1);
                pieces[pi] = std::move(joined);
                pieces.erase(pieces.begin() + std::ptrdiff_t(pj));
                merged = true;
            }
        }
    }

    return pieces;
}

int
addCut(Context& ctx,
       Plan& plan,
       int a,
       int b,
       double t,
       std::size_t axis,
       std::int64_t planeIndex,
       double planePos)
{
    // Pieces that share an edge must share the corner a plane cuts on it.
    const std::array<std::int64_t, 4> cornerKey { std::min(a, b), std::max(a, b), std::int64_t(axis), planeIndex };
    const auto existing = plan.cutCorners.find(cornerKey);
    if (existing != plan.cutCorners.end()) {
        return existing->second;
    }
    Corner cut;
    const Corner& ca = plan.corners[std::size_t(a)];
    const Corner& cb = plan.corners[std::size_t(b)];
    for (std::size_t k = 0; k < 3; ++k) {
        cut.pos[k] = ca.pos[k] + (cb.pos[k] - ca.pos[k]) * t;
    }
    cut.pos[axis] = planePos;
    for (const auto& [index, weight] : ca.weights) {
        cut.weights.emplace_back(index, weight * (1. - t));
    }
    for (const auto& [index, weight] : cb.weights) {
        bool found = false;
        for (auto& entry : cut.weights) {
            if (entry.first == index) {
                entry.second += weight * t;
                found = true;
                break;
            }
        }
        if (!found) {
            cut.weights.emplace_back(index, weight * t);
        }
    }
    std::array<GeoOffset, 4> key {};
    bool keyed = false;
    if (ca.original >= 0 && cb.original >= 0) {
        const GeoOffset pa = plan.sourcePoints[std::size_t(ca.original)];
        const GeoOffset pb = plan.sourcePoints[std::size_t(cb.original)];
        if (pa != pb) {
            key = { std::min(pa, pb), std::max(pa, pb), GeoOffset(axis), GeoOffset(planeIndex) };
            keyed = true;
        }
    }
    const auto cached = keyed ? ctx.cutPoints.find(key) : ctx.cutPoints.end();
    if (cached != ctx.cutPoints.end()) {
        cut.newPoint = cached->second;
    } else {
        NewPoint point;
        point.pos = cut.pos;
        for (const auto& [index, weight] : cut.weights) {
            point.points.push_back(plan.sourcePoints[std::size_t(index)]);
            point.weights.push_back(weight);
        }
        cut.newPoint = int(ctx.newPoints.size());
        ctx.newPoints.push_back(std::move(point));
        if (keyed) {
            ctx.cutPoints[key] = cut.newPoint;
        }
    }
    plan.corners.push_back(std::move(cut));
    const int index = int(plan.corners.size()) - 1;
    plan.cutCorners[cornerKey] = index;

    return index;
}

/** Splits a convex piece at one plane; false when the piece does not cross it. */
bool
clipPiece(Context& ctx,
          Plan& plan,
          const Piece& piece,
          std::size_t axis,
          std::int64_t planeIndex,
          double planePos,
          double snap,
          Piece* below,
          Piece* above)
{
    const std::size_t n = piece.size();
    std::vector<double> d(n);
    std::vector<int> side(n);
    bool anyBelow = false;
    bool anyAbove = false;
    for (std::size_t i = 0; i < n; ++i) {
        d[i] = plan.corners[std::size_t(piece[i])].pos[axis] - planePos;
        side[i] = d[i] < -snap ? -1 : (d[i] > snap ? 1 : 0);
        anyBelow = anyBelow || side[i] < 0;
        anyAbove = anyAbove || side[i] > 0;
    }
    if (!anyBelow || !anyAbove) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = (i + 1) % n;
        if (side[i] <= 0) {
            below->push_back(piece[i]);
        }
        if (side[i] >= 0) {
            above->push_back(piece[i]);
        }
        if (side[i] * side[j] < 0) {
            const int cut = addCut(ctx, plan, piece[i], piece[j], d[i] / (d[i] - d[j]), axis, planeIndex, planePos);
            below->push_back(cut);
            above->push_back(cut);
        }
    }

    return true;
}

void
brick(const GeoDivideParams& params,
      Context& ctx,
      Plan& plan,
      std::vector<Piece>& pieces)
{
    const std::size_t originals = plan.sourcePoints.size();
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double size = params.brickSize[axis];
        if (!(size > 0.)) {
            continue;
        }
        const double offset = params.brickOffset[axis];
        double lo = plan.corners[0].pos[axis];
        double hi = lo;
        for (std::size_t i = 0; i < originals; ++i) {
            lo = std::min(lo, plan.corners[i].pos[axis]);
            hi = std::max(hi, plan.corners[i].pos[axis]);
        }
        const double snap = 1e-6 * size;
        const std::int64_t first = std::int64_t(std::floor((lo - offset) / size)) + 1;
        const std::int64_t last = std::int64_t(std::ceil((hi - offset) / size)) - 1;
        for (std::int64_t k = first; k <= last; ++k) {
            const double planePos = offset + double(k) * size;
            if (planePos <= lo + snap || planePos >= hi - snap) {
                continue;
            }
            std::vector<Piece> next;
            for (const Piece& piece : pieces) {
                Piece below;
                Piece above;
                if (clipPiece(ctx, plan, piece, axis, k, planePos, snap, &below, &above)) {
                    next.push_back(std::move(below));
                    next.push_back(std::move(above));
                } else {
                    next.push_back(piece);
                }
            }
            pieces = std::move(next);
        }
    }
}

bool
planPolygon(const GeoDivideParams& params,
            Context& ctx,
            const GeoDetail& detail,
            const std::vector<Vec3>& positions,
            GeoOffset prim,
            Plan* plan)
{
    plan->prim = prim;
    plan->range = detail.primitiveVertices(prim);
    const int n = int(plan->range.count);
    for (int i = 0; i < n; ++i) {
        const GeoOffset point = detail.vertexPoint(plan->range.start + i);
        plan->sourcePoints.push_back(point);
        Corner corner;
        corner.pos = positions[std::size_t(point)];
        corner.weights.emplace_back(i, 1.);
        corner.original = i;
        plan->corners.push_back(std::move(corner));
    }
    Piece whole(static_cast<std::size_t>(n));
    std::iota(whole.begin(), whole.end(), 0);
    std::vector<Piece> pieces { whole };
    const std::size_t maxEdges = std::size_t(std::max(params.maxEdges, 3));
    if (params.convexPolygons) {
        pieces = convexPieces(plan->corners, whole, maxEdges);
    }
    if (params.bricker) {
        std::vector<Piece> convex;
        for (const Piece& piece : pieces) {
            const Frame frame = makeFrame(plan->corners, piece);
            if (isConvex(plan->corners, piece, frame)) {
                convex.push_back(piece);
            } else {
                for (Piece& part : convexPieces(plan->corners, piece, std::numeric_limits<std::size_t>::max())) {
                    convex.push_back(std::move(part));
                }
            }
        }
        pieces = std::move(convex);
        brick(params, ctx, *plan, pieces);
    }
    if (params.triangulate) {
        std::vector<Piece> triangles;
        for (const Piece& piece : pieces) {
            for (Piece& tri : earClip(plan->corners, piece)) {
                triangles.push_back(std::move(tri));
            }
        }
        pieces = std::move(triangles);
    }
    if (pieces.size() == 1 && pieces[0] == whole) {
        return false;
    }
    plan->pieces = std::move(pieces);

    return true;
}

struct VertexOut {
    GeoOffset vertex;
    const Plan* plan;
    int corner;
};

std::vector<std::pair<const GeoAttribute*, GeoAttribute*>>
attributeWriters(GeoDetailBuilder& builder,
                 const GeoDetail& source,
                 GeoAttribClassEnum cls)
{
    std::vector<std::pair<const GeoAttribute*, GeoAttribute*>> pairs;
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& from = source.attribute(cls, i);
        if (cls == eGeoAttribClassPoint && from.name() == GeoDetail::kPositionName) {
            continue;
        }
        if (GeoAttribute* to = builder.attributeForWriting(cls, from.name())) {
            pairs.emplace_back(&from, to);
        }
    }

    return pairs;
}
} // anonymous namespace

bool
GeoDivide::divide(GeoDetailBuilder& builder,
                  const GeoDivideParams& params,
                  std::string* error)
{
    GeoElementMask mask(builder.detail().elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }
    if (!params.convexPolygons && !params.triangulate && !params.bricker) {
        return true;
    }
    const GeoDetail snapshot = builder.detail();
    const std::vector<Vec3> positions = geoPointPositions(snapshot);
    Context ctx;
    std::vector<Plan> plans;
    snapshot.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (snapshot.primitiveType(prim) != eGeoPrimitivePolygon || !mask[std::size_t(prim)] || snapshot.primitiveVertices(prim).count < 3) {
            return;
        }
        Plan plan;
        if (planPolygon(params, ctx, snapshot, positions, prim, &plan)) {
            plans.push_back(std::move(plan));
        }
    });
    if (plans.empty()) {
        return true;
    }

    const GeoOffset firstPoint = ctx.newPoints.empty() ? 0 : builder.appendPoints(GeoIndex(ctx.newPoints.size()));
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> points;
    for (const Plan& plan : plans) {
        for (const Piece& piece : plan.pieces) {
            counts.push_back(std::int32_t(piece.size()));
            for (const int c : piece) {
                const Corner& corner = plan.corners[std::size_t(c)];
                points.push_back(corner.original >= 0 ? plan.sourcePoints[std::size_t(corner.original)]
                                                      : firstPoint + corner.newPoint);
            }
        }
    }
    const GeoOffset firstPrim = builder.appendPrimitives(eGeoPrimitivePolygon, counts, points);

    for (std::size_t i = 0; i < ctx.newPoints.size(); ++i) {
        const Vec3& p = ctx.newPoints[i].pos;
        builder.setPointPosition(firstPoint + GeoOffset(i), p[0], p[1], p[2]);
    }
    for (const auto& [from, to] : attributeWriters(builder, snapshot, eGeoAttribClassPoint)) {
        for (std::size_t i = 0; i < ctx.newPoints.size(); ++i) {
            geoBlendElement(*to, std::size_t(firstPoint) + i, *from, ctx.newPoints[i].points, ctx.newPoints[i].weights);
        }
    }
    for (const std::string& name : snapshot.groupNames(eGeoAttribClassPoint)) {
        const GeoElementGroup* from = snapshot.findGroup(eGeoAttribClassPoint, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPoint, name);
        if (!from || !to) {
            continue;
        }
        for (std::size_t i = 0; i < ctx.newPoints.size(); ++i) {
            bool member = true;
            for (const GeoOffset source : ctx.newPoints[i].points) {
                member = member && from->contains(source);
            }
            if (member) {
                to->add(firstPoint + GeoOffset(i));
            }
        }
    }

    std::vector<VertexOut> vertices;
    std::vector<std::pair<GeoOffset, GeoOffset>> primPairs;
    std::vector<GeoOffset> doomed;
    GeoOffset prim = firstPrim;
    for (const Plan& plan : plans) {
        doomed.push_back(plan.prim);
        for (const Piece& piece : plan.pieces) {
            primPairs.emplace_back(prim, plan.prim);
            const GeoOffset start = builder.detail().primitiveVertices(prim).start;
            for (std::size_t k = 0; k < piece.size(); ++k) {
                vertices.push_back({ start + GeoOffset(k), &plan, piece[k] });
            }
            ++prim;
        }
    }

    auto sourcesOf = [](const VertexOut& out, std::vector<GeoOffset>& offsets, std::vector<double>& weights) {
        offsets.clear();
        weights.clear();
        for (const auto& [index, weight] : out.plan->corners[std::size_t(out.corner)].weights) {
            offsets.push_back(out.plan->range.start + index);
            weights.push_back(weight);
        }
    };
    std::vector<GeoOffset> offsets;
    std::vector<double> weights;
    for (const auto& [from, to] : attributeWriters(builder, snapshot, eGeoAttribClassVertex)) {
        for (const VertexOut& out : vertices) {
            sourcesOf(out, offsets, weights);
            geoBlendElement(*to, std::size_t(out.vertex), *from, offsets, weights);
        }
    }
    for (const std::string& name : snapshot.groupNames(eGeoAttribClassVertex)) {
        const GeoElementGroup* from = snapshot.findGroup(eGeoAttribClassVertex, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassVertex, name);
        if (!from || !to) {
            continue;
        }
        for (const VertexOut& out : vertices) {
            sourcesOf(out, offsets, weights);
            std::size_t best = 0;
            for (std::size_t i = 1; i < weights.size(); ++i) {
                if (weights[i] > weights[best]) {
                    best = i;
                }
            }
            if (from->contains(offsets[best])) {
                to->add(out.vertex);
            }
        }
    }
    for (const auto& [from, to] : attributeWriters(builder, snapshot, eGeoAttribClassPrimitive)) {
        for (const auto& [dst, src] : primPairs) {
            geoCopyElement(*to, std::size_t(dst), *from, std::size_t(src));
        }
    }
    for (const std::string& name : snapshot.groupNames(eGeoAttribClassPrimitive)) {
        const GeoElementGroup* from = snapshot.findGroup(eGeoAttribClassPrimitive, name);
        GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPrimitive, name);
        if (!from || !to) {
            continue;
        }
        for (const auto& [dst, src] : primPairs) {
            if (from->contains(src)) {
                to->add(dst);
            }
        }
    }
    builder.deletePrimitives(doomed, false);

    return true;
}

GeoDivide::GeoDivide(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoDivide::~GeoDivide()
{
}

const NodeSpec*
GeoDivide::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoDivide::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoDivideParamGroup);
    group->setHintToolTip(tr("The polygons to divide: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every primitive. Primitives that "
                             "are not polygons pass through.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobBoolPtr convex = AppManager::createKnob<KnobBool>(this, tr("Convex Polygons").toStdString());
    convex->setName(kGeoDivideParamConvexPolygons);
    convex->setHintToolTip(tr("Splits concave polygons, and polygons with more than Max Edges edges, into convex pieces "
                              "with as few pieces as a greedy merge of triangles finds.")
                               .toStdString());
    convex->setDefaultValue(true);
    convex->setAnimationEnabled(false);
    page->addKnob(convex);
    _convexPolygons = convex;

    KnobIntPtr maxEdges = AppManager::createKnob<KnobInt>(this, tr("Max Edges").toStdString());
    maxEdges->setName(kGeoDivideParamMaxEdges);
    maxEdges->setHintToolTip(tr("The most edges a convex piece may have. 3 makes triangles.").toStdString());
    maxEdges->setDefaultValue(100);
    maxEdges->setMinimum(3);
    maxEdges->setDisplayMinimum(3);
    maxEdges->setDisplayMaximum(100);
    maxEdges->setAnimationEnabled(false);
    page->addKnob(maxEdges);
    _maxEdges = maxEdges;

    KnobBoolPtr triangulate = AppManager::createKnob<KnobBool>(this, tr("Triangulate").toStdString());
    triangulate->setName(kGeoDivideParamTriangulate);
    triangulate->setHintToolTip(tr("Cuts every polygon into triangles by ear clipping. Non-planar polygons are cut as seen along "
                                   "their average normal.")
                                    .toStdString());
    triangulate->setDefaultValue(false);
    triangulate->setAnimationEnabled(false);
    page->addKnob(triangulate);
    _triangulate = triangulate;

    KnobBoolPtr bricker = AppManager::createKnob<KnobBool>(this, tr("Bricker").toStdString());
    bricker->setName(kGeoDivideParamBricker);
    bricker->setHintToolTip(tr("Cuts polygons along planes perpendicular to the X, Y and Z axes, spaced Brick Size apart and "
                               "shifted by Brick Offset. Edges the cuts cross get a new point; polygons that share an edge "
                               "share the point. Concave polygons are split into convex pieces first.")
                                .toStdString());
    bricker->setDefaultValue(false);
    bricker->setAnimationEnabled(false);
    page->addKnob(bricker);
    _bricker = bricker;

    KnobDoublePtr size = AppManager::createKnob<KnobDouble>(this, tr("Brick Size").toStdString(), 3);
    size->setName(kGeoDivideParamBrickSize);
    size->setHintToolTip(tr("The spacing of the cutting planes along each axis. 0 on an axis makes no cuts along it.").toStdString());
    for (int i = 0; i < 3; ++i) {
        size->setDefaultValue(1., i);
        size->setMinimum(0., i);
        size->setDisplayMinimum(0., i);
        size->setDisplayMaximum(10., i);
    }
    size->setAnimationEnabled(false);
    page->addKnob(size);
    _brickSize = size;

    KnobDoublePtr offset = AppManager::createKnob<KnobDouble>(this, tr("Brick Offset").toStdString(), 3);
    offset->setName(kGeoDivideParamBrickOffset);
    offset->setHintToolTip(tr("Where the first cutting plane of each axis sits; the others follow at Brick Size steps.").toStdString());
    for (int i = 0; i < 3; ++i) {
        offset->setDefaultValue(0., i);
        offset->setDisplayMinimum(-10., i);
        offset->setDisplayMaximum(10., i);
    }
    offset->setAnimationEnabled(false);
    page->addKnob(offset);
    _brickOffset = offset;

    updateEnabled();
}

void
GeoDivide::updateEnabled()
{
    const KnobBoolPtr convex = _convexPolygons.lock();
    const KnobIntPtr maxEdges = _maxEdges.lock();
    if (convex && maxEdges) {
        maxEdges->setAllDimensionsEnabled(convex->getValue());
    }
    const KnobBoolPtr bricker = _bricker.lock();
    const KnobDoublePtr size = _brickSize.lock();
    const KnobDoublePtr offset = _brickOffset.lock();
    if (bricker && size && offset) {
        size->setAllDimensionsEnabled(bricker->getValue());
        offset->setAllDimensionsEnabled(bricker->getValue());
    }
}

void
GeoDivide::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoDivide::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr convex = _convexPolygons.lock();
    const KnobBoolPtr bricker = _bricker.lock();
    if ((convex && k == convex.get()) || (bricker && k == bricker.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

StatusEnum
GeoDivide::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    GeoDivideParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.convexPolygons = valueAt<bool>(_convexPolygons, p.convexPolygons, args.time, args.view);
    p.maxEdges = valueAt<int>(_maxEdges, p.maxEdges, args.time, args.view);
    p.triangulate = valueAt<bool>(_triangulate, p.triangulate, args.time, args.view);
    p.bricker = valueAt<bool>(_bricker, p.bricker, args.time, args.view);
    if (const KnobDoublePtr size = _brickSize.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.brickSize[std::size_t(i)] = size->getValueAtTime(args.time, i, args.view);
        }
    }
    if (const KnobDoublePtr offset = _brickOffset.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.brickOffset[std::size_t(i)] = offset->getValueAtTime(args.time, i, args.view);
        }
    }

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return divide(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
