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

#include "GeoPolyBevel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Curve.h"
#include "Engine/Geo/GeoHalfEdge.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;
typedef std::vector<std::pair<GeoOffset, double>> Weights;

const double kPi = 3.14159265358979323846;

Vec3
operator+(const Vec3& a,
          const Vec3& b)
{
    return Vec3 { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
operator-(const Vec3& a,
          const Vec3& b)
{
    return Vec3 { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
operator*(double s,
          const Vec3& a)
{
    return Vec3 { s * a[0], s * a[1], s * a[2] };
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
    return Vec3 { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

Vec3
unit(const Vec3& a)
{
    const double l = length(a);

    return l > 0. ? (1. / l) * a : Vec3 { 0., 0., 0. };
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

void
addScaled(Weights* out,
          const Weights& in,
          double scale)
{
    for (const std::pair<GeoOffset, double>& w : in) {
        out->emplace_back(w.first, w.second * scale);
    }
}

// Coons blends and concave miters give negative weights; blending attributes with them would
// extrapolate, so they are dropped rather than passed on.
Weights
normalized(Weights in)
{
    std::sort(in.begin(), in.end());
    Weights merged;
    for (const std::pair<GeoOffset, double>& w : in) {
        if (!merged.empty() && merged.back().first == w.first) {
            merged.back().second += w.second;
        } else {
            merged.push_back(w);
        }
    }
    double sum = 0.;
    std::size_t best = 0;
    for (std::size_t i = 0; i < merged.size(); ++i) {
        if (merged[i].second > merged[best].second) {
            best = i;
        }
        merged[i].second = std::max(0., merged[i].second);
        sum += merged[i].second;
    }
    if (merged.empty()) {
        return merged;
    }
    if (!(sum > 0.)) {
        return Weights { std::make_pair(merged[best].first, 1.) };
    }
    Weights out;
    for (const std::pair<GeoOffset, double>& w : merged) {
        if (w.second > 0.) {
            out.emplace_back(w.first, w.second / sum);
        }
    }

    return out;
}

GeoOffset
largest(const Weights& w)
{
    GeoOffset best = -1;
    double bestWeight = -1.;
    for (const std::pair<GeoOffset, double>& e : w) {
        if (e.second > bestWeight) {
            bestWeight = e.second;
            best = e.first;
        }
    }

    return best;
}

// A point of the result: positive ids are new points, negative ids are original point offsets.
struct Ref {
    std::int64_t id = 0;
    Weights vertexWeights;
};

std::int64_t
originalId(GeoOffset point)
{
    return -point - 1;
}

struct Sample {
    Vec3 position {};
    Weights pointWeights;
    // The bevelled point whose fan made this sample.
    GeoOffset owner = -1;
};

// A cut point at a bevelled point, at v + d * delta for the offset d.
struct BoundaryPoint {
    Vec3 delta {};
    // Per unit of offset, the weight moved from the bevelled point to each other point.
    std::vector<std::pair<GeoOffset, double>> terms;
};

enum OutputGroupEnum {
    eOutputGroupNone = 0,
    eOutputGroupEdge,
    eOutputGroupPoint,
    eOutputGroupCorner,
};

struct OutputPolygon {
    std::vector<Ref> corners;
    GeoOffset source = -1;
    OutputGroupEnum group = eOutputGroupNone;
};

// The polygons around a bevelled point v, in the order the half-edges turn: face[j] lies
// between edge j and edge j + 1, and an open fan has one more edge than faces.
struct Fan {
    GeoOffset v = -1;
    bool closed = true;
    int faceCount = 0;
    int edgeCount = 0;
    std::vector<GeoHalfEdge::Id> halfEdges;
    std::vector<GeoOffset> faces;
    std::vector<GeoOffset> far;
    std::vector<double> lengths;
    std::vector<Vec3> directions;
    std::vector<char> bevelled;
    std::vector<int> bevelledEdges;
    std::vector<BoundaryPoint> points;
    std::vector<std::vector<int>> chains;
    std::vector<int> left;
    std::vector<int> right;
};

class Beveller {
public:
    Beveller(const GeoDetail& source,
             const GeoPolyBevelParams& params)
        : _src(source)
        , _params(params)
        , _he(source.halfEdges())
    {
    }

    bool run(GeoDetailBuilder& builder,
             std::string* errorMessage,
             std::string* infoMessage);

private:
    bool select(std::vector<char>* processed,
                std::string* errorMessage);
    bool buildFan(GeoOffset v,
                  Fan* fan,
                  std::string* errorMessage) const;
    void cornerFrame(const Fan& fan,
                     int x,
                     Vec3* a,
                     Vec3* b,
                     double* sine) const;
    int addPoint(Fan* fan,
                 const Vec3& delta,
                 std::vector<std::pair<GeoOffset, double>> terms) const;
    int slideAlongNext(Fan* fan,
                       int x) const;
    int slidePastPrevious(Fan* fan,
                          int x) const;
    int average(Fan* fan,
                int a,
                int b) const;
    void layoutEdgeFan(Fan* fan) const;
    void layoutPointFan(Fan* fan) const;
    double clampedOffset(const std::vector<Fan>& fans) const;

    Vec3 position(GeoOffset point) const
    {
        return _src.pointPosition(point);
    }

    Vec3 faceNormal(GeoOffset primitive) const;
    Weights inFace(const Weights& pointWeights,
                   GeoOffset face,
                   GeoOffset fallbackVertex) const;
    int addSample(const Vec3& p,
                  Weights pointWeights);
    Ref blend(std::span<const std::pair<double, const Ref*>> parts);
    Ref lerp(const Ref& a,
             const Ref& b,
             double t);
    Vec3 profilePosition(const Fan& fan,
                         int j,
                         const Vec3& a,
                         const Vec3& b,
                         double t) const;
    std::vector<Ref> profile(const Fan& fan,
                             int j,
                             const Ref& from,
                             const Ref& to);
    void fill(const Fan& fan,
              const std::vector<std::vector<Ref>>& sides,
              const std::vector<Ref>& ring,
              bool patchable);
    void patch(const std::vector<std::vector<Ref>>& sides,
               GeoOffset source);
    void emit(const Fan& fan,
              double d,
              std::vector<std::vector<Ref>>* chainRefs);
    void write(GeoDetailBuilder& builder,
               const std::vector<char>& rebuilt,
               const std::vector<char>& processed) const;

    const GeoDetail& _src;
    const GeoPolyBevelParams& _params;
    std::shared_ptr<const GeoHalfEdge> _he;
    mutable std::vector<Vec3> _normals;
    mutable std::vector<char> _normalDone;
    std::vector<char> _edgeBevelled;
    bool _edgeMode = true;
    std::vector<Sample> _samples;
    GeoOffset _owner = -1;
    std::vector<OutputPolygon> _output;
    // Per half-edge leaving a bevelled point along a bevelled edge: its profile at that point.
    std::vector<std::vector<Ref>> _profiles;
    std::vector<std::pair<int, int>> _chainOf;
};

Vec3
Beveller::faceNormal(GeoOffset primitive) const
{
    const std::size_t i = static_cast<std::size_t>(primitive);
    if (i >= _normals.size()) {
        const std::size_t size = static_cast<std::size_t>(_src.elementOffsetSize(eGeoAttribClassPrimitive));
        _normals.resize(size);
        _normalDone.resize(size, 0);
    }
    if (!_normalDone[i]) {
        const GeoVertexRange range = _src.primitiveVertices(primitive);
        Vec3 n { 0., 0., 0. };
        for (GeoOffset c = 0; c < range.count; ++c) {
            const Vec3 p = position(_src.vertexPoint(range.start + c));
            const Vec3 q = position(_src.vertexPoint(range.start + (c + 1) % range.count));
            n[0] += (p[1] - q[1]) * (p[2] + q[2]);
            n[1] += (p[2] - q[2]) * (p[0] + q[0]);
            n[2] += (p[0] - q[0]) * (p[1] + q[1]);
        }
        _normals[i] = unit(n);
        _normalDone[i] = 1;
    }

    return _normals[i];
}

Weights
Beveller::inFace(const Weights& pointWeights,
                 GeoOffset face,
                 GeoOffset fallbackVertex) const
{
    const GeoVertexRange range = _src.primitiveVertices(face);
    Weights out;
    for (const std::pair<GeoOffset, double>& w : pointWeights) {
        GeoOffset vertex = fallbackVertex;
        for (GeoOffset c = 0; c < range.count; ++c) {
            if (_src.vertexPoint(range.start + c) == w.first) {
                vertex = range.start + c;
                break;
            }
        }
        out.emplace_back(vertex, w.second);
    }

    return normalized(out);
}

bool
Beveller::select(std::vector<char>* processed,
                 std::string* errorMessage)
{
    GeoPolyBevelGroupTypeEnum type = _params.groupType;
    if (type == eGeoPolyBevelGroupTypeGuess) {
        type = eGeoPolyBevelGroupTypeEdges;
        if (!isBlank(_params.group)) {
            const GeoGroupTypeEnum allowed[] = { eGeoGroupTypeEdges, eGeoGroupTypePoints };
            GeoGroupTypeEnum guessed = eGeoGroupTypeEdges;
            if (!geoGuessGroupType(_src, _params.group, allowed, eGeoGroupTypeEdges, &guessed, errorMessage)) {
                return false;
            }
            type = guessed == eGeoGroupTypePoints ? eGeoPolyBevelGroupTypePoints : eGeoPolyBevelGroupTypeEdges;
        }
    }
    _edgeMode = type == eGeoPolyBevelGroupTypeEdges;
    const GeoHalfEdge& he = *_he;
    processed->assign(static_cast<std::size_t>(_src.elementOffsetSize(eGeoAttribClassPoint)), 0);

    if (_edgeMode) {
        std::set<GeoEdge> edges;
        if (!geoSelectEdges(_src, _params.group, &edges, errorMessage)) {
            return false;
        }
        _edgeBevelled.assign(he.edgeCount(), 0);
        const double flatCos = std::cos(_params.flatAngle * kPi / 180.);
        for (std::size_t i = 0; i < he.halfEdgeCount(); ++i) {
            const GeoHalfEdge::HalfEdge& h = he.halfEdge(static_cast<GeoHalfEdge::Id>(i));
            if (h.edge < 0 || !edges.count(GeoEdge(h.source, h.target))) {
                continue;
            }
            if (h.isNonManifold()) {
                if (errorMessage) {
                    *errorMessage = "The edge between points " + std::to_string(_src.pointMap().indexFromOffset(h.source)) + " and "
                        + std::to_string(_src.pointMap().indexFromOffset(h.target))
                        + " is shared by more than two polygons or used twice in the same direction, so it cannot be bevelled. "
                          "Clean up the geometry first, for example with GeoClean.";
                }

                return false;
            }
            if (h.isBoundary() || h.twin == GeoHalfEdge::kNone) {
                continue;
            }
            if (_params.ignoreFlatEdges) {
                const double c = dot(faceNormal(h.primitive), faceNormal(he.halfEdge(h.twin).primitive));
                if (c >= flatCos) {
                    continue;
                }
            }
            _edgeBevelled[static_cast<std::size_t>(h.edge)] = 1;
            (*processed)[static_cast<std::size_t>(h.source)] = 1;
            (*processed)[static_cast<std::size_t>(h.target)] = 1;
        }

        return true;
    }

    GeoElementMask mask(processed->size(), 0);
    if (!geoSelectElements(_src, eGeoAttribClassPoint, _params.group, &mask, errorMessage)) {
        return false;
    }
    mask.resize(processed->size(), 0);
    for (std::size_t p = 0; p < mask.size(); ++p) {
        if (!mask[p] || he.outgoing(static_cast<GeoOffset>(p)).empty()) {
            continue;
        }
        bool shared = false;
        if (_params.ignoreSharedPoints) {
            for (const GeoHalfEdge::Id h : he.outgoing(static_cast<GeoOffset>(p))) {
                const GeoHalfEdge::HalfEdge& e = he.halfEdge(h);
                const GeoOffset previous = he.halfEdge(e.prev).source;
                if (mask[static_cast<std::size_t>(e.target)] || mask[static_cast<std::size_t>(previous)]) {
                    shared = true;
                }
            }
        }
        (*processed)[p] = shared ? 0 : 1;
    }

    return true;
} // Beveller::select

bool
Beveller::buildFan(GeoOffset v,
                   Fan* fan,
                   std::string* errorMessage) const
{
    const GeoHalfEdge& he = *_he;
    const std::span<const GeoHalfEdge::Id> out = he.outgoing(v);
    auto fail = [this, v, errorMessage](const char* problem) {
        if (errorMessage) {
            *errorMessage = "Point " + std::to_string(_src.pointMap().indexFromOffset(v)) + " cannot be bevelled: " + problem
                + ". The geometry is non-manifold there; clean it up first, for example with GeoClean.";
        }

        return false;
    };
    GeoHalfEdge::Id start = GeoHalfEdge::kNone;
    for (const GeoHalfEdge::Id h : out) {
        const GeoHalfEdge::HalfEdge& e = he.halfEdge(h);
        if (e.isNonManifold() || he.halfEdge(e.prev).isNonManifold()) {
            return fail("it touches an edge shared by more than two polygons or used twice in the same direction");
        }
        if (e.twin == GeoHalfEdge::kNone && start == GeoHalfEdge::kNone) {
            start = h;
        }
    }
    fan->v = v;
    fan->closed = start == GeoHalfEdge::kNone;
    if (fan->closed) {
        start = out.front();
    }
    GeoHalfEdge::Id h = start;
    while (true) {
        fan->halfEdges.push_back(h);
        if (fan->halfEdges.size() > out.size()) {
            break;
        }
        const GeoHalfEdge::Id next = he.halfEdge(he.halfEdge(h).prev).twin;
        if (next == GeoHalfEdge::kNone || next == start) {
            break;
        }
        h = next;
    }
    if (fan->halfEdges.size() != out.size()) {
        return fail("polygons around it meet only at the point");
    }

    const int k = static_cast<int>(fan->halfEdges.size());
    fan->faceCount = k;
    fan->edgeCount = fan->closed ? k : k + 1;
    const Vec3 pv = position(v);
    for (int j = 0; j < fan->edgeCount; ++j) {
        GeoOffset farPoint;
        bool bevel = false;
        if (j < k) {
            const GeoHalfEdge::HalfEdge& e = he.halfEdge(fan->halfEdges[static_cast<std::size_t>(j)]);
            farPoint = e.target;
            bevel = _edgeMode && e.edge >= 0 && _edgeBevelled[static_cast<std::size_t>(e.edge)];
        } else {
            farPoint = he.halfEdge(he.halfEdge(fan->halfEdges.back()).prev).source;
        }
        const Vec3 d = position(farPoint) - pv;
        fan->far.push_back(farPoint);
        fan->lengths.push_back(length(d));
        fan->directions.push_back(unit(d));
        fan->bevelled.push_back(bevel ? 1 : 0);
        if (bevel) {
            fan->bevelledEdges.push_back(j);
        }
    }
    for (int j = 0; j < k; ++j) {
        fan->faces.push_back(he.halfEdge(fan->halfEdges[static_cast<std::size_t>(j)]).primitive);
    }
    fan->chains.assign(static_cast<std::size_t>(k), std::vector<int>());
    fan->left.assign(static_cast<std::size_t>(fan->edgeCount), -1);
    fan->right.assign(static_cast<std::size_t>(fan->edgeCount), -1);

    return true;
} // Beveller::buildFan

void
Beveller::cornerFrame(const Fan& fan,
                      int x,
                      Vec3* a,
                      Vec3* b,
                      double* sine) const
{
    *a = fan.directions[static_cast<std::size_t>(x)];
    *b = fan.directions[static_cast<std::size_t>((x + 1) % fan.edgeCount)];
    *sine = dot(*b, cross(faceNormal(fan.faces[static_cast<std::size_t>(x)]), *a));
}

int
Beveller::addPoint(Fan* fan,
                   const Vec3& delta,
                   std::vector<std::pair<GeoOffset, double>> terms) const
{
    BoundaryPoint p;
    p.delta = delta;
    p.terms = std::move(terms);
    fan->points.push_back(std::move(p));

    return static_cast<int>(fan->points.size()) - 1;
}

// Where the cut parallel to bevelled edge x crosses edge x + 1 in face x. Nearly parallel
// edges would send it off to infinity; it then slides as far along the edge as the offset.
int
Beveller::slideAlongNext(Fan* fan,
                         int x) const
{
    Vec3 a, b;
    double s;
    cornerFrame(*fan, x, &a, &b, &s);
    const int e = (x + 1) % fan->edgeCount;
    const double t = s > 0.01 ? 1. / s : 1.;
    const double l = fan->lengths[static_cast<std::size_t>(e)];
    std::vector<std::pair<GeoOffset, double>> terms;
    if (l > 0.) {
        terms.emplace_back(fan->far[static_cast<std::size_t>(e)], t / l);
    }

    return addPoint(fan, t * b, std::move(terms));
}

int
Beveller::slidePastPrevious(Fan* fan,
                            int x) const
{
    Vec3 a, b;
    double s;
    cornerFrame(*fan, x, &a, &b, &s);
    const double t = s > 0.01 ? 1. / s : 1.;
    const double l = fan->lengths[static_cast<std::size_t>(x)];
    std::vector<std::pair<GeoOffset, double>> terms;
    if (l > 0.) {
        terms.emplace_back(fan->far[static_cast<std::size_t>(x)], t / l);
    }

    return addPoint(fan, t * a, std::move(terms));
}

int
Beveller::average(Fan* fan,
                  int a,
                  int b) const
{
    const BoundaryPoint& pa = fan->points[static_cast<std::size_t>(a)];
    const BoundaryPoint& pb = fan->points[static_cast<std::size_t>(b)];
    std::vector<std::pair<GeoOffset, double>> terms;
    for (const std::pair<GeoOffset, double>& t : pa.terms) {
        terms.emplace_back(t.first, 0.5 * t.second);
    }
    for (const std::pair<GeoOffset, double>& t : pb.terms) {
        terms.emplace_back(t.first, 0.5 * t.second);
    }

    return addPoint(fan, 0.5 * (pa.delta + pb.delta), std::move(terms));
}

void
Beveller::layoutEdgeFan(Fan* fan) const
{
    const int m = fan->edgeCount;
    const std::vector<int>& bev = fan->bevelledEdges;
    const int nb = static_cast<int>(bev.size());
    auto chain = [fan](int x) -> std::vector<int>& {
        return fan->chains[static_cast<std::size_t>(x)];
    };

    auto run = [&](int j1, int j2) {
        const int r = j2 - j1;
        const int f1 = j1 % m;
        const int f2 = (j2 - 1) % m;
        if (r == 1) {
            Vec3 a, b;
            double s;
            cornerFrame(*fan, f1, &a, &b, &s);
            int miter;
            if (std::abs(s) > 1e-6) {
                std::vector<std::pair<GeoOffset, double>> terms;
                const double la = fan->lengths[static_cast<std::size_t>(f1)];
                const double lb = fan->lengths[static_cast<std::size_t>((f1 + 1) % m)];
                if (la > 0.) {
                    terms.emplace_back(fan->far[static_cast<std::size_t>(f1)], 1. / (s * la));
                }
                if (lb > 0.) {
                    terms.emplace_back(fan->far[static_cast<std::size_t>((f1 + 1) % m)], 1. / (s * lb));
                }
                miter = addPoint(fan, (1. / s) * (a + b), std::move(terms));
            } else {
                const Vec3 n = faceNormal(fan->faces[static_cast<std::size_t>(f1)]);
                miter = addPoint(fan, unit(cross(n, a) + cross(b, n)), {});
            }
            fan->right[static_cast<std::size_t>(f1)] = miter;
            fan->left[static_cast<std::size_t>(j2 % m)] = miter;
            chain(f1).push_back(miter);

            return;
        }
        if (r == 2) {
            const int shared = average(fan, slideAlongNext(fan, f1), slidePastPrevious(fan, f2));
            fan->right[static_cast<std::size_t>(f1)] = shared;
            fan->left[static_cast<std::size_t>(j2 % m)] = shared;
            chain(f1).push_back(shared);
            chain(f2).push_back(shared);

            return;
        }
        const int s1 = slideAlongNext(fan, f1);
        const int s2 = slidePastPrevious(fan, f2);
        fan->right[static_cast<std::size_t>(f1)] = s1;
        fan->left[static_cast<std::size_t>(j2 % m)] = s2;
        chain(f1).push_back(s1);
        for (int x = j1 + 1; x < j2 - 2; ++x) {
            chain(x % m).push_back(s1);
        }
        chain((j2 - 2) % m).push_back(s2);
        chain((j2 - 2) % m).push_back(s1);
        chain(f2).push_back(s2);
    };

    if (fan->closed) {
        for (int i = 0; i < nb; ++i) {
            const int j1 = bev[static_cast<std::size_t>(i)];
            const int j2 = i + 1 < nb ? bev[static_cast<std::size_t>(i + 1)] : bev.front() + m;
            run(j1, j2);
        }

        return;
    }
    for (int i = 0; i + 1 < nb; ++i) {
        run(bev[static_cast<std::size_t>(i)], bev[static_cast<std::size_t>(i + 1)]);
    }
    const int first = bev.front();
    const int lead = slidePastPrevious(fan, first - 1);
    fan->left[static_cast<std::size_t>(first)] = lead;
    for (int x = 0; x < first; ++x) {
        chain(x).push_back(lead);
    }
    const int last = bev.back();
    const int trail = slideAlongNext(fan, last);
    fan->right[static_cast<std::size_t>(last)] = trail;
    for (int x = last; x < fan->faceCount; ++x) {
        chain(x).push_back(trail);
    }
} // Beveller::layoutEdgeFan

void
Beveller::layoutPointFan(Fan* fan) const
{
    std::vector<int> slides;
    for (int j = 0; j < fan->edgeCount; ++j) {
        const double l = fan->lengths[static_cast<std::size_t>(j)];
        std::vector<std::pair<GeoOffset, double>> terms;
        if (l > 0.) {
            terms.emplace_back(fan->far[static_cast<std::size_t>(j)], 1. / l);
        }
        slides.push_back(addPoint(fan, fan->directions[static_cast<std::size_t>(j)], std::move(terms)));
    }
    for (int x = 0; x < fan->faceCount; ++x) {
        fan->chains[static_cast<std::size_t>(x)].push_back(slides[static_cast<std::size_t>((x + 1) % fan->edgeCount)]);
        fan->chains[static_cast<std::size_t>(x)].push_back(slides[static_cast<std::size_t>(x)]);
    }
}

// The largest offset at which, along every edge of every cut polygon, the cut points from its
// two ends have not passed each other.
double
Beveller::clampedOffset(const std::vector<Fan>& fans) const
{
    const GeoHalfEdge& he = *_he;
    double d = _params.offset;
    std::vector<char> seen(he.halfEdgeCount(), 0);
    auto endDelta = [&](GeoHalfEdge::Id h, bool first) -> Vec3 {
        const std::pair<int, int>& at = _chainOf[static_cast<std::size_t>(h)];
        if (at.first < 0) {
            return Vec3 { 0., 0., 0. };
        }
        const Fan& fan = fans[static_cast<std::size_t>(at.first)];
        const std::vector<int>& chain = fan.chains[static_cast<std::size_t>(at.second)];

        return fan.points[static_cast<std::size_t>(first ? chain.front() : chain.back())].delta;
    };
    auto check = [&](GeoHalfEdge::Id h) {
        if (seen[static_cast<std::size_t>(h)]) {
            return;
        }
        seen[static_cast<std::size_t>(h)] = 1;
        const GeoHalfEdge::HalfEdge& e = he.halfEdge(h);
        const Vec3 along = position(e.target) - position(e.source);
        const double l = length(along);
        const Vec3 u = unit(along);
        const double c = dot(endDelta(h, false), u) - dot(endDelta(e.next, true), u);
        if (c > 0. && l / c < d) {
            d = l / c;
        }
    };
    for (const Fan& fan : fans) {
        for (const GeoHalfEdge::Id h : fan.halfEdges) {
            check(h);
            check(he.halfEdge(h).prev);
        }
    }

    return d;
}

int
Beveller::addSample(const Vec3& p,
                    Weights pointWeights)
{
    Sample s;
    s.position = p;
    s.pointWeights = normalized(std::move(pointWeights));
    s.owner = _owner;
    _samples.push_back(std::move(s));

    return static_cast<int>(_samples.size()) - 1;
}

Ref
Beveller::blend(std::span<const std::pair<double, const Ref*>> parts)
{
    Vec3 p { 0., 0., 0. };
    Weights pw;
    Weights vw;
    for (const std::pair<double, const Ref*>& part : parts) {
        const Sample& s = _samples[static_cast<std::size_t>(part.second->id)];
        p = p + part.first * s.position;
        addScaled(&pw, s.pointWeights, part.first);
        addScaled(&vw, part.second->vertexWeights, part.first);
    }
    Ref r;
    r.id = addSample(p, std::move(pw));
    r.vertexWeights = normalized(std::move(vw));

    return r;
}

Ref
Beveller::lerp(const Ref& a,
               const Ref& b,
               double t)
{
    const std::pair<double, const Ref*> parts[] = { { 1. - t, &a }, { t, &b } };

    return blend(parts);
}

Vec3
Beveller::profilePosition(const Fan& fan,
                          int j,
                          const Vec3& a,
                          const Vec3& b,
                          double t) const
{
    const Vec3 v = position(fan.v);
    const Vec3 e = fan.directions[static_cast<std::size_t>(j)];
    const Vec3 k = v + dot(0.5 * (a + b) - v, e) * e;
    const Vec3 straight = a + t * (b - a);
    if (_params.profileShape == eGeoPolyBevelProfileShapeRound) {
        const double theta = 0.5 * kPi * t;
        const double c = std::cos(theta);
        const double s = std::sin(theta);
        const Vec3 arc = a + b - k + c * (k - b) + s * (k - a);
        const Vec3 chord = a + (s / (s + c)) * (b - a);

        return chord + _params.convexity * (arc - chord);
    }
    if (_params.profileShape == eGeoPolyBevelProfileShapeCustom) {
        const double height = _params.profileRamp ? _params.profileRamp(t) : 0.5;
        const double f = (2. * height - 1.) * _params.profileScale;
        const Vec3 corner = t <= 0.5 ? a + (2. * t) * (k - a) : k + (2. * t - 1.) * (b - k);

        return straight + f * (corner - straight);
    }

    return straight;
}

std::vector<Ref>
Beveller::profile(const Fan& fan,
                  int j,
                  const Ref& from,
                  const Ref& to)
{
    const int n = _params.divisions;
    const Vec3 a = _samples[static_cast<std::size_t>(from.id)].position;
    const Vec3 b = _samples[static_cast<std::size_t>(to.id)].position;
    std::vector<Ref> out;
    out.push_back(from);
    for (int i = 1; i < n; ++i) {
        const double t = static_cast<double>(i) / n;
        Ref r = lerp(from, to, t);
        _samples[static_cast<std::size_t>(r.id)].position = profilePosition(fan, j, a, b, t);
        out.push_back(std::move(r));
    }
    out.push_back(to);

    return out;
}

void
Beveller::patch(const std::vector<std::vector<Ref>>& sides,
                GeoOffset source)
{
    const int n = _params.divisions;
    const int h = n / 2;
    const bool even = n % 2 == 0;
    const int ns = static_cast<int>(sides.size());
    auto side = [&](int s) -> const std::vector<Ref>& {
        return sides[static_cast<std::size_t>((s % ns + ns) % ns)];
    };
    auto pos = [this](const Ref& r) {
        return _samples[static_cast<std::size_t>(r.id)].position;
    };

    Vec3 centroid { 0., 0., 0. };
    Vec3 bulge { 0., 0., 0. };
    std::vector<std::pair<double, const Ref*>> cornerParts;
    for (int s = 0; s < ns; ++s) {
        const std::vector<Ref>& q = side(s);
        centroid = centroid + pos(q.front());
        const Vec3 mid = even ? pos(q[static_cast<std::size_t>(h)]) : 0.5 * (pos(q[static_cast<std::size_t>(h)]) + pos(q[static_cast<std::size_t>(h + 1)]));
        bulge = bulge + (mid - 0.5 * (pos(q.front()) + pos(q.back())));
        cornerParts.emplace_back(1. / ns, &q.front());
    }
    Ref centre = blend(cornerParts);
    _samples[static_cast<std::size_t>(centre.id)].position = (1. / ns) * (centroid + bulge);

    std::vector<Ref> inner;
    for (int s = 0; s < ns; ++s) {
        if (even) {
            inner.push_back(centre);
        } else {
            inner.push_back(lerp(side(s).front(), centre, 2. * h / n));
        }
    }
    auto spoke = [&](const Ref& from, const Ref& to) {
        std::vector<Ref> out { from };
        for (int b = 1; b < h; ++b) {
            out.push_back(lerp(from, to, static_cast<double>(b) / h));
        }
        out.push_back(to);

        return out;
    };
    std::vector<std::vector<Ref>> spokeA;
    std::vector<std::vector<Ref>> spokeB;
    for (int s = 0; s < ns; ++s) {
        spokeA.push_back(spoke(side(s)[static_cast<std::size_t>(h)], inner[static_cast<std::size_t>(s)]));
        if (even) {
            spokeB.push_back(spokeA.back());
        } else {
            spokeB.push_back(spoke(side(s)[static_cast<std::size_t>(h + 1)], inner[static_cast<std::size_t>((s + 1) % ns)]));
        }
    }

    auto quad = [&](const Ref& p0, const Ref& p1, const Ref& p2, const Ref& p3) {
        OutputPolygon poly;
        poly.corners = { p0, p1, p2, p3 };
        poly.source = source;
        poly.group = eOutputGroupCorner;
        _output.push_back(std::move(poly));
    };
    for (int s = 0; s < ns; ++s) {
        const std::vector<Ref>& q = side(s);
        const std::vector<Ref>& qPrev = side(s - 1);
        const std::vector<Ref>& along = spokeA[static_cast<std::size_t>(s)];
        const std::vector<Ref>& back = spokeB[static_cast<std::size_t>((s - 1 + ns) % ns)];
        std::vector<std::vector<Ref>> g(static_cast<std::size_t>(h + 1), std::vector<Ref>(static_cast<std::size_t>(h + 1)));
        for (int i = 0; i <= h; ++i) {
            g[static_cast<std::size_t>(i)][0] = q[static_cast<std::size_t>(i)];
            g[0][static_cast<std::size_t>(i)] = qPrev[static_cast<std::size_t>(n - i)];
            g[static_cast<std::size_t>(h)][static_cast<std::size_t>(i)] = along[static_cast<std::size_t>(i)];
            g[static_cast<std::size_t>(i)][static_cast<std::size_t>(h)] = back[static_cast<std::size_t>(i)];
        }
        for (int a = 1; a < h; ++a) {
            for (int b = 1; b < h; ++b) {
                const double u = static_cast<double>(a) / h;
                const double w = static_cast<double>(b) / h;
                auto at = [&g](int i, int j) {
                    return &g[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)];
                };
                const std::pair<double, const Ref*> parts[] = {
                    { 1. - w, at(a, 0) },
                    { w, at(a, h) },
                    { 1. - u, at(0, b) },
                    { u, at(h, b) },
                    { -(1. - u) * (1. - w), at(0, 0) },
                    { -u * (1. - w), at(h, 0) },
                    { -(1. - u) * w, at(0, h) },
                    { -u * w, at(h, h) },
                };
                g[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)] = blend(parts);
            }
        }
        for (int a = 0; a < h; ++a) {
            for (int b = 0; b < h; ++b) {
                const std::size_t ia = static_cast<std::size_t>(a);
                const std::size_t ib = static_cast<std::size_t>(b);
                quad(g[ia][ib + 1], g[ia][ib], g[ia + 1][ib], g[ia + 1][ib + 1]);
            }
        }
        if (!even) {
            const std::vector<Ref>& sa = spokeA[static_cast<std::size_t>(s)];
            const std::vector<Ref>& sb = spokeB[static_cast<std::size_t>(s)];
            for (int i = 0; i < h; ++i) {
                const std::size_t ii = static_cast<std::size_t>(i);
                quad(sa[ii], sb[ii], sb[ii + 1], sa[ii + 1]);
            }
        }
    }
    if (!even) {
        OutputPolygon poly;
        poly.corners = inner;
        poly.source = source;
        poly.group = eOutputGroupCorner;
        _output.push_back(std::move(poly));
    }
} // Beveller::patch

void
Beveller::fill(const Fan& fan,
               const std::vector<std::vector<Ref>>& sides,
               const std::vector<Ref>& ring,
               bool patchable)
{
    if (_params.pointFilling == eGeoPolyBevelPointFillingNone) {
        return;
    }
    const GeoOffset source = fan.faces[static_cast<std::size_t>(fan.bevelledEdges.front())];
    if (_params.pointFilling == eGeoPolyBevelPointFillingPatch && patchable && _params.divisions >= 2 && sides.size() >= 3) {
        patch(sides, source);

        return;
    }
    if (ring.size() < 3) {
        return;
    }
    OutputPolygon poly;
    poly.corners = ring;
    poly.source = source;
    poly.group = eOutputGroupCorner;
    _output.push_back(std::move(poly));
}

void
Beveller::emit(const Fan& fan,
               double d,
               std::vector<std::vector<Ref>>* chainRefs)
{
    _owner = fan.v;
    const Vec3 v = position(fan.v);
    const GeoHalfEdge& he = *_he;
    // Only points some polygon uses become samples: averaged slides leave their two parts unused.
    std::vector<int> sampleOf(fan.points.size(), -1);
    auto sampleFor = [&](int point) {
        int& id = sampleOf[static_cast<std::size_t>(point)];
        if (id < 0) {
            const BoundaryPoint& p = fan.points[static_cast<std::size_t>(point)];
            Weights pw;
            double moved = 0.;
            for (const std::pair<GeoOffset, double>& t : p.terms) {
                pw.emplace_back(t.first, t.second * d);
                moved += t.second * d;
            }
            pw.emplace_back(fan.v, 1. - moved);
            id = addSample(v + d * p.delta, std::move(pw));
        }

        return id;
    };
    auto vertexOf = [&](int x) {
        return he.halfEdge(fan.halfEdges[static_cast<std::size_t>(x)]).vertex;
    };
    auto refIn = [&](int point, int x) {
        Ref r;
        r.id = sampleFor(point);
        r.vertexWeights = inFace(_samples[static_cast<std::size_t>(r.id)].pointWeights, fan.faces[static_cast<std::size_t>(x)], vertexOf(x));

        return r;
    };
    chainRefs->assign(static_cast<std::size_t>(fan.faceCount), std::vector<Ref>());
    for (int x = 0; x < fan.faceCount; ++x) {
        for (const int p : fan.chains[static_cast<std::size_t>(x)]) {
            (*chainRefs)[static_cast<std::size_t>(x)].push_back(refIn(p, x));
        }
    }

    const int m = fan.edgeCount;
    if (!_edgeMode) {
        if (_params.pointFilling == eGeoPolyBevelPointFillingNone || m < 3) {
            return;
        }
        OutputPolygon cap;
        for (int j = 0; j < m; ++j) {
            const int x = j < fan.faceCount ? j : j - 1;
            cap.corners.push_back(refIn(fan.chains[static_cast<std::size_t>(x)][j < fan.faceCount ? 1 : 0], x));
        }
        cap.source = fan.faces.front();
        cap.group = eOutputGroupPoint;
        _output.push_back(std::move(cap));

        return;
    }

    const std::vector<int>& bev = fan.bevelledEdges;
    const int nb = static_cast<int>(bev.size());
    auto runLength = [&](int i) {
        const int j1 = bev[static_cast<std::size_t>(i)];
        const int j2 = i + 1 < nb ? bev[static_cast<std::size_t>(i + 1)] : bev.front() + m;

        return j2 - j1;
    };
    // Two bevels through a point with at most one edge between them on either side: both profiles
    // span the same two cut points, so they become one profile shared by both strips.
    const bool sharedPair = fan.closed && nb == 2 && runLength(0) <= 2 && runLength(1) <= 2;
    std::vector<std::vector<Ref>> profiles;
    for (int i = 0; i < (sharedPair ? 1 : nb); ++i) {
        const int j = bev[static_cast<std::size_t>(i)];
        const Ref from = refIn(fan.left[static_cast<std::size_t>(j)], (j - 1 + m) % m);
        const Ref to = refIn(fan.right[static_cast<std::size_t>(j)], j);
        profiles.push_back(profile(fan, j, from, to));
    }

    bool hole = true;
    if (fan.closed && nb == 1) {
        hole = false;
        const int j = bev.front();
        if (runLength(0) >= 3) {
            std::vector<Ref>& chain = (*chainRefs)[static_cast<std::size_t>((j - 2 + m) % m)];
            const std::vector<Ref>& p = profiles.front();
            chain.insert(chain.begin() + 1, p.begin() + 1, p.end() - 1);
        }
    } else if (sharedPair) {
        hole = false;
        const std::vector<Ref>& first = profiles.front();
        const int n = _params.divisions;
        const Vec3 a = _samples[static_cast<std::size_t>(first.back().id)].position;
        const Vec3 b = _samples[static_cast<std::size_t>(first.front().id)].position;
        for (int k = 1; k < n; ++k) {
            Sample& s = _samples[static_cast<std::size_t>(first[static_cast<std::size_t>(k)].id)];
            const Vec3 other = profilePosition(fan, bev[1], a, b, static_cast<double>(n - k) / n);
            s.position = 0.5 * (s.position + other);
        }
        std::vector<Ref> reversed(first.rbegin(), first.rend());
        profiles.push_back(std::move(reversed));
    } else if (!fan.closed && nb < 2) {
        hole = false;
    }
    for (int i = 0; i < nb; ++i) {
        _profiles[static_cast<std::size_t>(fan.halfEdges[static_cast<std::size_t>(bev[static_cast<std::size_t>(i)])])] = profiles[static_cast<std::size_t>(i)];
    }
    if (!hole) {
        return;
    }

    std::vector<Ref> ring;
    bool patchable = fan.closed;
    for (int i = 0; i < nb; ++i) {
        for (const Ref& r : profiles[static_cast<std::size_t>(i)]) {
            if (ring.empty() || ring.back().id != r.id) {
                ring.push_back(r);
            }
        }
        if (fan.closed && runLength(i) >= 3) {
            patchable = false;
        }
    }
    if (ring.size() > 1 && ring.front().id == ring.back().id) {
        ring.pop_back();
    }
    fill(fan, profiles, ring, patchable);
} // Beveller::emit

void
Beveller::write(GeoDetailBuilder& builder,
                const std::vector<char>& rebuilt,
                const std::vector<char>& processed) const
{
    const GeoOffset firstPoint = _samples.empty() ? GeoOffset(-1) : builder.appendPoints(static_cast<GeoIndex>(_samples.size()));
    auto pointOf = [firstPoint](std::int64_t id) {
        return id >= 0 ? firstPoint + static_cast<GeoOffset>(id) : static_cast<GeoOffset>(-id - 1);
    };
    for (std::size_t i = 0; i < _samples.size(); ++i) {
        const Vec3& p = _samples[i].position;
        builder.setPointPosition(firstPoint + static_cast<GeoOffset>(i), p[0], p[1], p[2]);
    }
    std::vector<GeoOffset> offsets;
    std::vector<double> weights;
    auto split = [&offsets, &weights](const Weights& w) {
        offsets.clear();
        weights.clear();
        for (const std::pair<GeoOffset, double>& e : w) {
            offsets.push_back(e.first);
            weights.push_back(e.second);
        }
    };
    if (!_samples.empty()) {
        for (std::size_t a = 0; a < _src.attributeCount(eGeoAttribClassPoint); ++a) {
            const GeoAttribute& from = _src.attribute(eGeoAttribClassPoint, a);
            if (from.name() == GeoDetail::kPositionName) {
                continue;
            }
            GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPoint, from.name());
            if (!to) {
                continue;
            }
            for (std::size_t i = 0; i < _samples.size(); ++i) {
                split(_samples[i].pointWeights);
                geoBlendElement(*to, static_cast<std::size_t>(firstPoint) + i, from, offsets, weights);
            }
        }
        for (const std::string& name : _src.groupNames(eGeoAttribClassPoint)) {
            const GeoElementGroup* from = _src.findGroup(eGeoAttribClassPoint, name);
            GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPoint, name);
            if (!from || !to) {
                continue;
            }
            for (std::size_t i = 0; i < _samples.size(); ++i) {
                const GeoOffset best = largest(_samples[i].pointWeights);
                to->set(firstPoint + static_cast<GeoOffset>(i), best >= 0 && from->contains(best));
            }
        }
    }

    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (const OutputPolygon& poly : _output) {
        counts.push_back(static_cast<std::int32_t>(poly.corners.size()));
        for (const Ref& r : poly.corners) {
            corners.push_back(pointOf(r.id));
        }
    }
    const GeoOffset firstPrimitive = counts.empty() ? GeoOffset(-1) : builder.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    if (firstPrimitive >= 0) {
        std::vector<GeoOffset> newVertices;
        std::vector<const Weights*> newWeights;
        for (std::size_t i = 0; i < _output.size(); ++i) {
            const GeoVertexRange range = builder.detail().primitiveVertices(firstPrimitive + static_cast<GeoOffset>(i));
            for (GeoOffset c = 0; c < range.count; ++c) {
                newVertices.push_back(range.start + c);
                newWeights.push_back(&_output[i].corners[static_cast<std::size_t>(c)].vertexWeights);
            }
        }
        for (std::size_t a = 0; a < _src.attributeCount(eGeoAttribClassVertex); ++a) {
            const GeoAttribute& from = _src.attribute(eGeoAttribClassVertex, a);
            GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassVertex, from.name());
            if (!to) {
                continue;
            }
            for (std::size_t i = 0; i < newVertices.size(); ++i) {
                split(*newWeights[i]);
                geoBlendElement(*to, static_cast<std::size_t>(newVertices[i]), from, offsets, weights);
            }
        }
        for (const std::string& name : _src.groupNames(eGeoAttribClassVertex)) {
            const GeoElementGroup* from = _src.findGroup(eGeoAttribClassVertex, name);
            GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassVertex, name);
            if (!from || !to) {
                continue;
            }
            for (std::size_t i = 0; i < newVertices.size(); ++i) {
                const GeoOffset best = largest(*newWeights[i]);
                to->set(newVertices[i], best >= 0 && from->contains(best));
            }
        }
        for (std::size_t a = 0; a < _src.attributeCount(eGeoAttribClassPrimitive); ++a) {
            const GeoAttribute& from = _src.attribute(eGeoAttribClassPrimitive, a);
            GeoAttribute* to = builder.attributeForWriting(eGeoAttribClassPrimitive, from.name());
            if (!to) {
                continue;
            }
            for (std::size_t i = 0; i < _output.size(); ++i) {
                geoCopyElement(*to, static_cast<std::size_t>(firstPrimitive) + i, from, static_cast<std::size_t>(_output[i].source));
            }
        }
        for (const std::string& name : _src.groupNames(eGeoAttribClassPrimitive)) {
            const GeoElementGroup* from = _src.findGroup(eGeoAttribClassPrimitive, name);
            GeoElementGroup* to = builder.groupForWriting(eGeoAttribClassPrimitive, name);
            if (!from || !to) {
                continue;
            }
            for (std::size_t i = 0; i < _output.size(); ++i) {
                to->set(firstPrimitive + static_cast<GeoOffset>(i), from->contains(_output[i].source));
            }
        }
    }
    const struct {
        OutputGroupEnum group;
        bool enabled;
        const std::string& name;
    } outputGroups[] = {
        { eOutputGroupEdge, _params.outputEdgeGroup, _params.edgeGroupName },
        { eOutputGroupPoint, _params.outputPointGroup, _params.pointGroupName },
        { eOutputGroupCorner, _params.outputCornerGroup, _params.cornerGroupName },
    };
    for (const auto& g : outputGroups) {
        if (!g.enabled || isBlank(g.name)) {
            continue;
        }
        GeoElementGroup& group = builder.addGroup(eGeoAttribClassPrimitive, g.name);
        for (std::size_t i = 0; i < _output.size(); ++i) {
            if (_output[i].group == g.group) {
                group.set(firstPrimitive + static_cast<GeoOffset>(i), true);
            }
        }
    }

    std::vector<GeoOffset> replaced;
    std::vector<char> stillUsed(processed.size(), 0);
    _src.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (rebuilt[static_cast<std::size_t>(prim)]) {
            replaced.push_back(prim);

            return;
        }
        const GeoVertexRange range = _src.primitiveVertices(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            stillUsed[static_cast<std::size_t>(_src.vertexPoint(range.start + c))] = 1;
        }
    });
    if (!replaced.empty()) {
        builder.deletePrimitives(replaced, false);
    }
    std::vector<GeoOffset> unused;
    for (std::size_t p = 0; p < processed.size(); ++p) {
        if (processed[p] && !stillUsed[p]) {
            unused.push_back(static_cast<GeoOffset>(p));
        }
    }
    if (!unused.empty()) {
        builder.deletePoints(unused, eGeoPointDeleteDegenerate);
    }

    if (_src.edgeGroupNames().empty()) {
        return;
    }
    std::vector<char> replacedPoints(_src.elementOffsetSize(eGeoAttribClassPoint), 0);
    for (GeoOffset prim : replaced) {
        const GeoVertexRange range = _src.primitiveVertices(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            replacedPoints[static_cast<std::size_t>(_src.vertexPoint(range.start + c))] = 1;
        }
    }
    auto ownerOf = [this](const Ref& r) {
        return r.id < 0 ? static_cast<GeoOffset>(-r.id - 1) : _samples[static_cast<std::size_t>(r.id)].owner;
    };
    // An output edge between pieces of two different source points descends from the source edge
    // joining them: a shortened edge, or a side of the strip that replaced a bevelled edge.
    std::vector<std::pair<GeoEdge, GeoEdge>> lineage;
    for (const OutputPolygon& poly : _output) {
        const std::size_t n = poly.corners.size();
        for (std::size_t c = 0; c < n; ++c) {
            const Ref& r1 = poly.corners[c];
            const Ref& r2 = poly.corners[(c + 1) % n];
            const GeoOffset o1 = ownerOf(r1);
            const GeoOffset o2 = ownerOf(r2);
            const GeoOffset p1 = pointOf(r1.id);
            const GeoOffset p2 = pointOf(r2.id);
            if (o1 >= 0 && o2 >= 0 && o1 != o2 && p1 != p2) {
                lineage.push_back({ GeoEdge(o1, o2), GeoEdge(p1, p2) });
            }
        }
    }
    geoRemapEdgeGroups(builder, _src, replacedPoints, lineage);
} // Beveller::write

bool
Beveller::run(GeoDetailBuilder& builder,
              std::string* errorMessage,
              std::string* infoMessage)
{
    if (!(_params.offset > 0.) || !_he) {
        return true;
    }
    std::vector<char> processed;
    if (!select(&processed, errorMessage)) {
        return false;
    }
    const GeoHalfEdge& he = *_he;
    std::vector<Fan> fans;
    for (std::size_t p = 0; p < processed.size(); ++p) {
        if (!processed[p]) {
            continue;
        }
        Fan fan;
        if (!buildFan(static_cast<GeoOffset>(p), &fan, errorMessage)) {
            return false;
        }
        if (_edgeMode) {
            layoutEdgeFan(&fan);
        } else {
            layoutPointFan(&fan);
        }
        fans.push_back(std::move(fan));
    }
    if (fans.empty()) {
        return true;
    }

    _chainOf.assign(he.halfEdgeCount(), std::make_pair(-1, -1));
    std::vector<char> rebuilt(static_cast<std::size_t>(_src.elementOffsetSize(eGeoAttribClassPrimitive)), 0);
    for (std::size_t f = 0; f < fans.size(); ++f) {
        for (int x = 0; x < fans[f].faceCount; ++x) {
            _chainOf[static_cast<std::size_t>(fans[f].halfEdges[static_cast<std::size_t>(x)])] = std::make_pair(static_cast<int>(f), x);
            rebuilt[static_cast<std::size_t>(fans[f].faces[static_cast<std::size_t>(x)])] = 1;
        }
    }

    double d = _params.offset;
    if (_params.clampOverlap) {
        d = clampedOffset(fans);
        if (d < _params.offset * (1. - 1e-9) && infoMessage) {
            *infoMessage = "Offset clamped to " + std::to_string(d) + " so that no polygon turns over.";
        }
    }

    _profiles.assign(he.halfEdgeCount(), std::vector<Ref>());
    std::vector<std::vector<std::vector<Ref>>> chainRefs(fans.size());
    for (std::size_t f = 0; f < fans.size(); ++f) {
        emit(fans[f], d, &chainRefs[f]);
    }

    if (_edgeMode) {
        const int n = _params.divisions;
        for (std::size_t i = 0; i < he.halfEdgeCount(); ++i) {
            const GeoHalfEdge::Id h = static_cast<GeoHalfEdge::Id>(i);
            const GeoHalfEdge::HalfEdge& e = he.halfEdge(h);
            if (e.twin == GeoHalfEdge::kNone || e.twin < h || e.edge < 0 || !_edgeBevelled[static_cast<std::size_t>(e.edge)]) {
                continue;
            }
            const std::vector<Ref>& pv = _profiles[i];
            const std::vector<Ref>& pw = _profiles[static_cast<std::size_t>(e.twin)];
            if (pv.size() != static_cast<std::size_t>(n + 1) || pw.size() != static_cast<std::size_t>(n + 1)) {
                continue;
            }
            for (int k = 0; k < n; ++k) {
                OutputPolygon quad;
                quad.corners = { pv[static_cast<std::size_t>(k)], pw[static_cast<std::size_t>(n - k)], pw[static_cast<std::size_t>(n - k - 1)], pv[static_cast<std::size_t>(k + 1)] };
                quad.source = e.primitive;
                quad.group = eOutputGroupEdge;
                _output.push_back(std::move(quad));
            }
        }
    }

    for (std::size_t prim = 0; prim < rebuilt.size(); ++prim) {
        if (!rebuilt[prim]) {
            continue;
        }
        const GeoVertexRange range = _src.primitiveVertices(static_cast<GeoOffset>(prim));
        OutputPolygon poly;
        poly.source = static_cast<GeoOffset>(prim);
        for (GeoOffset c = 0; c < range.count; ++c) {
            const GeoOffset vertex = range.start + c;
            const GeoHalfEdge::Id h = he.halfEdgeOfVertex(vertex);
            const std::pair<int, int> at = h == GeoHalfEdge::kNone ? std::make_pair(-1, -1) : _chainOf[static_cast<std::size_t>(h)];
            if (at.first < 0) {
                Ref r;
                r.id = originalId(_src.vertexPoint(vertex));
                r.vertexWeights = Weights { std::make_pair(vertex, 1.) };
                poly.corners.push_back(std::move(r));
                continue;
            }
            for (const Ref& r : chainRefs[static_cast<std::size_t>(at.first)][static_cast<std::size_t>(at.second)]) {
                poly.corners.push_back(r);
            }
        }
        std::vector<Ref> kept;
        for (Ref& r : poly.corners) {
            if (kept.empty() || kept.back().id != r.id) {
                kept.push_back(std::move(r));
            }
        }
        while (kept.size() > 1 && kept.front().id == kept.back().id) {
            kept.pop_back();
        }
        if (kept.size() < 3) {
            continue;
        }
        poly.corners = std::move(kept);
        _output.push_back(std::move(poly));
    }

    write(builder, rebuilt, processed);

    return true;
} // Beveller::run
} // anonymous namespace

bool
geoPolyBevel(GeoDetailBuilder& detail,
             const GeoPolyBevelParams& params,
             std::string* errorMessage,
             std::string* infoMessage)
{
    if (infoMessage) {
        infoMessage->clear();
    }
    GeoPolyBevelParams p = params;
    p.divisions = std::max(1, p.divisions);
    const GeoDetail source = detail.detail();
    Beveller beveller(source, p);

    return beveller.run(detail, errorMessage, infoMessage);
}

GeoPolyBevel::GeoPolyBevel(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPolyBevel::~GeoPolyBevel()
{
}

const NodeSpec*
GeoPolyBevel::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPolyBevel::initializeKnobs()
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
    auto makeDouble = [this, &parent](const QString& label, const char* name, const QString& toolTip, double defaultValue, double minimum, double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(minimum);
        knob->setDisplayMinimum(minimum);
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

    _group = makeString(tr("Group"), kGeoPolyBevelParamGroup,
                        tr("The edges or points to bevel, as a group pattern: edge paths such as p3-4-5, edge or point groups, element "
                           "numbers, @attribute comparisons, ! and ^. Empty bevels every edge, or every point when Group Type is Points."),
                        std::string());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("edges", tr("Edges").toStdString(), tr("Round off the selected edges.").toStdString()));
        options.push_back(ChoiceOption("points", tr("Points").toStdString(), tr("Cut off the corners at the selected points.").toStdString()));
        options.push_back(ChoiceOption("guess", tr("Guess").toStdString(),
                                       tr("Edges when Group names edges or is empty, Points when it names points.").toStdString()));
        _groupType = makeChoice(tr("Group Type"), kGeoPolyBevelParamGroupType, tr("What Group selects."), options,
                                static_cast<int>(eGeoPolyBevelGroupTypeGuess));
    }

    GeoAttribOps::geoOpsAddSeparator(this, page, "offsetSeparator");
    _offset = makeDouble(tr("Offset"), kGeoPolyBevelParamOffset,
                         tr("How far into each polygon the bevel cuts, measured square to the bevelled edge, or along each edge for a point "
                            "bevel."),
                         0.1, 0., 1.);
    _clampOverlap = makeToggle(tr("Clamp Overlap"), kGeoPolyBevelParamClampOverlap,
                               tr("Lower the offset everywhere until no two cuts pass each other along an edge, so no polygon turns over."), true);
    {
        KnobIntPtr knob = createKnob<KnobInt>(tr("Divisions").toStdString());
        knob->setName(kGeoPolyBevelParamDivisions);
        knob->setHintToolTip(tr("The number of rows of polygons across each bevel.").toStdString());
        knob->setDefaultValue(1);
        knob->setMinimum(1);
        knob->setDisplayMinimum(1);
        knob->setDisplayMaximum(16);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
        _divisions = knob;
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Leave the holes where bevels meet open.").toStdString()));
        options.push_back(ChoiceOption("flat", tr("Flat").toStdString(), tr("Close each hole with one polygon.").toStdString()));
        options.push_back(ChoiceOption("patch", tr("Patch").toStdString(),
                                       tr("Close holes bounded by three or more bevels with a grid of quads that follows their profiles; other "
                                          "holes get one polygon.")
                                           .toStdString()));
        _pointFilling = makeChoice(tr("Point Filling"), kGeoPolyBevelParamPointFilling,
                                   tr("How to close the holes left where bevelled edges meet, and the cut at each bevelled point."), options,
                                   static_cast<int>(eGeoPolyBevelPointFillingPatch));
    }

    const KnobGroupPtr profileGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Profile"), "profile", true);
    parent = profileGroup;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("round", tr("Round").toStdString(), tr("A circular arc, shaped by Convexity.").toStdString()));
        options.push_back(ChoiceOption("linear", tr("Linear").toStdString(), tr("A flat chamfer.").toStdString()));
        options.push_back(ChoiceOption("custom", tr("Custom").toStdString(), tr("The shape drawn in Profile Ramp.").toStdString()));
        _profileShape = makeChoice(tr("Profile Shape"), kGeoPolyBevelParamProfileShape,
                                   tr("The shape of the bevel across each edge when Divisions is above 1."), options,
                                   static_cast<int>(eGeoPolyBevelProfileShapeRound));
    }
    _convexity = makeDouble(tr("Convexity"), kGeoPolyBevelParamConvexity,
                            tr("For a round profile: 1 bulges out in a circular arc, 0 is flat, -1 dips in."), 1., -1., 1.);
    if (const KnobDoublePtr knob = _convexity.lock()) {
        knob->setMaximum(1.);
    }
    _profileScale = makeDouble(tr("Profile Scale"), kGeoPolyBevelParamProfileScale,
                               tr("For a custom profile: multiplies how far Profile Ramp moves the bevel off the flat cut."), 1., -10., 2.);
    {
        KnobParametricPtr knob = createKnob<KnobParametric>(tr("Profile Ramp").toStdString(), 1);
        knob->setName(kGeoPolyBevelParamProfileRamp);
        knob->setHintToolTip(tr("For a custom profile: the height of the bevel across the edge. 0.5 is the flat cut, 1 reaches the original "
                                "corner and 0 dips in as far.")
                                 .toStdString());
        knob->setParametricRange(0., 1.);
        // A curve edit refreshes the tangents of the edited key before its neighbours', so a smooth
        // end key would read the middle key's stale slope. A flat-topped middle key has a slope that
        // never changes, and adding it last refreshes both ends against it, so the default curve is
        // the same however it is reached.
        const double points[3][2] = { { 0., 0.5 }, { 1., 0.5 }, { 0.5, 0.75 } };
        const KeyframeTypeEnum types[3] = { eKeyframeTypeSmooth, eKeyframeTypeSmooth, eKeyframeTypeHorizontal };
        for (int i = 0; i < 3; ++i) {
            StatusEnum stat = knob->addControlPoint(eValueChangedReasonPluginEdited, 0, points[i][0], points[i][1], types[i]);
            Q_UNUSED(stat);
        }
        knob->setDefaultCurvesFromCurves();
        profileGroup->addKnob(knob);
        _profileRamp = knob;
    }

    const KnobGroupPtr edgeFilterGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Edge Filter"), "edgeFilter", false);
    parent = edgeFilterGroup;
    _ignoreFlatEdges = makeToggle(tr("Ignore Flat Edges"), kGeoPolyBevelParamIgnoreFlatEdges,
                                  tr("Leave edges whose two polygons are within Flat Angle of facing the same way."), false);
    _flatAngle = makeDouble(tr("Flat Angle"), kGeoPolyBevelParamFlatAngle,
                            tr("The angle, in degrees, between two polygons' facing below which the edge between them is flat."), 2., 0., 180.);
    if (const KnobDoublePtr knob = _flatAngle.lock()) {
        knob->setMaximum(180.);
    }
    _ignoreSharedPoints = makeToggle(tr("Ignore Shared Points"), kGeoPolyBevelParamIgnoreSharedPoints,
                                     tr("With Group Type Points, leave selected points that share an edge with another selected point."), false);

    const KnobGroupPtr outputGroupsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Output Groups"), "outputGroups", false);
    parent = outputGroupsGroup;
    _outputEdgeGroup = makeToggle(tr("Output Edge Group"), kGeoPolyBevelParamOutputEdgeGroup,
                                  tr("Put the polygons across bevelled edges in a primitive group."), true);
    _edgeGroupName = makeString(tr("Edge Group Name"), kGeoPolyBevelParamEdgeGroupName, tr("The name of the edge bevel group."), "edgeBevel");
    _outputPointGroup = makeToggle(tr("Output Point Group"), kGeoPolyBevelParamOutputPointGroup,
                                   tr("Put the polygons capping bevelled points in a primitive group."), true);
    _pointGroupName = makeString(tr("Point Group Name"), kGeoPolyBevelParamPointGroupName, tr("The name of the point bevel group."), "pointBevel");
    _outputCornerGroup = makeToggle(tr("Output Corner Group"), kGeoPolyBevelParamOutputCornerGroup,
                                    tr("Put the polygons filling the holes where bevelled edges meet in a primitive group."), true);
    _cornerGroupName = makeString(tr("Corner Group Name"), kGeoPolyBevelParamCornerGroupName, tr("The name of the corner bevel group."),
                                  "cornerBevel");

    updateEnabled();
} // GeoPolyBevel::initializeKnobs

void
GeoPolyBevel::updateEnabled()
{
    auto on = [](const KnobBoolWPtr& weak) {
        const KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    auto choice = [](const KnobChoiceWPtr& weak, int fallback) {
        const KnobChoicePtr knob = weak.lock();

        return knob ? knob->getValue() : fallback;
    };
    auto enable = [](const auto& weak, bool enabled) {
        if (const auto knob = weak.lock()) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    const int shape = choice(_profileShape, static_cast<int>(eGeoPolyBevelProfileShapeRound));
    enable(_flatAngle, on(_ignoreFlatEdges));
    enable(_ignoreSharedPoints, choice(_groupType, static_cast<int>(eGeoPolyBevelGroupTypeGuess)) != static_cast<int>(eGeoPolyBevelGroupTypeEdges));
    enable(_convexity, shape == static_cast<int>(eGeoPolyBevelProfileShapeRound));
    enable(_profileScale, shape == static_cast<int>(eGeoPolyBevelProfileShapeCustom));
    enable(_profileRamp, shape == static_cast<int>(eGeoPolyBevelProfileShapeCustom));
    enable(_edgeGroupName, on(_outputEdgeGroup));
    enable(_pointGroupName, on(_outputPointGroup));
    enable(_cornerGroupName, on(_outputCornerGroup));
}

void
GeoPolyBevel::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoPolyBevel::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    for (const KnobChoiceWPtr& weak : { _groupType, _profileShape }) {
        const KnobChoicePtr choice = weak.lock();
        if (choice && k == choice.get()) {
            updateEnabled();

            return true;
        }
    }
    for (const KnobBoolWPtr& weak : { _ignoreFlatEdges, _outputEdgeGroup, _outputPointGroup, _outputCornerGroup }) {
        const KnobBoolPtr toggle = weak.lock();
        if (toggle && k == toggle.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoPolyBevelParams
GeoPolyBevel::readParams(double time,
                         ViewSpec view) const
{
    GeoPolyBevelParams p;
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
    auto option = [time, view](const KnobChoiceWPtr& weak, int count, int fallback) {
        const KnobChoicePtr knob = weak.lock();
        if (!knob) {
            return fallback;
        }
        const int value = knob->getValueAtTime(time, 0, view);

        return value >= 0 && value < count ? value : fallback;
    };
    text(_group, &p.group);
    p.groupType = static_cast<GeoPolyBevelGroupTypeEnum>(option(_groupType, 3, static_cast<int>(p.groupType)));
    flag(_ignoreFlatEdges, &p.ignoreFlatEdges);
    number(_flatAngle, &p.flatAngle);
    flag(_ignoreSharedPoints, &p.ignoreSharedPoints);
    number(_offset, &p.offset);
    flag(_clampOverlap, &p.clampOverlap);
    if (const KnobIntPtr knob = _divisions.lock()) {
        p.divisions = knob->getValueAtTime(time, 0, view);
    }
    p.profileShape = static_cast<GeoPolyBevelProfileShapeEnum>(option(_profileShape, 3, static_cast<int>(p.profileShape)));
    number(_convexity, &p.convexity);
    number(_profileScale, &p.profileScale);
    if (const KnobParametricPtr knob = _profileRamp.lock()) {
        const std::shared_ptr<const CurveSnapshot> ramp = std::make_shared<const CurveSnapshot>(knob->getParametricCurve(0));
        p.profileRamp = [ramp](double t) { return ramp->valueAt(t); };
    }
    p.pointFilling = static_cast<GeoPolyBevelPointFillingEnum>(option(_pointFilling, 3, static_cast<int>(p.pointFilling)));
    flag(_outputEdgeGroup, &p.outputEdgeGroup);
    text(_edgeGroupName, &p.edgeGroupName);
    flag(_outputPointGroup, &p.outputPointGroup);
    text(_pointGroupName, &p.pointGroupName);
    flag(_outputCornerGroup, &p.outputCornerGroup);
    text(_cornerGroupName, &p.cornerGroupName);

    return p;
} // GeoPolyBevel::readParams

StatusEnum
GeoPolyBevel::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const GeoPolyBevelParams params = readParams(args.time, args.view);
    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&params, &info](GeoDetailBuilder& detail, std::string* error) { return geoPolyBevel(detail, params, error, &info) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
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
