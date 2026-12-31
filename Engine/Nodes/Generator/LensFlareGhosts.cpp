/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

// Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later, v1.0.3 at
// 9ce30b0): flare/engine/tasks/common/disc.py, flare/engine/tasks/preprocess.py,
// flare/engine/tasks/shaders/preprocess.comp and flare/engine/tasks/raytrace.py.

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "LensFlareGhosts.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>

#include "Engine/Optics/Paraxial.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareGhosts {

int
DiscMesh::vertexIndex(int ring,
                      int point)
{
    if (ring < 0) {
        return 0;
    }
    const int count = (ring + 1) * 6;

    return 1 + 3 * ring * (ring + 1) + point % count;
}

std::vector<Vec2>
DiscMesh::vertices(double radius,
                   int divisions)
{
    std::vector<Vec2> out;
    out.reserve((std::size_t)vertexCount(divisions));
    out.push_back(Vec2());
    for (int ring = 0; ring < divisions; ++ring) {
        const double scale = (double)(ring + 1) / divisions;
        const int count = (ring + 1) * 6;
        const double step = 2. * std::numbers::pi / count;
        for (int point = 0; point < count; ++point) {
            out.push_back(Vec2 { radius * std::cos(step * point) * scale, radius * std::sin(step * point) * scale });
        }
    }

    return out;
}

std::vector<std::array<int, 3>>
DiscMesh::triangles(int divisions)
{
    std::vector<std::array<int, 3>> out;
    out.reserve((std::size_t)triangleCount(divisions));
    for (int ring = 0; ring < divisions; ++ring) {
        const int inner = ring - 1;
        int innerPoint = 0;
        const int count = (ring + 1) * 6;
        for (int point = 0; point < count; ++point) {
            if (point % (ring + 1) == 0) {
                out.push_back({ vertexIndex(inner, innerPoint), vertexIndex(ring, point + 1), vertexIndex(ring, point) });
            } else {
                out.push_back({ vertexIndex(inner, innerPoint), vertexIndex(inner, innerPoint + 1), vertexIndex(ring, point) });
                out.push_back({ vertexIndex(inner, innerPoint + 1), vertexIndex(ring, point + 1), vertexIndex(ring, point) });
                ++innerPoint;
            }
        }
    }

    return out;
}

std::vector<std::array<int, 6>>
DiscMesh::neighbours(int divisions)
{
    std::vector<std::array<int, 6>> out((std::size_t)vertexCount(divisions));
    std::vector<int> filled(out.size(), 0);
    for (std::array<int, 6>& n : out) {
        n.fill(-1);
    }
    const std::vector<std::array<int, 3>> tris = triangles(divisions);
    for (int face = 0; face < (int)tris.size(); ++face) {
        for (int v : tris[face]) {
            out[v][filled[v]++] = face;
        }
    }

    return out;
}

double
DiscMesh::triangleArea(double radius,
                       int divisions)
{
    return std::numbers::pi * radius * radius / (double)triangleCount(divisions);
}

Optics::Vec3
lightDirection(double x,
               double y,
               const FilmFormat& format,
               double sensorWidthMm,
               double focalLengthMm,
               double focalLengthXMm)
{
    const double width = format.x2 - format.x1;
    const double height = format.y2 - format.y1;
    if (width <= 0. || height <= 0.) {
        return Optics::Vec3 { 0., 0., 1. };
    }
    const double ndcX = 2. * (x - format.x1) / width - 1.;
    const double ndcY = 2. * (y - format.y1) / height - 1.;
    const double sensorHeightMm = sensorWidthMm * height / width;
    Optics::Vec3 d { ndcX * sensorWidthMm / 2., ndcY * sensorHeightMm / 2., focalLengthMm };
    if (focalLengthXMm > 0. && focalLengthXMm != focalLengthMm) {
        d.x *= focalLengthMm / focalLengthXMm;
    }
    const double norm = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (norm <= 1e-6) {
        return Optics::Vec3 { 0., 0., 1. };
    }

    return Optics::Vec3 { d.x / norm, d.y / norm, d.z / norm };
}

double
focalLengthX(const Optics::Prescription& lens,
             double focalLengthMm)
{
    if (!lens.isAnamorphic()) {
        return focalLengthMm;
    }
    Optics::ParaxialFacts facts;
    std::string error;
    if (!Optics::paraxialFacts(lens, &facts, &error, {}, Optics::Meridian::XZ) || !(facts.effectiveFocalLength > 0.)) {
        return focalLengthMm;
    }

    return facts.effectiveFocalLength;
}

Vec2
lightAzimuth(const Optics::Vec3& direction)
{
    const double norm = std::hypot(direction.x, direction.y);
    if (norm <= 1e-6) {
        return Vec2 { 1., 0. };
    }

    return Vec2 { direction.x / norm, direction.y / norm };
}

Vec2
GhostGrid::position(const Vec2& local) const
{
    return Vec2 { centre.x + axis.x * local.x - axis.y * local.y, centre.y + axis.y * local.x + axis.x * local.y };
}

GhostGrid
initialGrid(const Optics::Prescription& lens,
            const Optics::GhostPath& path,
            int ghostIndex,
            const Optics::Vec3& direction,
            int divisions)
{
    GhostGrid grid;
    grid.path = path;
    grid.ghostIndex = ghostIndex;
    grid.divisions = divisions;
    grid.radius = lens.surfaces.empty() ? 0. : lens.surfaces[0].semiDiameter;
    grid.axis = lightAzimuth(direction);

    return grid;
}

namespace {

    double
    stopLimit(double fStop)
    {
        return fStop > 0. ? 1. / fStop : std::numeric_limits<double>::infinity();
    }

    bool
    insideHousing(const Optics::TraceResult& r)
    {
        return r.valid && std::isfinite(r.reflectance) && insideClearApertures(r.rrel);
    }

    bool
    insideStop(const Optics::TraceResult& r,
               double limit)
    {
        return std::max(std::fabs(r.stopX), std::fabs(r.stopY)) <= limit;
    }

    // The meridional scan samples this many points per ring spacing of the whole-surface grid, so that
    // it finds beams far narrower than the rings it stands in for.
    constexpr int kBeamScanStepsPerRing = 32;
    // Beam edges are bisected to this fraction of the scan step: well under a micron on any front
    // surface.
    constexpr double kBeamEdgeTolerance = 1. / 1024.;
    // The footprint's extent is measured along this many directions from the middle of its meridional
    // stretch: clear apertures of different sizes and the square stop test cut beams that are neither
    // symmetric about the meridional line nor widest across its middle.
    constexpr int kFootprintDirections = 16;
    // Each direction is walked out in steps of this fraction of the stretch's half length before its
    // edge is bisected.
    constexpr int kFootprintStrides = 8;
    // A direction's edge is bisected to this fraction of the stride, far inside the ring spacing the
    // grid keeps to spare.
    constexpr double kFootprintEdgeTolerance = 1. / 64.;
    // The farthest directions are refined by halving the angle between them and their neighbours this
    // many times, so the narrow tip of a slanted beam is not missed between two directions.
    constexpr int kFootprintTipRefinements = 5;
    // An anamorphic lens's beam need not cross the light's meridional line, or may only clip it: when
    // the scan finds fewer passing samples than one ring spacing holds, a lattice of this many steps
    // across the front surface is scanned too, and the footprint is walked from the middle of its
    // largest lit patch.
    constexpr int kBeamLatticeSteps = 64;
    constexpr int kFewMeridionalSamples = kBeamScanStepsPerRing;
    // A beam narrower than the lattice step can fall between its samples while rays near it stay
    // inside every clear aperture and only miss the stop. When no sample passes, this many of those
    // nearest the stop's centre are walked towards it by Newton's method on the stop position.
    constexpr int kStopSearchStarts = 8;
    constexpr int kStopSearchIterations = 16;
    // The search's finite-difference step, as a fraction of the lattice step.
    constexpr double kStopSearchDifference = 1. / 1024.;

    class BeamProbe {
    public:
        BeamProbe(const Optics::TraceSystem& system,
                  const GhostGrid& grid,
                  const Optics::Vec3& direction,
                  int wavelengthIndex,
                  double fStop)
            : _system(system)
            , _grid(grid)
            , _direction(direction)
            , _wavelengthIndex(wavelengthIndex)
            , _stopLimit(stopLimit(fStop))
        {
        }

        // The ghost ray through the grid's local point.
        Optics::TraceResult trace(double x,
                                  double y) const
        {
            const Vec2 q = _grid.position(Vec2 { x, y });

            return _system.traceGhost(_system.rayAtFrontSurface(q.x, q.y, _direction), _wavelengthIndex, _grid.path.bounce1,
                                      _grid.path.bounce2);
        }

        // Whether r is a ray raysInsideGhost keeps by the stop.
        bool passes(const Optics::TraceResult& r) const
        {
            return insideHousing(r) && insideStop(r, _stopLimit);
        }

        // Whether the ray through the grid's local point is one raysInsideGhost keeps by the stop.
        bool passes(double x,
                    double y) const
        {
            return passes(trace(x, y));
        }

        // How far the beam reaches from (x, y) along the unit direction at angle, walking out in stride
        // steps and bisecting the edge to within tolerance; (x, y) is taken to pass.
        double extent(double x,
                      double y,
                      double angle,
                      double stride,
                      double limit,
                      double tolerance) const
        {
            const double dx = std::cos(angle);
            const double dy = std::sin(angle);
            double distance = 0.;
            while (distance < limit) {
                const double next = distance + stride;
                if (!passes(x + next * dx, y + next * dy)) {
                    return edge(x, y, dx, dy, distance, next, tolerance);
                }
                distance = next;
            }

            return distance;
        }

        // The last passing point found between inside (passing) and outside (not), to within tolerance,
        // on the line through (x, y) + t * (dx, dy).
        double edge(double x,
                    double y,
                    double dx,
                    double dy,
                    double inside,
                    double outside,
                    double tolerance) const
        {
            while (std::fabs(outside - inside) > tolerance) {
                const double middle = (inside + outside) / 2.;
                if (passes(x + middle * dx, y + middle * dy)) {
                    inside = middle;
                } else {
                    outside = middle;
                }
            }

            return inside;
        }

    private:
        const Optics::TraceSystem& _system;
        const GhostGrid& _grid;
        Optics::Vec3 _direction;
        int _wavelengthIndex;
        double _stopLimit;
    };

    int
    meridionalScanSteps(const GhostGrid& grid)
    {
        return 2 * grid.divisions * kBeamScanStepsPerRing;
    }

    int
    latticeSamples(bool anamorphic)
    {
        return anamorphic ? (kBeamLatticeSteps + 1) * (kBeamLatticeSteps + 1) : 0;
    }

    // Lattice sample k's point in grid's local frame; false when it lies outside the front surface.
    bool
    latticePoint(const GhostGrid& grid,
                 int k,
                 Vec2* point)
    {
        const double step = 2. * grid.radius / kBeamLatticeSteps;
        *point = Vec2 { -grid.radius + (k % (kBeamLatticeSteps + 1)) * step, -grid.radius + (k / (kBeamLatticeSteps + 1)) * step };

        return std::hypot(point->x, point->y) <= grid.radius;
    }

    // The farthest the beam reaches from (x, y), which passes, over kFootprintDirections directions
    // and their refined tips, and at least extent.
    double
    footprintExtent(const BeamProbe& probe,
                    double x,
                    double y,
                    double stride,
                    double rim,
                    double extent)
    {
        const double spacing = 2. * std::numbers::pi / kFootprintDirections;
        const auto reachAt = [&](double angle) { return probe.extent(x, y, angle, stride, 2. * rim, stride * kFootprintEdgeTolerance); };
        std::array<double, kFootprintDirections> distances;
        for (int k = 0; k < kFootprintDirections; ++k) {
            distances[k] = reachAt(k * spacing);
        }
        for (int k = 0; k < kFootprintDirections; ++k) {
            const double previous = distances[(k + kFootprintDirections - 1) % kFootprintDirections];
            const double next = distances[(k + 1) % kFootprintDirections];
            extent = std::max(extent, distances[k]);
            if (distances[k] < previous || distances[k] < next) {
                continue;
            }
            double angle = k * spacing;
            double best = distances[k];
            double turn = spacing / 2.;
            for (int i = 0; i < kFootprintTipRefinements; ++i, turn /= 2.) {
                const double before = reachAt(angle - turn);
                const double after = reachAt(angle + turn);
                if (before > best && before >= after) {
                    angle -= turn;
                    best = before;
                } else if (after > best) {
                    angle += turn;
                    best = after;
                }
            }
            extent = std::max(extent, best);
        }

        return extent;
    }

    // A passing point found by Newton's method on the stop position from start, a point whose ray
    // misses the stop, aiming at the stop's centre; steps are kept within maxStep and inside the
    // front surface's radius rim, and halved while they land on a ray that is not traced.
    bool
    stopSearch(const BeamProbe& probe,
               double rim,
               Vec2 point,
               double maxStep,
               Vec2* found)
    {
        const double h = maxStep * kStopSearchDifference;
        Optics::TraceResult at = probe.trace(point.x, point.y);
        for (int iteration = 0; iteration < kStopSearchIterations && at.valid; ++iteration) {
            if (probe.passes(at)) {
                *found = point;

                return true;
            }
            double jacobian[2][2];
            for (int axis = 0; axis < 2; ++axis) {
                double sign = 1.;
                Optics::TraceResult moved = probe.trace(point.x + (axis == 0 ? h : 0.), point.y + (axis == 1 ? h : 0.));
                if (!moved.valid) {
                    sign = -1.;
                    moved = probe.trace(point.x - (axis == 0 ? h : 0.), point.y - (axis == 1 ? h : 0.));
                }
                if (!moved.valid) {
                    return false;
                }
                jacobian[0][axis] = sign * (moved.stopX - at.stopX) / h;
                jacobian[1][axis] = sign * (moved.stopY - at.stopY) / h;
            }
            const double determinant = jacobian[0][0] * jacobian[1][1] - jacobian[0][1] * jacobian[1][0];
            if (!(std::fabs(determinant) > 0.) || !std::isfinite(determinant)) {
                return false;
            }
            Vec2 delta { -(jacobian[1][1] * at.stopX - jacobian[0][1] * at.stopY) / determinant,
                         -(-jacobian[1][0] * at.stopX + jacobian[0][0] * at.stopY) / determinant };
            const double length = std::hypot(delta.x, delta.y);
            if (length > maxStep) {
                delta.x *= maxStep / length;
                delta.y *= maxStep / length;
            }
            Optics::TraceResult next;
            Vec2 candidate;
            for (int halving = 0; halving < kStopSearchIterations; ++halving) {
                candidate = Vec2 { point.x + delta.x, point.y + delta.y };
                if (std::hypot(candidate.x, candidate.y) <= rim) {
                    next = probe.trace(candidate.x, candidate.y);
                    if (next.valid) {
                        break;
                    }
                }
                delta.x /= 2.;
                delta.y /= 2.;
            }
            if (!next.valid) {
                return false;
            }
            point = candidate;
            at = next;
        }
        if (at.valid && probe.passes(at)) {
            *found = point;

            return true;
        }

        return false;
    }

    // The lattice sample nearest the middle of the largest 4-connected patch of passing samples, and
    // that patch's sample count; with no passing sample, the point stopSearch finds from the samples
    // inside every clear aperture nearest the stop's centre, and a count of 0; false when neither
    // finds one. reach, when given, holds the lattice's
    // samples from latticeStart on.
    bool
    latticeSeed(const BeamProbe& probe,
                const GhostGrid& grid,
                const std::vector<int>* reach,
                size_t latticeStart,
                Vec2* seed,
                int* count)
    {
        const int side = kBeamLatticeSteps + 1;
        const int samples = side * side;
        std::vector<char> lit((size_t)samples, 0);
        bool anyLit = false;
        std::vector<std::pair<double, int>> housed;
        for (int k = 0; k < samples; ++k) {
            Vec2 q;
            if (latticePoint(grid, k, &q) && (!reach || (*reach)[latticeStart + (size_t)k] >= grid.path.bounce1)) {
                const Optics::TraceResult r = probe.trace(q.x, q.y);
                lit[(size_t)k] = probe.passes(r) ? 1 : 0;
                anyLit = anyLit || lit[(size_t)k];
                if (!lit[(size_t)k] && insideHousing(r)) {
                    housed.emplace_back(std::max(std::fabs(r.stopX), std::fabs(r.stopY)), k);
                }
            }
        }
        if (!anyLit) {
            std::sort(housed.begin(), housed.end());
            const double latticeStep = 2. * grid.radius / kBeamLatticeSteps;
            for (size_t i = 0; i < housed.size() && i < (size_t)kStopSearchStarts; ++i) {
                Vec2 start;
                latticePoint(grid, housed[i].second, &start);
                if (stopSearch(probe, grid.radius, start, latticeStep, seed)) {
                    *count = 0;

                    return true;
                }
            }

            return false;
        }
        std::vector<int> patch((size_t)samples, -1);
        std::vector<int> best;
        std::vector<int> members;
        std::vector<int> stack;
        for (int k = 0; k < samples; ++k) {
            if (!lit[(size_t)k] || patch[(size_t)k] >= 0) {
                continue;
            }
            members.clear();
            stack.assign(1, k);
            patch[(size_t)k] = k;
            while (!stack.empty()) {
                const int m = stack.back();
                stack.pop_back();
                members.push_back(m);
                const int mx = m % side;
                const int my = m / side;
                const int neighbours[4][2] = { { mx - 1, my }, { mx + 1, my }, { mx, my - 1 }, { mx, my + 1 } };
                for (const auto& n : neighbours) {
                    if (n[0] < 0 || n[0] >= side || n[1] < 0 || n[1] >= side) {
                        continue;
                    }
                    const int j = n[1] * side + n[0];
                    if (lit[(size_t)j] && patch[(size_t)j] < 0) {
                        patch[(size_t)j] = k;
                        stack.push_back(j);
                    }
                }
            }
            if (members.size() > best.size()) {
                best = members;
            }
        }
        if (best.empty()) {
            return false;
        }
        Vec2 mean;
        for (int m : best) {
            Vec2 q;
            latticePoint(grid, m, &q);
            mean.x += q.x / (double)best.size();
            mean.y += q.y / (double)best.size();
        }
        double nearest = std::numeric_limits<double>::infinity();
        for (int m : best) {
            Vec2 q;
            latticePoint(grid, m, &q);
            const double d = std::hypot(q.x - mean.x, q.y - mean.y);
            if (d < nearest) {
                nearest = d;
                *seed = q;
            }
        }
        *count = (int)best.size();

        return true;
    }

    // The circle around the beam's footprint in grid's local frame; false when neither the meridional
    // scan nor, for an anamorphic lens, the lattice finds a passing ray. reach, when it matches the
    // scans, skips the samples that cannot pass.
    bool
    beamFootprint(const BeamProbe& probe,
                  const GhostGrid& grid,
                  bool anamorphic,
                  const std::vector<int>* reach,
                  Vec2* centre,
                  double* radius)
    {
        const double rim = grid.radius;
        if (!(rim > 0.) || grid.divisions < 1) {
            return false;
        }
        const int steps = meridionalScanSteps(grid);
        const double step = 2. * rim / steps;
        const double tolerance = step * kBeamEdgeTolerance;
        if (reach && (int)reach->size() != steps + 1 + latticeSamples(anamorphic)) {
            reach = nullptr;
        }
        int bestFirst = -1;
        int bestLast = -1;
        int first = -1;
        for (int i = 0; i <= steps; ++i) {
            if ((!reach || (*reach)[i] >= grid.path.bounce1) && probe.passes(-rim + i * step, 0.)) {
                if (first < 0) {
                    first = i;
                }
                if (bestFirst < 0 || i - first > bestLast - bestFirst) {
                    bestFirst = first;
                    bestLast = i;
                }
            } else {
                first = -1;
            }
        }
        if (anamorphic && (bestFirst < 0 || bestLast - bestFirst + 1 < kFewMeridionalSamples)) {
            Vec2 seed;
            int count = 0;
            if (latticeSeed(probe, grid, reach, (size_t)steps + 1, &seed, &count)) {
                const double latticeStep = 2. * rim / kBeamLatticeSteps;
                const double halfWidth = std::sqrt((double)count / std::numbers::pi) * latticeStep;
                const double stride = std::max(step, halfWidth / kFootprintStrides);
                *centre = seed;
                *radius = footprintExtent(probe, seed.x, seed.y, stride, rim, 0.);

                return *radius > 0.;
            }
        }
        if (bestFirst < 0) {
            return false;
        }

        const double firstX = -rim + bestFirst * step;
        const double lastX = -rim + bestLast * step;
        const double low = bestFirst > 0 ? probe.edge(0., 0., 1., 0., firstX, firstX - step, tolerance) : firstX;
        const double high = bestLast < steps ? probe.edge(0., 0., 1., 0., lastX, lastX + step, tolerance) : lastX;
        const double middle = (low + high) / 2.;
        const double stride = std::max(step, (high - low) / 2. / kFootprintStrides);

        *centre = Vec2 { middle, 0. };
        *radius = footprintExtent(probe, middle, 0., stride, rim, (high - low) / 2.);

        return *radius > 0.;
    }

} // namespace

std::vector<int>
meridionalReach(const Optics::TraceSystem& system,
                const Optics::Vec3& direction,
                int wavelengthIndex)
{
    const Optics::Prescription& lens = system.prescription();
    const int surfaces = (int)lens.surfaces.size();
    const GhostGrid grid = initialGrid(lens, Optics::GhostPath(), 0, direction);
    if (surfaces < 2 || !(grid.radius > 0.)) {
        return std::vector<int>();
    }
    const int steps = meridionalScanSteps(grid);
    const double step = 2. * grid.radius / steps;
    const int lattice = latticeSamples(lens.isAnamorphic());
    std::vector<int> reach(steps + 1 + lattice, -1);
    std::vector<Optics::Vec3> path;
    for (int i = 0; i <= steps + lattice; ++i) {
        Vec2 local { -grid.radius + i * step, 0. };
        if (i > steps && !latticePoint(grid, i - steps - 1, &local)) {
            continue;
        }
        const Vec2 q = grid.position(local);
        path.clear();
        // Bouncing at the last surface makes the first leg the sequential trace through every surface.
        system.traceGhostPath(system.rayAtFrontSurface(q.x, q.y, direction), wavelengthIndex, surfaces - 1, 0, &path);
        const int hits = std::min(surfaces, (int)path.size() - 1);
        for (int surface = 0; surface < hits; ++surface) {
            const Optics::Surface& s = lens.surfaces[surface];
            const Optics::Vec3& hit = path[surface + 1];
            if (s.type != Optics::SurfaceType::Stop && s.semiDiameter > 0.
                && !insideClearApertures(std::hypot(hit.x, hit.y) / s.semiDiameter)) {
                break;
            }
            reach[i] = surface;
        }
    }

    return reach;
}

GhostGrid
initialGrid(const Optics::TraceSystem& system,
            const Optics::GhostPath& path,
            int ghostIndex,
            const Optics::Vec3& direction,
            int wavelengthIndex,
            double fStop,
            GhostStats* stats,
            const std::vector<int>* reach)
{
    GhostGrid grid = initialGrid(system.prescription(), path, ghostIndex, direction);
    GhostStats measured = measureGhost(system, grid, direction, wavelengthIndex, fStop);
    Vec2 footprintCentre;
    double footprintRadius = 0.;
    if (!measured.hasStopTriangles
        && beamFootprint(BeamProbe(system, grid, direction, wavelengthIndex, fStop), grid, system.prescription().isAnamorphic(),
                         reach, &footprintCentre, &footprintRadius)) {
        GhostGrid seeded = grid;
        seeded.centre = grid.position(footprintCentre);
        seeded.radius = footprintRadius * seeded.divisions / std::max(1, seeded.divisions - 1);
        const GhostStats seededStats = measureGhost(system, seeded, direction, wavelengthIndex, fStop);
        if (seededStats.hasStopTriangles) {
            grid = seeded;
            measured = seededStats;
        }
    }
    if (stats) {
        *stats = measured;
    }

    return grid;
}

std::vector<Optics::Ray>
gridRays(const Optics::TraceSystem& system,
         const GhostGrid& grid,
         const Optics::Vec3& direction)
{
    const std::vector<Vec2> local = DiscMesh::vertices(grid.radius, grid.divisions);
    std::vector<Optics::Ray> rays;
    rays.reserve(local.size());
    for (const Vec2& p : local) {
        const Vec2 q = grid.position(p);
        rays.push_back(system.rayAtFrontSurface(q.x, q.y, direction));
    }

    return rays;
}

std::vector<Optics::TraceResult>
traceGrid(const Optics::TraceSystem& system,
          const GhostGrid& grid,
          const Optics::Vec3& direction,
          int wavelengthIndex)
{
    const std::vector<Optics::Ray> rays = gridRays(system, grid, direction);
    std::vector<Optics::TraceResult> out;
    out.reserve(rays.size());
    for (const Optics::Ray& r : rays) {
        out.push_back(system.traceGhost(r, wavelengthIndex, grid.path.bounce1, grid.path.bounce2));
    }

    return out;
}

std::vector<char>
raysInsideGhost(const std::vector<Optics::TraceResult>& rays,
                double fStop)
{
    const double limit = stopLimit(fStop);
    std::vector<char> inside(rays.size(), 0);
    bool anyThroughStop = false;
    for (size_t i = 0; i < rays.size(); ++i) {
        inside[i] = insideHousing(rays[i]);
        anyThroughStop = anyThroughStop || (inside[i] && insideStop(rays[i], limit));
    }
    if (anyThroughStop) {
        for (size_t i = 0; i < rays.size(); ++i) {
            inside[i] = inside[i] && insideStop(rays[i], limit);
        }
    }

    return inside;
}

GhostStats
measureGhost(const Optics::TraceSystem& system,
             const GhostGrid& grid,
             const Optics::Vec3& direction,
             int wavelengthIndex,
             double fStop)
{
    GhostStats stats;
    const std::vector<Optics::TraceResult> rays = traceGrid(system, grid, direction, wavelengthIndex);
    const double limit = stopLimit(fStop);
    const auto throughStop = [limit](const Optics::TraceResult& r) { return insideHousing(r) && insideStop(r, limit); };
    const std::vector<std::array<int, 3>> triangles = DiscMesh::triangles(grid.divisions);
    const double originalArea = DiscMesh::triangleArea(grid.radius, grid.divisions);

    std::vector<double> areas;
    areas.reserve(triangles.size());
    double intensitySum = 0.;
    for (const std::array<int, 3>& t : triangles) {
        const Optics::TraceResult& a = rays[t[0]];
        const Optics::TraceResult& b = rays[t[1]];
        const Optics::TraceResult& c = rays[t[2]];
        if (!a.valid || !b.valid || !c.valid) {
            continue;
        }
        if (!insideClearApertures(a.rrel) && !insideClearApertures(b.rrel) && !insideClearApertures(c.rrel)) {
            continue;
        }
        const Optics::Vec3& pa = a.ray.position;
        const Optics::Vec3& pb = b.ray.position;
        const Optics::Vec3& pc = c.ray.position;
        const double area = std::fabs((pa.x - pb.x) * (pc.y - pa.y) - (pa.y - pb.y) * (pc.x - pa.x)) / 2.;
        if (area < kMinPreprocessTriangleArea) {
            continue;
        }
        const double reflectance = (a.reflectance + b.reflectance + c.reflectance) / 3.;
        areas.push_back(area);
        intensitySum += reflectance * originalArea / area;
        stats.hasStopTriangles = stats.hasStopTriangles || throughStop(a) || throughStop(b) || throughStop(c);
    }

    if (!areas.empty()) {
        const double n = (double)areas.size();
        double sum = 0.;
        for (double a : areas) {
            sum += a;
        }
        const double mean = sum / n;
        double squares = 0.;
        for (double a : areas) {
            squares += (a - mean) * (a - mean);
        }
        stats.hasTriangles = true;
        stats.meanIntensity = intensitySum / n;
        stats.meanArea = mean;
        stats.areaVariance = squares / n;
    }

    const std::vector<char> inside = raysInsideGhost(rays, fStop);
    const std::vector<Vec2> positions = DiscMesh::vertices(grid.radius, grid.divisions);
    double minX = std::numeric_limits<double>::infinity();
    double minY = minX;
    double maxX = -minX;
    double maxY = -minX;
    for (size_t i = 0; i < positions.size(); ++i) {
        if (!inside[i]) {
            continue;
        }
        minX = std::min(minX, positions[i].x);
        minY = std::min(minY, positions[i].y);
        maxX = std::max(maxX, positions[i].x);
        maxY = std::max(maxY, positions[i].y);
        stats.hasBounds = true;
    }
    if (stats.hasBounds) {
        stats.boundsCentre = Vec2 { (minX + maxX) / 2., (minY + maxY) / 2. };
        double radius = 0.;
        for (size_t i = 0; i < positions.size(); ++i) {
            if (inside[i]) {
                radius = std::max(radius, std::hypot(positions[i].x - stats.boundsCentre.x, positions[i].y - stats.boundsCentre.y));
            }
        }
        stats.boundsRadius = radius + grid.radius / grid.divisions;
    }

    return stats;
}

std::vector<GhostGrid>
selectGhosts(const std::vector<GhostGrid>& grids,
             const std::vector<GhostStats>& stats,
             const PreprocessSettings& settings)
{
    const int count = (int)std::min(grids.size(), stats.size());
    std::vector<GhostGrid> survivors;
    std::vector<char> kept(count, 0);
    if (settings.isolateGhost >= 0) {
        if (settings.isolateGhost < count) {
            kept[settings.isolateGhost] = 1;
        }
    } else {
        std::vector<int> lit;
        for (int i = 0; i < count; ++i) {
            if (stats[i].hasTriangles && stats[i].meanIntensity > kBlackGhostIntensity) {
                lit.push_back(i);
            }
        }
        std::stable_sort(lit.begin(), lit.end(), [&](int a, int b) { return stats[a].meanIntensity > stats[b].meanIntensity; });
        const double cull = std::clamp(settings.cullPercentage, 0., 1.);
        const double threshold = (1. - cull) * (double)lit.size();
        for (int rank = 0; rank < (int)lit.size(); ++rank) {
            if (rank < threshold) {
                kept[lit[rank]] = 1;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        if (!stats[i].hasBounds) {
            kept[i] = 0;
        }
    }

    const int minDivisions = std::max(1, settings.minDivisions);
    const int maxDivisions = std::max(minDivisions, settings.maxDivisions);
    std::vector<int> spread;
    std::vector<double> logVariation(count, 0.);
    for (int i = 0; i < count; ++i) {
        if (kept[i] && stats[i].hasTriangles && stats[i].meanArea > 0.) {
            spread.push_back(i);
            logVariation[i] = std::log1p(stats[i].areaVariance / (stats[i].meanArea * stats[i].meanArea));
        }
    }
    double lowest = std::numeric_limits<double>::infinity();
    double highest = -lowest;
    for (int i : spread) {
        lowest = std::min(lowest, logVariation[i]);
        highest = std::max(highest, logVariation[i]);
    }

    for (int i = 0; i < count; ++i) {
        if (!kept[i]) {
            continue;
        }
        GhostGrid grid = grids[i];
        const GhostStats& s = stats[i];
        grid.meanIntensity = s.meanIntensity;
        grid.divisions = minDivisions;
        if (s.hasTriangles && s.meanArea > 0.) {
            grid.areaVariation = s.areaVariance / (s.meanArea * s.meanArea);
            const double t = highest > lowest ? (logVariation[i] - lowest) / (highest - lowest) : 0.;
            grid.divisions = (int)std::nearbyint(minDivisions + (maxDivisions - minDivisions) * t);
        }
        if (s.boundsRadius < grid.radius) {
            grid.centre = grids[i].position(s.boundsCentre);
            grid.radius = s.boundsRadius;
        }
        survivors.push_back(grid);
    }

    return survivors;
}

bool
preprocessGhosts(const Optics::TraceSystem& system,
                 int wavelengthIndex,
                 const Optics::Vec3& direction,
                 const PreprocessSettings& settings,
                 int maxThreads,
                 const std::function<bool()>& aborted,
                 std::vector<GhostGrid>* survivors)
{
    survivors->clear();
    const std::vector<Optics::GhostPath> paths = Optics::enumerateGhosts(system.prescription());
    const int count = (int)paths.size();
    std::vector<GhostGrid> grids(count);
    std::vector<GhostStats> stats(count);

    const std::vector<int> reach = meridionalReach(system, direction, wavelengthIndex);
    std::atomic<bool> stopped(false);
    parallelForOnGlobalPool(count, maxThreads, [&](int i) {
        if (stopped.load(std::memory_order_relaxed)) {
            return;
        }
        if (aborted && aborted()) {
            stopped.store(true, std::memory_order_relaxed);
            return;
        }
        grids[i] = initialGrid(system, paths[i], i, direction, wavelengthIndex, settings.fStop, &stats[i], &reach);
    });
    if (stopped.load() || (aborted && aborted())) {
        return false;
    }

    *survivors = selectGhosts(grids, stats, settings);
    if (!settings.measureSourceJacobian) {
        return true;
    }
    parallelForOnGlobalPool((int)survivors->size(), maxThreads, [&](int i) {
        if (stopped.load(std::memory_order_relaxed)) {
            return;
        }
        if (aborted && aborted()) {
            stopped.store(true, std::memory_order_relaxed);
            return;
        }
        GhostGrid& grid = (*survivors)[i];
        grid.sourceJacobian = sourceJacobian(system, grid, direction, wavelengthIndex, settings.fStop);
    });
    if (stopped.load() || (aborted && aborted())) {
        survivors->clear();

        return false;
    }

    return true;
}

std::array<double, 4>
sourceJacobian(const Optics::TraceSystem& system,
               const GhostGrid& grid,
               const Optics::Vec3& direction,
               int wavelengthIndex,
               double fStop)
{
    // Wide enough that the rounding of the traced positions stays well below the displacement, and
    // narrow next to the angular sizes of lights.
    constexpr double kStep = 1e-3;
    std::array<double, 4> jacobian { 0., 0., 0., 0. };
    const double length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(length > 0.) || !std::isfinite(length)) {
        return jacobian;
    }
    const Optics::Vec3 d { direction.x / length, direction.y / length, direction.z / length };
    // u is the sensor's x made perpendicular to d, or its y when d lies along x.
    Optics::Vec3 u { 1. - d.x * d.x, -d.x * d.y, -d.x * d.z };
    double uLength = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    if (!(uLength > 1e-6)) {
        u = Optics::Vec3 { -d.y * d.x, 1. - d.y * d.y, -d.y * d.z };
        uLength = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    }
    u = Optics::Vec3 { u.x / uLength, u.y / uLength, u.z / uLength };
    const Optics::Vec3 v { d.y * u.z - d.z * u.y, d.z * u.x - d.x * u.z, d.x * u.y - d.y * u.x };
    const auto turned = [&](const Optics::Vec3& t) {
        const Optics::Vec3 e { d.x + kStep * t.x, d.y + kStep * t.y, d.z + kStep * t.z };
        const double n = std::sqrt(e.x * e.x + e.y * e.y + e.z * e.z);

        return Optics::Vec3 { e.x / n, e.y / n, e.z / n };
    };
    // atan(kStep) is the angle each turned direction makes with d.
    const double angle = std::atan(kStep);

    GhostGrid coarse = grid;
    coarse.divisions = std::min(grid.divisions, kPreprocessDivisions);
    const std::vector<Optics::TraceResult> base = traceGrid(system, coarse, d, wavelengthIndex);
    const std::vector<Optics::TraceResult> alongU = traceGrid(system, coarse, turned(u), wavelengthIndex);
    const std::vector<Optics::TraceResult> alongV = traceGrid(system, coarse, turned(v), wavelengthIndex);
    const std::vector<char> inside = raysInsideGhost(base, fStop);
    std::array<double, 4> sum { 0., 0., 0., 0. };
    int count = 0;
    for (size_t i = 0; i < base.size(); ++i) {
        if (!inside[i] || !base[i].valid || !alongU[i].valid || !alongV[i].valid) {
            continue;
        }
        const Optics::Vec3& p = base[i].ray.position;
        const Optics::Vec3& pu = alongU[i].ray.position;
        const Optics::Vec3& pv = alongV[i].ray.position;
        const std::array<double, 4> delta { pu.x - p.x, pv.x - p.x, pu.y - p.y, pv.y - p.y };
        bool finite = true;
        for (double x : delta) {
            finite = finite && std::isfinite(x);
        }
        if (!finite) {
            continue;
        }
        for (int k = 0; k < 4; ++k) {
            sum[k] += delta[k];
        }
        ++count;
    }
    if (count > 0) {
        for (int k = 0; k < 4; ++k) {
            jacobian[k] = sum[k] / ((double)count * angle);
        }
    }

    return jacobian;
}

double
triangleIntensity(const Vec2& a,
                  const Vec2& b,
                  const Vec2& c,
                  double originalArea,
                  const TriangleSettings& settings)
{
    const double area = std::fabs((a.x - b.x) * (c.y - a.y) - (a.y - b.y) * (c.x - a.x)) / 2.;
    const double safeArea = std::max(area, settings.minArea * originalArea);
    if (!(safeArea > 0.)) {
        return 0.;
    }
    double intensity = originalArea / safeArea;

    const double squares = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y)
        + (c.x - b.x) * (c.x - b.x) + (c.y - b.y) * (c.y - b.y)
        + (a.x - c.x) * (a.x - c.x) + (a.y - c.y) * (a.y - c.y);
    const double quality = squares > 0. ? 4. * std::sqrt(3.) * area / squares : 0.;
    const double high = settings.minSliver;
    const double low = std::clamp(settings.minSliver - 0.5, 0., 0.1);
    double fade;
    if (high <= low) {
        fade = quality >= high ? 1. : 0.;
    } else {
        const double t = std::clamp((quality - low) / (high - low), 0., 1.);
        fade = t * t * (3. - 2. * t);
    }

    return intensity * fade;
}

bool
triangleHealthy(const Vec2& a,
                const Vec2& b,
                const Vec2& c,
                double originalArea,
                const TriangleSettings& settings)
{
    const double area = std::fabs((a.x - b.x) * (c.y - a.y) - (a.y - b.y) * (c.x - a.x)) / 2.;
    if (!(area > 0.) || area < settings.minArea * originalArea) {
        return false;
    }
    const double squares = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y)
        + (c.x - b.x) * (c.x - b.x) + (c.y - b.y) * (c.y - b.y)
        + (a.x - c.x) * (a.x - c.x) + (a.y - c.y) * (a.y - c.y);
    const double quality = squares > 0. ? 4. * std::sqrt(3.) * area / squares : 0.;

    return quality >= settings.minSliver;
}

GhostMesh
buildGhostMesh(const GhostGrid& grid,
               const std::vector<std::vector<Optics::TraceResult>>& rays,
               const TriangleSettings& settings)
{
    GhostMesh mesh;
    mesh.ghostIndex = grid.ghostIndex;
    mesh.divisions = grid.divisions;
    const int wavelengthCount = (int)rays.size();
    const std::size_t vertexCount = (std::size_t)DiscMesh::vertexCount(grid.divisions);
    const std::vector<std::array<int, 3>> triangles = DiscMesh::triangles(grid.divisions);
    const double originalArea = DiscMesh::triangleArea(grid.radius, grid.divisions);

    mesh.triangleArea = originalArea;
    mesh.sourceJacobian = grid.sourceJacobian;
    mesh.triangleSettings = settings;

    std::vector<std::vector<float>> triangleIntensities(wavelengthCount, std::vector<float>(triangles.size(), 0.f));
    std::vector<char> kept(triangles.size(), 0);
    std::vector<std::uint32_t> orientations(vertexCount, 0u);
    for (size_t t = 0; t < triangles.size(); ++t) {
        bool usable = wavelengthCount > 0;
        bool housed = false;
        std::uint32_t windings = 0u;
        for (int w = 0; w < wavelengthCount && usable; ++w) {
            const Optics::TraceResult* r[3] = { &rays[w][triangles[t][0]], &rays[w][triangles[t][1]], &rays[w][triangles[t][2]] };
            for (const Optics::TraceResult* ray : r) {
                if (!ray->valid || !std::isfinite(ray->reflectance)) {
                    usable = false;
                }
            }
            if (!usable) {
                break;
            }
            housed = housed || insideClearApertures(r[0]->rrel) || insideClearApertures(r[1]->rrel)
                || insideClearApertures(r[2]->rrel);
            const Vec2 a { r[0]->ray.position.x, r[0]->ray.position.y };
            const Vec2 b { r[1]->ray.position.x, r[1]->ray.position.y };
            const Vec2 c { r[2]->ray.position.x, r[2]->ray.position.y };
            triangleIntensities[w][t] = (float)triangleIntensity(a, b, c, originalArea, settings);
            if (w < kOrientationWavelengths && triangleHealthy(a, b, c, originalArea, settings)) {
                const double winding = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
                windings |= std::uint32_t(winding > 0. ? 1u : 2u) << (2 * w);
            }
        }
        if (usable && housed) {
            kept[t] = 1;
            mesh.indices.insert(mesh.indices.end(), triangles[t].begin(), triangles[t].end());
            for (int corner : triangles[t]) {
                orientations[corner] |= windings;
            }
        }
    }
    if (mesh.indices.empty()) {
        return mesh;
    }
    mesh.orientations = std::move(orientations);

    const std::vector<std::array<int, 6>> neighbours = DiscMesh::neighbours(grid.divisions);
    mesh.wavelengths.resize(wavelengthCount);
    for (int w = 0; w < wavelengthCount; ++w) {
        GhostWavelengthMesh& out = mesh.wavelengths[w];
        out.position.resize(vertexCount);
        out.intensity.assign(vertexCount, 0.f);
        out.reflectance.assign(vertexCount, 0.f);
        out.rrel.assign(vertexCount, 0.f);
        out.stop.resize(vertexCount);
        for (std::size_t v = 0; v < vertexCount; ++v) {
            const Optics::TraceResult& r = rays[w][v];
            if (r.valid && std::isfinite(r.reflectance)) {
                out.position[v] = Vec2 { r.ray.position.x, r.ray.position.y };
                out.reflectance[v] = (float)r.reflectance;
                out.rrel[v] = (float)r.rrel;
                out.stop[v] = Vec2 { r.stopX, r.stopY };
            }
            double sum = 0.;
            int n = 0;
            for (int face : neighbours[v]) {
                if (face >= 0 && kept[face]) {
                    sum += triangleIntensities[w][face];
                    ++n;
                }
            }
            if (n > 0) {
                out.intensity[v] = (float)(sum / n);
            }
        }
    }

    return mesh;
}

bool
traceGhostMeshes(const Optics::TraceSystem& system,
                 const std::vector<GhostGrid>& grids,
                 const Optics::Vec3& direction,
                 const TriangleSettings& settings,
                 int maxThreads,
                 const std::function<bool()>& aborted,
                 std::vector<GhostMesh>* meshes)
{
    meshes->clear();
    const int count = (int)grids.size();
    const int wavelengthCount = (int)system.wavelengths().size();
    std::vector<GhostMesh> result(count);
    std::atomic<bool> stopped(false);
    parallelForOnGlobalPool(count, maxThreads, [&](int i) {
        if (stopped.load(std::memory_order_relaxed)) {
            return;
        }
        if (aborted && aborted()) {
            stopped.store(true, std::memory_order_relaxed);
            return;
        }
        std::vector<std::vector<Optics::TraceResult>> rays(wavelengthCount);
        for (int w = 0; w < wavelengthCount; ++w) {
            rays[w] = traceGrid(system, grids[i], direction, w);
        }
        result[i] = buildGhostMesh(grids[i], rays, settings);
    });
    if (stopped.load() || (aborted && aborted())) {
        return false;
    }
    *meshes = std::move(result);

    return true;
}

} // namespace LensFlareGhosts

NATRON_NAMESPACE_EXIT
