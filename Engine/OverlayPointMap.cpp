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

#include "OverlayPointMap.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include <QThreadPool>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/PoolQueueWait.h"
#include "Engine/Transform.h"

NATRON_NAMESPACE_ENTER

namespace OverlayPointMap {
namespace {
    const int kMaxSubdivisionDepth = 8;
    const int kMaxLineSearchHalvings = 10;
    // A segment with a leg change inside is bisected until its source length is this fraction of
    // the tolerance, which places the break to well within it.
    const double kBreakResolution = 0.25;
    // A curve tessellated for drawing has many times the vertices its mapping needs. Vertices a
    // chord passes within this fraction of the tolerance are not sampled: the subdivision still
    // bends each chord to the map, and the drawn shape moves by at most that fraction.
    const double kSourceSimplifyFraction = 1. / 16.;
    // A warp magnifying the dropped vertices past this fraction of the tolerance has its span
    // simplified again at the magnified scale. Above the fraction above, so an ordinary warp costs
    // no extra samples.
    const double kMagnifiedSimplifyFraction = 1. / 4.;
    const double kMaxMagnification = 1e4;

    thread_local unsigned long long s_threadEvaluations = 0;

    bool
    isFinite(const Point& p)
    {
        return std::isfinite(p.x) && std::isfinite(p.y);
    }

    double
    distance(const Point& a,
             const Point& b)
    {
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    Point
    midpoint(const Point& a,
             const Point& b)
    {
        Point m;

        m.x = 0.5 * (a.x + b.x);
        m.y = 0.5 * (a.y + b.y);

        return m;
    }

    double
    segmentDistance(const Point& p,
                    const Point& a,
                    const Point& b)
    {
        const double vx = b.x - a.x;
        const double vy = b.y - a.y;
        const double len2 = vx * vx + vy * vy;
        double t = (len2 > 0.) ? ((p.x - a.x) * vx + (p.y - a.y) * vy) / len2 : 0.;

        t = std::max(0., std::min(1., t));
        Point q;
        q.x = a.x + t * vx;
        q.y = a.y + t * vy;

        return distance(p, q);
    }

    // The largest distance from a vertex strictly between lo and hi to the chord lo-hi.
    double
    spanDeviation(const std::vector<Point>& points,
                  std::size_t lo,
                  std::size_t hi)
    {
        double worst = 0.;

        for (std::size_t i = lo + 1; i < hi; ++i) {
            worst = std::max(worst, segmentDistance(points[i], points[lo], points[hi]));
        }

        return worst;
    }

    // Douglas-Peucker over the vertices between lo and hi: marks in keep those a chord through the
    // others would miss by more than epsilon.
    void
    simplifySpan(const std::vector<Point>& points,
                 std::size_t lo,
                 std::size_t hi,
                 double epsilon,
                 std::vector<char>* keep)
    {
        std::vector<std::pair<std::size_t, std::size_t>> spans(1, std::make_pair(lo, hi));

        while (!spans.empty()) {
            const std::size_t a = spans.back().first;
            const std::size_t b = spans.back().second;
            spans.pop_back();
            double worst = -1.;
            std::size_t at = a;
            for (std::size_t i = a + 1; i < b; ++i) {
                const double d = segmentDistance(points[i], points[a], points[b]);
                if (d > worst) {
                    worst = d;
                    at = i;
                }
            }
            if ((at > a) && (worst > epsilon)) {
                (*keep)[at] = 1;
                spans.push_back(std::make_pair(a, at));
                spans.push_back(std::make_pair(at, b));
            }
        }
    }

    // The indices of the vertices of points that a chord through the others would miss by more than
    // epsilon (Douglas-Peucker), ends kept; a closed one also keeps the vertex farthest from its
    // first so it never folds to a segment. Points with a non-finite vertex are kept whole.
    std::vector<std::size_t>
    simplifyPolyline(const std::vector<Point>& points,
                     bool closed,
                     double epsilon)
    {
        const std::size_t n = points.size();
        std::vector<std::size_t> kept;
        bool whole = (n < 3) || !(epsilon > 0.);

        for (std::size_t i = 0; !whole && (i < n); ++i) {
            whole = !isFinite(points[i]);
        }
        if (whole) {
            kept.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                kept[i] = i;
            }

            return kept;
        }
        std::vector<char> keep(n, 0);
        keep[0] = 1;
        keep[n - 1] = 1;
        std::size_t far = n - 1;
        if (closed) {
            double farthest = -1.;
            for (std::size_t i = 1; i < n; ++i) {
                const double d = distance(points[i], points[0]);
                if (d > farthest) {
                    farthest = d;
                    far = i;
                }
            }
            keep[far] = 1;
        }
        simplifySpan(points, 0, far, epsilon, &keep);
        if (far < n - 1) {
            simplifySpan(points, far, n - 1, epsilon, &keep);
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (keep[i]) {
                kept.push_back(i);
            }
        }

        return kept;
    }

    Result
    residual(const PointFn& fn,
             const Point& p,
             const Point& target,
             Point* r)
    {
        Point mapped = p;
        const Result result = fn(p, &mapped);

        if (!isUsable(result)) {
            return result;
        }
        if (!isFinite(mapped)) {
            return eUnmappable;
        }
        r->x = mapped.x - target.x;
        r->y = mapped.y - target.y;

        return eMapped;
    }

    Result
    newton(const PointFn& fn,
           const Point& target,
           const Point& seed,
           const InvertOptions& options,
           Point* out)
    {
        Point p = seed;
        Point r;
        Result result = residual(fn, p, target, &r);

        if (!isUsable(result)) {
            return result;
        }
        double norm = std::hypot(r.x, r.y);
        for (int iteration = 0; iteration <= options.maxIterations; ++iteration) {
            if (norm <= options.tolerance) {
                *out = p;

                return eMapped;
            }
            if (iteration == options.maxIterations) {
                break;
            }
            // The step scales with the point so the difference stays well above rounding at large
            // coordinates and well inside the local linear region at small ones.
            const double h = 1e-4 * std::max(1., std::max(std::fabs(p.x), std::fabs(p.y)));
            Point px0 = p, px1 = p, py0 = p, py1 = p;
            px0.x -= h;
            px1.x += h;
            py0.y -= h;
            py1.y += h;
            Point rx0, rx1, ry0, ry1;
            if ((residual(fn, px0, target, &rx0) != eMapped) || (residual(fn, px1, target, &rx1) != eMapped) || (residual(fn, py0, target, &ry0) != eMapped) || (residual(fn, py1, target, &ry1) != eMapped)) {
                return eUnmappable;
            }
            const double j00 = (rx1.x - rx0.x) / (2. * h);
            const double j10 = (rx1.y - rx0.y) / (2. * h);
            const double j01 = (ry1.x - ry0.x) / (2. * h);
            const double j11 = (ry1.y - ry0.y) / (2. * h);
            const double det = j00 * j11 - j01 * j10;
            if (!std::isfinite(det) || (std::fabs(det) < 1e-14)) {
                return eUnmappable;
            }
            const double dx = -(j11 * r.x - j01 * r.y) / det;
            const double dy = -(-j10 * r.x + j00 * r.y) / det;
            double lambda = 1.;
            bool improved = false;
            for (int halving = 0; halving < kMaxLineSearchHalvings; ++halving, lambda *= 0.5) {
                Point trial = p;
                trial.x += lambda * dx;
                trial.y += lambda * dy;
                Point rt;
                if (residual(fn, trial, target, &rt) != eMapped) {
                    continue;
                }
                const double trialNorm = std::hypot(rt.x, rt.y);
                if (trialNorm < norm) {
                    p = trial;
                    r = rt;
                    norm = trialNorm;
                    improved = true;
                    break;
                }
            }
            if (!improved) {
                break;
            }
        }

        return eUnmappable;
    } // newton

    struct Sample {
        Point source;
        Point mapped;
        Result result = eUnmappable;
    };

    class PolylineBuilder {
    public:
        PolylineBuilder(const SeededPointFn& fn,
                        double tolerance,
                        std::vector<std::vector<Point>>* runs)
            : _fn(fn)
            , _tolerance(tolerance)
            , _runs(runs)
        {
        }

        Sample sample(const Point& p,
                      const Point& seed)
        {
            Sample s;

            s.source = p;
            s.mapped = seed;
            s.result = _fn(p, seed, &s.mapped);
            if (isUsable(s.result) && !isFinite(s.mapped)) {
                s.result = eUnmappable;
            }
            if (s.result == ePending) {
                _pending = true;
            }
            if (s.result == eMapped) {
                _anyMapped = true;
            }

            return s;
        }

        void emit(const Sample& s)
        {
            if (!isUsable(s.result)) {
                closeRun();

                return;
            }
            _current.push_back(s.mapped);
        }

        void closeRun()
        {
            if (_current.size() >= 2) {
                _runs->push_back(_current);
            }
            _current.clear();
        }

        // Emits the points after a, up to and including b.
        void subdivide(const Sample& a,
                       const Sample& b,
                       int depth)
        {
            if (depth >= kMaxSubdivisionDepth) {
                emit(b);

                return;
            }
            const bool aOk = isUsable(a.result);
            const bool bOk = isUsable(b.result);
            // Where only the break between mapped and unmapped is left to find, depth 8 would spend
            // 16 evaluations, each a failed inverse, on resolving it far below the tolerance.
            if ((!aOk || !bOk) && (distance(a.source, b.source) <= _tolerance * kBreakResolution)) {
                emit(b);

                return;
            }
            const Point seed = aOk ? a.mapped : (bOk ? b.mapped : midpoint(a.source, b.source));
            const Sample m = sample(midpoint(a.source, b.source), seed);
            const bool mOk = isUsable(m.result);
            if (aOk && bOk && mOk) {
                if (distance(m.mapped, midpoint(a.mapped, b.mapped)) <= _tolerance) {
                    emit(b);

                    return;
                }
            } else if (!aOk && !bOk && !mOk) {
                emit(b);

                return;
            }
            subdivide(a, m, depth + 1);
            subdivide(m, b, depth + 1);
        }

        bool pending() const
        {
            return _pending;
        }

        bool anyMapped() const
        {
            return _anyMapped;
        }

    private:
        const SeededPointFn& _fn;
        const double _tolerance;
        std::vector<std::vector<Point>>* _runs;
        std::vector<Point> _current;
        bool _pending = false;
        bool _anyMapped = false;
    };
} // anon namespace

Direction
opposite(Direction direction)
{
    return (direction == eDirectionForward) ? eDirectionInverse : eDirectionForward;
}

Result
applyMatrix(const Transform::Matrix3x3& m,
            const Point& in,
            Point* out)
{
    const Transform::Point3D p = Transform::matApply(m, Transform::Point3D(in.x, in.y, 1.));

    if (!std::isfinite(p.z) || (std::fabs(p.z) < 1e-12)) {
        return eUnmappable;
    }
    Point result;
    result.x = p.x / p.z;
    result.y = p.y / p.z;
    if (!isFinite(result)) {
        return eUnmappable;
    }
    *out = result;

    return eMapped;
}

Result
invertNumerically(const PointFn& fn,
                  const Point& target,
                  const Point& seed,
                  Point* out,
                  const InvertOptions& options)
{
    if (!isFinite(target)) {
        return eUnmappable;
    }
    const Point start = isFinite(seed) ? seed : target;
    const Result first = newton(fn, target, start, options, out);
    if ((first == eMapped) || (first == ePending)) {
        return first;
    }
    if (options.seedRegion.isNull() || !(options.seedStep > 0.)) {
        return eUnmappable;
    }
    double best = std::numeric_limits<double>::infinity();
    Point bestSeed = start;
    const std::vector<Point> grid = sampleGrid(options.seedRegion, options.seedStep);
    for (const Point& q : grid) {
        Point r;
        const Result result = residual(fn, q, target, &r);
        if (result == ePending) {
            return ePending;
        }
        if (result != eMapped) {
            continue;
        }
        const double norm = std::hypot(r.x, r.y);
        if (norm < best) {
            best = norm;
            bestSeed = q;
        }
    }
    if (!std::isfinite(best)) {
        return eUnmappable;
    }

    return newton(fn, target, bestSeed, options, out);
} // invertNumerically

std::vector<Point>
sampleGrid(const RectD& region,
           double step)
{
    std::vector<Point> points;

    if (region.isNull() || !(step > 0.) || !std::isfinite(region.x1) || !std::isfinite(region.x2) || !std::isfinite(region.y1) || !std::isfinite(region.y2)) {
        return points;
    }
    const int nx = std::max(1, (int)std::ceil(region.width() / step)) + 1;
    const int ny = std::max(1, (int)std::ceil(region.height() / step)) + 1;
    points.reserve((std::size_t)nx * (std::size_t)ny);
    for (int j = 0; j < ny; ++j) {
        Point p;
        p.y = std::min(region.y2, region.y1 + j * step);
        for (int i = 0; i < nx; ++i) {
            p.x = std::min(region.x2, region.x1 + i * step);
            points.push_back(p);
        }
    }

    return points;
}

Result
mapPolyline(const SeededPointFn& fn,
            const std::vector<Point>& source,
            bool closed,
            double tolerancePx,
            double viewportScale,
            std::vector<std::vector<Point>>* runs)
{
    runs->clear();
    if (source.empty()) {
        return eUnmappable;
    }
    const double scale = (viewportScale > 0.) ? viewportScale : 1.;
    const double tolerance = std::max(tolerancePx, 1e-6) / scale;
    const double epsilon = tolerance * kSourceSimplifyFraction;
    const std::vector<std::size_t> kept = simplifyPolyline(source, closed, epsilon);
    PolylineBuilder builder(fn, tolerance, runs);
    Sample previous = builder.sample(source[kept[0]], source[kept[0]]);
    const Sample first = previous;
    builder.emit(previous);
    std::vector<char> keep;
    for (std::size_t k = 1; k < kept.size(); ++k) {
        const std::size_t lo = kept[k - 1];
        const std::size_t hi = kept[k];
        const Point seed = isUsable(previous.result) ? previous.mapped : source[hi];
        const Sample next = builder.sample(source[hi], seed);
        /*
         * The vertices dropped between lo and hi lie within epsilon of the source chord, but the map
         * stretches that by its magnification there, read off the chord's two mapped ends: where the
         * dropped detail would move the drawn curve too far, the span is simplified again finer.
         */
        const double sourceLength = distance(source[lo], source[hi]);
        if ((hi > lo + 1) && isUsable(previous.result) && isUsable(next.result) && (sourceLength > 0.)) {
            const double magnification = std::min(distance(previous.mapped, next.mapped) / sourceLength, kMaxMagnification);
            if (magnification * spanDeviation(source, lo, hi) > tolerance * kMagnifiedSimplifyFraction) {
                keep.assign(source.size(), 0);
                simplifySpan(source, lo, hi, epsilon / magnification, &keep);
                for (std::size_t i = lo + 1; i < hi; ++i) {
                    if (!keep[i]) {
                        continue;
                    }
                    const Sample inner = builder.sample(source[i], isUsable(previous.result) ? previous.mapped : source[i]);
                    builder.subdivide(previous, inner, 0);
                    previous = inner;
                }
            }
        }
        builder.subdivide(previous, next, 0);
        previous = next;
    }
    if (closed && (kept.size() > 2)) {
        builder.subdivide(previous, first, 0);
    }
    builder.closeRun();
    if (builder.pending()) {
        runs->clear();

        return ePending;
    }
    if (runs->empty()) {
        return eUnmappable;
    }

    return builder.anyMapped() ? eMapped : eIdentity;
} // mapPolyline

SeedGrid::SeedGrid(const RectD& region,
                   int nx,
                   int ny)
    : _region(region)
    , _nx(std::max(1, nx))
    , _ny(std::max(1, ny))
    , _values((std::size_t)_nx * (std::size_t)_ny)
    , _distances((std::size_t)_nx * (std::size_t)_ny, std::numeric_limits<double>::infinity())
{
}

bool
SeedGrid::cellOf(const Point& at,
                 bool clamp,
                 int* i,
                 int* j) const
{
    if (!isFinite(at) || _region.isNull()) {
        return false;
    }
    const double fx = (at.x - _region.x1) / _region.width() * _nx;
    const double fy = (at.y - _region.y1) / _region.height() * _ny;
    if (!clamp && ((fx < 0.) || (fy < 0.) || (fx >= _nx) || (fy >= _ny))) {
        return false;
    }
    *i = (int)std::min((double)(_nx - 1), std::max(0., std::floor(fx)));
    *j = (int)std::min((double)(_ny - 1), std::max(0., std::floor(fy)));

    return true;
}

void
SeedGrid::add(const Point& at,
              const Point& value)
{
    int i = 0, j = 0;

    if (!isFinite(value) || !cellOf(at, false, &i, &j)) {
        return;
    }
    Point centre;
    centre.x = _region.x1 + (i + 0.5) * _region.width() / _nx;
    centre.y = _region.y1 + (j + 0.5) * _region.height() / _ny;
    const double d = distance(at, centre);
    const std::size_t index = (std::size_t)j * _nx + i;
    if (d < _distances[index]) {
        _distances[index] = d;
        _values[index] = value;
        _any = true;
    }
}

bool
SeedGrid::fillHoles(const std::function<bool()>& aborted)
{
    if (!_any) {
        return true;
    }
    std::vector<std::size_t> frontier;
    for (std::size_t index = 0; index < _distances.size(); ++index) {
        if (std::isfinite(_distances[index])) {
            frontier.push_back(index);
        }
    }
    const std::size_t cellsPerPoll = 65536;
    std::size_t visited = 0;
    while (!frontier.empty()) {
        std::vector<std::size_t> next;
        for (std::size_t index : frontier) {
            if ((visited++ % cellsPerPoll == 0) && aborted && aborted()) {
                return false;
            }
            const int i = (int)(index % _nx);
            const int j = (int)(index / _nx);
            const int neighbours[4][2] = { { i - 1, j }, { i + 1, j }, { i, j - 1 }, { i, j + 1 } };
            for (const int* n : neighbours) {
                if ((n[0] < 0) || (n[1] < 0) || (n[0] >= _nx) || (n[1] >= _ny)) {
                    continue;
                }
                const std::size_t ni = (std::size_t)n[1] * _nx + n[0];
                if (std::isfinite(_distances[ni])) {
                    continue;
                }
                // Filled cells stay behind every sample that lands in them later.
                _distances[ni] = std::numeric_limits<double>::max();
                _values[ni] = _values[index];
                next.push_back(ni);
            }
        }
        frontier.swap(next);
    }

    return true;
}

bool
SeedGrid::lookup(const Point& at,
                 Point* value) const
{
    int i = 0, j = 0;

    if (!_any || !cellOf(at, true, &i, &j)) {
        return false;
    }
    const std::size_t index = (std::size_t)j * _nx + i;
    if (!std::isfinite(_distances[index])) {
        return false;
    }
    *value = _values[index];

    return true;
}

namespace {
    U64
    mixHash(U64 h,
            U64 v)
    {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);

        return h;
    }

    U64
    mixHash(U64 h,
            double v)
    {
        U64 bits = 0;

        std::memcpy(&bits, &v, sizeof(bits));

        return mixHash(h, bits);
    }

    class FunctionLeg
        : public PreparedLeg {
    public:
        FunctionLeg(const LegFn& fn,
                    bool settled,
                    const char* kind)
            : _fn(fn)
            , _settled(settled)
            , _kind(kind)
        {
        }

        virtual Result map(Direction direction,
                           const Point& in,
                           Point* out) const OVERRIDE FINAL
        {
            return _fn(direction, in, out);
        }

        virtual bool settled() const OVERRIDE FINAL
        {
            return _settled;
        }

        virtual const char* kind() const OVERRIDE FINAL
        {
            return _kind;
        }

    private:
        const LegFn _fn;
        const bool _settled;
        const char* const _kind;
    };

    class IdentityLeg
        : public PreparedLeg {
    public:
        virtual Result map(Direction /*direction*/,
                           const Point& /*in*/,
                           Point* /*out*/) const OVERRIDE FINAL
        {
            return eIdentity;
        }
    };

    class MatrixLeg
        : public PreparedLeg {
    public:
        explicit MatrixLeg(const Transform::Matrix3x3& forward)
            : _forward(forward)
            , _invertible(false)
        {
            const double det = Transform::matDeterminant(forward);
            if (std::isfinite(det) && (std::fabs(det) >= 1e-12)) {
                _inverse = Transform::matInverse(forward, det);
                _invertible = true;
            }
        }

        virtual Result map(Direction direction,
                           const Point& in,
                           Point* out) const OVERRIDE FINAL
        {
            if (direction == eDirectionForward) {
                return applyMatrix(_forward, in, out);
            }
            if (!_invertible) {
                return eUnmappable;
            }

            return applyMatrix(_inverse, in, out);
        }

    private:
        Transform::Matrix3x3 _forward;
        Transform::Matrix3x3 _inverse;
        bool _invertible;
    };
} // anon namespace

PreparedLegConstPtr
makePreparedLeg(const LegFn& fn,
                bool settled,
                const char* kind)
{
    return std::make_shared<FunctionLeg>(fn, settled, kind);
}

PreparedLegConstPtr
identityLeg()
{
    return std::make_shared<IdentityLeg>();
}

PreparedLegConstPtr
resultLeg(Result result,
          bool settled)
{
    return makePreparedLeg([result](Direction, const Point&, Point*) { return result; }, settled);
}

PreparedLegConstPtr
matrixLeg(const Transform::Matrix3x3& forward)
{
    if (forward.isIdentity()) {
        return identityLeg();
    }

    return std::make_shared<MatrixLeg>(forward);
}

Result
PreparedOverlayMapChain::mapStep(const Step& step,
                                 const Point& in,
                                 const Point* seed,
                                 Point* out) const
{
    if (!step.leg) {
        EffectInstancePtr effect = step.effect.lock();
        if (!effect) {
            return eUnmappable;
        }

        return effect->mapOverlayPoint_public(step.time, step.view, step.inputNb, step.direction, in, out, seed);
    }
    Point result = seed ? *seed : in;
    const Result answer = step.leg->map(step.direction, in, &result);
    switch (answer) {
    case eMapped:
        *out = result;
        break;
    case eIdentity:
        *out = in;
        break;
    case eUnmappable:
    case ePending:
        break;
    }

    return answer;
}

Result
PreparedOverlayMapChain::mapPoint(const Point& in,
                                  Point* out,
                                  std::vector<Point>* seeds,
                                  bool* pendingLegs) const
{
    Point p = in;
    bool pending = false;
    bool mapped = false;

    ++s_threadEvaluations;
    if (seeds && (seeds->size() != _steps.size())) {
        seeds->assign(_steps.size(), in);
    }
    for (std::size_t i = 0; i < _steps.size(); ++i) {
        Point next = p;
        const Point* seed = seeds ? &(*seeds)[i] : 0;
        const Result result = mapStep(_steps[i], p, seed, &next);
        switch (result) {
        case eUnmappable:

            return eUnmappable;
        case ePending:
            pending = true;
            next = p;
            break;
        case eIdentity:
            next = p;
            break;
        case eMapped:
            mapped = true;
            break;
        }
        if (seeds) {
            (*seeds)[i] = next;
        }
        p = next;
    }
    if (pending) {
        if (!pendingLegs) {
            return ePending;
        }
        *pendingLegs = true;
    }
    *out = p;

    return mapped ? eMapped : eIdentity;
} // PreparedOverlayMapChain::mapPoint

Result
PreparedOverlayMapChain::mapPolyline(const std::vector<Point>& points,
                                     bool closed,
                                     double tolerancePx,
                                     double viewportScale,
                                     std::vector<std::vector<Point>>* runs,
                                     bool* pendingLegs) const
{
    // Samples arrive in nearly curve order, so each leg's last answer is a close seed for the next
    // sample's numeric inverse.
    std::vector<Point> seeds;
    std::vector<Point> trial;
    const SeededPointFn fn = [&](const Point& in, const Point& /*seed*/, Point* out) {
        trial = seeds;
        const Result result = mapPoint(in, out, &trial, pendingLegs);
        if (isUsable(result)) {
            seeds.swap(trial);
        }

        return result;
    };

    return OverlayPointMap::mapPolyline(fn, points, closed, tolerancePx, viewportScale, runs);
}

unsigned long long
threadEvaluations()
{
    return s_threadEvaluations;
}

bool
PreparedOverlayMapChain::settled() const
{
    for (const Step& step : _steps) {
        if (step.leg && !step.leg->settled()) {
            return false;
        }
    }

    return true;
}

namespace {
    std::atomic<unsigned long long> preparedLegs { 0 };
} // anonymous namespace

unsigned long long
preparedLegCount()
{
    return preparedLegs.load();
}

OverlayMapChain::OverlayMapChain()
    : _cache(std::make_shared<PreparedCache>())
{
}

void
OverlayMapChain::append(const EffectInstancePtr& effect,
                        int inputNb,
                        Direction direction)
{
    Leg leg;

    leg.effect = effect;
    leg.inputNb = inputNb;
    leg.direction = direction;
    _legs.push_back(leg);
    // Copies of this chain keep the old legs, and with them the old prepared legs.
    _inverted = false;
    _cache = std::make_shared<PreparedCache>();
}

void
OverlayMapChain::append(const EffectInstancePtr& effect,
                        int inputNb,
                        Direction direction,
                        double time)
{
    append(effect, inputNb, direction);
    _legs.back().timed = true;
    _legs.back().time = time;
}

OverlayMapChain
OverlayMapChain::inverted() const
{
    OverlayMapChain ret;

    for (std::vector<Leg>::const_reverse_iterator it = _legs.rbegin(); it != _legs.rend(); ++it) {
        Leg leg = *it;
        leg.direction = opposite(leg.direction);
        ret._legs.push_back(leg);
    }
    ret._inverted = !_inverted;
    ret._cache = _cache;

    return ret;
}

U64
OverlayMapChain::appendedHash() const
{
    const std::size_t n = _legs.size();
    U64 h = mixHash((U64)0, (U64)n);

    for (std::size_t a = 0; a < n; ++a) {
        const Leg& leg = _legs[_inverted ? n - 1 - a : a];
        EffectInstancePtr effect = leg.effect.lock();
        if (!effect) {
            return 0;
        }
        h = mixHash(h, (U64)(std::uintptr_t)effect.get());
        h = mixHash(h, effect->getHash());
        h = mixHash(h, (U64)(leg.inputNb + 1));
        h = mixHash(h, (U64)(_inverted ? opposite(leg.direction) : leg.direction));
        h = mixHash(h, (U64)(leg.timed ? 1 : 0));
        if (leg.timed) {
            h = mixHash(h, leg.time);
        }
    }

    // 0 stands for a chain whose node is gone.
    return h ? h : 1;
}

U64
OverlayMapChain::hash() const
{
    const U64 h = appendedHash();

    if (!h) {
        return 0;
    }
    const U64 oriented = mixHash(h, (U64)(_inverted ? 1 : 0));

    return oriented ? oriented : 1;
}

PreparedOverlayMapChainConstPtr
OverlayMapChain::chainOf(const std::vector<PreparedLegConstPtr>& legs,
                         const std::vector<double>& times,
                         ViewIdx view) const
{
    const std::size_t n = _legs.size();
    std::shared_ptr<PreparedOverlayMapChain> chain = std::make_shared<PreparedOverlayMapChain>();
    chain->_steps.resize(n);
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t a = _inverted ? n - 1 - k : k;
        PreparedOverlayMapChain::Step& step = chain->_steps[k];
        step.effect = _legs[k].effect;
        step.inputNb = _legs[k].inputNb;
        step.direction = _legs[k].direction;
        step.time = times[a];
        step.view = view;
        step.leg = legs[a];
    }

    return PreparedOverlayMapChainConstPtr(chain);
}

PreparedOverlayMapChainConstPtr
OverlayMapChain::prepare(double time,
                         ViewIdx view,
                         PrepareStats* stats) const
{
    return prepareImpl(time, view, stats, 0, 0);
}

PreparedOverlayMapChainConstPtr
OverlayMapChain::prepareOrDefer(double time,
                                ViewIdx view,
                                PrepareStats* stats,
                                const PreparedFn& then,
                                bool* deferred) const
{
    return prepareImpl(time, view, stats, then ? &then : 0, deferred);
}

PreparedOverlayMapChainConstPtr
OverlayMapChain::preparedIfReady(double time,
                                 ViewIdx view,
                                 bool anyHash) const
{
    const std::size_t n = _legs.size();
    const U64 hash = appendedHash();

    if (!hash) {
        return PreparedOverlayMapChainConstPtr();
    }
    std::vector<double> times(n);
    for (std::size_t a = 0; a < n; ++a) {
        const Leg& leg = _legs[_inverted ? n - 1 - a : a];
        times[a] = leg.timed ? leg.time : time;
    }
    const int orientation = _inverted ? 1 : 0;
    PreparedCache& cache = *_cache;
    std::lock_guard<std::mutex> lock(cache.mutex);
    const bool unsettled = (anyHash || (cache.unsettledHash == hash)) && (cache.unsettledTimes == times) && (cache.unsettledView == (int)view) && (cache.unsettledLegs.size() == n);
    // Unsettled legs are only kept while newer than the settled ones.
    if (unsettled && anyHash) {
        return chainOf(cache.unsettledLegs, times, view);
    }
    if ((anyHash || (cache.hash == hash)) && (cache.times == times) && ((int)cache.view == (int)view) && (cache.legs.size() == n)) {
        if (!cache.chains[orientation]) {
            cache.chains[orientation] = chainOf(cache.legs, times, view);
        }

        return cache.chains[orientation];
    }
    if (unsettled) {
        return chainOf(cache.unsettledLegs, times, view);
    }

    return PreparedOverlayMapChainConstPtr();
}

bool
OverlayMapChain::sameLegs(const OverlayMapChain& other) const
{
    if (_legs.size() != other._legs.size()) {
        return false;
    }
    for (std::size_t k = 0; k < _legs.size(); ++k) {
        const Leg& a = _legs[k];
        const Leg& b = other._legs[k];
        const EffectInstancePtr effect = a.effect.lock();
        if (!effect || (effect != b.effect.lock()) || (a.inputNb != b.inputNb) || (a.direction != b.direction) || (a.timed != b.timed) || (a.timed && (a.time != b.time))) {
            return false;
        }
    }

    return true;
}

void
OverlayMapChain::prepareInBackground(double time,
                                     ViewIdx view) const
{
    if (!appendedHash()) {
        return;
    }
    {
        PreparedCache& cache = *_cache;
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (cache.preparing || cache.backgroundQueued) {
            return;
        }
        cache.backgroundQueued = true;
    }
    const OverlayMapChain chain = *this;
    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [chain, time, view]() {
        bool deferred = false;
        // A thread that claimed the chain meanwhile prepares it; nothing is left to do here then.
        (void)chain.prepareOrDefer(time, view, 0, [](const PreparedOverlayMapChainConstPtr&, bool) { }, &deferred);
        std::lock_guard<std::mutex> lock(chain._cache->mutex);
        chain._cache->backgroundQueued = false;
    });
}

bool
OverlayMapChain::isPreparing() const
{
    std::lock_guard<std::mutex> lock(_cache->mutex);

    return _cache->preparing || _cache->backgroundQueued;
}

PreparedOverlayMapChainConstPtr
OverlayMapChain::prepareImpl(double time,
                             ViewIdx view,
                             PrepareStats* stats,
                             const PreparedFn* then,
                             bool* deferred) const
{
    if (deferred) {
        *deferred = false;
    }
    const std::chrono::steady_clock::time_point started = stats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    const auto elapsedMs = [](const std::chrono::steady_clock::time_point& since) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
    };
    const std::size_t n = _legs.size();
    const int orientation = _inverted ? 1 : 0;
    const U64 hash = appendedHash();

    if (!hash) {
        return PreparedOverlayMapChainConstPtr();
    }
    std::vector<double> times(n);
    for (std::size_t a = 0; a < n; ++a) {
        const Leg& leg = _legs[_inverted ? n - 1 - a : a];
        times[a] = leg.timed ? leg.time : time;
    }
    PreparedCache& cache = *_cache;
    // Under cache.mutex.
    const auto cached = [&]() {
        if ((cache.hash != hash) || (cache.times != times) || ((int)cache.view != (int)view) || (cache.legs.size() != n)) {
            return PreparedOverlayMapChainConstPtr();
        }
        if (!cache.chains[orientation]) {
            cache.chains[orientation] = chainOf(cache.legs, times, view);
        }

        return cache.chains[orientation];
    };

    const auto finish = [&](bool chainCached) {
        if (stats) {
            stats->chainCached = chainCached;
            stats->totalMs = elapsedMs(started);
        }
    };

    PreparedOverlayMapChainConstPtr ret;
    {
        // A thread claims the preparing under the lock, so a deferring caller never waits for one.
        std::unique_lock<std::mutex> lock(cache.mutex);
        for (;;) {
            ret = cached();
            if (ret) {
                lock.unlock();
                finish(true);

                return ret;
            }
            if (!cache.preparing) {
                cache.preparing = true;
                break;
            }
            if (then) {
                PreparedCache::Waiter waiter;
                waiter.hash = hash;
                waiter.times = times;
                waiter.view = (int)view;
                waiter.orientation = orientation;
                waiter.then = *then;
                cache.waiters.push_back(std::move(waiter));
                if (deferred) {
                    *deferred = true;
                }

                return PreparedOverlayMapChainConstPtr();
            }
            cache.prepared.wait(lock);
        }
    }
    const auto release = [&](const PreparedOverlayMapChainConstPtr& result) {
        std::vector<PreparedCache::Waiter> waiters;
        {
            std::lock_guard<std::mutex> lock(cache.mutex);
            cache.preparing = false;
            waiters.swap(cache.waiters);
        }
        cache.prepared.notify_all();
        // The waiters continue on the pool, never on the preparing thread, which may be one that must not block.
        for (PreparedCache::Waiter& w : waiters) {
            const bool same = (w.hash == hash) && (w.times == times) && (w.view == (int)view) && (w.orientation == orientation);
            const PreparedOverlayMapChainConstPtr given = same ? result : PreparedOverlayMapChainConstPtr();
            const PreparedFn continuation = std::move(w.then);
            PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [continuation, given, same]() { continuation(given, !same); });
        }
    };
    try {
        ret = prepareLegs(view, hash, times, stats);
    } catch (...) {
        release(PreparedOverlayMapChainConstPtr());
        throw;
    }
    finish(false);
    release(ret);

    return ret;
} // OverlayMapChain::prepareImpl

PreparedOverlayMapChainConstPtr
OverlayMapChain::prepareLegs(ViewIdx view,
                             U64 hash,
                             const std::vector<double>& times,
                             PrepareStats* stats) const
{
    const auto elapsedMs = [](const std::chrono::steady_clock::time_point& since) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
    };
    const std::size_t n = _legs.size();
    const int orientation = _inverted ? 1 : 0;
    PreparedCache& cache = *_cache;
    std::vector<PreparedLegConstPtr> legs(n);
    for (std::size_t a = 0; a < n; ++a) {
        const Leg& leg = _legs[_inverted ? n - 1 - a : a];
        EffectInstancePtr effect = leg.effect.lock();
        if (!effect) {
            return PreparedOverlayMapChainConstPtr();
        }
        // The direction is left out: the prepared leg serves both, as chains and their inverses share it.
        U64 legHash = mixHash((U64)0, (U64)(std::uintptr_t)effect.get());
        legHash = mixHash(legHash, effect->getHash());
        legHash = mixHash(legHash, (U64)(leg.inputNb + 1));
        legHash = mixHash(legHash, times[a]);
        PrepareStats::LegStat legStat;
        {
            std::lock_guard<std::mutex> lock(cache.mutex);
            if ((cache.legSlots.size() == n) && cache.legSlots[a].leg && (cache.legSlots[a].hash == legHash) && (cache.legSlots[a].time == times[a]) && (cache.legSlots[a].view == (int)view)) {
                legs[a] = cache.legSlots[a].leg;
            }
        }
        if (!legs[a]) {
            const std::chrono::steady_clock::time_point legStarted = stats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
            legs[a] = effect->prepareOverlayMap_public(times[a], view, leg.inputNb);
            preparedLegs.fetch_add(1);
            legStat.fresh = true;
            if (stats) {
                legStat.ms = elapsedMs(legStarted);
            }
            if (legs[a] && legs[a]->settled()) {
                std::lock_guard<std::mutex> lock(cache.mutex);
                if (cache.legSlots.size() != n) {
                    cache.legSlots.assign(n, PreparedCache::LegSlot());
                }
                cache.legSlots[a].hash = legHash;
                cache.legSlots[a].time = times[a];
                cache.legSlots[a].view = (int)view;
                cache.legSlots[a].leg = legs[a];
            }
        }
        if (stats) {
            legStat.node = effect->getNode() ? effect->getNode()->getScriptName_mt_safe() : std::string();
            legStat.kind = legs[a] ? legs[a]->kind() : "none";
            legStat.settled = !legs[a] || legs[a]->settled();
            stats->legs.push_back(legStat);
        }
    }
    const PreparedOverlayMapChainConstPtr ret = chainOf(legs, times, view);
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (ret->settled()) {
        cache.hash = hash;
        cache.times = times;
        cache.view = view;
        cache.legs = legs;
        cache.chains[orientation] = ret;
        cache.chains[1 - orientation].reset();
        cache.unsettledLegs.clear();
    } else {
        cache.unsettledHash = hash;
        cache.unsettledTimes = times;
        cache.unsettledView = (int)view;
        cache.unsettledLegs = legs;
    }

    return ret;
} // OverlayMapChain::prepareLegs

Result
OverlayMapChain::mapPoint(double time,
                          ViewIdx view,
                          const Point& in,
                          Point* out,
                          std::vector<Point>* seeds) const
{
    const PreparedOverlayMapChainConstPtr prepared = prepare(time, view);

    if (!prepared) {
        return eUnmappable;
    }

    return prepared->mapPoint(in, out, seeds);
}

Result
OverlayMapChain::mapPolyline(double time,
                             ViewIdx view,
                             const std::vector<Point>& points,
                             bool closed,
                             double tolerancePx,
                             double viewportScale,
                             std::vector<std::vector<Point>>* runs) const
{
    const PreparedOverlayMapChainConstPtr prepared = prepare(time, view);

    if (!prepared) {
        runs->clear();

        return eUnmappable;
    }

    return prepared->mapPolyline(points, closed, tolerancePx, viewportScale, runs);
}

bool
inverseSeedsFrom(const PreparedOverlayMapChain& forward,
                 const Point& source,
                 std::vector<Point>* inverseSeeds)
{
    std::vector<Point> forwardSeeds;
    Point image = source;
    bool pending = false;

    if (!isUsable(forward.mapPoint(source, &image, &forwardSeeds, &pending))) {
        return false;
    }
    // Inverse leg k undoes forward leg n - 1 - k, so it lands on that leg's input: the output of
    // the forward leg before it, or source itself for the first forward leg.
    const std::size_t n = forwardSeeds.size();
    inverseSeeds->resize(n);
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t forwardLeg = n - 1 - k;
        (*inverseSeeds)[k] = (forwardLeg > 0) ? forwardSeeds[forwardLeg - 1] : source;
    }

    return true;
}

Result
invertPoint(const PreparedOverlayMapChain& inverse,
            const Point& target,
            const std::vector<std::vector<Point>>& seedSets,
            const Point* reference,
            Point* out,
            std::vector<Point>* seeds,
            bool* pendingLegs)
{
    Result best = eUnmappable;
    double bestDistance = std::numeric_limits<double>::infinity();
    Point bestPoint = target;
    std::vector<Point> bestSeeds;
    bool bestPending = false;
    const std::size_t n = inverse.legCount();

    for (std::size_t attempt = 0; attempt <= seedSets.size(); ++attempt) {
        std::vector<Point> trialSeeds;
        if (attempt < seedSets.size()) {
            if (seedSets[attempt].size() != n) {
                continue;
            }
            trialSeeds = seedSets[attempt];
        } else {
            trialSeeds.assign(n, target);
        }
        Point p = target;
        bool pending = false;
        const Result result = inverse.mapPoint(target, &p, &trialSeeds, &pending);
        if (!isUsable(result) || !isFinite(p)) {
            continue;
        }
        const double d = reference ? distance(p, *reference) : 0.;
        if (isUsable(best) && !(d < bestDistance)) {
            continue;
        }
        best = result;
        bestDistance = d;
        bestPoint = p;
        bestSeeds.swap(trialSeeds);
        bestPending = pending;
        if (!reference) {
            break;
        }
    }
    if (!isUsable(best)) {
        return best;
    }
    *out = bestPoint;
    if (seeds) {
        seeds->swap(bestSeeds);
    }
    if (bestPending && pendingLegs) {
        *pendingLegs = true;
    }

    return best;
} // invertPoint

bool
inversePixelScale(const PreparedOverlayMapChain& inverse,
                  const Point& target,
                  const std::vector<Point>& seeds,
                  double pixelX,
                  double pixelY,
                  double* scaleX,
                  double* scaleY)
{
    if (!(pixelX > 0.) || !(pixelY > 0.)) {
        return false;
    }
    std::vector<Point> centreSeeds = seeds;
    if (centreSeeds.size() != inverse.legCount()) {
        centreSeeds.assign(inverse.legCount(), target);
    }
    bool pending = false;
    Point centre = target;
    std::vector<Point> centreOut = centreSeeds;
    if (!isUsable(inverse.mapPoint(target, &centre, &centreOut, &pending))) {
        return false;
    }
    // The preimage's change per screen pixel along one screen axis.
    const auto column = [&](double dx, double dy, Point* d) {
        Point lo = target, hi = target;
        lo.x -= dx;
        lo.y -= dy;
        hi.x += dx;
        hi.y += dy;
        Point loOut = centre, hiOut = centre;
        std::vector<Point> loSeeds = centreOut;
        std::vector<Point> hiSeeds = centreOut;
        bool p = false;
        const bool loOk = isUsable(inverse.mapPoint(lo, &loOut, &loSeeds, &p)) && isFinite(loOut);
        const bool hiOk = isUsable(inverse.mapPoint(hi, &hiOut, &hiSeeds, &p)) && isFinite(hiOut);
        if (loOk && hiOk) {
            d->x = 0.5 * (hiOut.x - loOut.x);
            d->y = 0.5 * (hiOut.y - loOut.y);
        } else if (hiOk) {
            d->x = hiOut.x - centre.x;
            d->y = hiOut.y - centre.y;
        } else if (loOk) {
            d->x = centre.x - loOut.x;
            d->y = centre.y - loOut.y;
        } else {
            return false;
        }

        return true;
    };
    Point cx, cy;
    if (!column(pixelX, 0., &cx) || !column(0., pixelY, &cy)) {
        return false;
    }
    const double sx = std::hypot(cx.x, cy.x);
    const double sy = std::hypot(cx.y, cy.y);
    if (!(sx > 0.) || !(sy > 0.) || !std::isfinite(sx) || !std::isfinite(sy)) {
        return false;
    }
    *scaleX = sx;
    *scaleY = sy;

    return true;
} // inversePixelScale

namespace {
    class ResultSurfaceLeg
        : public PreparedSurfaceLeg {
    public:
        ResultSurfaceLeg(Result result,
                         bool settled)
            : _result(result)
            , _settled(settled)
        {
        }

        virtual Result toSurface(const Point& /*in*/,
                                 std::vector<SurfacePoint>* /*out*/) const OVERRIDE FINAL
        {
            return _result;
        }

        virtual Result fromSurface(const SurfacePoint& /*in*/,
                                   Point* /*out*/) const OVERRIDE FINAL
        {
            return _result;
        }

        virtual Result pick(const SurfaceRay& /*ray*/,
                            SurfacePoint* /*out*/) const OVERRIDE FINAL
        {
            return _result;
        }

        virtual bool settled() const OVERRIDE FINAL
        {
            return _settled;
        }

    private:
        const Result _result;
        const bool _settled;
    };

    class ResultViewLeg
        : public PreparedViewLeg {
    public:
        ResultViewLeg(Result result,
                      bool settled)
            : _result(result)
            , _settled(settled)
        {
        }

        virtual Result project(const SurfacePoint& /*in*/,
                               Point* /*out*/,
                               bool* /*hidden*/) const OVERRIDE FINAL
        {
            return _result;
        }

        virtual Result ray(const Point& /*in*/,
                           SurfaceRay* /*out*/) const OVERRIDE FINAL
        {
            return _result;
        }

        virtual bool settled() const OVERRIDE FINAL
        {
            return _settled;
        }

    private:
        const Result _result;
        const bool _settled;
    };

    // A pending leg makes the whole mapping pending; otherwise the first failure ends it.
    Result
    worstOf(Result a,
            Result b)
    {
        if ((a == ePending) || (b == ePending)) {
            return ePending;
        }
        if (!isUsable(a)) {
            return a;
        }

        return isUsable(b) ? eMapped : b;
    }
} // anonymous namespace

PreparedSurfaceLegConstPtr
resultSurfaceLeg(Result result,
                 bool settled)
{
    return std::make_shared<ResultSurfaceLeg>(result, settled);
}

PreparedViewLegConstPtr
resultViewLeg(Result result,
              bool settled)
{
    return std::make_shared<ResultViewLeg>(result, settled);
}

PreparedSurfacePath::PreparedSurfacePath(const Part& before,
                                         const PreparedSurfaceLegConstPtr& surface,
                                         const PreparedViewLegConstPtr& view,
                                         const Part& after)
    : _before(before)
    , _surface(surface ? surface : resultSurfaceLeg(eUnmappable, true))
    , _view(view)
    , _after(after)
{
}

Result
PreparedSurfacePath::applyForward(const Part& part,
                                  const Point& in,
                                  Point* out)
{
    if (part.chain) {
        *out = in;
        const Result result = part.chain->mapPoint(in, out);
        if (result == eIdentity) {
            *out = in;
        }

        return result;
    }
    if (part.matrix.isIdentity()) {
        *out = in;

        return eIdentity;
    }

    return applyMatrix(part.matrix, in, out);
}

Result
PreparedSurfacePath::applyInverse(const Part& part,
                                  const Point& in,
                                  Point* out)
{
    if (part.chain) {
        if (!part.inverse) {
            return eUnmappable;
        }
        *out = in;
        const Result result = part.inverse->mapPoint(in, out);
        if (result == eIdentity) {
            *out = in;
        }

        return result;
    }
    if (part.matrix.isIdentity()) {
        *out = in;

        return eIdentity;
    }
    const double det = Transform::matDeterminant(part.matrix);
    if (!std::isfinite(det) || (std::fabs(det) < 1e-12)) {
        return eUnmappable;
    }

    return applyMatrix(Transform::matInverse(part.matrix, det), in, out);
}

Result
PreparedSurfacePath::mapToSurface(const Point& in,
                                  std::vector<SurfacePoint>* out) const
{
    out->clear();
    Point image = in;
    const Result before = applyForward(_before, in, &image);
    if (!isUsable(before)) {
        return before;
    }

    return worstOf(eMapped, _surface->toSurface(image, out));
}

Result
PreparedSurfacePath::mapPoint(const Point& in,
                              std::vector<ViewPoint>* out) const
{
    out->clear();
    if (!_view) {
        return eUnmappable;
    }
    std::vector<SurfacePoint> surface;
    const Result onSurface = mapToSurface(in, &surface);
    if (!isUsable(onSurface)) {
        return onSurface;
    }
    Result result = eUnmappable;
    for (std::size_t i = 0; i < surface.size(); ++i) {
        ViewPoint view;
        const Result shown = viewPoint(surface[i], &view);
        if (shown == ePending) {
            out->clear();

            return ePending;
        }
        if (!isUsable(shown)) {
            continue;
        }
        view.nearest = (i == 0) || !_surface->firstIsNearest();
        out->push_back(view);
        result = eMapped;
    }

    return result;
}

Result
PreparedSurfacePath::viewPoint(const SurfacePoint& in,
                               ViewPoint* out) const
{
    if (!_view) {
        return eUnmappable;
    }
    Point projected;
    const Result shown = _view->project(in, &projected, &out->hidden);
    if (!isUsable(shown)) {
        return shown;
    }
    const Result after = applyForward(_after, projected, &out->point);
    if (!isUsable(after)) {
        return after;
    }

    return isFinite(out->point) ? eMapped : eUnmappable;
}

Result
PreparedSurfacePath::invertRay(const SurfaceRay& ray,
                               Point* out) const
{
    SurfacePoint hit;
    const Result picked = _surface->pick(ray, &hit);
    if (!isUsable(picked)) {
        return picked;
    }
    Point image;
    const Result shown = _surface->fromSurface(hit, &image);
    if (!isUsable(shown)) {
        return shown;
    }
    const Result before = applyInverse(_before, image, out);

    return isUsable(before) ? eMapped : before;
}

Result
PreparedSurfacePath::invertPoint(const Point& target,
                                 Point* out) const
{
    if (!_view) {
        return eUnmappable;
    }
    Point viewPoint;
    const Result after = applyInverse(_after, target, &viewPoint);
    if (!isUsable(after)) {
        return after;
    }
    SurfaceRay ray;
    const Result cast = _view->ray(viewPoint, &ray);
    if (!isUsable(cast)) {
        return cast;
    }

    return invertRay(ray, out);
}

bool
PreparedSurfacePath::settled() const
{
    return _surface->settled() && (!_view || _view->settled()) && (!_before.chain || _before.chain->settled()) && (!_before.inverse || _before.inverse->settled()) && (!_after.chain || _after.chain->settled()) && (!_after.inverse || _after.inverse->settled());
}
} // namespace OverlayPointMap

NATRON_NAMESPACE_EXIT
