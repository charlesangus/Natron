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
    std::vector<Vec3> normals;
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
           const Vec3& u)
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
    hull.normals.push_back(n);
    hull.normals.push_back(neg(n));
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const Vec3& a = pts[chain[i]];
        const Vec3& b = pts[chain[(i + 1) % chain.size()]];
        hull.vertices.push_back(a);
        const Vec3 outward = cross(sub(b, a), n);
        const double l = length(outward);
        if (l > 0.) {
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

    Hull build()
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
            hull.normals.push_back(dir);
            hull.normals.push_back(neg(dir));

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
            return planarHull(_pts, n, dir);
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
            if (length2(f.n) > 0.) {
                addDistinctNormal(hull.normals, f.n);
            }
        }
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        for (std::size_t i : used) {
            hull.vertices.push_back(_pts[i]);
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

struct BoxFrame {
    std::array<Vec3, 3> axes;
    std::array<double, 3> half;
};
} // anonymous namespace

struct InstanceOverlap::PrototypeShape {
    bool empty = true;
    Vec3 centre { 0., 0., 0. };
    Vec3 half { 0., 0., 0. };
    // The largest distance from the centre to a sample.
    double radius = 0.;
    // Hull vertices, or the bounds corners.
    std::vector<Vec3> samples;
    std::vector<Vec3> normals;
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
        forChunks(n, 4096, _threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                setup(i);
            }
        });
        for (std::size_t i = 0; i < n; ++i) {
            if (_active[i]) {
                _maxRadius = std::max(_maxRadius, _radii[i]);
            }
        }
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

    // Cells at least as wide as the largest pair of radii, so every overlapping pair shares a cell
    // or neighbouring cells; null when no shape has any extent and so nothing can overlap.
    std::unique_ptr<GeoHashGrid> makeGrid() const
    {
        if (!(_maxRadius > 0.) || !std::isfinite(_maxRadius)) {
            return std::unique_ptr<GeoHashGrid>();
        }

        return std::make_unique<GeoHashGrid>(std::span<const Vec3>(_centres), 2. * _maxRadius);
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

            return boxSat(i, j, false, normal, depth);
        }
        case Shape::ConvexHull:
            return hullsWithin(i, j);
        }

        return false;
    }

    /**
     * The contact normal points from i to j. Pairs are evaluated in one order whichever way they are
     * asked, so i and j always get exactly opposite pushes.
     **/
    bool contact(std::size_t i,
                 std::size_t j,
                 std::uint32_t iteration,
                 Vec3& normal,
                 double& depth) const
    {
        if (i > j) {
            const bool hit = contact(j, i, iteration, normal, depth);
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
        switch (_owner._shape) {
        case Shape::Sphere:
        case Shape::Footprint:
            normal = coincident ? randomDirection(i, j, iteration) : mul(d, 1. / dist);
            depth = reach - dist;

            return true;
        case Shape::OrientedBox:
            if (coincident) {
                normal = randomDirection(i, j, iteration);
                depth = boxRadius(i, normal) + boxRadius(j, normal);

                return depth > 0.;
            }

            return boxSat(i, j, true, normal, depth);
        case Shape::ConvexHull:
            if (!hullsWithin(i, j)) {
                return false;
            }
            hullSeparation(i, j, coincident ? randomDirection(i, j, iteration) : mul(d, 1. / dist), normal, depth);

            return true;
        }

        return false;
    }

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
        case Shape::ConvexHull:
            _radii[i] = proto.radius * largestStretch(m) + halfPad;
            break;
        case Shape::Footprint: {
            double r2 = 0.;
            for (const Vec3& s : proto.samples) {
                Vec3 v = transformed(m, sub(s, proto.centre));
                v[_up] = 0.;
                r2 = std::max(r2, length2(v));
            }
            _radii[i] = std::sqrt(r2) + halfPad;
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

    double boxRadius(std::size_t i,
                     const Vec3& n) const
    {
        const BoxFrame& b = _boxes[i];

        return b.half[0] * std::abs(dot(n, b.axes[0])) + b.half[1] * std::abs(dot(n, b.axes[1])) + b.half[2] * std::abs(dot(n, b.axes[2]));
    }

    // Separating axes of two parallelepipeds: the face normals of each and the cross products of
    // their edge directions. Overlap is the least penetration over the axes.
    bool boxSat(std::size_t i,
                std::size_t j,
                bool wantDepth,
                Vec3& normal,
                double& depth) const
    {
        const BoxFrame& a = _boxes[i];
        const BoxFrame& b = _boxes[j];
        const Vec3 d = sub(_centres[j], _centres[i]);
        double best = std::numeric_limits<double>::infinity();
        Vec3 bestAxis { 0., 0., 0. };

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
            if (wantDepth && (penetration < best)) {
                best = penetration;
                bestAxis = s < 0. ? neg(n) : n;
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
            normal = bestAxis;
            depth = best;
        }

        return true;
    } // boxSat

    Vec3 hullSupport(std::size_t i,
                     const Vec3& direction) const
    {
        const Instance& in = _instances[i];
        const std::vector<Vec3>& samples = _owner._prototypes[in.prototype].samples;
        const Vec3 local = applyTransposed(in.linear, direction);
        std::size_t best = 0;
        double bestValue = -std::numeric_limits<double>::infinity();
        for (std::size_t k = 0; k < samples.size(); ++k) {
            const double v = dot(local, samples[k]);
            if (v > bestValue) {
                bestValue = v;
                best = k;
            }
        }

        return add(_positions[i], transformed(in.linear, samples[best]));
    }

    double hullExtent(std::size_t i,
                      const Vec3& direction) const
    {
        return dot(direction, hullSupport(i, direction));
    }

    // GJK on the Minkowski difference: whether the hulls come closer than the padding.
    bool hullsWithin(std::size_t i,
                     std::size_t j) const
    {
        const double threshold = _padding > 0. ? _padding : 1e-12 * (_radii[i] + _radii[j]);
        const double threshold2 = threshold * threshold;
        auto support = [&](const Vec3& dir) {
            return sub(hullSupport(i, dir), hullSupport(j, neg(dir)));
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

    void hullSeparation(std::size_t i,
                        std::size_t j,
                        const Vec3& centreDirection,
                        Vec3& normal,
                        double& depth) const
    {
        double best = std::numeric_limits<double>::infinity();
        Vec3 bestAxis = centreDirection;
        auto tryAxis = [&](const Vec3& axis) {
            const double l = length(axis);
            if (!(l > 0.)) {
                return;
            }
            const Vec3 n = mul(axis, 1. / l);
            const double maxA = hullExtent(i, n), minA = -hullExtent(i, neg(n));
            const double maxB = hullExtent(j, n), minB = -hullExtent(j, neg(n));
            const double forward = maxA - minB;
            const double backward = maxB - minA;
            if (forward <= backward) {
                if (forward < best) {
                    best = forward;
                    bestAxis = n;
                }
            } else if (backward < best) {
                best = backward;
                bestAxis = neg(n);
            }
        };
        tryAxis(centreDirection);
        for (std::size_t k : { i, j }) {
            const Instance& in = _instances[k];
            for (const Vec3& n : _owner._prototypes[in.prototype].normals) {
                tryAxis(applyCofactor(in.linear, n));
            }
        }
        normal = bestAxis;
        depth = std::max(0., best + _padding);
    }

    const InstanceOverlap& _owner;
    std::span<const Instance> _instances;
    double _padding;
    std::uint32_t _seed;
    int _threads;
    int _up;
    double _maxRadius = 0.;
    std::vector<Vec3> _positions;
    std::vector<std::uint8_t> _active;
    std::vector<Vec3> _offsets;
    std::vector<Vec3> _centres;
    std::vector<double> _radii;
    std::vector<BoxFrame> _boxes;
};

namespace {
/**
 * Keeps the instances of @p order in turn unless one conflicts with an instance kept before it,
 * which is the sequential greedy result. Blocks of the order are first tested in parallel against
 * the instances kept by earlier blocks; only the survivors are then tested, in order, against the
 * ones kept earlier in their own block. Each cell's kept instances fill the cell's own range of
 * the grid's entries, so a test reads only kept instances however dense the cell is.
 **/
template <typename Conflict>
bool
greedyKeep(const GeoHashGrid& grid,
           const std::vector<Vec3>& centres,
           const std::vector<double>& radii,
           const std::vector<std::uint32_t>& order,
           const Conflict& conflict,
           int threads,
           const std::function<bool()>& abortRequested,
           std::vector<std::uint8_t>& removed)
{
    constexpr std::uint32_t kNone = ~std::uint32_t(0);
    const std::vector<std::uint32_t>& starts = grid.cellStarts();
    const std::vector<std::uint32_t>& entries = grid.entries();
    const std::size_t cellCount = grid.cellCount();

    auto forEachNeighbourCell = [&](std::size_t c, auto&& f) {
        const std::array<std::int64_t, 3> xyz = grid.cellOf(centres[entries[starts[c]]]);
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const std::size_t cell = grid.findCell(GeoHashGrid::cellKey(xyz[0] + dx, xyz[1] + dy, xyz[2] + dz));
                    if (cell != GeoHashGrid::kNoCell) {
                        f(std::uint32_t(cell));
                    }
                }
            }
        }
    };
    // Everything a query reads about a cell, together, since cells are visited in random order.
    struct Cell {
        std::uint32_t start = 0;
        std::uint32_t keptCount = 0;
        std::uint32_t neighbourBegin = 0;
        std::uint32_t neighbourEnd = 0;
        std::uint32_t blockStamp = 0;
        std::uint32_t blockBase = 0;
    };
    std::vector<Cell> cells(cellCount);
    forChunks(cellCount, 1024, threads, [&](std::size_t begin, std::size_t end) {
        for (std::size_t c = begin; c < end; ++c) {
            std::uint32_t count = 0;
            forEachNeighbourCell(c, [&](std::uint32_t) {
                ++count;
            });
            cells[c].start = starts[c];
            cells[c].neighbourEnd = count;
        }
    });
    std::uint32_t neighbourTotal = 0;
    for (Cell& cell : cells) {
        cell.neighbourBegin = neighbourTotal;
        neighbourTotal += cell.neighbourEnd;
        cell.neighbourEnd = neighbourTotal;
    }
    std::vector<std::uint32_t> neighbours(neighbourTotal);
    forChunks(cellCount, 1024, threads, [&](std::size_t begin, std::size_t end) {
        for (std::size_t c = begin; c < end; ++c) {
            std::uint32_t at = cells[c].neighbourBegin;
            forEachNeighbourCell(c, [&](std::uint32_t cell) {
                neighbours[at++] = cell;
            });
        }
    });

    std::vector<std::uint32_t> cellOfInstance(centres.size(), kNone);
    for (std::size_t c = 0; c < cellCount; ++c) {
        for (std::uint32_t k = starts[c]; k < starts[c + 1]; ++k) {
            cellOfInstance[entries[k]] = std::uint32_t(c);
        }
    }

    // The bounding sphere sits beside the instance number so most rejections read no other memory.
    struct Kept {
        Vec3 centre;
        double radius;
        std::uint32_t instance;
    };
    auto conflicts = [&](std::uint32_t i, const Kept& k) {
        const Vec3 d = sub(k.centre, centres[i]);
        const double reach = k.radius + radii[i];

        return (length2(d) < reach * reach) && conflict(i, k.instance);
    };
    std::vector<Kept> kept(entries.size());

    const std::size_t blockSize = 16384;
    std::vector<std::uint8_t> rejected(blockSize);
    std::uint32_t block = 0;
    for (std::size_t blockStart = 0; blockStart < order.size(); blockStart += blockSize) {
        if (abortRequested && abortRequested()) {
            return false;
        }
        ++block;
        const std::size_t blockEnd = std::min(order.size(), blockStart + blockSize);
        forChunks(blockEnd - blockStart, 256, threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                const std::uint32_t i = order[blockStart + k];
                const std::uint32_t c = cellOfInstance[i];
                bool hit = false;
                if (c != kNone) {
                    for (std::uint32_t n = cells[c].neighbourBegin; !hit && n < cells[c].neighbourEnd; ++n) {
                        const Cell& cell = cells[neighbours[n]];
                        for (std::uint32_t s = cell.start, e = cell.start + cell.keptCount; s < e; ++s) {
                            if (conflicts(i, kept[s])) {
                                hit = true;
                                break;
                            }
                        }
                    }
                }
                rejected[k] = hit ? 1 : 0;
            }
        });
        for (std::size_t k = blockStart; k < blockEnd; ++k) {
            const std::uint32_t i = order[k];
            const std::uint32_t c = cellOfInstance[i];
            if (c == kNone) {
                continue;
            }
            bool hit = rejected[k - blockStart] != 0;
            for (std::uint32_t n = cells[c].neighbourBegin; !hit && n < cells[c].neighbourEnd; ++n) {
                const Cell& cell = cells[neighbours[n]];
                if (cell.blockStamp != block) {
                    continue;
                }
                for (std::uint32_t s = cell.start + cell.blockBase, e = cell.start + cell.keptCount; s < e; ++s) {
                    if (conflicts(i, kept[s])) {
                        hit = true;
                        break;
                    }
                }
            }
            if (hit) {
                removed[i] = 1;
                continue;
            }
            Cell& home = cells[c];
            if (home.blockStamp != block) {
                home.blockStamp = block;
                home.blockBase = home.keptCount;
            }
            kept[home.start + home.keptCount++] = Kept { centres[i], radii[i], i };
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
        Hull hull = QuickHull(std::move(points)).build();
        out.samples = std::move(hull.vertices);
        out.normals = std::move(hull.normals);
        double r2 = 0.;
        for (const Vec3& s : out.samples) {
            r2 = std::max(r2, length2(sub(s, out.centre)));
        }
        out.radius = std::sqrt(r2);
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
                         std::uint32_t seed) const
{
    const std::array<Instance, 2> pair { a, b };
    const Solver solver(*this, pair, padding, seed, 1);

    return solver.contact(0, 1, 0, normal, depth);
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
        const std::unique_ptr<GeoHashGrid> grid = solver.makeGrid();
        if (grid) {
            const auto conflict = [&](std::size_t i, std::size_t j) {
                return solver.overlap(i, j);
            };
            if (!greedyKeep(*grid, solver.centres(), solver.radii(), priorityOrder(candidates, options), conflict, threads, abortRequested, result.removed)) {
                return abortedResult();
            }
        }
        result.positions = solver.positions();

        return result;
    }

    const double tolerance = std::max(0., options.tolerance);
    std::vector<Vec3>& positions = solver.positions();
    std::vector<Vec3> push(n);
    std::vector<std::uint8_t> pushed(n);
    for (int iteration = 0; iteration < options.iterations; ++iteration) {
        if (abortRequested && abortRequested()) {
            return abortedResult();
        }
        const std::unique_ptr<GeoHashGrid> grid = solver.makeGrid();
        if (!grid) {
            break;
        }
        const std::vector<Vec3>& centres = solver.centres();
        forChunks(candidates.size(), 1024, threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                const std::uint32_t i = candidates[k];
                Vec3 sum { 0., 0., 0. };
                bool hit = false;
                grid->forEachNear(centres[i], [&](std::uint32_t j) {
                    if (j == i) {
                        return;
                    }
                    Vec3 normal;
                    double depth;
                    if (solver.contact(i, j, std::uint32_t(iteration), normal, depth) && (depth > 0.)) {
                        sum = sub(sum, mul(normal, 0.5 * (depth + tolerance)));
                        hit = true;
                    }
                });
                push[i] = sum;
                pushed[i] = hit ? 1 : 0;
            }
        });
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
                Vec3 p = add(positions[i], push[i]);
                if (options.reproject) {
                    p = options.reproject(i, p);
                }
                positions[i] = p;
            }
        });
        solver.updateCentres();
        result.iterationsRun = iteration + 1;
    }

    const std::unique_ptr<GeoHashGrid> grid = solver.makeGrid();
    if (grid) {
        const std::uint32_t finalIteration = std::uint32_t(std::max(0, options.iterations));
        const auto leftover = [&](std::size_t i, std::size_t j) {
            Vec3 normal;
            double depth;

            return solver.contact(i, j, finalIteration, normal, depth) && (depth > tolerance);
        };
        const std::vector<Vec3>& centres = solver.centres();
        std::vector<std::uint8_t> isLeftover(n, 0);
        forChunks(candidates.size(), 1024, threads, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                const std::uint32_t i = candidates[k];
                bool hit = false;
                grid->forEachNear(centres[i], [&](std::uint32_t j) {
                    if (!hit && (j != i)) {
                        hit = leftover(i, j);
                    }
                });
                isLeftover[i] = hit ? 1 : 0;
            }
        });
        for (std::uint32_t i : candidates) {
            if (isLeftover[i]) {
                result.leftovers.push_back(i);
            }
        }
        if ((options.leftoverAction == LeftoverAction::Remove) && !result.leftovers.empty()) {
            if (!greedyKeep(*grid, centres, solver.radii(), priorityOrder(result.leftovers, options), leftover, threads, abortRequested, result.removed)) {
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
