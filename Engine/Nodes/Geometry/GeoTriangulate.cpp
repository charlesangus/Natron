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

#include "GeoTriangulate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include <CDT.h>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"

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
typedef std::array<double, 2> Vec2;
typedef std::pair<GeoOffset, GeoOffset> OffsetPair;

constexpr GeoOffset kNoVertex = -1;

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

Vec3
normalized(const Vec3& v)
{
    const double len = std::sqrt(dot(v, v));
    if (!(len > 0.)) {
        return { 0., 0., 0. };
    }

    return { v[0] / len, v[1] / len, v[2] / len };
}

bool
isSelected(const GeoElementMask& mask,
           GeoOffset offset)
{
    return offset >= 0 && std::size_t(offset) < mask.size() && mask[std::size_t(offset)];
}

// An orthonormal basis of the plane with normal n; u cross v is n, so a loop that turns
// counter-clockwise in (u, v) faces along n.
struct Frame {
    Vec3 origin { 0., 0., 0. };
    Vec3 u { 1., 0., 0. };
    Vec3 v { 0., 1., 0. };

    Frame() = default;

    Frame(const Vec3& o,
          const Vec3& normal)
        : origin(o)
    {
        const double ax = std::abs(normal[0]);
        const double ay = std::abs(normal[1]);
        const double az = std::abs(normal[2]);
        const Vec3 helper = (ax <= ay && ax <= az) ? Vec3 { 1., 0., 0. } : (ay <= az ? Vec3 { 0., 1., 0. } : Vec3 { 0., 0., 1. });
        u = normalized(cross(helper, normal));
        v = cross(normal, u);
    }

    Vec2 project(const Vec3& p) const
    {
        const Vec3 d = sub(p, origin);

        return { dot(d, u), dot(d, v) };
    }
};

// 0 outside, 1 inside, 2 within eps of the boundary.
int
classify(const std::vector<Vec2>& loop,
         const Vec2& q,
         double eps)
{
    bool inside = false;
    const std::size_t n = loop.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Vec2& a = loop[i];
        const Vec2& b = loop[(i + 1) % n];
        const double dx = b[0] - a[0];
        const double dy = b[1] - a[1];
        const double len2 = dx * dx + dy * dy;
        const double t = len2 > 0. ? std::clamp(((q[0] - a[0]) * dx + (q[1] - a[1]) * dy) / len2, 0., 1.) : 0.;
        const double ex = q[0] - a[0] - t * dx;
        const double ey = q[1] - a[1] - t * dy;
        if (ex * ex + ey * ey <= eps * eps) {
            return 2;
        }
        if ((a[1] > q[1]) != (b[1] > q[1])) {
            const double x = a[0] + (q[1] - a[1]) / (b[1] - a[1]) * dx;
            if (q[0] < x) {
                inside = !inside;
            }
        }
    }

    return inside ? 1 : 0;
}

struct Loop {
    std::vector<GeoOffset> points;
    bool closed = true;
};

struct Mesh {
    // The input point behind each triangulation vertex.
    std::vector<GeoOffset> points;
    std::vector<std::array<std::size_t, 3>> triangles;
};

// Constrained Delaunay triangulation of @p pointList and the loops' points in the plane of
// @p frame. Points that land on the same spot in the plane share a vertex.
bool
triangulatePlane(const GeoDetail& detail,
                 const Frame& frame,
                 const std::vector<GeoOffset>& pointList,
                 const std::vector<Loop>& loops,
                 bool constrain,
                 bool removeOutside,
                 Mesh* mesh,
                 std::string* error)
{
    std::vector<CDT::V2d<double>> coords;
    std::map<std::pair<double, double>, std::size_t> seen;
    std::unordered_map<GeoOffset, std::size_t> index;
    const auto vertexOf = [&](GeoOffset point) {
        const auto known = index.find(point);
        if (known != index.end()) {
            return known->second;
        }
        const Vec2 q = frame.project(detail.pointPosition(point));
        const auto [it, inserted] = seen.emplace(std::make_pair(q[0], q[1]), mesh->points.size());
        if (inserted) {
            mesh->points.push_back(point);
            coords.push_back(CDT::V2d<double>(q[0], q[1]));
        }
        index.emplace(point, it->second);

        return it->second;
    };
    for (const GeoOffset p : pointList) {
        vertexOf(p);
    }
    std::vector<std::vector<std::size_t>> loopVertices;
    std::set<std::pair<std::size_t, std::size_t>> edgeSet;
    std::vector<CDT::Edge> edges;
    for (const Loop& loop : loops) {
        std::vector<std::size_t> vertices;
        for (const GeoOffset p : loop.points) {
            const std::size_t v = vertexOf(p);
            if (vertices.empty() || vertices.back() != v) {
                vertices.push_back(v);
            }
        }
        while (vertices.size() > 1 && vertices.front() == vertices.back()) {
            vertices.pop_back();
        }
        if (constrain) {
            const std::size_t segments = loop.closed && vertices.size() > 2 ? vertices.size() : (vertices.empty() ? 0 : vertices.size() - 1);
            for (std::size_t i = 0; i < segments; ++i) {
                const std::size_t a = vertices[i];
                const std::size_t b = vertices[(i + 1) % vertices.size()];
                if (a != b && edgeSet.emplace(std::min(a, b), std::max(a, b)).second) {
                    edges.push_back(CDT::Edge(CDT::VertInd(a), CDT::VertInd(b)));
                }
            }
        }
        if (loop.closed && vertices.size() >= 3) {
            loopVertices.push_back(std::move(vertices));
        }
    }

    CDT::Triangulation<double> cdt(CDT::VertexInsertionOrder::Auto, CDT::IntersectingConstraintEdges::NotAllowed, 0.);
    try {
        cdt.insertVertices(coords);
        if (!edges.empty()) {
            cdt.insertEdges(edges);
        }
        cdt.eraseSuperTriangle();
    } catch (const std::exception& e) {
        if (error) {
            *error = std::string("GeoTriangulate: ") + e.what();
        }

        return false;
    }

    std::vector<std::vector<Vec2>> outlines;
    if (removeOutside) {
        for (const std::vector<std::size_t>& vertices : loopVertices) {
            std::vector<Vec2> outline;
            for (const std::size_t v : vertices) {
                outline.push_back({ coords[v].x, coords[v].y });
            }
            outlines.push_back(std::move(outline));
        }
    }
    for (const CDT::Triangle& t : cdt.triangles) {
        const std::size_t a = t.vertices[0];
        const std::size_t b = t.vertices[1];
        const std::size_t c = t.vertices[2];
        if (!outlines.empty()) {
            const Vec2 centre { (coords[a].x + coords[b].x + coords[c].x) / 3., (coords[a].y + coords[b].y + coords[c].y) / 3. };
            int crossings = 0;
            for (const std::vector<Vec2>& outline : outlines) {
                crossings += classify(outline, centre, 0.) == 1 ? 1 : 0;
            }
            if (crossings % 2 == 0) {
                continue;
            }
        }
        mesh->triangles.push_back({ a, b, c });
    }

    return true;
}

// What is added to the output, and what it replaces.
struct Emission {
    std::vector<GeoOffset> points;
    std::vector<GeoOffset> sourceVertices;
    std::vector<GeoOffset> sourcePrimitives;
    std::vector<GeoOffset> doomed;

    void addTriangle(const Mesh& mesh,
                     const std::array<std::size_t, 3>& triangle,
                     const std::unordered_map<GeoOffset, GeoOffset>& vertexOfPoint,
                     GeoOffset sourcePrimitive)
    {
        for (const std::size_t v : triangle) {
            const GeoOffset point = mesh.points[v];
            const auto it = vertexOfPoint.find(point);
            points.push_back(point);
            sourceVertices.push_back(it == vertexOfPoint.end() ? kNoVertex : it->second);
        }
        sourcePrimitives.push_back(sourcePrimitive);
    }
};

void
copyElements(GeoDetailBuilder& builder,
             const GeoDetail& source,
             GeoAttribClassEnum cls,
             const std::vector<OffsetPair>& pairs)
{
    if (pairs.empty()) {
        return;
    }
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& from = source.attribute(cls, i);
        GeoAttribute* to = builder.attributeForWriting(cls, from.name());
        if (!to) {
            continue;
        }
        for (const OffsetPair& pair : pairs) {
            geoCopyElement(*to, std::size_t(pair.first), from, std::size_t(pair.second));
        }
    }
    for (const std::string& name : source.groupNames(cls)) {
        const GeoElementGroup* from = source.findGroup(cls, name);
        GeoElementGroup* to = builder.groupForWriting(cls, name);
        if (!from || !to) {
            continue;
        }
        for (const OffsetPair& pair : pairs) {
            to->set(pair.first, from->contains(pair.second));
        }
    }
}

void
emit(GeoDetailBuilder& builder,
     Emission& emission,
     bool keepInput)
{
    const std::size_t triangleCount = emission.sourcePrimitives.size();
    if (triangleCount == 0) {
        return;
    }
    const GeoDetail snapshot = builder.detail();
    const std::vector<std::int32_t> counts(triangleCount, 3);
    const GeoOffset first = builder.appendPrimitives(eGeoPrimitivePolygon, counts, emission.points);

    std::vector<OffsetPair> vertexPairs;
    std::vector<OffsetPair> primitivePairs;
    for (std::size_t t = 0; t < triangleCount; ++t) {
        const GeoOffset prim = first + GeoOffset(t);
        const GeoVertexRange range = builder.detail().primitiveVertices(prim);
        for (std::size_t k = 0; k < 3; ++k) {
            const GeoOffset source = emission.sourceVertices[t * 3 + k];
            if (source != kNoVertex) {
                vertexPairs.emplace_back(range.start + GeoOffset(k), source);
            }
        }
        if (emission.sourcePrimitives[t] != kNoVertex) {
            primitivePairs.emplace_back(prim, emission.sourcePrimitives[t]);
        }
    }
    copyElements(builder, snapshot, eGeoAttribClassVertex, vertexPairs);
    copyElements(builder, snapshot, eGeoAttribClassPrimitive, primitivePairs);

    if (!keepInput && !emission.doomed.empty()) {
        std::sort(emission.doomed.begin(), emission.doomed.end());
        emission.doomed.erase(std::unique(emission.doomed.begin(), emission.doomed.end()), emission.doomed.end());
        builder.deletePrimitives(emission.doomed, false);
    }
}

struct Poly {
    GeoOffset prim = 0;
    std::vector<GeoOffset> points;
    std::vector<GeoOffset> vertices;
    std::vector<Vec3> positions;
    Vec3 normal { 0., 0., 0. };
    double area = 0.;
    Frame frame;
    std::vector<Vec2> outline;
    Vec3 lo { 0., 0., 0. };
    Vec3 hi { 0., 0., 0. };
    double diagonal = 0.;
};

bool
makePoly(const GeoDetail& detail,
         GeoOffset prim,
         Poly* poly)
{
    if (detail.primitiveType(prim) != eGeoPrimitivePolygon) {
        return false;
    }
    const GeoVertexRange range = detail.primitiveVertices(prim);
    poly->prim = prim;
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        const GeoOffset p = detail.vertexPoint(v);
        if (poly->points.empty() || poly->points.back() != p) {
            poly->points.push_back(p);
            poly->vertices.push_back(v);
        }
    }
    while (poly->points.size() > 1 && poly->points.front() == poly->points.back()) {
        poly->points.pop_back();
        poly->vertices.pop_back();
    }
    if (poly->points.size() < 3) {
        return false;
    }
    const std::array<double, 3> areaNormal = GeoNormals::polygonAreaNormal(detail, prim);
    const double length = std::sqrt(dot(areaNormal, areaNormal));
    if (!(length > 0.)) {
        return false;
    }
    poly->area = 0.5 * length;
    poly->normal = normalized(areaNormal);
    for (const GeoOffset p : poly->points) {
        poly->positions.push_back(detail.pointPosition(p));
    }
    poly->frame = Frame(poly->positions.front(), poly->normal);
    poly->lo = poly->hi = poly->positions.front();
    for (const Vec3& position : poly->positions) {
        poly->outline.push_back(poly->frame.project(position));
        for (std::size_t k = 0; k < 3; ++k) {
            poly->lo[k] = std::min(poly->lo[k], position[k]);
            poly->hi[k] = std::max(poly->hi[k], position[k]);
        }
    }
    poly->diagonal = std::sqrt(dot(sub(poly->hi, poly->lo), sub(poly->hi, poly->lo)));

    return true;
}

// Whether every point of @p inner lies inside @p outer or on its outline, in the plane of @p outer.
bool
encloses(const Poly& outer,
         const Poly& inner)
{
    if (!(inner.area < outer.area)) {
        return false;
    }
    const double boxTolerance = 1e-6 * outer.diagonal;
    const double planeTolerance = 1e-5 * outer.diagonal;
    for (std::size_t k = 0; k < 3; ++k) {
        if (inner.lo[k] < outer.lo[k] - boxTolerance || inner.hi[k] > outer.hi[k] + boxTolerance) {
            return false;
        }
    }
    for (const Vec3& position : inner.positions) {
        if (std::abs(dot(sub(position, outer.frame.origin), outer.normal)) > planeTolerance) {
            return false;
        }
    }
    for (const Vec3& position : inner.positions) {
        if (classify(outer.outline, outer.frame.project(position), boxTolerance) == 0) {
            return false;
        }
    }

    return true;
}

bool
triangulatePolygons(GeoDetailBuilder& builder,
                    const GeoTriangulateParams& params,
                    Emission* emission,
                    std::string* error)
{
    const GeoDetail& detail = builder.detail();
    GeoElementMask selected;
    if (!geoSelectElements(detail, eGeoAttribClassPrimitive, params.group, &selected, error)) {
        return false;
    }
    const bool explicitHoles = !params.holeGroup.empty();
    GeoElementMask holeMask;
    if (explicitHoles && !geoSelectElements(detail, eGeoAttribClassPrimitive, params.holeGroup, &holeMask, error)) {
        return false;
    }

    std::vector<Poly> polys;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!isSelected(selected, prim) && !isSelected(holeMask, prim)) {
            return;
        }
        Poly poly;
        if (makePoly(detail, prim, &poly)) {
            polys.push_back(std::move(poly));
        }
    });

    // Sweep along x so that only polygons with overlapping extents are compared.
    std::vector<std::size_t> order(polys.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return polys[a].lo[0] < polys[b].lo[0];
    });
    std::vector<double> sortedMin(order.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        sortedMin[i] = polys[order[i]].lo[0];
    }
    std::vector<std::vector<std::size_t>> enclosers(polys.size());
    for (std::size_t b = 0; b < polys.size(); ++b) {
        const Poly& outer = polys[b];
        const double tolerance = 1e-6 * outer.diagonal;
        std::size_t i = std::size_t(std::lower_bound(sortedMin.begin(), sortedMin.end(), outer.lo[0] - tolerance) - sortedMin.begin());
        for (; i < order.size() && sortedMin[i] <= outer.hi[0] + tolerance; ++i) {
            const std::size_t a = order[i];
            if (a != b && encloses(outer, polys[a])) {
                enclosers[a].push_back(b);
            }
        }
    }

    std::vector<char> isHole(polys.size(), 0);
    std::vector<char> isOuter(polys.size(), 0);
    std::vector<std::ptrdiff_t> parent(polys.size(), -1);
    for (std::size_t i = 0; i < polys.size(); ++i) {
        if (explicitHoles) {
            if (isSelected(holeMask, polys[i].prim)) {
                isHole[i] = 1;
                for (const std::size_t e : enclosers[i]) {
                    const bool candidate = isSelected(selected, polys[e].prim) && !isSelected(holeMask, polys[e].prim);
                    if (candidate && (parent[i] < 0 || polys[e].area < polys[std::size_t(parent[i])].area)) {
                        parent[i] = std::ptrdiff_t(e);
                    }
                }
            } else {
                isOuter[i] = 1;
            }
        } else if (enclosers[i].size() % 2 == 1) {
            isHole[i] = 1;
            for (const std::size_t e : enclosers[i]) {
                if (parent[i] < 0 || enclosers[e].size() > enclosers[std::size_t(parent[i])].size()) {
                    parent[i] = std::ptrdiff_t(e);
                }
            }
        } else {
            isOuter[i] = 1;
        }
    }
    std::vector<std::vector<std::size_t>> holesOf(polys.size());
    for (std::size_t i = 0; i < polys.size(); ++i) {
        if (isHole[i] && parent[i] >= 0) {
            holesOf[std::size_t(parent[i])].push_back(i);
        }
    }

    for (std::size_t i = 0; i < polys.size(); ++i) {
        if (!isOuter[i] || !isSelected(selected, polys[i].prim)) {
            continue;
        }
        const Poly& outer = polys[i];
        std::vector<Loop> loops;
        std::vector<GeoOffset> pointList;
        std::unordered_map<GeoOffset, GeoOffset> vertexOfPoint;
        const auto take = [&](const Poly& poly) {
            loops.push_back({ poly.points, true });
            for (std::size_t k = 0; k < poly.points.size(); ++k) {
                pointList.push_back(poly.points[k]);
                vertexOfPoint.emplace(poly.points[k], poly.vertices[k]);
            }
        };
        take(outer);
        for (const std::size_t h : holesOf[i]) {
            take(polys[h]);
        }
        Mesh mesh;
        if (!triangulatePlane(detail, outer.frame, pointList, loops, params.constrainEdges, params.removeOutside, &mesh, error)) {
            return false;
        }
        for (const auto& triangle : mesh.triangles) {
            emission->addTriangle(mesh, triangle, vertexOfPoint, outer.prim);
        }
        if (!mesh.triangles.empty()) {
            emission->doomed.push_back(outer.prim);
            for (const std::size_t h : holesOf[i]) {
                emission->doomed.push_back(polys[h].prim);
            }
        }
    }

    return true;
}

// The eigenvector of the smallest eigenvalue of a symmetric matrix, by Jacobi rotations.
Vec3
smallestEigenvector(double a[3][3])
{
    double v[3][3] = { { 1., 0., 0. }, { 0., 1., 0. }, { 0., 0., 1. } };
    const int pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
    for (int sweep = 0; sweep < 64; ++sweep) {
        const double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        const double diagonal = a[0][0] * a[0][0] + a[1][1] * a[1][1] + a[2][2] * a[2][2];
        if (off <= 1e-30 * diagonal || off == 0.) {
            break;
        }
        for (const auto& pq : pairs) {
            const int p = pq[0];
            const int q = pq[1];
            if (a[p][q] == 0.) {
                continue;
            }
            const double theta = (a[q][q] - a[p][p]) / (2. * a[p][q]);
            const double t = (theta >= 0. ? 1. : -1.) / (std::abs(theta) + std::sqrt(theta * theta + 1.));
            const double c = 1. / std::sqrt(t * t + 1.);
            const double s = t * c;
            for (int k = 0; k < 3; ++k) {
                const double kp = a[k][p];
                const double kq = a[k][q];
                a[k][p] = c * kp - s * kq;
                a[k][q] = s * kp + c * kq;
            }
            for (int k = 0; k < 3; ++k) {
                const double pk = a[p][k];
                const double qk = a[q][k];
                a[p][k] = c * pk - s * qk;
                a[q][k] = s * pk + c * qk;
            }
            for (int k = 0; k < 3; ++k) {
                const double kp = v[k][p];
                const double kq = v[k][q];
                v[k][p] = c * kp - s * kq;
                v[k][q] = s * kp + c * kq;
            }
        }
    }
    int smallest = 0;
    for (int k = 1; k < 3; ++k) {
        if (a[k][k] < a[smallest][smallest]) {
            smallest = k;
        }
    }

    return { v[0][smallest], v[1][smallest], v[2][smallest] };
}

bool
triangulatePointSet(GeoDetailBuilder& builder,
                    const GeoTriangulateParams& params,
                    Emission* emission,
                    std::string* error)
{
    const GeoDetail& detail = builder.detail();
    GeoElementMask selected;
    if (!geoSelectElements(detail, eGeoAttribClassPoint, params.group, &selected, error)) {
        return false;
    }
    std::vector<GeoOffset> pointList;
    for (const std::size_t p : geoLiveOffsets(detail.pointMap())) {
        if (isSelected(selected, GeoOffset(p))) {
            pointList.push_back(GeoOffset(p));
        }
    }
    if (pointList.size() < 3) {
        return true;
    }

    std::vector<Loop> loops;
    std::vector<GeoOffset> loopPrimitives;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        Loop loop;
        loop.closed = type == eGeoPrimitivePolygon;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            const GeoOffset p = detail.vertexPoint(v);
            if (!isSelected(selected, p)) {
                return;
            }
            loop.points.push_back(p);
        }
        if (loop.points.size() >= (loop.closed ? 3u : 2u)) {
            loops.push_back(std::move(loop));
            loopPrimitives.push_back(prim);
        }
    });

    Vec3 centre { 0., 0., 0. };
    std::vector<Vec3> positions;
    for (const GeoOffset p : pointList) {
        positions.push_back(detail.pointPosition(p));
        for (std::size_t k = 0; k < 3; ++k) {
            centre[k] += positions.back()[k];
        }
    }
    for (double& c : centre) {
        c /= double(positions.size());
    }
    Vec3 normal { 0., 0., 1. };
    switch (params.plane) {
    case eGeoTriangulatePlaneXY:
        normal = { 0., 0., 1. };
        break;
    case eGeoTriangulatePlaneYZ:
        normal = { 1., 0., 0. };
        break;
    case eGeoTriangulatePlaneZX:
        normal = { 0., 1., 0. };
        break;
    case eGeoTriangulatePlaneBestFit: {
        double covariance[3][3] = { { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } };
        for (const Vec3& position : positions) {
            const Vec3 d = sub(position, centre);
            for (std::size_t r = 0; r < 3; ++r) {
                for (std::size_t c = 0; c < 3; ++c) {
                    covariance[r][c] += d[r] * d[c];
                }
            }
        }
        normal = normalized(smallestEigenvector(covariance));
        if (!(dot(normal, normal) > 0.)) {
            normal = { 0., 0., 1. };
        }
        double sign = 0.;
        for (std::size_t i = 0; i < loops.size() && sign == 0.; ++i) {
            if (!loops[i].closed) {
                continue;
            }
            Vec3 sum { 0., 0., 0. };
            for (std::size_t k = 0; k < loops[i].points.size(); ++k) {
                const Vec3 a = detail.pointPosition(loops[i].points[k]);
                const Vec3 b = detail.pointPosition(loops[i].points[(k + 1) % loops[i].points.size()]);
                const Vec3 c = cross(a, b);
                for (std::size_t m = 0; m < 3; ++m) {
                    sum[m] += c[m];
                }
            }
            sign = dot(sum, normal);
        }
        if (sign == 0.) {
            std::size_t major = 0;
            for (std::size_t k = 1; k < 3; ++k) {
                if (std::abs(normal[k]) > std::abs(normal[major])) {
                    major = k;
                }
            }
            sign = normal[major];
        }
        if (sign < 0.) {
            for (double& c : normal) {
                c = -c;
            }
        }
        break;
    }
    }

    Mesh mesh;
    if (!triangulatePlane(detail, Frame(centre, normal), pointList, loops, params.constrainEdges, params.removeOutside, &mesh, error)) {
        return false;
    }
    const std::shared_ptr<const GeoReverseTopology> reverse = detail.reverseTopology();
    std::unordered_map<GeoOffset, GeoOffset> vertexOfPoint;
    for (const GeoOffset point : mesh.points) {
        const std::span<const GeoOffset> vertices = reverse->pointVertices(point);
        if (!vertices.empty()) {
            vertexOfPoint.emplace(point, vertices.front());
        }
    }
    for (const auto& triangle : mesh.triangles) {
        emission->addTriangle(mesh, triangle, vertexOfPoint, kNoVertex);
    }
    if (!mesh.triangles.empty()) {
        for (std::size_t i = 0; i < loops.size(); ++i) {
            if (loops[i].closed) {
                emission->doomed.push_back(loopPrimitives[i]);
            }
        }
    }

    return true;
}
} // anonymous namespace

bool
GeoTriangulate::triangulate(GeoDetailBuilder& builder,
                            const GeoTriangulateParams& params,
                            std::string* error)
{
    Emission emission;
    const bool ok = params.mode == eGeoTriangulateModePointSet ? triangulatePointSet(builder, params, &emission, error)
                                                               : triangulatePolygons(builder, params, &emission, error);
    if (!ok) {
        return false;
    }
    emit(builder, emission, params.keepInput);

    return true;
}

GeoTriangulate::GeoTriangulate(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoTriangulate::~GeoTriangulate()
{
}

const NodeSpec*
GeoTriangulate::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoTriangulate::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoTriangulateParamGroup);
    group->setHintToolTip(tr("What to triangulate: the polygons in Polygons mode, the points in Point Set mode. Element numbers "
                             "and ranges (0-10, 0-20:2), group names or globs, * for everything, @attribute comparisons, and "
                             "the prefixes ! (everything the term does not select) and ^ (remove the term's elements). "
                             "Blank means everything.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode").toStdString());
    mode->setName(kGeoTriangulateParamMode);
    mode->setHintToolTip(tr("What is triangulated.").toStdString());
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("polygons", tr("Polygons").toStdString(),
                                 tr("Fills each polygon with triangles. Polygons nested inside it become holes.").toStdString()));
    modes.push_back(ChoiceOption("pointSet", tr("Point Set").toStdString(),
                                 tr("Connects the selected points into a Delaunay triangulation.").toStdString()));
    mode->populateChoices(modes);
    mode->setDefaultValue((int)eGeoTriangulateModePolygons);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobStringPtr holeGroup = createKnob<KnobString>(tr("Hole Group").toStdString());
    holeGroup->setName(kGeoTriangulateParamHoleGroup);
    holeGroup->setHintToolTip(tr("Polygons mode: the primitives that are holes, written as a primitive group pattern. Each hole "
                                 "belongs to the smallest selected polygon around it. Blank finds holes by nesting: a polygon "
                                 "inside one other selected polygon is a hole, one inside two is filled again, and so on.")
                                  .toStdString());
    holeGroup->setAnimationEnabled(false);
    page->addKnob(holeGroup);
    _holeGroup = holeGroup;

    KnobChoicePtr plane = createKnob<KnobChoice>(tr("Plane").toStdString());
    plane->setName(kGeoTriangulateParamPlane);
    plane->setHintToolTip(tr("Point Set mode: the plane the points are projected onto before they are triangulated.").toStdString());
    std::vector<ChoiceOption> planes;
    planes.push_back(ChoiceOption("bestFit", tr("Best Fit").toStdString(),
                                  tr("The plane that passes closest to the points.").toStdString()));
    planes.push_back(ChoiceOption("xy", tr("XY").toStdString(), tr("The XY plane, seen from +Z.").toStdString()));
    planes.push_back(ChoiceOption("yz", tr("YZ").toStdString(), tr("The YZ plane, seen from +X.").toStdString()));
    planes.push_back(ChoiceOption("zx", tr("ZX").toStdString(), tr("The ZX plane, seen from +Y.").toStdString()));
    plane->populateChoices(planes);
    plane->setDefaultValue((int)eGeoTriangulatePlaneBestFit);
    plane->setAnimationEnabled(false);
    page->addKnob(plane);
    _plane = plane;

    KnobBoolPtr constrain = createKnob<KnobBool>(tr("Constrain Edges").toStdString());
    constrain->setName(kGeoTriangulateParamConstrainEdges);
    constrain->setHintToolTip(tr("Keeps the edges of the polygons (in Point Set mode, of the polygons and polylines whose points "
                                 "are all selected) as edges of the triangulation. Edges that cross are an error.")
                                  .toStdString());
    constrain->setDefaultValue(true);
    constrain->setAnimationEnabled(false);
    page->addKnob(constrain);
    _constrainEdges = constrain;

    KnobBoolPtr outside = createKnob<KnobBool>(tr("Remove Outside").toStdString());
    outside->setName(kGeoTriangulateParamRemoveOutside);
    outside->setHintToolTip(tr("Drops the triangles outside the polygons and inside their holes. Without it the triangles also "
                               "fill the convex hull. In Point Set mode it needs closed polygons around the points.")
                                .toStdString());
    outside->setDefaultValue(true);
    outside->setAnimationEnabled(false);
    page->addKnob(outside);
    _removeOutside = outside;

    KnobBoolPtr keep = createKnob<KnobBool>(tr("Keep Input").toStdString());
    keep->setName(kGeoTriangulateParamKeepInput);
    keep->setHintToolTip(tr("Keeps the polygons that were triangulated next to the triangles instead of replacing them.")
                             .toStdString());
    keep->setDefaultValue(false);
    keep->setAnimationEnabled(false);
    page->addKnob(keep);
    _keepInput = keep;

    updateEnabled();
}

void
GeoTriangulate::updateEnabled()
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobStringPtr holeGroup = _holeGroup.lock();
    const KnobChoicePtr plane = _plane.lock();
    if (mode && holeGroup && plane) {
        const bool pointSet = mode->getValue() == (int)eGeoTriangulateModePointSet;
        holeGroup->setAllDimensionsEnabled(!pointSet);
        plane->setAllDimensionsEnabled(pointSet);
    }
}

void
GeoTriangulate::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoTriangulate::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

StatusEnum
GeoTriangulate::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    GeoTriangulateParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    const int mode = valueAt<int>(_mode, (int)p.mode, args.time, args.view);
    if (mode >= eGeoTriangulateModePolygons && mode <= eGeoTriangulateModePointSet) {
        p.mode = (GeoTriangulateModeEnum)mode;
    }
    p.holeGroup = valueAt<std::string>(_holeGroup, p.holeGroup, args.time, args.view);
    const int plane = valueAt<int>(_plane, (int)p.plane, args.time, args.view);
    if (plane >= eGeoTriangulatePlaneBestFit && plane <= eGeoTriangulatePlaneZX) {
        p.plane = (GeoTriangulatePlaneEnum)plane;
    }
    p.constrainEdges = valueAt<bool>(_constrainEdges, p.constrainEdges, args.time, args.view);
    p.removeOutside = valueAt<bool>(_removeOutside, p.removeOutside, args.time, args.view);
    p.keepInput = valueAt<bool>(_keepInput, p.keepInput, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return triangulate(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
