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

#include "GeoLattice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

// A rest point within this fraction of a cell of a grid point is taken to lie on it.
constexpr double kGridTolerance = 0.01;

typedef std::vector<std::pair<GeoIndex, double>> WeightList;

constexpr int kRadiiCircleSegments = 24;

std::vector<Vec3>
densePositions(const GeoDetail& detail,
               std::vector<GeoOffset>* offsets = nullptr)
{
    std::vector<Vec3> out;
    out.reserve(static_cast<std::size_t>(detail.pointCount()));
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(detail.pointPosition(offset));
        if (offsets) {
            offsets->push_back(offset);
        }
    });

    return out;
}

// The rest points (by point number) that restGroup selects.
bool
selectRestPoints(const GeoDetail& rest,
                 const std::vector<GeoOffset>& restOffsets,
                 const std::string& restGroup,
                 std::vector<GeoIndex>* selected,
                 std::string* error)
{
    GeoElementMask restMask;
    if (!geoSelectElements(rest, eGeoAttribClassPoint, restGroup, &restMask, error)) {
        return false;
    }
    selected->clear();
    for (std::size_t n = 0; n < restOffsets.size(); ++n) {
        const std::size_t offset = (std::size_t)restOffsets[n];
        if (offset < restMask.size() && restMask[offset]) {
            selected->push_back((GeoIndex)n);
        }
    }

    return true;
}

// Sums the weights of repeated points; the order of the result is by point number.
void
mergeWeights(WeightList& list)
{
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::size_t out = 0;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (out > 0 && list[out - 1].first == list[i].first) {
            list[out - 1].second += list[i].second;
        } else {
            list[out++] = list[i];
        }
    }
    list.resize(out);
    list.erase(std::remove_if(list.begin(), list.end(), [](const auto& e) { return e.second == 0.; }), list.end());
}

std::vector<double>
linearBasis(int divisions,
            double t)
{
    std::vector<double> b(static_cast<std::size_t>(divisions + 1), 0.);
    const double x = t * divisions;
    const int cell = std::clamp((int)std::floor(x), 0, divisions - 1);
    const double f = x - cell;
    b[(std::size_t)cell] = 1. - f;
    b[(std::size_t)cell + 1] = f;

    return b;
}

std::vector<double>
bernsteinBasis(int divisions,
               double t)
{
    std::vector<double> b(static_cast<std::size_t>(divisions + 1), 0.);
    b[0] = 1.;
    for (int degree = 1; degree <= divisions; ++degree) {
        for (int i = degree; i >= 0; --i) {
            const double fromLeft = i > 0 ? t * b[(std::size_t)i - 1] : 0.;
            b[(std::size_t)i] = (1. - t) * b[(std::size_t)i] + fromLeft;
        }
    }

    return b;
}

// Uniform B-spline basis over divisions + 1 control points with a clamped knot vector, so the
// end control points are interpolated.
std::vector<double>
nurbsBasis(int divisions,
           int order,
           double t)
{
    const std::int64_t n = (std::int64_t)divisions + 1;
    const std::int64_t k = std::clamp<std::int64_t>(order, 2, n);
    const std::int64_t p = k - 1;
    std::vector<double> knots(static_cast<std::size_t>(n + k), 0.);
    for (std::int64_t i = 0; i < n + k; ++i) {
        if (i >= n) {
            knots[(std::size_t)i] = 1.;
        } else if (i >= k) {
            knots[(std::size_t)i] = double(i - k + 1) / double(n - k + 1);
        }
    }
    std::int64_t span = n - 1;
    if (t < 1.) {
        span = p;
        while (span < n - 1 && t >= knots[(std::size_t)span + 1]) {
            ++span;
        }
    }
    std::vector<double> local(static_cast<std::size_t>(p + 1), 0.);
    std::vector<double> left(static_cast<std::size_t>(p + 1), 0.);
    std::vector<double> right(static_cast<std::size_t>(p + 1), 0.);
    local[0] = 1.;
    for (std::int64_t j = 1; j <= p; ++j) {
        left[(std::size_t)j] = t - knots[(std::size_t)(span + 1 - j)];
        right[(std::size_t)j] = knots[(std::size_t)(span + j)] - t;
        double saved = 0.;
        for (std::int64_t r = 0; r < j; ++r) {
            const double denominator = right[(std::size_t)r + 1] + left[(std::size_t)(j - r)];
            const double temp = denominator != 0. ? local[(std::size_t)r] / denominator : 0.;
            local[(std::size_t)r] = saved + right[(std::size_t)r + 1] * temp;
            saved = left[(std::size_t)(j - r)] * temp;
        }
        local[(std::size_t)j] = saved;
    }
    std::vector<double> b(static_cast<std::size_t>(n), 0.);
    for (std::int64_t j = 0; j <= p; ++j) {
        b[(std::size_t)(span - p + j)] = local[(std::size_t)j];
    }

    return b;
}

struct Grid {
    std::array<int, 3> divisions = { 1, 1, 1 };
    std::array<int, 3> count = { 2, 2, 2 };
    Vec3 lo = { 0., 0., 0. };
    Vec3 extent = { 1., 1., 1. };
    // For each grid point, the rest points it moves with and their weights.
    std::vector<WeightList> nodes;

    std::size_t index(int i,
                      int j,
                      int k) const
    {
        return (std::size_t)i + (std::size_t)count[0] * ((std::size_t)j + (std::size_t)count[1] * (std::size_t)k);
    }

    bool onSurface(int i,
                   int j,
                   int k) const
    {
        return i == 0 || j == 0 || k == 0 || i == divisions[0] || j == divisions[1] || k == divisions[2];
    }
};

bool
buildGrid(const std::vector<Vec3>& rest,
          const GeoLatticeParams& params,
          Grid* grid,
          std::string* error)
{
    for (int a = 0; a < 3; ++a) {
        if (params.divisions[(std::size_t)a] < 1) {
            *error = "GeoLattice needs at least one division along each axis.";

            return false;
        }
        if (params.divisions[(std::size_t)a] == std::numeric_limits<int>::max()) {
            *error = "GeoLattice's Divisions of " + std::to_string(params.divisions[(std::size_t)a])
                + " along an axis is too large: its grid point count does not fit in an int.";

            return false;
        }
        grid->divisions[(std::size_t)a] = params.divisions[(std::size_t)a];
        grid->count[(std::size_t)a] = params.divisions[(std::size_t)a] + 1;
    }
    std::size_t total = 1;
    for (std::size_t a = 0; a < 3; ++a) {
        if (__builtin_mul_overflow(total, (std::size_t)grid->count[a], &total)) {
            *error = "GeoLattice's Divisions make more grid points than can be addressed.";

            return false;
        }
    }
    if (rest.empty()) {
        *error = "GeoLattice's Rest Lattice has no points.";

        return false;
    }
    Vec3 lo = rest[0];
    Vec3 hi = rest[0];
    for (const Vec3& p : rest) {
        for (std::size_t c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], p[c]);
            hi[c] = std::max(hi[c], p[c]);
        }
    }
    for (std::size_t c = 0; c < 3; ++c) {
        grid->extent[c] = hi[c] - lo[c];
        if (!(grid->extent[c] > 0.) || !std::isfinite(grid->extent[c])) {
            *error = "GeoLattice's Rest Lattice is flat: its bounding box needs a size along every axis.";

            return false;
        }
    }
    grid->lo = lo;
    std::vector<std::vector<GeoIndex>> members(total);
    for (std::size_t n = 0; n < rest.size(); ++n) {
        std::array<int, 3> at;
        for (std::size_t c = 0; c < 3; ++c) {
            const double t = (rest[n][c] - lo[c]) / grid->extent[c] * grid->divisions[c];
            const double nearest = std::round(t);
            if (std::abs(t - nearest) > kGridTolerance) {
                *error = "GeoLattice's Rest Lattice point " + std::to_string(n) + " does not lie on the grid its bounding box and "
                                                                                  "Divisions make; the Divisions must match the lattice's.";

                return false;
            }
            at[c] = (int)nearest;
        }
        members[grid->index(at[0], at[1], at[2])].push_back((GeoIndex)n);
    }

    grid->nodes.assign(total, WeightList());
    for (int k = 0; k < grid->count[2]; ++k) {
        for (int j = 0; j < grid->count[1]; ++j) {
            for (int i = 0; i < grid->count[0]; ++i) {
                const std::vector<GeoIndex>& m = members[grid->index(i, j, k)];
                if (m.empty()) {
                    if (grid->onSurface(i, j, k)) {
                        *error = "GeoLattice's Rest Lattice has no point at grid point (" + std::to_string(i) + ", " + std::to_string(j) + ", "
                            + std::to_string(k) + "); the Divisions must match the lattice's.";

                        return false;
                    }
                    continue;
                }
                WeightList& node = grid->nodes[grid->index(i, j, k)];
                for (GeoIndex p : m) {
                    node.emplace_back(p, 1. / (double)m.size());
                }
            }
        }
    }

    // Interior grid points without a rest point blend the surface points around them as a
    // transfinite (Coons) volume, which reproduces any affine motion of the surface exactly.
    const int I = grid->divisions[0];
    const int J = grid->divisions[1];
    const int K = grid->divisions[2];
    for (int k = 1; k < K; ++k) {
        for (int j = 1; j < J; ++j) {
            for (int i = 1; i < I; ++i) {
                const std::size_t self = grid->index(i, j, k);
                if (!members[self].empty()) {
                    continue;
                }
                const double u = double(i) / I;
                const double v = double(j) / J;
                const double w = double(k) / K;
                const double us[2] = { 1. - u, u };
                const double vs[2] = { 1. - v, v };
                const double ws[2] = { 1. - w, w };
                const int is[2] = { 0, I };
                const int js[2] = { 0, J };
                const int ks[2] = { 0, K };
                WeightList blend;
                auto add = [&](int a, int b, int c, double coefficient) {
                    for (const auto& e : grid->nodes[grid->index(a, b, c)]) {
                        blend.emplace_back(e.first, e.second * coefficient);
                    }
                };
                for (int s = 0; s < 2; ++s) {
                    add(is[s], j, k, us[s]);
                    add(i, js[s], k, vs[s]);
                    add(i, j, ks[s], ws[s]);
                }
                for (int s = 0; s < 2; ++s) {
                    for (int r = 0; r < 2; ++r) {
                        add(is[s], js[r], k, -us[s] * vs[r]);
                        add(is[s], j, ks[r], -us[s] * ws[r]);
                        add(i, js[s], ks[r], -vs[s] * ws[r]);
                    }
                }
                for (int s = 0; s < 2; ++s) {
                    for (int r = 0; r < 2; ++r) {
                        for (int q = 0; q < 2; ++q) {
                            add(is[s], js[r], ks[q], us[s] * vs[r] * ws[q]);
                        }
                    }
                }
                mergeWeights(blend);
                grid->nodes[self] = std::move(blend);
            }
        }
    }

    return true;
}

std::vector<double>
axisBasis(const GeoLatticeParams& params,
          std::size_t axis,
          double t)
{
    const int divisions = params.divisions[axis];
    switch (params.interpolation) {
    case eGeoLatticeInterpolationLinear:
        return linearBasis(divisions, t);
    case eGeoLatticeInterpolationNurbs:
        return nurbsBasis(divisions, params.order[axis], t);
    case eGeoLatticeInterpolationBezier:
    default:
        return bernsteinBasis(divisions, t);
    }
}

GeoCaptureConstPtr
captureLattice(const std::vector<Vec3>& positions,
               const GeoElementMask& mask,
               const std::vector<Vec3>& rest,
               const GeoLatticeParams& params,
               std::string* error)
{
    Grid grid;
    if (!buildGrid(rest, params, &grid, error)) {
        return GeoCaptureConstPtr();
    }
    std::vector<WeightList> perPoint(mask.size());
    geoParallelFor(mask.size(), [&](std::size_t offset) {
        if (!mask[offset]) {
            return;
        }
        const Vec3& p = positions[offset];
        Vec3 t;
        double distance2 = 0.;
        for (std::size_t c = 0; c < 3; ++c) {
            const double raw = (p[c] - grid.lo[c]) / grid.extent[c];
            t[c] = std::clamp(raw, 0., 1.);
            const double outside = (raw - t[c]) * grid.extent[c];
            distance2 += outside * outside;
        }
        const double distance = std::sqrt(distance2);
        double scale = 1.;
        if (distance > 0. && params.falloff >= 0.) {
            scale = params.falloff > 0. ? std::max(0., 1. - distance / params.falloff) : 0.;
        }
        if (!(scale > 0.)) {
            return;
        }
        const std::vector<double> bx = axisBasis(params, 0, t[0]);
        const std::vector<double> by = axisBasis(params, 1, t[1]);
        const std::vector<double> bz = axisBasis(params, 2, t[2]);
        WeightList& list = perPoint[offset];
        for (std::size_t k = 0; k < bz.size(); ++k) {
            if (bz[k] == 0.) {
                continue;
            }
            for (std::size_t j = 0; j < by.size(); ++j) {
                const double wyz = by[j] * bz[k];
                if (wyz == 0.) {
                    continue;
                }
                for (std::size_t i = 0; i < bx.size(); ++i) {
                    const double weight = bx[i] * wyz * scale;
                    if (weight == 0.) {
                        continue;
                    }
                    for (const auto& e : grid.nodes[grid.index((int)i, (int)j, (int)k)]) {
                        list.emplace_back(e.first, e.second * weight);
                    }
                }
            }
        }
        mergeWeights(list);
    });

    auto capture = std::make_shared<GeoCapture>();
    capture->starts.assign(mask.size() + 1, 0);
    std::size_t total = 0;
    for (std::size_t offset = 0; offset < perPoint.size(); ++offset) {
        capture->starts[offset] = total;
        total += perPoint[offset].size();
    }
    capture->starts[perPoint.size()] = total;
    capture->restPoints.reserve(total);
    capture->weights.reserve(total);
    for (const WeightList& list : perPoint) {
        for (const auto& e : list) {
            capture->restPoints.push_back(e.first);
            capture->weights.push_back(e.second);
        }
    }

    return capture;
}

GeoCaptureConstPtr
captureRestPoints(const std::vector<Vec3>& positions,
                  const GeoElementMask& mask,
                  const std::vector<Vec3>& rest,
                  const std::vector<GeoIndex>& selected,
                  const GeoLatticeParams& params)
{
    std::vector<std::array<double, 3>> at;
    at.reserve(selected.size());
    for (GeoIndex n : selected) {
        at.push_back(rest[(std::size_t)n]);
    }
    const GeoPointTree tree { std::span<const std::array<double, 3>>(at), std::span<const GeoIndex>(selected) };

    std::vector<WeightList> perPoint(mask.size());
    geoParallelFor(mask.size(), [&](std::size_t offset) {
        if (!mask[offset] || tree.size() == 0) {
            return;
        }
        const Vec3& p = positions[offset];
        std::vector<GeoIndex> found;
        tree.within(p, params.radius, 0, found);
        WeightList& list = perPoint[offset];
        double sum = 0.;
        for (GeoIndex n : found) {
            const Vec3& r = rest[(std::size_t)n];
            const double dx = p[0] - r[0], dy = p[1] - r[1], dz = p[2] - r[2];
            const double w = geoCaptureKernel(params.kernel, std::sqrt(dx * dx + dy * dy + dz * dz) / params.radius);
            if (w > 0.) {
                list.emplace_back(n, w);
                sum += w;
            }
        }
        if (sum > params.normalizeThreshold && sum > 0.) {
            for (auto& e : list) {
                e.second /= sum;
            }
        }
        mergeWeights(list);
    });

    auto capture = std::make_shared<GeoCapture>();
    capture->starts.assign(mask.size() + 1, 0);
    std::size_t total = 0;
    for (std::size_t offset = 0; offset < perPoint.size(); ++offset) {
        capture->starts[offset] = total;
        total += perPoint[offset].size();
    }
    capture->starts[perPoint.size()] = total;
    capture->restPoints.reserve(total);
    capture->weights.reserve(total);
    for (const WeightList& list : perPoint) {
        for (const auto& e : list) {
            capture->restPoints.push_back(e.first);
            capture->weights.push_back(e.second);
        }
    }

    return capture;
}

void
appendRadiiCircles(GeoDetailBuilder& builder,
                   const std::vector<Vec3>& rest,
                   const std::vector<GeoIndex>& selected,
                   double radius)
{
    if (selected.empty()) {
        return;
    }
    constexpr double kTwoPi = 6.28318530717958647692;
    const std::size_t perPoint = 3 * (std::size_t)kRadiiCircleSegments;
    const GeoOffset first = builder.appendPoints((GeoIndex)(selected.size() * perPoint));
    std::vector<GeoOffset> primitives;
    primitives.reserve(selected.size() * 3);
    std::vector<GeoOffset> loop((std::size_t)kRadiiCircleSegments + 1);
    for (std::size_t s = 0; s < selected.size(); ++s) {
        const Vec3& c = rest[(std::size_t)selected[s]];
        for (std::size_t plane = 0; plane < 3; ++plane) {
            const std::size_t a = plane;
            const std::size_t b = (plane + 1) % 3;
            const GeoOffset base = first + (GeoOffset)(s * perPoint + plane * (std::size_t)kRadiiCircleSegments);
            for (int i = 0; i < kRadiiCircleSegments; ++i) {
                const double angle = kTwoPi * i / kRadiiCircleSegments;
                Vec3 p = c;
                p[a] += radius * std::cos(angle);
                p[b] += radius * std::sin(angle);
                builder.setPointPosition(base + i, p[0], p[1], p[2]);
                loop[(std::size_t)i] = base + i;
            }
            loop[(std::size_t)kRadiiCircleSegments] = base;
            primitives.push_back(builder.appendPrimitive(eGeoPrimitivePolyline, std::span<const GeoOffset>(loop)));
        }
    }
    GeoElementGroup* group = builder.groupForWriting(eGeoAttribClassPrimitive, kGeoLatticeRadiiGroup);
    if (!group) {
        group = &builder.addGroup(eGeoAttribClassPrimitive, kGeoLatticeRadiiGroup);
    }
    group->add(std::span<const GeoOffset>(primitives));
}

U64
paramsKey(const GeoLatticeParams& params)
{
    if (params.mode == eGeoLatticeModePoints) {
        U64 h = GeoCaptureCache::combine(0x4c6174506f696e74ULL, (U64)params.kernel);
        h = GeoCaptureCache::combineDouble(h, params.radius);
        h = GeoCaptureCache::combineDouble(h, params.normalizeThreshold);
        h = GeoCaptureCache::combine(h, (U64)params.restGroup.size());
        for (char c : params.restGroup) {
            h = GeoCaptureCache::combine(h, (U64)(unsigned char)c);
        }

        return h;
    }
    U64 h = GeoCaptureCache::combine(0x4c61747469636521ULL, (U64)params.interpolation);
    for (std::size_t a = 0; a < 3; ++a) {
        h = GeoCaptureCache::combine(h, (U64)(std::int64_t)params.divisions[a]);
        const int order = params.interpolation == eGeoLatticeInterpolationNurbs ? params.order[a] : 0;
        h = GeoCaptureCache::combine(h, (U64)(std::int64_t)order);
    }

    return GeoCaptureCache::combineDouble(h, params.falloff);
}
} // anonymous namespace

bool
geoLattice(GeoDetailBuilder& builder,
           const GeoDetail& rest,
           const GeoDetail& deformed,
           const GeoLatticeParams& params,
           GeoCaptureCache* cache,
           std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        if (rest.pointCount() != deformed.pointCount()) {
            return fail("GeoLattice's Rest Lattice has " + std::to_string(rest.pointCount()) + " points but its Deformed Lattice has "
                        + std::to_string(deformed.pointCount()) + "; they must have the same points.");
        }
        const bool pointsMode = params.mode == eGeoLatticeModePoints;
        if (pointsMode && (!(params.radius > 0.) || !std::isfinite(params.radius))) {
            return fail("GeoLattice needs a positive Radius in Points mode.");
        }
        std::string error;
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &mask, &error)) {
            return fail(error);
        }
        const std::vector<Vec3> positions = geoPointPositions(builder.detail());
        std::vector<GeoOffset> restOffsets;
        const std::vector<Vec3> restPositions = densePositions(rest, &restOffsets);
        const std::vector<Vec3> deformedPositions = densePositions(deformed);
        std::vector<GeoIndex> selectedRest;
        if (pointsMode && !selectRestPoints(rest, restOffsets, params.restGroup, &selectedRest, &error)) {
            return fail(error);
        }

        auto compute = [&](std::string* captureError) {
            if (pointsMode) {
                return captureRestPoints(positions, mask, restPositions, selectedRest, params);
            }

            return captureLattice(positions, mask, restPositions, params, captureError);
        };
        GeoCaptureConstPtr capture;
        if (cache) {
            const GeoCaptureKey key { GeoCaptureCache::geometryKey(builder.detail(), mask), rest.contentHash(), paramsKey(params) };
            capture = cache->findOrCapture(key, compute, &error);
        } else {
            capture = compute(&error);
        }
        if (!capture) {
            return fail(error);
        }

        std::vector<Vec3> motion(restPositions.size());
        for (std::size_t n = 0; n < motion.size(); ++n) {
            for (std::size_t c = 0; c < 3; ++c) {
                motion[n][c] = deformedPositions[n][c] - restPositions[n][c];
            }
        }
        for (std::size_t offset = 0; offset < mask.size(); ++offset) {
            const std::size_t begin = capture->starts[offset];
            const std::size_t end = capture->starts[offset + 1];
            if (!mask[offset] || begin == end) {
                continue;
            }
            Vec3 p = positions[offset];
            for (std::size_t e = begin; e < end; ++e) {
                const Vec3& m = motion[(std::size_t)capture->restPoints[e]];
                const double w = capture->weights[e];
                for (std::size_t c = 0; c < 3; ++c) {
                    p[c] += w * m[c];
                }
            }
            builder.setPointPosition((GeoOffset)offset, p[0], p[1], p[2]);
        }
        if (pointsMode && params.visualizeRadii) {
            appendRadiiCircles(builder, restPositions, selectedRest, params.radius);
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoLattice

GeoLattice::GeoLattice(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoLattice::~GeoLattice()
{
}

const NodeSpec*
GeoLattice::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {
KnobIntPtr
addIntTripleKnob(KnobHolder* holder,
                 const KnobPagePtr& page,
                 const QString& label,
                 const char* name,
                 const QString& toolTip,
                 int defaultValue,
                 int minimum,
                 int displayMaximum)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label.toStdString(), 3);
    knob->setName(name);
    knob->setHintToolTip(toolTip.toStdString());
    for (int d = 0; d < 3; ++d) {
        knob->setDefaultValue(defaultValue, d);
        knob->setMinimum(minimum, d);
        knob->setDisplayMinimum(minimum, d);
        knob->setDisplayMaximum(displayMaximum, d);
    }
    knob->setAnimationEnabled(false);
    page->addKnob(knob);

    return knob;
}
} // anonymous namespace

void
GeoLattice::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoLatticeParamGroup,
                                 tr("The points to deform: a group pattern read over the points (group names, globs, point numbers, "
                                    "@attr comparisons, ! and ^). Empty is every point."),
                                 std::string());
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("lattice", tr("Lattice").toStdString(),
                                 tr("The rest and deformed inputs are a box lattice of Divisions, as a subdivided box makes.").toStdString()));
    modes.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                 tr("The rest and deformed inputs are any point cloud with the same points; each rest point captures the "
                                    "points within the Radius.")
                                     .toStdString()));
    _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kGeoLatticeParamMode, tr("What the rest and deformed inputs are."), modes,
                                (int)eGeoLatticeModeLattice);
    _divisions = addIntTripleKnob(this, page, tr("Divisions"), kGeoLatticeParamDivisions,
                                  tr("The number of cells of the lattice along X, Y and Z. It must match the lattice on the Rest Lattice "
                                     "input, which has one more point than this along each axis."),
                                  2, 1, 16);
    std::vector<ChoiceOption> interpolations;
    interpolations.push_back(ChoiceOption("linear", tr("Linear").toStdString(),
                                          tr("Each point follows the eight lattice points of its cell, blended linearly.").toStdString()));
    interpolations.push_back(ChoiceOption("bezier", tr("Bezier").toStdString(),
                                          tr("Each point follows every lattice point as a Bezier volume; nearer lattice points weigh more.")
                                              .toStdString()));
    interpolations.push_back(ChoiceOption("nurbs", tr("NURBS").toStdString(),
                                          tr("Each point follows the lattice points nearest it along each axis, as many as the Order, as a "
                                             "NURBS volume.")
                                              .toStdString()));
    _interpolation = geoOpsAddChoiceKnob(this, page, tr("Interpolation"), kGeoLatticeParamInterpolation,
                                         tr("How the lattice's motion is interpolated over the points inside it."), interpolations,
                                         (int)eGeoLatticeInterpolationBezier);
    _order = addIntTripleKnob(this, page, tr("Order"), kGeoLatticeParamOrder,
                              tr("The NURBS order along X, Y and Z: 2 is linear, higher is smoother but strays further from the lattice. "
                                 "Above Divisions + 1 it smooths no further."),
                              3, 2, 11);
    _falloff = geoOpsAddDoubleKnob(this, page, tr("Falloff"), kGeoLatticeParamFalloff,
                                   tr("How far outside the rest lattice points are still deformed. Points on its surface move fully, points "
                                      "this far away do not move, and the motion fades linearly between. 0 leaves every point outside alone; "
                                      "a negative value deforms every point, those outside by the motion at the nearest place on the lattice."),
                                   1, 0., -1., 10.);
    _restGroup = geoOpsAddStringKnob(this, page, tr("Rest Group"), kGeoLatticeParamRestGroup,
                                     tr("The rest points that capture, a group pattern read over the Rest Lattice's points; the deformed "
                                        "points with the same numbers drive them. Empty is every point."),
                                     std::string());
    std::vector<ChoiceOption> kernels;
    kernels.push_back(ChoiceOption("wyvill", tr("Wyvill").toStdString(),
                                   tr("1 - 4/9 t^6 + 17/9 t^4 - 22/9 t^2, with t the distance over the Radius.").toStdString()));
    kernels.push_back(ChoiceOption("elendt", tr("Elendt").toStdString(),
                                   tr("(1 - t^2)^2: close to Wyvill, the simplest and fastest.").toStdString()));
    kernels.push_back(ChoiceOption("blinn", tr("Blinn").toStdString(),
                                   tr("A Gaussian brought to zero at the Radius: the strongest core.").toStdString()));
    kernels.push_back(ChoiceOption("links", tr("Links").toStdString(),
                                   tr("1 - 3 t^2 up to t = 1/3, then 1.5 (1 - t)^2.").toStdString()));
    kernels.push_back(ChoiceOption("renderman", tr("RenderMan").toStdString(),
                                   tr("1 - 3 t^2 + 3 t^4 - t^6.").toStdString()));
    kernels.push_back(ChoiceOption("hart", tr("Hart").toStdString(),
                                   tr("1 - 6 t^5 + 15 t^4 - 10 t^3.").toStdString()));
    _kernelFunction = geoOpsAddChoiceKnob(this, page, tr("Kernel Function"), kGeoLatticeParamKernelFunction,
                                          tr("How a rest point's influence falls off from 1 at its position to 0 at the Radius."), kernels,
                                          (int)eGeoCaptureKernelWyvill);
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kGeoLatticeParamRadius,
                                  tr("How far each rest point's influence reaches. Larger radii average more rest points and deform "
                                     "more smoothly; smaller ones give sharper, more local deformations."),
                                  1, 1., 0., 10.);
    _normalizeThreshold = geoOpsAddDoubleKnob(this, page, tr("Normalize Threshold"), kGeoLatticeParamNormalizeThreshold,
                                              tr("A point whose capture weights sum to more than this has them divided by their sum, so it "
                                                 "follows the rest points fully; below it the weights are kept and the motion fades out "
                                                 "toward the edge of the capture regions. 0 gives a steep transition at that edge, larger "
                                                 "values a smoother one."),
                                              1, 1., 0., 4.);
    _visualizeRadii = geoOpsAddBoolKnob(this, page, tr("Visualize Radii"), kGeoLatticeParamVisualizeRadii,
                                        tr("Add three circles of the Radius around each capturing rest point, at its rest position, to the "
                                           "output, in the primitive group latticeRadii."),
                                        false);

    updateEnabled();
}

void
GeoLattice::updateEnabled()
{
    const KnobChoicePtr mode = _mode.lock();
    const bool points = mode && mode->getValue() == (int)eGeoLatticeModePoints;
    const KnobChoicePtr interpolation = _interpolation.lock();
    const bool nurbs = interpolation && interpolation->getValue() == (int)eGeoLatticeInterpolationNurbs;
    if (const KnobIntPtr k = _divisions.lock()) {
        k->setAllDimensionsEnabled(!points);
    }
    if (interpolation) {
        interpolation->setAllDimensionsEnabled(!points);
    }
    if (const KnobIntPtr k = _order.lock()) {
        k->setAllDimensionsEnabled(!points && nurbs);
    }
    if (const KnobDoublePtr k = _falloff.lock()) {
        k->setAllDimensionsEnabled(!points);
    }
    if (const KnobStringPtr k = _restGroup.lock()) {
        k->setAllDimensionsEnabled(points);
    }
    if (const KnobChoicePtr k = _kernelFunction.lock()) {
        k->setAllDimensionsEnabled(points);
    }
    if (const KnobDoublePtr k = _radius.lock()) {
        k->setAllDimensionsEnabled(points);
    }
    if (const KnobDoublePtr k = _normalizeThreshold.lock()) {
        k->setAllDimensionsEnabled(points);
    }
    if (const KnobBoolPtr k = _visualizeRadii.lock()) {
        k->setAllDimensionsEnabled(points);
    }
}

void
GeoLattice::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoLattice::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr interpolation = _interpolation.lock();
    const KnobChoicePtr mode = _mode.lock();
    if ((interpolation && k == interpolation.get()) || (mode && k == mode.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoLatticeParams
GeoLattice::readParams(double time,
                       ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoLatticeParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t i = (std::size_t)d;
        p.divisions[i] = valueAt<KnobInt, int>(_divisions, p.divisions[i], time, view, d);
        p.order[i] = valueAt<KnobInt, int>(_order, p.order[i], time, view, d);
    }
    const int interpolation = valueAt<KnobChoice, int>(_interpolation, (int)p.interpolation, time, view);
    if (interpolation >= (int)eGeoLatticeInterpolationLinear && interpolation <= (int)eGeoLatticeInterpolationNurbs) {
        p.interpolation = (GeoLatticeInterpolationEnum)interpolation;
    }
    p.falloff = valueAt<KnobDouble, double>(_falloff, p.falloff, time, view);
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, time, view);
    if (mode >= (int)eGeoLatticeModeLattice && mode <= (int)eGeoLatticeModePoints) {
        p.mode = (GeoLatticeModeEnum)mode;
    }
    p.restGroup = valueAt<KnobString, std::string>(_restGroup, p.restGroup, time, view);
    const int kernel = valueAt<KnobChoice, int>(_kernelFunction, (int)p.kernel, time, view);
    if (kernel >= (int)eGeoCaptureKernelWyvill && kernel <= (int)eGeoCaptureKernelHart) {
        p.kernel = (GeoCaptureKernelEnum)kernel;
    }
    p.radius = valueAt<KnobDouble, double>(_radius, p.radius, time, view);
    p.normalizeThreshold = valueAt<KnobDouble, double>(_normalizeThreshold, p.normalizeThreshold, time, view);
    p.visualizeRadii = valueAt<KnobBool, bool>(_visualizeRadii, p.visualizeRadii, time, view);

    return p;
}

StatusEnum
GeoLattice::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoDetailConstPtr rest = args.getInputDetail(1);
    const GeoDetailConstPtr deformed = args.getInputDetail(2);
    if (!args.getInputDetail(0) || !rest || !deformed) {
        if (errorMessage) {
            *errorMessage = tr("GeoLattice needs geometry on its Geometry, Rest Lattice and Deformed Lattice inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoLatticeParams params = readParams(args.time, args.view);
    GeoCaptureCache* cache = &_captureCache;

    return renderGeometryFromInput(args, 0, [&rest, &deformed, &params, cache](GeoDetailBuilder& detail, std::string* error) { return geoLattice(detail, *rest, *deformed, params, cache, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
