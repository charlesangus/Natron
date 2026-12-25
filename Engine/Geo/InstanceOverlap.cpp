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

#include "InstanceOverlap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include <QtCore/QThreadPool>

#include "Engine/Geo/GeoHashGrid.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef InstanceOverlap::Vec3 Vec3;
typedef InstanceOverlap::Mat3 Mat3;

constexpr double kTwoPi = 6.283185307179586476925286766559;

inline Vec3
add(const Vec3& a,
    const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

inline Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

inline Vec3
mul(const Vec3& a,
    double s)
{
    return { a[0] * s, a[1] * s, a[2] * s };
}

inline Vec3
neg(const Vec3& a)
{
    return { -a[0], -a[1], -a[2] };
}

inline double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

inline double
length2(const Vec3& a)
{
    return dot(a, a);
}

inline double
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

// A surface normal as a unit vector, or zero when it is too short or not finite to give a plane.
inline Vec3
unitOrZero(const Vec3& v)
{
    const double l = length(v);
    if (!std::isfinite(l) || !(l > 1e-12)) {
        return { 0., 0., 0. };
    }

    return mul(v, 1. / l);
}

// A separating axis whose part in the surface plane is shorter than this cannot be reached by
// moving in the plane without a step many thousands of times its overlap, so it is left out.
constexpr double kMinTangent = 1e-4;

// The component of v in the plane of the unit normal s.
inline Vec3
tangential(const Vec3& v,
           const Vec3& s)
{
    return sub(v, mul(s, dot(v, s)));
}

inline Vec3
transformed(const Mat3& m,
            const Vec3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
             m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
}

inline Vec3
applyTransposed(const Mat3& m,
                const Vec3& v)
{
    return { m[0] * v[0] + m[3] * v[1] + m[6] * v[2], m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
             m[2] * v[0] + m[5] * v[1] + m[8] * v[2] };
}

inline Vec3
column(const Mat3& m,
       int k)
{
    return { m[k], m[3 + k], m[6 + k] };
}

// det(m) * inverse-transpose(m), which maps local normals to world normals even for a singular m.
inline Vec3
applyCofactor(const Mat3& m,
              const Vec3& n)
{
    const Vec3 c0 = column(m, 0);
    const Vec3 c1 = column(m, 1);
    const Vec3 c2 = column(m, 2);

    return add(add(mul(cross(c1, c2), n[0]), mul(cross(c2, c0), n[1])), mul(cross(c0, c1), n[2]));
}

inline bool
isFinite(const Vec3& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// The spectral norm: the square root of the largest eigenvalue of m^T m, in closed form.
double
largestStretch(const Mat3& m)
{
    const Vec3 c0 = column(m, 0);
    const Vec3 c1 = column(m, 1);
    const Vec3 c2 = column(m, 2);
    const double a00 = dot(c0, c0), a11 = dot(c1, c1), a22 = dot(c2, c2);
    const double a01 = dot(c0, c1), a02 = dot(c0, c2), a12 = dot(c1, c2);
    const double p1 = a01 * a01 + a02 * a02 + a12 * a12;

    if (p1 <= 0.) {
        return std::sqrt(std::max(a00, std::max(a11, a22)));
    }
    const double q = (a00 + a11 + a22) / 3.;
    const double b00 = a00 - q, b11 = a11 - q, b22 = a22 - q;
    const double p = std::sqrt((b00 * b00 + b11 * b11 + b22 * b22 + 2. * p1) / 6.);
    if (!(p > 0.)) {
        return std::sqrt(std::max(q, 0.));
    }
    const double detB = b00 * (b11 * b22 - a12 * a12) - a01 * (a01 * b22 - a12 * a02) + a02 * (a01 * a12 - b11 * a02);
    const double r = std::clamp(detB / (2. * p * p * p), -1., 1.);
    const double largest = q + 2. * p * std::cos(std::acos(r) / 3.);
    // The closed form can land a few ulps under the largest diagonal entry, which is a lower bound.
    return std::sqrt(std::max(largest, std::max(a00, std::max(a11, a22))));
}

inline std::uint64_t
mix64(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;

    return x ^ (x >> 31);
}

inline double
unitDouble(std::uint64_t h)
{
    return double(h >> 11) * (1. / 9007199254740992.);
}

int
resolveThreads(int maxThreads)
{
    if (maxThreads > 0) {
        return maxThreads;
    }
    const int budget = AppTLS::currentThreadBudget();

    return budget > 0 ? budget : std::max(1, QThreadPool::globalInstance()->maxThreadCount());
}

void
forChunks(std::size_t count,
          std::size_t chunk,
          int threads,
          const std::function<void(std::size_t, std::size_t)>& body)
{
    if (count == 0) {
        return;
    }
    const std::size_t chunks = (count + chunk - 1) / chunk;
    if ((chunks <= 1) || (threads <= 1)) {
        body(0, count);

        return;
    }
    parallelForOnGlobalPool(int(chunks), threads, [&](int c) {
        const std::size_t begin = std::size_t(c) * chunk;
        body(begin, std::min(count, begin + chunk));
    });
}

struct Hull {
    std::vector<Vec3> vertices;
    // Distinct outward face normals; only filled when asked for.
    std::vector<Vec3> normals;
    // Of a solid hull: its triangles, as numbers into vertices, with their outward planes n.x = d.
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<Vec3> triangleNormals;
    std::vector<double> triangleOffsets;
    // A flat hull lists its vertices around its outline, so each neighbours the next.
    bool ring = false;
};

void
addDistinctNormal(std::vector<Vec3>& normals,
                  const Vec3& n)
{
    for (const Vec3& m : normals) {
        if (dot(m, n) > 1. - 1e-9) {
            return;
        }
    }
    normals.push_back(n);
}

// Andrew's monotone chain in the plane through the points with normal n and in-plane axis u.
Hull
planarHull(const std::vector<Vec3>& pts,
           const Vec3& n,
           const Vec3& u,
           bool wantNormals)
{
    const Vec3 w = cross(n, u);
    std::vector<std::size_t> order(pts.size());
    for (std::size_t i = 0; i < pts.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const double ua = dot(pts[a], u), ub = dot(pts[b], u);
        if (ua != ub) {
            return ua < ub;
        }
        const double wa = dot(pts[a], w), wb = dot(pts[b], w);
        if (wa != wb) {
            return wa < wb;
        }
        return a < b;
    });
    auto turn = [&](std::size_t o, std::size_t a, std::size_t b) {
        const double oa0 = dot(pts[a], u) - dot(pts[o], u), oa1 = dot(pts[a], w) - dot(pts[o], w);
        const double ob0 = dot(pts[b], u) - dot(pts[o], u), ob1 = dot(pts[b], w) - dot(pts[o], w);
        return oa0 * ob1 - oa1 * ob0;
    };
    std::vector<std::size_t> chain(2 * order.size());
    std::size_t k = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        while (k >= 2 && turn(chain[k - 2], chain[k - 1], order[i]) <= 0.) {
            --k;
        }
        chain[k++] = order[i];
    }
    for (std::size_t i = order.size() - 1, t = k + 1; i-- > 0;) {
        while (k >= t && turn(chain[k - 2], chain[k - 1], order[i]) <= 0.) {
            --k;
        }
        chain[k++] = order[i];
    }
    chain.resize(k > 1 ? k - 1 : k);

    Hull hull;
    hull.ring = true;
    if (wantNormals) {
        hull.normals.push_back(n);
        hull.normals.push_back(neg(n));
    }
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const Vec3& a = pts[chain[i]];
        const Vec3& b = pts[chain[(i + 1) % chain.size()]];
        hull.vertices.push_back(a);
        const Vec3 outward = cross(sub(b, a), n);
        const double l = length(outward);
        if (wantNormals && (l > 0.)) {
            addDistinctNormal(hull.normals, mul(outward, 1. / l));
        }
    }

    return hull;
}

class QuickHull {
public:
    explicit QuickHull(std::vector<Vec3> points)
        : _pts(std::move(points))
    {
    }

    Hull build(bool wantNormals)
    {
        Hull hull;
        if (_pts.empty()) {
            return hull;
        }
        Vec3 lo = _pts[0], hi = _pts[0];
        double maxAbs = 0.;
        for (const Vec3& p : _pts) {
            for (int a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
                maxAbs = std::max(maxAbs, std::abs(p[a]));
            }
        }
        _eps = 1e-11 * (maxAbs + length(sub(hi, lo)));

        std::array<std::size_t, 6> extremes {};
        for (std::size_t i = 0; i < _pts.size(); ++i) {
            for (int a = 0; a < 3; ++a) {
                if (_pts[i][a] < _pts[extremes[2 * a]][a]) {
                    extremes[2 * a] = i;
                }
                if (_pts[i][a] > _pts[extremes[2 * a + 1]][a]) {
                    extremes[2 * a + 1] = i;
                }
            }
        }
        std::size_t i0 = 0, i1 = 0;
        double best = -1.;
        for (int a = 0; a < 6; ++a) {
            for (int b = a + 1; b < 6; ++b) {
                const double d = length2(sub(_pts[extremes[a]], _pts[extremes[b]]));
                if (d > best) {
                    best = d;
                    i0 = extremes[a];
                    i1 = extremes[b];
                }
            }
        }
        if (std::sqrt(best) <= _eps) {
            hull.vertices.push_back(_pts[i0]);

            return hull;
        }
        const Vec3 dir = mul(sub(_pts[i1], _pts[i0]), 1. / length(sub(_pts[i1], _pts[i0])));
        std::size_t i2 = i0;
        best = -1.;
        for (std::size_t i = 0; i < _pts.size(); ++i) {
            const double d = length(cross(sub(_pts[i], _pts[i0]), dir));
            if (d > best) {
                best = d;
                i2 = i;
            }
        }
        if (best <= _eps) {
            hull.vertices.push_back(_pts[i0]);
            hull.vertices.push_back(_pts[i1]);
            if (wantNormals) {
                hull.normals.push_back(dir);
                hull.normals.push_back(neg(dir));
            }

            return hull;
        }
        Vec3 n = cross(sub(_pts[i1], _pts[i0]), sub(_pts[i2], _pts[i0]));
        n = mul(n, 1. / length(n));
        std::size_t i3 = i0;
        best = -1.;
        for (std::size_t i = 0; i < _pts.size(); ++i) {
            const double d = std::abs(dot(sub(_pts[i], _pts[i0]), n));
            if (d > best) {
                best = d;
                i3 = i;
            }
        }
        if (best <= _eps) {
            return planarHull(_pts, n, dir, wantNormals);
        }

        const std::array<std::size_t, 4> simplex { i0, i1, i2, i3 };
        const Vec3 centroid = mul(add(add(_pts[i0], _pts[i1]), add(_pts[i2], _pts[i3])), 0.25);
        const std::array<std::array<int, 3>, 4> tetra { { { 0, 1, 2 }, { 0, 1, 3 }, { 0, 2, 3 }, { 1, 2, 3 } } };
        for (const std::array<int, 3>& t : tetra) {
            Face f;
            f.v = { simplex[t[0]], simplex[t[1]], simplex[t[2]] };
            setPlane(f);
            if (distance(f, centroid) > 0.) {
                std::swap(f.v[1], f.v[2]);
                setPlane(f);
            }
            addFace(std::move(f));
        }
        for (std::size_t i = 0; i < _pts.size(); ++i) {
            if ((i == i0) || (i == i1) || (i == i2) || (i == i3)) {
                continue;
            }
            assign(i, 0);
        }

        std::vector<std::uint32_t> mark;
        std::uint32_t round = 0;
        for (std::size_t f = 0; f < _faces.size(); ++f) {
            if (!_faces[f].alive || _faces[f].outside.empty()) {
                continue;
            }
            std::size_t far = _faces[f].outside[0];
            double farDistance = -1.;
            for (std::size_t p : _faces[f].outside) {
                const double d = distance(_faces[f], _pts[p]);
                if (d > farDistance) {
                    farDistance = d;
                    far = p;
                }
            }
            const Vec3 apex = _pts[far];

            ++round;
            mark.resize(_faces.size(), 0);
            std::vector<std::size_t> visible { f };
            std::vector<std::size_t> stack { f };
            std::vector<std::pair<std::size_t, std::size_t>> horizon;
            mark[f] = round;
            while (!stack.empty()) {
                const std::size_t g = stack.back();
                stack.pop_back();
                for (int e = 0; e < 3; ++e) {
                    const std::size_t a = _faces[g].v[e];
                    const std::size_t b = _faces[g].v[(e + 1) % 3];
                    const std::unordered_map<std::uint64_t, std::size_t>::const_iterator it = _edges.find(edgeKey(b, a));
                    if (it == _edges.end()) {
                        horizon.emplace_back(a, b);
                        continue;
                    }
                    const std::size_t h = it->second;
                    if (mark[h] == round) {
                        continue;
                    }
                    if (distance(_faces[h], apex) > _eps) {
                        mark[h] = round;
                        visible.push_back(h);
                        stack.push_back(h);
                    } else {
                        horizon.emplace_back(a, b);
                    }
                }
            }

            std::vector<std::size_t> orphans;
            for (std::size_t g : visible) {
                for (std::size_t p : _faces[g].outside) {
                    if (p != far) {
                        orphans.push_back(p);
                    }
                }
                removeFace(g);
            }
            const std::size_t firstNew = _faces.size();
            for (const std::pair<std::size_t, std::size_t>& edge : horizon) {
                Face nf;
                nf.v = { edge.first, edge.second, far };
                setPlane(nf);
                addFace(std::move(nf));
            }
            for (std::size_t p : orphans) {
                assign(p, firstNew);
            }
        }

        std::vector<std::size_t> used;
        for (const Face& f : _faces) {
            if (!f.alive) {
                continue;
            }
            used.insert(used.end(), f.v.begin(), f.v.end());
            if (wantNormals && (length2(f.n) > 0.)) {
                addDistinctNormal(hull.normals, f.n);
            }
        }
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        std::unordered_map<std::size_t, std::uint32_t> number;
        for (std::size_t i : used) {
            number[i] = std::uint32_t(hull.vertices.size());
            hull.vertices.push_back(_pts[i]);
        }
        for (const Face& f : _faces) {
            if (!f.alive) {
                continue;
            }
            hull.triangles.push_back({ number[f.v[0]], number[f.v[1]], number[f.v[2]] });
            hull.triangleNormals.push_back(f.n);
            hull.triangleOffsets.push_back(f.d);
        }

        return hull;
    } // build

private:
    struct Face {
        std::array<std::size_t, 3> v {};
        Vec3 n { 0., 0., 0. };
        double d = 0.;
        std::vector<std::size_t> outside;
        bool alive = true;
    };

    static std::uint64_t edgeKey(std::size_t a,
                                 std::size_t b)
    {
        return (std::uint64_t(a) << 32) | std::uint64_t(std::uint32_t(b));
    }

    void setPlane(Face& f) const
    {
        const Vec3 n = cross(sub(_pts[f.v[1]], _pts[f.v[0]]), sub(_pts[f.v[2]], _pts[f.v[0]]));
        const double l = length(n);
        if (l > 0.) {
            f.n = mul(n, 1. / l);
            f.d = dot(f.n, _pts[f.v[0]]);
        } else {
            f.n = { 0., 0., 0. };
            f.d = 0.;
        }
    }

    static double distance(const Face& f,
                           const Vec3& p)
    {
        return dot(f.n, p) - f.d;
    }

    void addFace(Face&& f)
    {
        const std::size_t index = _faces.size();
        for (int e = 0; e < 3; ++e) {
            _edges[edgeKey(f.v[e], f.v[(e + 1) % 3])] = index;
        }
        _faces.push_back(std::move(f));
    }

    void removeFace(std::size_t index)
    {
        Face& f = _faces[index];
        for (int e = 0; e < 3; ++e) {
            const std::unordered_map<std::uint64_t, std::size_t>::iterator it = _edges.find(edgeKey(f.v[e], f.v[(e + 1) % 3]));
            if ((it != _edges.end()) && (it->second == index)) {
                _edges.erase(it);
            }
        }
        f.alive = false;
        f.outside.clear();
        f.outside.shrink_to_fit();
    }

    void assign(std::size_t point,
                std::size_t firstFace)
    {
        for (std::size_t f = firstFace; f < _faces.size(); ++f) {
            if (_faces[f].alive && (distance(_faces[f], _pts[point]) > _eps)) {
                _faces[f].outside.push_back(point);

                return;
            }
        }
    }

    std::vector<Vec3> _pts;
    std::vector<Face> _faces;
    std::unordered_map<std::uint64_t, std::size_t> _edges;
    double _eps = 0.;
};

struct Simplex {
    std::array<Vec3, 4> p;
    int n = 0;
};

Vec3
closestOnSegment(Simplex& s)
{
    const Vec3 a = s.p[0];
    const Vec3 ab = sub(s.p[1], a);
    const double ab2 = length2(ab);
    if (!(ab2 > 0.)) {
        s.n = 1;

        return a;
    }
    const double t = -dot(a, ab) / ab2;
    if (t <= 0.) {
        s.n = 1;

        return a;
    }
    if (t >= 1.) {
        s.p[0] = s.p[1];
        s.n = 1;

        return s.p[0];
    }

    return add(a, mul(ab, t));
}

// The closest point of a triangle to the origin by its Voronoi regions, keeping in the simplex
// only the corners of the feature it lies on.
Vec3
closestOnTriangle(Simplex& s)
{
    const Vec3 a = s.p[0], b = s.p[1], c = s.p[2];
    const Vec3 ab = sub(b, a), ac = sub(c, a);
    const Vec3 ap = neg(a);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if ((d1 <= 0.) && (d2 <= 0.)) {
        s.n = 1;

        return a;
    }
    const Vec3 bp = neg(b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if ((d3 >= 0.) && (d4 <= d3)) {
        s.p[0] = b;
        s.n = 1;

        return b;
    }
    const double vc = d1 * d4 - d3 * d2;
    if ((vc <= 0.) && (d1 >= 0.) && (d3 <= 0.)) {
        const double v = d1 / (d1 - d3);
        s.n = 2;

        return add(a, mul(ab, v));
    }
    const Vec3 cp = neg(c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if ((d6 >= 0.) && (d5 <= d6)) {
        s.p[0] = c;
        s.n = 1;

        return c;
    }
    const double vb = d5 * d2 - d1 * d6;
    if ((vb <= 0.) && (d2 >= 0.) && (d6 <= 0.)) {
        const double w = d2 / (d2 - d6);
        s.p[1] = c;
        s.n = 2;

        return add(a, mul(ac, w));
    }
    const double va = d3 * d6 - d5 * d4;
    if ((va <= 0.) && ((d4 - d3) >= 0.) && ((d5 - d6) >= 0.)) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        s.p[0] = b;
        s.p[1] = c;
        s.n = 2;

        return add(b, mul(sub(c, b), w));
    }
    const double sum = va + vb + vc;
    if (!(sum > 0.)) {
        Vec3 best { 0., 0., 0. };
        double bestDistance = std::numeric_limits<double>::infinity();
        Simplex bestSimplex;
        const std::array<std::array<int, 2>, 3> edges { { { 0, 1 }, { 0, 2 }, { 1, 2 } } };
        for (const std::array<int, 2>& e : edges) {
            Simplex t;
            t.p[0] = s.p[e[0]];
            t.p[1] = s.p[e[1]];
            t.n = 2;
            const Vec3 q = closestOnSegment(t);
            if (length2(q) < bestDistance) {
                bestDistance = length2(q);
                best = q;
                bestSimplex = t;
            }
        }
        s = bestSimplex;

        return best;
    }
    const double denominator = 1. / sum;

    return add(a, add(mul(ab, vb * denominator), mul(ac, vc * denominator)));
} // closestOnTriangle

// Whether the origin and d lie on opposite sides of plane abc; a degenerate d counts as opposite so
// the face is still searched.
bool
originOutside(const Vec3& a,
              const Vec3& b,
              const Vec3& c,
              const Vec3& d)
{
    const Vec3 n = cross(sub(b, a), sub(c, a));
    const double signOrigin = -dot(a, n);
    const double signD = dot(sub(d, a), n);
    if (signD * signD <= 1e-30 * length2(n) * length2(sub(d, a))) {
        return true;
    }

    return signOrigin * signD < 0.;
}

Vec3
closestOnTetrahedron(Simplex& s)
{
    const std::array<std::array<int, 4>, 4> faces { { { 0, 1, 2, 3 }, { 0, 2, 3, 1 }, { 0, 3, 1, 2 }, { 1, 3, 2, 0 } } };
    Vec3 best { 0., 0., 0. };
    double bestDistance = std::numeric_limits<double>::infinity();
    Simplex bestSimplex;
    bool outside = false;

    for (const std::array<int, 4>& f : faces) {
        if (!originOutside(s.p[f[0]], s.p[f[1]], s.p[f[2]], s.p[f[3]])) {
            continue;
        }
        outside = true;
        Simplex t;
        t.p[0] = s.p[f[0]];
        t.p[1] = s.p[f[1]];
        t.p[2] = s.p[f[2]];
        t.n = 3;
        const Vec3 q = closestOnTriangle(t);
        if (length2(q) < bestDistance) {
            bestDistance = length2(q);
            best = q;
            bestSimplex = t;
        }
    }
    if (!outside) {
        return { 0., 0., 0. };
    }
    s = bestSimplex;

    return best;
}

Vec3
closestOnSimplex(Simplex& s)
{
    switch (s.n) {
    case 1:
        return s.p[0];
    case 2:
        return closestOnSegment(s);
    case 3:
        return closestOnTriangle(s);
    default:
        return closestOnTetrahedron(s);
    }
}

// An upper bound on the distance from p to the convex hull of vertices: GJK's last point lies in
// the hull, so its distance is never short of the true one.
double
distanceToHull(const std::vector<Vec3>& vertices,
               const Vec3& p)
{
    auto support = [&](const Vec3& d) {
        std::size_t best = 0;
        double bestValue = -std::numeric_limits<double>::infinity();
        for (std::size_t k = 0; k < vertices.size(); ++k) {
            const double value = dot(d, vertices[k]);
            if (value > bestValue) {
                bestValue = value;
                best = k;
            }
        }

        return sub(vertices[best], p);
    };
    Simplex s;
    s.p[0] = sub(vertices[0], p);
    s.n = 1;
    Vec3 v = s.p[0];
    for (int iteration = 0; iteration < 64; ++iteration) {
        const double vv = length2(v);
        if (!(vv > 0.)) {
            return 0.;
        }
        const Vec3 w = support(neg(v));
        if (vv - dot(v, w) <= 1e-12 * vv) {
            break;
        }
        bool repeated = false;
        for (int k = 0; k < s.n; ++k) {
            repeated = repeated || (s.p[k] == w);
        }
        if (repeated) {
            break;
        }
        s.p[s.n++] = w;
        v = closestOnSimplex(s);
        if (s.n == 4) {
            return 0.;
        }
    }

    return std::sqrt(length2(v));
}

/**
 * Up to InstanceOverlap::kMaxHullVertices vertices of a solid hull, picked in rounds: the extreme
 * vertices along 26 directions first, then for each face of the hull picked so far the vertex
 * farthest outside it. Returns false when the picked vertices span no solid.
 **/
bool
reduceHull(const Hull& full,
           double radius,
           Hull& reduced,
           double& margin)
{
    constexpr std::uint32_t kNone = ~std::uint32_t(0);
    const std::size_t budget = InstanceOverlap::kMaxHullVertices;
    const std::vector<Vec3>& v = full.vertices;
    std::vector<std::uint8_t> chosen(v.size(), 0);
    std::vector<std::uint32_t> picks;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if ((dx == 0) && (dy == 0) && (dz == 0)) {
                    continue;
                }
                const Vec3 d { double(dx), double(dy), double(dz) };
                std::uint32_t best = 0;
                for (std::uint32_t k = 1; k < v.size(); ++k) {
                    if (dot(d, v[k]) > dot(d, v[best])) {
                        best = k;
                    }
                }
                if (!chosen[best]) {
                    chosen[best] = 1;
                    picks.push_back(best);
                }
            }
        }
    }
    const double tolerance = 1e-9 * radius;
    for (;;) {
        std::vector<Vec3> points;
        points.reserve(picks.size());
        for (std::uint32_t k : picks) {
            points.push_back(v[k]);
        }
        reduced = QuickHull(std::move(points)).build(false);
        if (reduced.triangles.empty()) {
            return false;
        }
        if (picks.size() >= budget) {
            break;
        }
        const std::size_t faces = reduced.triangles.size();
        std::vector<std::pair<double, std::uint32_t>> farthest(faces, { tolerance, kNone });
        for (std::uint32_t k = 0; k < v.size(); ++k) {
            if (chosen[k]) {
                continue;
            }
            double excess = -std::numeric_limits<double>::infinity();
            std::size_t face = 0;
            for (std::size_t f = 0; f < faces; ++f) {
                const double e = dot(reduced.triangleNormals[f], v[k]) - reduced.triangleOffsets[f];
                if (e > excess) {
                    excess = e;
                    face = f;
                }
            }
            if (excess > farthest[face].first) {
                farthest[face] = { excess, k };
            }
        }
        std::vector<std::pair<double, std::uint32_t>> additions;
        for (const std::pair<double, std::uint32_t>& f : farthest) {
            if (f.second != kNone) {
                additions.push_back(f);
            }
        }
        if (additions.empty()) {
            break;
        }
        std::sort(additions.begin(), additions.end(), [](const std::pair<double, std::uint32_t>& a, const std::pair<double, std::uint32_t>& b) {
            return (a.first != b.first) ? (a.first > b.first) : (a.second < b.second);
        });
        for (const std::pair<double, std::uint32_t>& a : additions) {
            if (picks.size() >= budget) {
                break;
            }
            chosen[a.second] = 1;
            picks.push_back(a.second);
        }
    }
    margin = 0.;
    for (std::uint32_t k = 0; k < v.size(); ++k) {
        if (!chosen[k]) {
            margin = std::max(margin, distanceToHull(reduced.vertices, v[k]));
        }
    }

    return true;
} // reduceHull

// Each vertex's neighbours along the hull's edges, sorted; empty when the hull has no edges to
// walk, which makes support queries scan every vertex.
void
hullAdjacency(const Hull& hull,
              std::vector<std::uint32_t>& starts,
              std::vector<std::uint32_t>& adjacency)
{
    const std::size_t n = hull.vertices.size();
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    if (!hull.triangles.empty()) {
        for (const std::array<std::uint32_t, 3>& t : hull.triangles) {
            for (int k = 0; k < 3; ++k) {
                edges.push_back({ t[k], t[(k + 1) % 3] });
                edges.push_back({ t[(k + 1) % 3], t[k] });
            }
        }
    } else if (hull.ring && (n >= 3)) {
        for (std::uint32_t k = 0; k < n; ++k) {
            const std::uint32_t next = std::uint32_t((k + 1) % n);
            edges.push_back({ k, next });
            edges.push_back({ next, k });
        }
    } else {
        return;
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    starts.assign(n + 1, 0);
    for (const std::pair<std::uint32_t, std::uint32_t>& e : edges) {
        ++starts[e.first + 1];
    }
    for (std::size_t k = 0; k < n; ++k) {
        starts[k + 1] += starts[k];
    }
    adjacency.resize(edges.size());
    for (std::size_t k = 0; k < edges.size(); ++k) {
        adjacency[k] = edges[k].second;
    }
}

/**
 * Instances binned by bounding radius into levels a factor of two apart, each level with a grid of
 * cells twice its largest radius, which holds the level's own instances, and a second grid of the
 * same cells holding every smaller instance. An instance finds the neighbours of its own size and
 * smaller in its own level and the larger ones in theirs, so every pair whose spheres touch is seen
 * once from each side and no cell is crowded by shapes much smaller than it.
 **/
class BroadPhase {
public:
    BroadPhase(const std::vector<Vec3>& centres,
               const std::vector<double>& radii)
        : _levelOf(centres.size(), kNoLevel)
    {
        const std::size_t n = centres.size();
        double smallest = std::numeric_limits<double>::infinity();
        double largest = 0.;
        for (std::size_t i = 0; i < n; ++i) {
            if (usable(centres[i], radii[i]) && (radii[i] > 0.)) {
                smallest = std::min(smallest, radii[i]);
                largest = std::max(largest, radii[i]);
            }
        }
        if (!(largest > 0.)) {
            return;
        }
        // Radii far below the largest share the lowest level rather than adding empty ones.
        const double base = std::max(smallest, std::ldexp(largest, -40));
        std::vector<int> level(n, -1);
        int top = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (!usable(centres[i], radii[i])) {
                continue;
            }
            int l = 0;
            if (radii[i] > base) {
                l = std::max(0, int(std::ceil(std::log2(radii[i] / base))));
                while (std::ldexp(base, l) < radii[i]) {
                    ++l;
                }
                while ((l > 0) && (std::ldexp(base, l - 1) >= radii[i])) {
                    --l;
                }
            }
            level[i] = l;
            top = std::max(top, l);
        }
        std::vector<int> rank(top + 1, -1);
        for (std::size_t i = 0; i < n; ++i) {
            if (level[i] >= 0) {
                rank[level[i]] = 0;
            }
        }
        std::vector<int> occupied;
        for (int l = 0; l <= top; ++l) {
            if (rank[l] == 0) {
                rank[l] = int(occupied.size());
                occupied.push_back(l);
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (level[i] >= 0) {
                _levelOf[i] = std::uint8_t(rank[level[i]]);
            }
        }
        _grids.resize(2 * occupied.size());
        for (std::size_t t = 0; t < occupied.size(); ++t) {
            const double cell = 2. * std::ldexp(base, occupied[t]);
            build(_grids[2 * t], centres, cell, [&](std::size_t i) { return std::size_t(_levelOf[i]) == t; });
            if (t > 0) {
                build(_grids[2 * t + 1], centres, cell, [&](std::size_t i) { return std::size_t(_levelOf[i]) < t; });
            }
        }
    }

    struct Grid {
        std::unique_ptr<GeoHashGrid> grid;
        // The instance of each grid entry.
        std::vector<std::uint32_t> ids;
    };

    bool empty() const
    {
        return _grids.empty();
    }

    const std::vector<Grid>& grids() const
    {
        return _grids;
    }

    /** @brief Calls f(g) for the grids holding every possible neighbour of instance i. */
    template <typename F>
    void forEachQueryGrid(std::size_t i,
                          F&& f) const
    {
        const std::uint8_t t = _levelOf[i];
        if (t == kNoLevel) {
            return;
        }
        if (_grids[2 * t + 1].grid) {
            f(2 * std::size_t(t) + 1);
        }
        for (std::size_t u = t; 2 * u < _grids.size(); ++u) {
            f(2 * u);
        }
    }

    /** @brief Calls f(g) for the grids instance i is an entry of. */
    template <typename F>
    void forEachHomeGrid(std::size_t i,
                         F&& f) const
    {
        const std::uint8_t t = _levelOf[i];
        if (t == kNoLevel) {
            return;
        }
        f(2 * std::size_t(t));
        for (std::size_t u = std::size_t(t) + 1; 2 * u < _grids.size(); ++u) {
            f(2 * u + 1);
        }
    }

    /** @brief Calls f(j) for every instance j that might touch instance i, i included. */
    template <typename F>
    void forEachNear(std::size_t i,
                     const Vec3& centre,
                     F&& f) const
    {
        forEachQueryGrid(i, [&](std::size_t g) {
            const Grid& grid = _grids[g];
            grid.grid->forEachNear(centre, [&](std::uint32_t entry) {
                f(grid.ids[entry]);
            });
        });
    }

private:
    static constexpr std::uint8_t kNoLevel = 0xff;

    static bool usable(const Vec3& centre,
                       double radius)
    {
        return isFinite(centre) && std::isfinite(radius) && (radius >= 0.);
    }

    template <typename Member>
    static void build(Grid& out,
                      const std::vector<Vec3>& centres,
                      double cell,
                      const Member& member)
    {
        std::vector<Vec3> positions;
        for (std::size_t i = 0; i < centres.size(); ++i) {
            if (member(i)) {
                out.ids.push_back(std::uint32_t(i));
                positions.push_back(centres[i]);
            }
        }
        if (!positions.empty()) {
            out.grid = std::make_unique<GeoHashGrid>(std::span<const Vec3>(positions), cell);
        }
    }

    std::vector<std::uint8_t> _levelOf;
    std::vector<Grid> _grids;
};

struct BoxFrame {
    std::array<Vec3, 3> axes;
    std::array<double, 3> half;
};
} // anonymous namespace

struct InstanceOverlap::PrototypeShape {
    bool empty = true;
    Vec3 centre { 0., 0., 0. };
    Vec3 half { 0., 0., 0. };
    // The largest distance from the centre to a vertex of the full hull.
    double radius = 0.;
    // The vertices of the hull, reduced when it has too many, or the bounds corners.
    std::vector<Vec3> samples;
    // Each sample's neighbours along the hull edges, as ranges of adjacency; empty when none.
    std::vector<std::uint32_t> adjacencyStarts;
    std::vector<std::uint32_t> adjacency;
    // Distinct outward face normals of the sample hull, and the least and greatest dot product of
    // each with a sample.
    std::vector<Vec3> normals;
    std::vector<double> normalLo;
    std::vector<double> normalHi;
    // How far a vertex of the full hull may lie outside the hull of the samples.
    double margin = 0.;
    // The samples' greatest distance from the centre, plus the margin.
    double reducedRadius = 0.;
};

class InstanceOverlap::Solver {
public:
    Solver(const InstanceOverlap& owner,
           std::span<const Instance> instances,
           double padding,
           std::uint32_t seed,
           int threads)
        : _owner(owner)
        , _instances(instances)
        , _padding(std::max(0., std::isfinite(padding) ? padding : 0.))
        , _seed(seed)
        , _threads(threads)
        , _up(int(owner._upAxis))
    {
        const std::size_t n = instances.size();
        _positions.resize(n);
        _active.assign(n, 0);
        _offsets.assign(n, Vec3 { 0., 0., 0. });
        _radii.assign(n, 0.);
        if (owner._shape == Shape::OrientedBox) {
            _boxes.resize(n);
        }
        if (owner._shape == Shape::ConvexHull) {
            _margins.assign(n, 0.);
        }
        forChunks(n, 4096, _threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                setup(i);
            }
        });
        updateCentres();
    }

    std::size_t size() const
    {
        return _instances.size();
    }

    bool active(std::size_t i) const
    {
        return _active[i] != 0;
    }

    std::vector<Vec3>& positions()
    {
        return _positions;
    }

    // One unit normal or zero per instance, or empty when Push has no surface.
    std::vector<Vec3>& surfaceNormals()
    {
        return _surfaceNormals;
    }

    const std::vector<Vec3>& centres() const
    {
        return _centres;
    }

    const std::vector<double>& radii() const
    {
        return _radii;
    }

    void updateCentres()
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        _centres.resize(_positions.size());
        forChunks(_positions.size(), 8192, _threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                if (!_active[i]) {
                    _centres[i] = { nan, nan, nan };
                    continue;
                }
                Vec3 c = add(_positions[i], _offsets[i]);
                if (_owner._shape == Shape::Footprint) {
                    c[_up] = 0.;
                }
                _centres[i] = c;
            }
        });
    }

    BroadPhase broadPhase() const
    {
        return BroadPhase(_centres, _radii);
    }

    bool overlap(std::size_t i,
                 std::size_t j) const
    {
        if (!_active[i] || !_active[j]) {
            return false;
        }
        const Vec3 d = sub(_centres[j], _centres[i]);
        const double reach = _radii[i] + _radii[j];
        if (!(length2(d) < reach * reach)) {
            return false;
        }
        switch (_owner._shape) {
        case Shape::Sphere:
        case Shape::Footprint:
            return true;
        case Shape::OrientedBox: {
            Vec3 normal;
            double depth;

            return boxSat(i, j, false, Vec3 { 0., 0., 0. }, normal, depth);
        }
        case Shape::ConvexHull:
            return hullsWithin(i, j);
        }

        return false;
    }

    /**
     * The contact normal points from i to j. Pairs are evaluated in one order whichever way they are
     * asked, so i and j always get exactly opposite pushes. With withinSurface and a surface normal
     * at either instance, the normal stays in the plane of the pair's surface normal and depth is
     * the distance along it that separates the pair.
     **/
    bool contact(std::size_t i,
                 std::size_t j,
                 std::uint32_t iteration,
                 bool withinSurface,
                 Vec3& normal,
                 double& depth) const
    {
        if (i > j) {
            const bool hit = contact(j, i, iteration, withinSurface, normal, depth);
            normal = neg(normal);

            return hit;
        }
        if (!_active[i] || !_active[j]) {
            return false;
        }
        const Vec3 d = sub(_centres[j], _centres[i]);
        const double reach = _radii[i] + _radii[j];
        const double d2 = length2(d);
        if (!(d2 < reach * reach)) {
            return false;
        }
        const double dist = std::sqrt(d2);
        const bool coincident = dist <= 1e-12 * reach;
        const Vec3 surface = withinSurface ? pairSurfaceNormal(i, j) : Vec3 { 0., 0., 0. };
        const bool planar = length2(surface) > 0.;
        switch (_owner._shape) {
        case Shape::Sphere:
            if (planar) {
                const double across = dot(d, surface);
                const Vec3 along = tangential(d, surface);
                const double l = length(along);
                normal = l <= 1e-12 * reach ? randomTangent(i, j, iteration, surface) : mul(along, 1. / l);
                depth = std::sqrt(std::max(0., reach * reach - across * across)) - l;

                return true;
            }
            normal = coincident ? randomDirection(i, j, iteration) : mul(d, 1. / dist);
            depth = reach - dist;

            return true;
        case Shape::Footprint:
            normal = coincident ? randomDirection(i, j, iteration) : mul(d, 1. / dist);
            depth = reach - dist;
            if (planar) {
                liftIntoSurface(surface, normal, depth);
            }

            return true;
        case Shape::OrientedBox:
            if (coincident) {
                normal = planar ? randomTangent(i, j, iteration, surface) : randomDirection(i, j, iteration);
                depth = boxRadius(i, normal) + boxRadius(j, normal);

                return depth > 0.;
            }

            return boxSat(i, j, true, surface, normal, depth);
        case Shape::ConvexHull: {
            Vec3 direction;
            if (coincident) {
                direction = planar ? randomTangent(i, j, iteration, surface) : randomDirection(i, j, iteration);
            } else {
                direction = mul(d, 1. / dist);
            }

            return hullContact(i, j, coincident, direction, surface, normal, depth);
        }
        }

        return false;
    } // contact

private:
    void setup(std::size_t i)
    {
        const Instance& in = _instances[i];
        _positions[i] = in.position;
        if (in.prototype >= _owner._prototypes.size()) {
            return;
        }
        const PrototypeShape& proto = _owner._prototypes[in.prototype];
        if (proto.empty || !isFinite(in.position)) {
            return;
        }
        bool zero = true;
        for (double v : in.linear) {
            if (!std::isfinite(v)) {
                return;
            }
            zero = zero && (v == 0.);
        }
        if (zero) {
            return;
        }
        const Mat3& m = in.linear;
        const double halfPad = 0.5 * _padding;
        _offsets[i] = transformed(m, proto.centre);
        switch (_owner._shape) {
        case Shape::OrientedBox: {
            BoxFrame& box = _boxes[i];
            for (int k = 0; k < 3; ++k) {
                const Vec3 c = column(m, k);
                const double l = length(c);
                if (l > 0.) {
                    box.axes[k] = mul(c, 1. / l);
                    box.half[k] = l * proto.half[k] + halfPad;
                } else {
                    box.axes[k] = { 0., 0., 0. };
                    box.half[k] = 0.;
                }
            }
            const Vec3 e0 = mul(box.axes[0], box.half[0]);
            const Vec3 e1 = mul(box.axes[1], box.half[1]);
            const Vec3 e2 = mul(box.axes[2], box.half[2]);
            double r2 = 0.;
            for (int s1 = -1; s1 <= 1; s1 += 2) {
                for (int s2 = -1; s2 <= 1; s2 += 2) {
                    r2 = std::max(r2, length2(add(e0, add(mul(e1, s1), mul(e2, s2)))));
                }
            }
            _radii[i] = std::sqrt(r2);
            break;
        }
        case Shape::Sphere:
            _radii[i] = proto.radius * largestStretch(m) + halfPad;
            break;
        case Shape::ConvexHull:
            _radii[i] = proto.radius * largestStretch(m) + halfPad;
            _margins[i] = proto.margin * largestStretch(m);
            break;
        case Shape::Footprint: {
            double r2 = 0.;
            for (const Vec3& s : proto.samples) {
                Vec3 v = transformed(m, sub(s, proto.centre));
                v[_up] = 0.;
                r2 = std::max(r2, length2(v));
            }
            _radii[i] = std::sqrt(r2) + proto.margin * largestStretch(m) + halfPad;
            break;
        }
        }
        _active[i] = 1;
    } // setup

    Vec3 randomDirection(std::size_t lo,
                         std::size_t hi,
                         std::uint32_t iteration) const
    {
        const std::uint64_t h1 = mix64(mix64(mix64(mix64(_seed) ^ lo) ^ hi) ^ iteration);
        const std::uint64_t h2 = mix64(h1);
        const double phi = kTwoPi * unitDouble(h1);
        if (_owner._shape == Shape::Footprint) {
            Vec3 v { 0., 0., 0. };
            v[(_up + 1) % 3] = std::cos(phi);
            v[(_up + 2) % 3] = std::sin(phi);

            return v;
        }
        const double z = 1. - 2. * unitDouble(h2);
        const double r = std::sqrt(std::max(0., 1. - z * z));

        return { r * std::cos(phi), r * std::sin(phi), z };
    }

    // The mean of the two instances' surface normals, oriented alike first, or zero.
    Vec3 pairSurfaceNormal(std::size_t i,
                           std::size_t j) const
    {
        if (_surfaceNormals.empty()) {
            return { 0., 0., 0. };
        }
        const Vec3& a = _surfaceNormals[i];
        const Vec3& b = _surfaceNormals[j];

        return unitOrZero(dot(a, b) < 0. ? sub(a, b) : add(a, b));
    }

    // A direction in the plane of the unit normal s drawn from the seed, the pair and the iteration.
    Vec3 randomTangent(std::size_t lo,
                       std::size_t hi,
                       std::uint32_t iteration,
                       const Vec3& s) const
    {
        int least = 0;
        for (int k = 1; k < 3; ++k) {
            if (std::abs(s[k]) < std::abs(s[least])) {
                least = k;
            }
        }
        Vec3 axis { 0., 0., 0. };
        axis[least] = 1.;
        const Vec3 e1 = unitOrZero(cross(s, axis));
        const Vec3 e2 = cross(s, e1);
        const double phi = kTwoPi * unitDouble(mix64(mix64(mix64(mix64(_seed) ^ lo) ^ hi) ^ iteration));

        return add(mul(e1, std::cos(phi)), mul(e2, std::sin(phi)));
    }

    /**
     * Footprints overlap in the plane normal to the up axis, so a footprint step keeps its direction
     * there and is tilted into the surface plane, lengthened so that its part in the up plane is
     * still the overlap; a step along a slope would otherwise lose that part to re-projection.
     * Left as is on a surface too near vertical for that.
     **/
    void liftIntoSurface(const Vec3& s,
                         Vec3& normal,
                         double& depth) const
    {
        const double up = s[_up];
        if (std::abs(up) < 0.2) {
            return;
        }
        Vec3 v = normal;
        v[_up] -= dot(normal, s) / up;
        const double l = length(v);
        normal = mul(v, 1. / l);
        depth *= l;
    }

    double boxRadius(std::size_t i,
                     const Vec3& n) const
    {
        const BoxFrame& b = _boxes[i];

        return b.half[0] * std::abs(dot(n, b.axes[0])) + b.half[1] * std::abs(dot(n, b.axes[1])) + b.half[2] * std::abs(dot(n, b.axes[2]));
    }

    /**
     * Separating axes of two parallelepipeds: the face normals of each and the cross products of
     * their edge directions. Overlap is the least penetration over the axes. With a unit surface
     * normal, moving along an axis's part in the surface plane by penetration / |that part| makes
     * the axis separate, so the least of that over the axes is the shortest in-plane separation.
     **/
    bool boxSat(std::size_t i,
                std::size_t j,
                bool wantDepth,
                const Vec3& surface,
                Vec3& normal,
                double& depth) const
    {
        const BoxFrame& a = _boxes[i];
        const BoxFrame& b = _boxes[j];
        const Vec3 d = sub(_centres[j], _centres[i]);
        const bool planar = length2(surface) > 0.;
        double best = std::numeric_limits<double>::infinity();
        Vec3 bestAxis { 0., 0., 0. };
        double best3D = std::numeric_limits<double>::infinity();
        Vec3 bestAxis3D { 0., 0., 0. };

        auto separated = [&](const Vec3& axis, double minLength) {
            const double l = length(axis);
            if (!(l > minLength)) {
                return false;
            }
            const Vec3 n = mul(axis, 1. / l);
            const double s = dot(n, d);
            const double penetration = boxRadius(i, n) + boxRadius(j, n) - std::abs(s);
            if (!(penetration > 0.)) {
                return true;
            }
            if (!wantDepth) {
                return false;
            }
            const Vec3 axis3D = s < 0. ? neg(n) : n;
            if (penetration < best3D) {
                best3D = penetration;
                bestAxis3D = axis3D;
            }
            if (planar) {
                const Vec3 t = tangential(axis3D, surface);
                const double lt = length(t);
                if ((lt > kMinTangent) && (penetration / lt < best)) {
                    best = penetration / lt;
                    bestAxis = mul(t, 1. / lt);
                }
            }

            return false;
        };

        for (int k = 0; k < 3; ++k) {
            if (separated(cross(a.axes[(k + 1) % 3], a.axes[(k + 2) % 3]), 1e-12)) {
                return false;
            }
        }
        for (int k = 0; k < 3; ++k) {
            if (separated(cross(b.axes[(k + 1) % 3], b.axes[(k + 2) % 3]), 1e-12)) {
                return false;
            }
        }
        // Near-parallel edges give an ill-conditioned axis, and the face normals already cover them.
        for (int k = 0; k < 3; ++k) {
            for (int l = 0; l < 3; ++l) {
                if (separated(cross(a.axes[k], b.axes[l]), 1e-6)) {
                    return false;
                }
            }
        }
        if (wantDepth) {
            if (planar && std::isfinite(best)) {
                normal = bestAxis;
                depth = best;
            } else {
                normal = bestAxis3D;
                depth = best3D;
            }
        }

        return true;
    } // boxSat

    // The sample of hull i farthest along a world direction, walking the hull edges from hint, which
    // is left on the answer so the next query along a nearby direction starts close to it.
    Vec3 hullSupport(std::size_t i,
                     const Vec3& direction,
                     std::uint32_t& hint) const
    {
        const Instance& in = _instances[i];
        const PrototypeShape& proto = _owner._prototypes[in.prototype];
        const std::vector<Vec3>& samples = proto.samples;
        const Vec3 local = applyTransposed(in.linear, direction);
        std::uint32_t at = hint < samples.size() ? hint : 0;
        if (proto.adjacencyStarts.empty()) {
            double bestValue = -std::numeric_limits<double>::infinity();
            for (std::uint32_t k = 0; k < samples.size(); ++k) {
                const double v = dot(local, samples[k]);
                if (v > bestValue) {
                    bestValue = v;
                    at = k;
                }
            }
        } else {
            double bestValue = dot(local, samples[at]);
            for (;;) {
                std::uint32_t next = at;
                for (std::uint32_t e = proto.adjacencyStarts[at]; e < proto.adjacencyStarts[at + 1]; ++e) {
                    const std::uint32_t k = proto.adjacency[e];
                    const double v = dot(local, samples[k]);
                    if (v > bestValue) {
                        bestValue = v;
                        next = k;
                    }
                }
                if (next == at) {
                    break;
                }
                at = next;
            }
        }
        hint = at;

        return add(_positions[i], transformed(in.linear, samples[at]));
    }

    // GJK on the Minkowski difference: whether the sample hulls come closer than the padding plus
    // what the reduction of each may have cut off.
    bool hullsWithin(std::size_t i,
                     std::size_t j) const
    {
        const double reach = _padding + _margins[i] + _margins[j];
        const double threshold = reach > 0. ? reach : 1e-12 * (_radii[i] + _radii[j]);
        const double threshold2 = threshold * threshold;
        std::uint32_t hintI = 0, hintJ = 0;
        auto support = [&](const Vec3& dir) {
            return sub(hullSupport(i, dir, hintI), hullSupport(j, neg(dir), hintJ));
        };
        Vec3 start = sub(_centres[i], _centres[j]);
        if (!(length2(start) > 0.)) {
            start = { 1., 0., 0. };
        }
        Simplex s;
        s.p[0] = support(start);
        s.n = 1;
        Vec3 v = s.p[0];
        for (int iteration = 0; iteration < 64; ++iteration) {
            const double vv = length2(v);
            if (vv < threshold2) {
                return true;
            }
            const Vec3 w = support(neg(v));
            const double vw = dot(v, w);
            if ((vw > 0.) && (vw * vw >= threshold2 * vv)) {
                return false;
            }
            if (vv - vw <= 1e-12 * vv) {
                return false;
            }
            for (int k = 0; k < s.n; ++k) {
                if (s.p[k] == w) {
                    return false;
                }
            }
            s.p[s.n++] = w;
            v = closestOnSimplex(s);
            if (s.n == 4) {
                return true;
            }
        }

        return length2(v) < threshold2;
    }

    /**
     * The push that separates hulls i and j, normal from i to j: GJK finds their distance, and when
     * they intersect, the expanding polytope search on the Minkowski difference finds the least
     * translation; the padding and both reduction margins are added either way. False when they are
     * no closer than those. Centres that coincide use a seeded direction instead. With a unit
     * surface normal the translation stays in its plane: the polytope search then finds the least
     * translation within the plane, and hulls closer than the padding without touching move along
     * the in-plane part of their closest direction, or by the face normals when that part is short.
     **/
    bool hullContact(std::size_t i,
                     std::size_t j,
                     bool coincident,
                     const Vec3& direction,
                     const Vec3& surface,
                     Vec3& normal,
                     double& depth) const
    {
        const bool planar = length2(surface) > 0.;
        const double reach = _padding + _margins[i] + _margins[j];
        const double threshold = reach > 0. ? reach : 1e-12 * (_radii[i] + _radii[j]);
        const double threshold2 = threshold * threshold;
        const double tiny = 1e-12 * (_radii[i] + _radii[j]);
        std::uint32_t hintI = 0, hintJ = 0;
        auto support = [&](const Vec3& dir) {
            return sub(hullSupport(i, dir, hintI), hullSupport(j, neg(dir), hintJ));
        };
        Vec3 start = sub(_centres[i], _centres[j]);
        if (!(length2(start) > 0.)) {
            start = { 1., 0., 0. };
        }
        Simplex s;
        s.p[0] = support(start);
        s.n = 1;
        Vec3 v = s.p[0];
        bool intersecting = false;
        for (int iteration = 0; iteration < 128; ++iteration) {
            const double vv = length2(v);
            if (vv <= tiny * tiny) {
                intersecting = true;
                break;
            }
            const Vec3 w = support(neg(v));
            const double vw = dot(v, w);
            if ((vw > 0.) && (vw * vw >= threshold2 * vv)) {
                return false;
            }
            bool repeated = vv - vw <= 1e-12 * vv;
            for (int k = 0; k < s.n; ++k) {
                repeated = repeated || (s.p[k] == w);
            }
            if (repeated) {
                break;
            }
            s.p[s.n++] = w;
            v = closestOnSimplex(s);
            if (s.n == 4) {
                intersecting = true;
                break;
            }
        }
        if (!intersecting) {
            const double vv = length2(v);
            if (!(vv < threshold2)) {
                return false;
            }
            if (coincident) {
                normal = direction;
                depth = std::max(0., axisOverlap(i, j, direction) + reach);

                return true;
            }
            const double l = std::sqrt(vv);
            normal = mul(v, -1. / l);
            depth = std::max(0., reach - l);
            if (planar) {
                const Vec3 t = tangential(normal, surface);
                const double lt = length(t);
                const double alongClosest = lt > kMinTangent ? depth / lt : std::numeric_limits<double>::infinity();
                if (lt < 0.5) {
                    hullSeparation(i, j, direction, surface, normal, depth);
                    if (alongClosest < depth) {
                        normal = mul(t, 1. / lt);
                        depth = alongClosest;
                    }
                } else {
                    normal = mul(t, 1. / lt);
                    depth = alongClosest;
                }
            }

            return true;
        }
        if (coincident) {
            normal = direction;
            depth = std::max(0., axisOverlap(i, j, direction) + reach);

            return true;
        }
        double penetration = 0.;
        if (!expandPolytope(s, support, tiny, 1e-7 * (_radii[i] + _radii[j]), surface, normal, penetration)) {
            hullSeparation(i, j, direction, surface, normal, depth);

            return true;
        }
        if (planar) {
            const Vec3 t = tangential(normal, surface);
            const double lt = length(t);
            normal = mul(t, 1. / lt);
            depth = (penetration + reach) / lt;

            return true;
        }
        depth = penetration + reach;

        return true;
    } // hullContact

    // How far the sample hulls of i and j overlap along a unit direction from i to j.
    double axisOverlap(std::size_t i,
                       std::size_t j,
                       const Vec3& n) const
    {
        std::uint32_t hintI = 0, hintJ = 0;

        return dot(n, hullSupport(i, n, hintI)) - dot(n, hullSupport(j, neg(n), hintJ));
    }

    /**
     * Grows the simplex GJK ended on into a tetrahedron around the origin, then repeatedly pushes
     * out the polytope face nearest the origin to the support point along its normal until that
     * gains no more than the accuracy; the face's normal and distance are then the least
     * translation, short by at most the accuracy. False when the
     * Minkowski difference is flat, so no tetrahedron exists.
     *
     * With a unit surface normal the face pushed out is instead the one least distance / |in-plane
     * part of its normal| away: the polytope's slice through the surface plane is the intersection
     * of its faces' half planes there, so that is the least in-plane translation out of the
     * polytope, and it bounds the Minkowski difference's from below as the plain distance does. The
     * face's normal is returned with the Minkowski difference's support along it as penetration, so
     * the in-plane step it gives always separates; a face whose normal has no in-plane part to
     * speak of is never picked, and false is returned when no face is left.
     **/
    template <typename Support>
    static bool expandPolytope(Simplex s,
                               const Support& support,
                               double tiny,
                               double accuracy,
                               const Vec3& surface,
                               Vec3& normal,
                               double& penetration)
    {
        const bool planar = length2(surface) > 0.;
        const std::array<Vec3, 6> axes { { { 1., 0., 0. }, { -1., 0., 0. }, { 0., 1., 0. }, { 0., -1., 0. }, { 0., 0., 1. }, { 0., 0., -1. } } };
        auto distinct = [&](const Vec3& w) {
            for (int k = 0; k < s.n; ++k) {
                if (length2(sub(w, s.p[k])) <= tiny * tiny) {
                    return false;
                }
            }

            return true;
        };
        if (s.n == 1) {
            for (const Vec3& a : axes) {
                const Vec3 w = support(a);
                if (distinct(w)) {
                    s.p[s.n++] = w;
                    break;
                }
            }
        }
        if (s.n == 2) {
            const Vec3 e = sub(s.p[1], s.p[0]);
            for (const Vec3& a : axes) {
                const Vec3 dir = cross(e, a);
                if (!(length2(dir) > 0.)) {
                    continue;
                }
                const Vec3 w = support(dir);
                if (length2(cross(sub(w, s.p[0]), e)) > tiny * tiny * length2(e)) {
                    s.p[s.n++] = w;
                    break;
                }
            }
        }
        if (s.n == 3) {
            const Vec3 n = cross(sub(s.p[1], s.p[0]), sub(s.p[2], s.p[0]));
            for (const Vec3& dir : { n, neg(n) }) {
                const Vec3 w = support(dir);
                if (std::abs(dot(sub(w, s.p[0]), n)) > tiny * std::sqrt(length2(n))) {
                    s.p[s.n++] = w;
                    break;
                }
            }
        }
        if (s.n != 4) {
            return false;
        }

        struct Face {
            std::array<std::uint32_t, 3> v;
            Vec3 n;
            double d;
            // What the search minimises: d, or d over the in-plane part of n with a surface.
            double cost;
            bool alive;
        };
        std::vector<Vec3> points(s.p.begin(), s.p.end());
        std::vector<Face> faces;
        auto addFace = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
            const Vec3 n = cross(sub(points[b], points[a]), sub(points[c], points[a]));
            const double l = length(n);
            Face f { { a, b, c }, { 0., 0., 0. }, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), true };
            if (l > 0.) {
                f.n = mul(n, 1. / l);
                f.d = dot(f.n, points[a]);
                f.cost = f.d;
                if (planar) {
                    const double lt = length(tangential(f.n, surface));
                    f.cost = lt > kMinTangent ? f.d / lt : std::numeric_limits<double>::infinity();
                }
            }
            faces.push_back(f);
        };
        const std::array<std::array<std::uint32_t, 4>, 4> tetra { { { 0, 1, 2, 3 }, { 0, 3, 1, 2 }, { 0, 2, 3, 1 }, { 1, 3, 2, 0 } } };
        for (const std::array<std::uint32_t, 4>& t : tetra) {
            const Vec3 n = cross(sub(points[t[1]], points[t[0]]), sub(points[t[2]], points[t[0]]));
            if (dot(n, sub(points[t[3]], points[t[0]])) > 0.) {
                addFace(t[0], t[2], t[1]);
            } else {
                addFace(t[0], t[1], t[2]);
            }
        }

        std::vector<std::pair<std::uint32_t, std::uint32_t>> horizon;
        std::size_t best = 0;
        double reached = std::numeric_limits<double>::quiet_NaN();
        for (int iteration = 0; iteration < 128; ++iteration) {
            best = faces.size();
            for (std::size_t f = 0; f < faces.size(); ++f) {
                if (faces[f].alive && ((best == faces.size()) || (faces[f].cost < faces[best].cost))) {
                    best = f;
                }
            }
            if ((best == faces.size()) || !std::isfinite(faces[best].cost)) {
                return false;
            }
            const Vec3 w = support(faces[best].n);
            const double gain = dot(w, faces[best].n) - faces[best].d;
            if (gain <= accuracy) {
                reached = dot(w, faces[best].n);
                break;
            }
            const std::uint32_t added = std::uint32_t(points.size());
            points.push_back(w);
            horizon.clear();
            for (Face& f : faces) {
                if (!f.alive || !(dot(f.n, w) - f.d > 0.)) {
                    continue;
                }
                f.alive = false;
                for (int k = 0; k < 3; ++k) {
                    const std::pair<std::uint32_t, std::uint32_t> e { f.v[k], f.v[(k + 1) % 3] };
                    const auto reverse = std::find(horizon.begin(), horizon.end(), std::make_pair(e.second, e.first));
                    if (reverse != horizon.end()) {
                        horizon.erase(reverse);
                    } else {
                        horizon.push_back(e);
                    }
                }
            }
            for (const std::pair<std::uint32_t, std::uint32_t>& e : horizon) {
                addFace(e.first, e.second, added);
            }
        }
        normal = faces[best].n;
        if (planar) {
            penetration = std::max(0., std::isnan(reached) ? dot(support(normal), normal) : reached);
        } else {
            penetration = std::max(0., faces[best].d);
        }

        return true;
    } // expandPolytope

    /**
     * The least overlap of the two hulls' extents over the centre direction and the face normals of
     * both. A hull's extent along its own face normal comes from the prototype's precomputed range:
     * the world normal u = cof(L) n / |cof(L) n| gives u . L p = det(L) / |cof(L) n| * (n . p).
     * With a unit surface normal each axis costs the overlap plus padding and margins over the
     * length of its in-plane part, the in-plane centre direction is an axis too, and the result is
     * the least of those along that part.
     **/
    void hullSeparation(std::size_t i,
                        std::size_t j,
                        const Vec3& centreDirection,
                        const Vec3& surface,
                        Vec3& normal,
                        double& depth) const
    {
        const bool planar = length2(surface) > 0.;
        const double reach = _padding + _margins[i] + _margins[j];
        double best = std::numeric_limits<double>::infinity();
        Vec3 bestAxis = planar ? unitOrZero(tangential(centreDirection, surface)) : centreDirection;
        std::uint32_t hints[2][2] = { { 0, 0 }, { 0, 0 } };
        auto supportRange = [&](int side, const Vec3& n, double& lo, double& hi) {
            const std::size_t k = side == 0 ? i : j;
            hi = dot(n, hullSupport(k, n, hints[side][0]));
            lo = -dot(neg(n), hullSupport(k, neg(n), hints[side][1]));
        };
        auto consider = [&](const Vec3& n, double loA, double hiA, double loB, double hiB) {
            double forward = hiA - loB + reach;
            double backward = hiB - loA + reach;
            Vec3 along = n;
            if (planar) {
                const Vec3 t = tangential(n, surface);
                const double lt = length(t);
                if (!(lt > kMinTangent)) {
                    return;
                }
                along = mul(t, 1. / lt);
                forward /= lt;
                backward /= lt;
            }
            if (forward <= backward) {
                if (forward < best) {
                    best = forward;
                    bestAxis = along;
                }
            } else if (backward < best) {
                best = backward;
                bestAxis = neg(along);
            }
        };
        auto considerDirection = [&](const Vec3& direction) {
            const double l = length(direction);
            if (l > 0.) {
                const Vec3 n = mul(direction, 1. / l);
                double loA, hiA, loB, hiB;
                supportRange(0, n, loA, hiA);
                supportRange(1, n, loB, hiB);
                consider(n, loA, hiA, loB, hiB);
            }
        };
        considerDirection(centreDirection);
        if (planar) {
            considerDirection(tangential(centreDirection, surface));
        }
        for (int side = 0; side < 2; ++side) {
            const std::size_t k = side == 0 ? i : j;
            const Instance& in = _instances[k];
            const PrototypeShape& proto = _owner._prototypes[in.prototype];
            const Mat3& m = in.linear;
            const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
            for (std::size_t f = 0; f < proto.normals.size(); ++f) {
                const Vec3 axis = applyCofactor(m, proto.normals[f]);
                const double l = length(axis);
                if (!(l > 0.)) {
                    continue;
                }
                const Vec3 n = mul(axis, 1. / l);
                const double scale = det / l;
                const double base = dot(n, _positions[k]);
                double ownLo = base + scale * proto.normalLo[f];
                double ownHi = base + scale * proto.normalHi[f];
                if (ownLo > ownHi) {
                    std::swap(ownLo, ownHi);
                }
                double otherLo, otherHi;
                supportRange(1 - side, n, otherLo, otherHi);
                if (side == 0) {
                    consider(n, ownLo, ownHi, otherLo, otherHi);
                } else {
                    consider(n, otherLo, otherHi, ownLo, ownHi);
                }
            }
        }
        normal = bestAxis;
        depth = std::isfinite(best) ? std::max(0., best) : 0.;
    }

    const InstanceOverlap& _owner;
    std::span<const Instance> _instances;
    double _padding;
    std::uint32_t _seed;
    int _threads;
    int _up;
    std::vector<Vec3> _positions;
    std::vector<std::uint8_t> _active;
    std::vector<Vec3> _offsets;
    std::vector<Vec3> _centres;
    std::vector<double> _radii;
    std::vector<BoxFrame> _boxes;
    // Per instance, the prototype's hull reduction margin under the instance's stretch.
    std::vector<double> _margins;
    std::vector<Vec3> _surfaceNormals;
};

namespace {
/**
 * Keeps the instances of @p order in turn unless one conflicts with an instance kept before it,
 * which is the sequential greedy result. Blocks of the order are first tested in parallel against
 * the instances kept by earlier blocks; only the survivors are then tested, in order, against the
 * ones kept earlier in their own block. A kept instance is recorded in every broad-phase grid it is
 * an entry of, each cell's kept instances filling the cell's own range of the entries, so a test
 * reads only kept instances however dense the cell is.
 **/
template <typename Conflict>
bool
greedyKeep(const BroadPhase& broad,
           const std::vector<Vec3>& centres,
           const std::vector<double>& radii,
           const std::vector<std::uint32_t>& order,
           const Conflict& conflict,
           int threads,
           const std::function<bool()>& abortRequested,
           std::vector<std::uint8_t>& removed,
           std::uint64_t& pairsTested)
{
    struct Cell {
        std::uint32_t keptCount = 0;
        std::uint32_t blockStamp = 0;
        std::uint32_t blockBase = 0;
    };
    // The bounding sphere sits beside the instance number so most rejections read no other memory.
    struct Kept {
        Vec3 centre;
        double radius;
        std::uint32_t instance;
    };
    struct GridState {
        std::vector<Cell> cells;
        std::vector<Kept> kept;
    };
    const std::vector<BroadPhase::Grid>& grids = broad.grids();
    std::vector<GridState> states(grids.size());
    for (std::size_t g = 0; g < grids.size(); ++g) {
        if (grids[g].grid) {
            states[g].cells.resize(grids[g].grid->cellCount());
            states[g].kept.resize(grids[g].grid->size());
        }
    }
    auto forEachCellNear = [&](const GeoHashGrid& grid, const Vec3& centre, auto&& f) {
        const std::array<std::int64_t, 3> xyz = grid.cellOf(centre);
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const std::size_t cell = grid.findCell(GeoHashGrid::cellKey(xyz[0] + dx, xyz[1] + dy, xyz[2] + dz));
                    if ((cell != GeoHashGrid::kNoCell) && !f(cell)) {
                        return false;
                    }
                }
            }
        }

        return true;
    };
    // Whether instance i conflicts with a kept instance of the cells around it; with sameBlock,
    // only with those kept earlier in the current block.
    auto hitsKept = [&](std::uint32_t i, std::uint32_t block, bool sameBlock, std::uint64_t& tested) {
        bool hit = false;
        broad.forEachQueryGrid(i, [&](std::size_t g) {
            if (hit) {
                return;
            }
            const GeoHashGrid& grid = *grids[g].grid;
            const std::vector<std::uint32_t>& starts = grid.cellStarts();
            const GridState& state = states[g];
            forEachCellNear(grid, centres[i], [&](std::size_t c) {
                const Cell& cell = state.cells[c];
                std::uint32_t first = 0;
                if (sameBlock) {
                    if (cell.blockStamp != block) {
                        return true;
                    }
                    first = cell.blockBase;
                }
                for (std::uint32_t s = starts[c] + first, e = starts[c] + cell.keptCount; s < e; ++s) {
                    const Kept& k = state.kept[s];
                    ++tested;
                    const Vec3 d = sub(k.centre, centres[i]);
                    const double reach = k.radius + radii[i];
                    if ((length2(d) < reach * reach) && conflict(i, k.instance)) {
                        hit = true;

                        return false;
                    }
                }

                return true;
            });
        });

        return hit;
    };

    const std::size_t blockSize = 16384;
    std::vector<std::uint8_t> rejected(blockSize);
    std::vector<std::uint64_t> chunkTested;
    std::uint32_t block = 0;
    for (std::size_t blockStart = 0; blockStart < order.size(); blockStart += blockSize) {
        if (abortRequested && abortRequested()) {
            return false;
        }
        ++block;
        const std::size_t blockEnd = std::min(order.size(), blockStart + blockSize);
        const std::size_t chunk = 256;
        chunkTested.assign((blockEnd - blockStart + chunk - 1) / chunk, 0);
        forChunks(blockEnd - blockStart, chunk, threads, [&](std::size_t begin, std::size_t end) {
            std::uint64_t tested = 0;
            for (std::size_t k = begin; k < end; ++k) {
                rejected[k] = hitsKept(order[blockStart + k], block, false, tested) ? 1 : 0;
            }
            chunkTested[begin / chunk] += tested;
        });
        for (std::uint64_t t : chunkTested) {
            pairsTested += t;
        }
        for (std::size_t k = blockStart; k < blockEnd; ++k) {
            const std::uint32_t i = order[k];
            if (rejected[k - blockStart] || hitsKept(i, block, true, pairsTested)) {
                removed[i] = 1;
                continue;
            }
            broad.forEachHomeGrid(i, [&](std::size_t g) {
                const GeoHashGrid& grid = *grids[g].grid;
                const std::array<std::int64_t, 3> xyz = grid.cellOf(centres[i]);
                const std::size_t c = grid.findCell(GeoHashGrid::cellKey(xyz[0], xyz[1], xyz[2]));
                GridState& state = states[g];
                Cell& home = state.cells[c];
                if (home.blockStamp != block) {
                    home.blockStamp = block;
                    home.blockBase = home.keptCount;
                }
                state.kept[grid.cellStarts()[c] + home.keptCount++] = Kept { centres[i], radii[i], i };
            });
        }
    }

    return true;
} // greedyKeep

InstanceOverlap::Result
abortedResult()
{
    InstanceOverlap::Result result;
    result.aborted = true;

    return result;
}

std::vector<std::uint32_t>
priorityOrder(const std::vector<std::uint32_t>& candidates,
              const InstanceOverlap::Options& options)
{
    std::vector<std::uint32_t> order = candidates;
    switch (options.priority) {
    case InstanceOverlap::Priority::Random: {
        const std::uint64_t salt = mix64(options.seed);
        std::vector<std::pair<std::uint64_t, std::uint32_t>> keyed(order.size());
        for (std::size_t k = 0; k < order.size(); ++k) {
            keyed[k] = { mix64(salt ^ order[k]), order[k] };
        }
        std::sort(keyed.begin(), keyed.end());
        for (std::size_t k = 0; k < order.size(); ++k) {
            order[k] = keyed[k].second;
        }
        break;
    }
    case InstanceOverlap::Priority::Ascending:
    case InstanceOverlap::Priority::Descending: {
        const bool descending = options.priority == InstanceOverlap::Priority::Descending;
        const std::span<const double> values = options.priorityValues;
        std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
            const double va = values[a], vb = values[b];
            const bool nanA = std::isnan(va), nanB = std::isnan(vb);
            if (nanA != nanB) {
                return nanB;
            }
            if (!nanA && (va != vb)) {
                return descending ? (va > vb) : (va < vb);
            }
            return a < b;
        });
        break;
    }
    }

    return order;
}
} // anonymous namespace

InstanceOverlap::Prototype
InstanceOverlap::Prototype::fromPoints(std::vector<Vec3> points)
{
    Prototype p;
    const double inf = std::numeric_limits<double>::infinity();
    p.boundsMin = { inf, inf, inf };
    p.boundsMax = { -inf, -inf, -inf };
    for (const Vec3& v : points) {
        if (!isFinite(v)) {
            continue;
        }
        for (int a = 0; a < 3; ++a) {
            p.boundsMin[a] = std::min(p.boundsMin[a], v[a]);
            p.boundsMax[a] = std::max(p.boundsMax[a], v[a]);
        }
    }
    p.points = std::move(points);

    return p;
}

InstanceOverlap::Instance
InstanceOverlap::Instance::fromOrientScale(const Vec3& position,
                                           const std::array<double, 4>& orient,
                                           const Vec3& scale,
                                           double pscale,
                                           std::uint32_t prototype)
{
    double x = orient[0], y = orient[1], z = orient[2], w = orient[3];
    const double l = std::sqrt(x * x + y * y + z * z + w * w);
    Mat3 r { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    if (l > 0.) {
        x /= l;
        y /= l;
        z /= l;
        w /= l;
        r = { 1. - 2. * (y * y + z * z), 2. * (x * y - z * w), 2. * (x * z + y * w),
              2. * (x * y + z * w), 1. - 2. * (x * x + z * z), 2. * (y * z - x * w),
              2. * (x * z - y * w), 2. * (y * z + x * w), 1. - 2. * (x * x + y * y) };
    }
    Instance in;
    in.position = position;
    in.prototype = prototype;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            in.linear[row * 3 + col] = r[row * 3 + col] * scale[col] * pscale;
        }
    }

    return in;
}

InstanceOverlap::InstanceOverlap(std::span<const Prototype> prototypes,
                                 Shape shape,
                                 UpAxis upAxis)
    : _shape(shape)
    , _upAxis(upAxis)
    , _prototypes(prototypes.size())
{
    for (std::size_t k = 0; k < prototypes.size(); ++k) {
        const Prototype& in = prototypes[k];
        PrototypeShape& out = _prototypes[k];
        bool empty = !isFinite(in.boundsMin) || !isFinite(in.boundsMax);
        for (int a = 0; a < 3 && !empty; ++a) {
            empty = in.boundsMin[a] > in.boundsMax[a];
        }
        if (empty) {
            continue;
        }
        out.empty = false;
        out.centre = mul(add(in.boundsMin, in.boundsMax), 0.5);
        out.half = mul(sub(in.boundsMax, in.boundsMin), 0.5);
        out.radius = length(out.half);
        if (shape == Shape::OrientedBox) {
            continue;
        }
        std::vector<Vec3> points;
        points.reserve(in.points.size());
        for (const Vec3& p : in.points) {
            if (isFinite(p)) {
                points.push_back(p);
            }
        }
        if (points.empty()) {
            for (int corner = 0; corner < 8; ++corner) {
                points.push_back({ (corner & 1) ? in.boundsMax[0] : in.boundsMin[0], (corner & 2) ? in.boundsMax[1] : in.boundsMin[1],
                                   (corner & 4) ? in.boundsMax[2] : in.boundsMin[2] });
            }
        }
        Hull hull = QuickHull(std::move(points)).build(false);
        double r2 = 0.;
        for (const Vec3& v : hull.vertices) {
            r2 = std::max(r2, length2(sub(v, out.centre)));
        }
        out.radius = std::sqrt(r2);
        if ((hull.vertices.size() > kMaxHullVertices) && !hull.triangles.empty()) {
            Hull reduced;
            double margin = 0.;
            if (reduceHull(hull, out.radius, reduced, margin)) {
                hull = std::move(reduced);
                out.margin = margin;
            }
        }
        if (hull.triangles.empty()) {
            std::vector<Vec3> vertices = hull.vertices;
            hull = QuickHull(std::move(vertices)).build(true);
        } else {
            for (const Vec3& n : hull.triangleNormals) {
                if (length2(n) > 0.) {
                    addDistinctNormal(hull.normals, n);
                }
            }
        }
        hullAdjacency(hull, out.adjacencyStarts, out.adjacency);
        out.samples = std::move(hull.vertices);
        out.normals = std::move(hull.normals);
        for (const Vec3& n : out.normals) {
            double lo = std::numeric_limits<double>::infinity();
            double hi = -lo;
            for (const Vec3& v : out.samples) {
                lo = std::min(lo, dot(n, v));
                hi = std::max(hi, dot(n, v));
            }
            out.normalLo.push_back(lo);
            out.normalHi.push_back(hi);
        }
        double reduced2 = 0.;
        for (const Vec3& v : out.samples) {
            reduced2 = std::max(reduced2, length2(sub(v, out.centre)));
        }
        out.reducedRadius = std::sqrt(reduced2) + out.margin;
    }
}

InstanceOverlap::~InstanceOverlap() = default;

std::size_t
InstanceOverlap::prototypeCount() const
{
    return _prototypes.size();
}

bool
InstanceOverlap::overlaps(const Instance& a,
                          const Instance& b,
                          double padding) const
{
    const std::array<Instance, 2> pair { a, b };
    const Solver solver(*this, pair, padding, 0, 1);

    return solver.overlap(0, 1);
}

bool
InstanceOverlap::contact(const Instance& a,
                         const Instance& b,
                         double padding,
                         Vec3& normal,
                         double& depth,
                         std::uint32_t seed,
                         const Vec3& surfaceNormal) const
{
    const std::array<Instance, 2> pair { a, b };
    Solver solver(*this, pair, padding, seed, 1);
    const Vec3 surface = unitOrZero(surfaceNormal);
    if (length2(surface) > 0.) {
        solver.surfaceNormals().assign(2, surface);
    }

    return solver.contact(0, 1, 0, true, normal, depth);
}

InstanceOverlap::Result
InstanceOverlap::run(std::span<const Instance> instances,
                     const Options& options) const
{
    const std::size_t n = instances.size();
    if (n >= std::size_t(std::numeric_limits<std::uint32_t>::max())) {
        throw std::invalid_argument("InstanceOverlap: 2^32 or more instances");
    }
    if ((options.priority != Priority::Random) && (options.priorityValues.size() != n)) {
        throw std::invalid_argument("InstanceOverlap: an attribute priority needs one priority value per instance");
    }
    const int threads = resolveThreads(options.maxThreads);
    const std::function<bool()>& abortRequested = options.abortRequested;

    Result result;
    Solver solver(*this, instances, options.padding, options.seed, threads);
    result.removed.assign(n, 0);
    result.moved.assign(n, 0);

    std::vector<std::uint32_t> candidates;
    candidates.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (solver.active(i)) {
            candidates.push_back(std::uint32_t(i));
        }
    }

    if (options.mode == Mode::Remove) {
        const BroadPhase broad = solver.broadPhase();
        if (!broad.empty()) {
            const auto conflict = [&](std::size_t i, std::size_t j) {
                return solver.overlap(i, j);
            };
            if (!greedyKeep(broad, solver.centres(), solver.radii(), priorityOrder(candidates, options), conflict, threads, abortRequested, result.removed, result.pairsTested)) {
                return abortedResult();
            }
        }
        result.positions = solver.positions();

        return result;
    }

    // Visits the candidates in blocks, each split across the threads, polling for an abort between
    // blocks on this thread only; returns false on an abort.
    const std::size_t sweepBlock = 65536;
    const std::size_t sweepChunk = 1024;
    std::vector<std::uint64_t> chunkTested;
    auto sweep = [&](const std::function<void(std::uint32_t, std::uint64_t&)>& visit) {
        for (std::size_t blockStart = 0; blockStart < candidates.size(); blockStart += sweepBlock) {
            if (abortRequested && abortRequested()) {
                return false;
            }
            const std::size_t blockEnd = std::min(candidates.size(), blockStart + sweepBlock);
            chunkTested.assign((blockEnd - blockStart + sweepChunk - 1) / sweepChunk, 0);
            forChunks(blockEnd - blockStart, sweepChunk, threads, [&](std::size_t begin, std::size_t end) {
                std::uint64_t tested = 0;
                for (std::size_t k = begin; k < end; ++k) {
                    visit(candidates[blockStart + k], tested);
                }
                chunkTested[begin / sweepChunk] += tested;
            });
            for (std::uint64_t t : chunkTested) {
                result.pairsTested += t;
            }
        }

        return true;
    };

    const double tolerance = std::max(0., options.tolerance);
    std::vector<Vec3>& positions = solver.positions();
    std::vector<Vec3>& surfaceNormals = solver.surfaceNormals();
    if (options.reproject) {
        surfaceNormals.assign(n, Vec3 { 0., 0., 0. });
        const bool swept = sweep([&](std::uint32_t i, std::uint64_t&) {
            surfaceNormals[i] = unitOrZero(options.reproject(i, positions[i]).normal);
        });
        if (!swept) {
            return abortedResult();
        }
    }
    std::vector<Vec3> push(n);
    std::vector<std::uint8_t> pushed(n);
    for (int iteration = 0; iteration < options.iterations; ++iteration) {
        if (abortRequested && abortRequested()) {
            return abortedResult();
        }
        const BroadPhase broad = solver.broadPhase();
        if (broad.empty()) {
            break;
        }
        const std::vector<Vec3>& centres = solver.centres();
        const bool swept = sweep([&](std::uint32_t i, std::uint64_t& tested) {
            Vec3 sum { 0., 0., 0. };
            bool hit = false;
            broad.forEachNear(i, centres[i], [&](std::uint32_t j) {
                if (j == i) {
                    return;
                }
                ++tested;
                Vec3 normal;
                double depth;
                if (solver.contact(i, j, std::uint32_t(iteration), true, normal, depth) && (depth > 0.)) {
                    sum = sub(sum, mul(normal, 0.5 * (depth + tolerance)));
                    hit = true;
                }
            });
            push[i] = sum;
            pushed[i] = hit ? 1 : 0;
        });
        if (!swept) {
            return abortedResult();
        }
        bool any = false;
        for (std::uint32_t i : candidates) {
            any = any || (pushed[i] != 0);
        }
        if (!any) {
            break;
        }
        forChunks(candidates.size(), 1024, threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                const std::uint32_t i = candidates[k];
                if (!pushed[i]) {
                    continue;
                }
                const Vec3 p = add(positions[i], push[i]);
                if (options.reproject) {
                    const SurfacePoint onSurface = options.reproject(i, p);
                    positions[i] = onSurface.position;
                    surfaceNormals[i] = unitOrZero(onSurface.normal);
                } else {
                    positions[i] = p;
                }
            }
        });
        solver.updateCentres();
        result.iterationsRun = iteration + 1;
    }

    const BroadPhase broad = solver.broadPhase();
    if (!broad.empty()) {
        const std::uint32_t finalIteration = std::uint32_t(std::max(0, options.iterations));
        const auto leftover = [&](std::size_t i, std::size_t j) {
            Vec3 normal;
            double depth;

            return solver.contact(i, j, finalIteration, false, normal, depth) && (depth > tolerance);
        };
        const std::vector<Vec3>& centres = solver.centres();
        std::vector<std::uint8_t> isLeftover(n, 0);
        const bool swept = sweep([&](std::uint32_t i, std::uint64_t& tested) {
            bool hit = false;
            broad.forEachNear(i, centres[i], [&](std::uint32_t j) {
                if (!hit && (j != i)) {
                    ++tested;
                    hit = leftover(i, j);
                }
            });
            isLeftover[i] = hit ? 1 : 0;
        });
        if (!swept) {
            return abortedResult();
        }
        for (std::uint32_t i : candidates) {
            if (isLeftover[i]) {
                result.leftovers.push_back(i);
            }
        }
        if ((options.leftoverAction == LeftoverAction::Remove) && !result.leftovers.empty()) {
            if (!greedyKeep(broad, centres, solver.radii(), priorityOrder(result.leftovers, options), leftover, threads, abortRequested, result.removed, result.pairsTested)) {
                return abortedResult();
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        result.moved[i] = (positions[i] != instances[i].position) ? 1 : 0;
    }
    result.positions = positions;

    return result;
} // run

NATRON_NAMESPACE_EXIT
