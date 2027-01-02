/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

/*
 * Ported from Niik-l's LensTrace (niikl/RB-2.6 Engine/Dev/PostFX/LensTrace.cpp,
 * GPL-2.0-or-later). Departures: the lens is laid out, dispersed (catalogue Sellmeier glass in
 * place of the Cauchy estimate), paraxially focused and intersected by Engine/Optics, which also
 * traces aspheres; the entrance pupil and the iris ratio are paraxial instead of found with real
 * rays; an anamorphic lens gets a 2D field table; rims past the 32nd surface still clip; colour off traces
 * green only; the rims' cut is a traced outline rather than fitted discs; kernel() also returns the
 * nearest entry's density, rims and validity; and the build can be cancelled.
 */

#include "Engine/Nodes/Filter/LensTable.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Engine/Nodes/Filter/LensStageLog.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/TraceDelta.h"

// Header-only and defined only in this translation unit so the XXH symbols stay internal.
#define XXH_INLINE_ALL
#include "xxhash.h"

namespace Natron {
namespace LensTrace {

    namespace {

        using Optics::Vec3;

        Vec3
        normalised(const Vec3& v)
        {
            const double l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);

            return Vec3 { v.x / l, v.y / l, v.z / l };
        }

        // Whether the lobes are not mirror symmetric about the field axis, so a bundle's lower half
        // can't be had from its upper.
        bool
        oddPattern(const Optics::PupilTerms& t)
        {
            return t.lobes != 0. && std::fabs(std::sin(t.lobeCount * t.lobeAngle)) > 1e-9;
        }

        // Of the 2x2 matrix a, row-major: the square root of a a^T's larger eigenvalue.
        double
        largestSingularValue(const double* a)
        {
            const double e00 = a[0] * a[0] + a[1] * a[1];
            const double e01 = a[0] * a[2] + a[1] * a[3];
            const double e11 = a[2] * a[2] + a[3] * a[3];

            return std::sqrt(std::max(0., 0.5 * (e00 + e11) + std::hypot(0.5 * (e00 - e11), e01)));
        }

        struct SensorHit {
            Vec3 position;
            // Stop crossing in stop radii.
            double stopX = 0.;
            double stopY = 0.;
            // First-surface crossing in that surface's semi-diameters.
            double frontX = 0.;
            double frontY = 0.;
            // The ray's dx / dz and dy / dz at the sensor.
            double slopeX = 0.;
            double slopeY = 0.;
            std::uint64_t blocked = 0;
        };

        // One channel's view of the shared trace: its wavelength and the sensor plane. Rays are given
        // and returned in a frame turned by (cosine, sine) from the lens's, x towards a field
        // position off the x axis.
        struct Channel {
            std::shared_ptr<const Optics::TraceSystem> system;
            int wavelength = 0;
            double sensorZ = 0.;
            double stopRadius = 1.;
            double cosine = 1.;
            double sine = 0.;
            // The pupil terms that shift the sensor plane, for field radius field (frame corners)
            // and colour channel index.
            Optics::PupilTerms terms;
            bool pupil = false;
            double field = 0.;
            int index = 1;
            // LensTableParams::doubleGrids.
            bool doubleGrids = false;

            bool turned() const { return sine != 0. || cosine != 1.; }

            // Apertures are recorded in blocked, not enforced.
            bool trace(const Vec3& origin,
                       const Vec3& direction,
                       SensorHit* hit) const
            {
                Optics::Ray in { origin, direction };
                if (turned()) {
                    in.position = Vec3 { cosine * origin.x - sine * origin.y, sine * origin.x + cosine * origin.y, origin.z };
                    in.direction = Vec3 { cosine * direction.x - sine * direction.y, sine * direction.x + cosine * direction.y, direction.z };
                }
                const Optics::TraceResult r = system->traceSequential(in, wavelength);
                if (!r.valid || r.ray.direction.z <= 1e-12) {
                    return false;
                }
                hit->stopX = r.stopX;
                hit->stopY = r.stopY;
                hit->frontX = r.frontX;
                hit->frontY = r.frontY;
                if (turned()) {
                    const double fx = hit->frontX, fy = hit->frontY;
                    hit->frontX = cosine * fx + sine * fy;
                    hit->frontY = -sine * fx + cosine * fy;
                    const double sx = hit->stopX, sy = hit->stopY;
                    hit->stopX = cosine * sx + sine * sy;
                    hit->stopY = -sine * sx + cosine * sy;
                }
                // The stop crossing is in the frame whose x is the field direction.
                const double z = pupil ? sensorZ + terms.deltaZAt(hit->stopX, hit->stopY, field, 0., index) : sensorZ;
                const double t = (z - r.ray.position.z) / r.ray.direction.z;
                hit->position = Vec3 { r.ray.position.x + t * r.ray.direction.x, r.ray.position.y + t * r.ray.direction.y, sensorZ };
                hit->slopeX = r.ray.direction.x / r.ray.direction.z;
                hit->slopeY = r.ray.direction.y / r.ray.direction.z;
                hit->blocked = r.vignettedBy;
                if (turned()) {
                    const Vec3 p = hit->position;
                    hit->position = Vec3 { cosine * p.x + sine * p.y, -sine * p.x + cosine * p.y, p.z };
                    const double mx = hit->slopeX, my = hit->slopeY;
                    hit->slopeX = cosine * mx + sine * my;
                    hit->slopeY = -sine * mx + cosine * my;
                }

                return true;
            }
        };

        // Rays a side of the grid that finds where the bundle enters the lens, and of the bake's grid.
        constexpr int kCoarseGrid = 56;
        // How often the first of those narrows before the lens counts as passing nothing.
        constexpr int kCoarsePasses = 8;
        // The passing rays a kernel's fit needs at least.
        constexpr int kLeastFitRays = 12;
        // The bake's rays reach past the stop so the spot mesh's rim cells and the rim outline have
        // rays to aim from.
        constexpr double kBakeReach = RimOutline::kReach;

        // How near its image height a chief ray has to land. Two searches that stop at different
        // points inside this must still draw the same kernel, and at the edge of a wide lens's
        // image circle 1e-4 is too coarse for that.
        constexpr double kImageHeightToleranceMm = 1e-6;

        // A chief ray: its object point, where it crosses the front vertex plane and where it lands.
        struct ChiefRay {
            double objectX = 0., objectY = 0.;
            double frontX = 0., frontY = 0.;
            double imageX = 0., imageY = 0.;
            // Where it crosses the entrance pupil's plane, distance from the object plane.
            double pupilX = 0., pupilY = 0., distance = 0.;
            // The sign the search's Jacobian has on the ray's side of any fold; 0 for no ray.
            double orientation = 0.;
            // The share of the height the search's path got to, less than 1 without a ray.
            double reached = 0.;
        };

        // The ray from the plane z = zObj through the stop's centre that lands at (height, 0), which need
        // not lie in the plane through the axis. Object point and pupil crossing are solved together,
        // following the ray from the axis out to height: a paraxial guess at a wide ray can miss the lens
        // altogether, or converge on a ray past the height where the image folds back.
        // The stop's centre and the landing fix the ray inside the lens wherever the object plane is, so
        // another object plane's ray to the same landing, given as known, is this one's but for rounding.
        // At the edge of the glass, where rounding decides whether the path gets through, known also gives
        // rays the path from the axis would not.
        // False when the path ends before height. *rays counts the rays traced.
        bool
        followChiefRay(const Channel& channel,
                       double zObj,
                       double zPupil,
                       double frontSemi,
                       double height,
                       const ChiefRay& known,
                       ChiefRay* out,
                       int* rays)
        {
            constexpr double kStopToleranceMm = 1e-7;
            constexpr double kMinStep = 1. / 1024.;
            constexpr int kIterations = 12;
            // Unknowns: object x and y, pupil crossing x and y.
            struct State {
                double q[4] = { 0., 0., 0., 0. };
                // dq for the whole of height, along the path.
                double tangent[4] = { 0., 0., 0., 0. };
                double image[2] = { 0., 0. };
            };
            const double distance = zPupil - zObj;
            // Rays start just before the lens: intersecting its first surface from an object point 100 m
            // away or more rounds by more than the tolerances. The plane is ahead of any sag a ray meets.
            const double zStart = std::max(zObj, -10. * frontSemi);
            // The ray's position at plane z, weighted so that a far object point's rounding shrinks with
            // its share.
            const auto at = [&](const double q[4], double z) {
                const double w = (zPupil - z) / distance;

                return Vec3 { q[2] * (1. - w) + q[0] * w, q[3] * (1. - w) + q[1] * w, z };
            };
            // Finite differences. The pupil crossing's is a fraction of the stop, not of the distance: a far
            // object point's would step across the narrow gap between a wide ray and the edge of the glass.
            const double objectDifference = 1e-6 * std::max(1., distance);
            const double pupilDifference = 1e-5 * channel.stopRadius;
            // The stop crossing and the landing relative to target, in mm.
            const auto residual = [&](const double q[4], double target, double r[4], double image[2]) {
                SensorHit hit;
                ++*rays;
                if (!channel.trace(at(q, zStart), normalised(Vec3 { (q[2] - q[0]) / distance, (q[3] - q[1]) / distance, 1. }), &hit)) {
                    return false;
                }
                image[0] = hit.position.x;
                image[1] = hit.position.y;
                r[0] = hit.stopX * channel.stopRadius;
                r[1] = hit.stopY * channel.stopRadius;
                r[2] = image[0] - target;
                r[3] = image[1];

                return true;
            };
            // The Jacobian's determinant on the axis; it changes sign where the image folds back.
            double axisDeterminant = 0.;
            // Newton from state.q to the ray that lands at target.
            const auto solve = [&](double target, State& state) {
                double r[4];
                if (!residual(state.q, target, r, state.image)) {
                    return false;
                }
                double last = std::numeric_limits<double>::infinity();
                for (int it = 0; it < kIterations; ++it) {
                    const double offStop = std::fabs(r[0]) + std::fabs(r[1]), offImage = std::hypot(r[2], r[3]);
                    const bool converged = offStop <= kStopToleranceMm && offImage <= kImageHeightToleranceMm;
                    // The first step is taken even from a converged start: it gives the tangent, and puts
                    // the ray well inside the tolerances rather than at their edge.
                    if (converged && it > 0) {
                        return true;
                    }
                    // Only whole steps are taken, which leave next to nothing on a flat stop and a quarter
                    // at a fold, so rounding never decides whether half is left.
                    const double off = offStop / channel.stopRadius + offImage / std::max(1., height);
                    if (it > 0 && off > 0.5 * last) {
                        return false;
                    }
                    last = off;
                    // The Jacobian, with the Newton step's and the tangent's right-hand sides.
                    double m[4][6];
                    for (int v = 0; v < 4; ++v) {
                        double q[4], moved[4], image[2], e = v < 2 ? objectDifference : pupilDifference;
                        std::copy(state.q, state.q + 4, q);
                        q[v] = state.q[v] + e;
                        if (!residual(q, target, moved, image)) {
                            e = -e;
                            q[v] = state.q[v] + e;
                            if (!residual(q, target, moved, image)) {
                                return false;
                            }
                        }
                        for (int k = 0; k < 4; ++k) {
                            m[k][v] = (moved[k] - r[k]) / e;
                        }
                    }
                    for (int k = 0; k < 4; ++k) {
                        m[k][4] = -r[k];
                        m[k][5] = k == 2 ? height : 0.;
                    }
                    double determinant = 1.;
                    for (int k = 0; k < 4; ++k) {
                        int pivot = k;
                        for (int j = k + 1; j < 4; ++j) {
                            if (std::fabs(m[j][k]) > std::fabs(m[pivot][k])) {
                                pivot = j;
                            }
                        }
                        if (!(std::fabs(m[pivot][k]) > 0.)) {
                            return false;
                        }
                        if (pivot != k) {
                            std::swap(m[pivot], m[k]);
                            determinant = -determinant;
                        }
                        determinant *= m[k][k];
                        for (int j = 0; j < 4; ++j) {
                            if (j == k) {
                                continue;
                            }
                            const double f = m[j][k] / m[k][k];
                            for (int c = k; c < 6; ++c) {
                                m[j][c] -= f * m[k][c];
                            }
                        }
                    }
                    if (axisDeterminant == 0.) {
                        axisDeterminant = determinant;
                    }
                    if ((determinant > 0.) != (axisDeterminant > 0.)) {
                        return false;
                    }
                    for (int k = 0; k < 4; ++k) {
                        state.q[k] += m[k][4] / m[k][k];
                        state.tangent[k] = m[k][5] / m[k][k];
                    }
                    if (!residual(state.q, target, r, state.image)) {
                        return false;
                    }
                }

                return false;
            };
            const auto finish = [&](const State& state) {
                const Vec3 front = at(state.q, 0.);
                *out = ChiefRay { state.q[0], state.q[1], front.x, front.y, state.image[0], state.image[1], state.q[2], state.q[3], distance, axisDeterminant > 0. ? 1. : -1., 1. };

                return true;
            };
            State state;
            if (known.orientation != 0.) {
                const double share = distance / known.distance;
                state.q[0] = known.pupilX + share * (known.objectX - known.pupilX);
                state.q[1] = known.pupilY + share * (known.objectY - known.pupilY);
                state.q[2] = known.pupilX;
                state.q[3] = known.pupilY;
                axisDeterminant = known.orientation;
                if (solve(height, state)) {
                    return finish(state);
                }
                state = State();
                axisDeterminant = 0.;
            }
            if (!solve(0., state)) {
                return false;
            }
            double t = height > 0. ? 0. : 1., step = 0.5;
            while (t < 1.) {
                if (step < kMinStep) {
                    out->reached = t;

                    return false;
                }
                const double next = std::min(1., t + step);
                State ahead = state;
                for (int k = 0; k < 4; ++k) {
                    ahead.q[k] += (next - t) * state.tangent[k];
                }
                if (solve(next * height, ahead)) {
                    state = ahead;
                    t = next;
                    step *= 2.;
                } else {
                    step *= 0.5;
                }
            }

            return finish(state);
        }

        // The rays traced from one object point (see LensTable::build).
        struct PointRays {
            int grid = 0;
            // Stop position in stop radii; sensor hit minus the chief ray's hit (mm); where the ray
            // crosses the front vertex plane (mm).
            std::vector<double> sx, sy, hx, hy, fx, fy;
            // Where the ray crosses the first surface, in that surface's semi-diameters.
            std::vector<double> qx, qy;
            std::vector<std::uint64_t> blk;
            std::vector<unsigned char> val;
            // The object point: height (mm) and distance from the entrance pupil.
            double objX = 0., objD = 0.;
            // Solid angle of the rays from it that pass every aperture.
            double omega = 0.;
            // For tracing more rays from the object point: where it is, the chief ray's sensor
            // position, the grid's cell on the front plane and the channel.
            Vec3 origin;
            double chiefX = 0., chiefY = 0., cellX = 0., cellY = 0.;
            // Where the chief ray crosses the front vertex plane.
            double frontX = 0., frontY = 0.;
            // Rays followChiefRay() took to find the chief ray, or to give up on it.
            int chiefRays = 0;
            // The ray followChiefRay() found. Set by the caller to another object plane's at the same field
            // position and channel, the search starts from that.
            ChiefRay chief;
            Channel channel;
            // The chief ray as traceGrid() traces from it, when it was recorded beforehand.
            std::shared_ptr<const Optics::DeltaChief> base;
            // Set by the caller: the sampler leaves the pupil terms out of the field maps.
            bool plain = false;
            // False when the bundle is not mirror symmetric in y (an anamorphic lens off its axes),
            // and every row of the grid was traced.
            bool symmetric = true;
            // Set by the caller for a radial table, whose kernels carry no sagittal shift or centroid.
            bool radial = false;
        };

        // One ray of a grid: where it crosses the stop (stop radii), where it lands relative to the
        // chief ray (mm), its dx / dz and dy / dz there, where it crosses the first surface (that
        // surface's semi-diameters) and the rims it crosses outside.
        struct GridRay {
            double sx = 0., sy = 0., hx = 0., hy = 0., mx = 0., my = 0., qx = 0., qy = 0.;
            std::uint64_t blk = 0;
        };

        // Cell i of n along a side of a grid on the front vertex plane.
        double
        gridPosition(double centre,
                     double half,
                     int i,
                     int n)
        {
            return half * (2. * (i + 0.5) / n - 1.) + centre;
        }

        // Fills out's n x n grid of rays from the object point (X, Y, zObj) to the front vertex plane,
        // centred at (cx, cy) with half extents hx and hy, and the solid angle of those that pass
        // every aperture. ray(k, fx, fy, &r) gives ray k of the grid's upper half, rows n / 2 on: the
        // object point is on the x axis of a lens mirror symmetric about it (Y and cy 0), so the upper
        // half's rays give the lower half's. When out.symmetric is false every row is traced instead,
        // ray k being grid ray k.
        template <typename TraceRay>
        void
        fillGrid(PointRays& out,
                 int n,
                 double cx,
                 double cy,
                 double hx,
                 double hy,
                 double X,
                 double Y,
                 double zObj,
                 const TraceRay& ray)
        {
            const bool full = !out.symmetric;
            out.grid = n;
            out.sx.assign(n * n, 0.);
            out.sy.assign(n * n, 0.);
            out.hx.assign(n * n, 0.);
            out.hy.assign(n * n, 0.);
            out.fx.assign(n * n, 0.);
            out.fy.assign(n * n, 0.);
            out.qx.assign(n * n, 0.);
            out.qy.assign(n * n, 0.);
            out.blk.assign(n * n, 0);
            out.val.assign(n * n, 0);
            out.cellX = 2. * hx / n;
            out.cellY = 2. * hy / n;
            // Solid angle of each grid cell seen from the object point: dA cos / r^2.
            const double dA = out.cellX * out.cellY;
            out.omega = 0.;
            for (int gy = full ? 0 : n / 2; gy < n; ++gy) {
                const int my = full ? gy : n - 1 - gy;
                const double weight = my == gy ? 1. : 2.;
                for (int gx = 0; gx < n; ++gx) {
                    const int i = gy * n + gx;
                    const double fx = gridPosition(cx, hx, gx, n), fy = gridPosition(full ? cy : 0., hy, gy, n);
                    GridRay r;
                    out.val[i] = 0;
                    out.fx[i] = fx;
                    out.fy[i] = fy;
                    if (ray(full ? i : (gy - n / 2) * n + gx, fx, fy, &r)) {
                        out.val[i] = 1;
                        out.sx[i] = r.sx;
                        out.sy[i] = r.sy;
                        out.hx[i] = r.hx;
                        out.hy[i] = r.hy;
                        out.qx[i] = r.qx;
                        out.qy[i] = r.qy;
                        out.blk[i] = r.blk;
                        if (r.blk == 0 && r.sx * r.sx + r.sy * r.sy <= 1.) {
                            const double rx = fx - X, ry = full ? fy - Y : fy, rz = 0. - zObj;
                            const double r2 = rx * rx + ry * ry + rz * rz;
                            out.omega += weight * dA * rz / (r2 * std::sqrt(r2));
                        }
                    }
                    const int m = my * n + gx;
                    if (m == i) {
                        continue;
                    }
                    out.val[m] = out.val[i];
                    out.fx[m] = fx;
                    out.fy[m] = -fy;
                    out.sx[m] = out.sx[i];
                    out.sy[m] = -out.sy[i];
                    out.hx[m] = out.hx[i];
                    out.hy[m] = -out.hy[i];
                    out.qx[m] = out.qx[i];
                    out.qy[m] = -out.qy[i];
                    out.blk[m] = out.blk[i];
                }
            }
        }

        // Records pr's chief ray for tracing the rays about it as differences from it; null when the lens
        // does not allow that, or the caller asked for double precision.
        std::shared_ptr<const Optics::DeltaChief>
        recordBase(const PointRays& pr)
        {
            const Channel& channel = pr.channel;
            const double cosine = channel.cosine, sine = channel.sine;
            const Vec3 origin { cosine * pr.origin.x - sine * pr.origin.y, sine * pr.origin.x + cosine * pr.origin.y, pr.origin.z };
            const double frontX = cosine * pr.frontX - sine * pr.frontY, frontY = sine * pr.frontX + cosine * pr.frontY;
            const std::shared_ptr<Optics::DeltaChief> base = std::make_shared<Optics::DeltaChief>();
            if (channel.doubleGrids
                || !Optics::recordChiefRay(*channel.system, channel.wavelength, origin, frontX, frontY, channel.sensorZ, base.get())) {
                return nullptr;
            }

            return base;
        }

        // Traces rays from pr's object point: as differences from the chief ray, a full set of lanes at a
        // time, or one by one in double precision where no chief ray is given.
        class RayTracer {
        public:
            static constexpr int kLanes = Optics::kDeltaLanes;

            RayTracer(const PointRays& pr,
                      const Optics::DeltaChief* chief)
                : _pr(pr)
                , _chief(chief)
            {
                if (chief) {
                    fromLens(chief->stop[0], chief->stop[1], _stop);
                    fromLens(chief->landing[0], chief->landing[1], _landing);
                    fromLens(chief->slope[0], chief->slope[1], _slope);
                    fromLens(chief->firstSurface[0], chief->firstSurface[1], _first);
                }
            }

            // The rays through the first n <= kLanes of the front-plane points (x, y).
            void trace(int n,
                       const double x[kLanes],
                       const double y[kLanes],
                       GridRay rays[kLanes],
                       bool valid[kLanes]) const
            {
                const Channel& channel = _pr.channel;
                if (!_chief) {
                    for (int l = 0; l < n; ++l) {
                        SensorHit hit;
                        valid[l] = channel.trace(_pr.origin, normalised(Vec3 { x[l] - _pr.origin.x, y[l] - _pr.origin.y, 0. - _pr.origin.z }), &hit);
                        rays[l] = GridRay { hit.stopX, hit.stopY, hit.position.x - _pr.chiefX, hit.position.y - _pr.chiefY, hit.slopeX, hit.slopeY, hit.frontX, hit.frontY, hit.blocked };
                    }

                    return;
                }
                float dx[kLanes] = {}, dy[kLanes] = {};
                for (int l = 0; l < n; ++l) {
                    const double fx = x[l] - _pr.frontX, fy = y[l] - _pr.frontY;
                    dx[l] = (float)(channel.cosine * fx - channel.sine * fy);
                    dy[l] = (float)(channel.sine * fx + channel.cosine * fy);
                }
                Optics::DeltaHits hits;
                Optics::traceDeltas(*_chief, dx, dy, &hits);
                for (int l = 0; l < n; ++l) {
                    valid[l] = hits.valid[l] != 0;
                    if (!valid[l]) {
                        continue;
                    }
                    double s[2], h[2], m[2], q[2];
                    fromLens(hits.stopX[l], hits.stopY[l], s);
                    fromLens(hits.landingX[l], hits.landingY[l], h);
                    fromLens(hits.slopeX[l], hits.slopeY[l], m);
                    fromLens(hits.firstSurfaceX[l], hits.firstSurfaceY[l], q);
                    GridRay& ray = rays[l];
                    ray.sx = _stop[0] + s[0];
                    ray.sy = _stop[1] + s[1];
                    ray.hx = _landing[0] - _pr.chiefX + h[0];
                    ray.hy = _landing[1] - _pr.chiefY + h[1];
                    ray.mx = _slope[0] + m[0];
                    ray.my = _slope[1] + m[1];
                    if (channel.pupil) {
                        const double z = channel.terms.deltaZAt(ray.sx, ray.sy, channel.field, 0., channel.index);
                        ray.hx += z * ray.mx;
                        ray.hy += z * ray.my;
                    }
                    ray.qx = _first[0] + q[0];
                    ray.qy = _first[1] + q[1];
                    ray.blk = hits.blocked[l] != 0;
                }
            }

        private:
            // From the lens's frame to the one rays are given and returned in.
            void fromLens(double x,
                          double y,
                          double out[2]) const
            {
                out[0] = _pr.channel.cosine * x + _pr.channel.sine * y;
                out[1] = -_pr.channel.sine * x + _pr.channel.cosine * y;
            }

            const PointRays& _pr;
            const Optics::DeltaChief* const _chief;
            // The chief ray's own crossings, landing and direction at the sensor.
            double _stop[2] = { 0., 0. }, _landing[2] = { 0., 0. }, _slope[2] = { 0., 0. }, _first[2] = { 0., 0. };
        };

        // fillGrid() with the rays from pr's object point.
        void
        traceGrid(PointRays& pr,
                  int n,
                  double cx,
                  double cy,
                  double hx,
                  double hy)
        {
            const std::shared_ptr<const Optics::DeltaChief> base = pr.base ? pr.base : recordBase(pr);
            const RayTracer tracer(pr, base.get());
            constexpr int kLanes = RayTracer::kLanes;
            const int firstRow = pr.symmetric ? n / 2 : 0, count = (n - firstRow) * n;
            std::vector<GridRay> rays(count + kLanes);
            std::vector<unsigned char> valid(count);
            for (int at = 0; at < count; at += kLanes) {
                const int lanes = std::min(kLanes, count - at);
                double x[kLanes], y[kLanes];
                bool ok[kLanes];
                for (int l = 0; l < lanes; ++l) {
                    x[l] = gridPosition(cx, hx, (at + l) % n, n);
                    y[l] = gridPosition(pr.symmetric ? 0. : cy, hy, firstRow + (at + l) / n, n);
                }
                tracer.trace(lanes, x, y, &rays[at], ok);
                std::copy(ok, ok + lanes, valid.begin() + at);
            }
            const Vec3 origin = pr.origin;
            fillGrid(pr, n, cx, cy, hx, hy, origin.x, origin.y, origin.z, [&](int k, double, double, GridRay* ray) {
                *ray = rays[k];

                return valid[k] != 0;
            });
        }

        // Rays from pr's object point to a grid on the front vertex plane. Two passes: a coarse grid over
        // the whole front element finds where the rays that reach the stop enter (a small patch for a
        // fisheye), then the fine grid covers the patch whose rays cross the stop within reach stop
        // radii. 0, or 2 when none does.
        int
        traceWindow(PointRays& pr,
                    double frontSemi,
                    int grid,
                    double reach)
        {
            const bool symmetric = pr.symmetric;
            double gr = 1.6 * frontSemi;
            const int coarse = std::min(grid, kCoarseGrid);
            double bx0 = 1e30, bx1 = -1e30, by0 = 1e30, by1 = symmetric ? 0. : -1e30;
            if (!pr.base) {
                pr.base = recordBase(pr);
            }
            // An object point just in front of the lens sends the rays that reach the stop through a
            // patch of the front element narrower than a coarse cell: narrow the grid around the
            // chief ray until it lands rays in the patch.
            for (int pass = 0; pass < kCoarsePasses && bx1 < bx0; ++pass) {
                gr *= pass > 0 ? 0.25 : 1.;
                traceGrid(pr, coarse, pr.frontX, pr.frontY, gr, gr);
                for (int i = 0; i < coarse * coarse; ++i) {
                    if (pr.val[i] && pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] <= reach * reach) {
                        bx0 = std::min(bx0, pr.fx[i]);
                        bx1 = std::max(bx1, pr.fx[i]);
                        if (symmetric) {
                            by1 = std::max(by1, std::fabs(pr.fy[i]));
                        } else {
                            by0 = std::min(by0, pr.fy[i]);
                            by1 = std::max(by1, pr.fy[i]);
                        }
                    }
                }
            }
            if (bx1 < bx0) {
                return 2;
            }
            const double cell = 2. * gr / coarse;
            if (symmetric) {
                traceGrid(pr, grid, 0.5 * (bx0 + bx1), 0., 0.5 * (bx1 - bx0) + cell, by1 + cell);
            } else {
                traceGrid(pr, grid, 0.5 * (bx0 + bx1), 0.5 * (by0 + by1), 0.5 * (bx1 - bx0) + cell, 0.5 * (by1 - by0) + cell);
            }

            return 0;
        }

        // The search for the front-plane point whose ray crosses the stop at a given point, by Broyden's
        // method: next is the point whose ray it needs, take() is given that ray, and once done the ray
        // nearest the target is in best. The jacobian, d(stop)/d(front) row by row, is the grid's local
        // estimate, so most aims take one or two rays; without one, and wherever it stops converging, it
        // is by finite differences. A step whose ray fails is halved.
        class Aim {
        public:
            double next[2] = { 0., 0. };
            bool done = false;
            // Once done: whether bestFront's ray crosses close enough to the target.
            bool found = false;
            double bestFront[2] = { 0., 0. };
            GridRay best;

            Aim() = default;

            // jacobian may be null.
            Aim(const PointRays& pr,
                double x,
                double y,
                const double* jacobian,
                const double front[2])
                : next { front[0], front[1] }
                , _target { x, y }
                , _difference { 0.25 * pr.cellX, 0.25 * pr.cellY }
                , _estimated(jacobian != nullptr)
            {
                if (jacobian) {
                    std::copy(jacobian, jacobian + 4, _jacobian);
                }
            }

            void take(const GridRay& ray,
                      bool valid)
            {
                switch (_stage) {
                case Stage::First:
                    if (!valid) {
                        done = true;

                        return;
                    }
                    moveTo(ray);
                    judge();

                    return;
                case Stage::Difference:
                    takeDifference(ray, valid);

                    return;
                case Stage::Step:
                    if (valid) {
                        correctJacobian(ray);
                        moveTo(ray);
                        judge();
                    } else if (++_halvings == kHalvings) {
                        finish();
                    } else {
                        _step[0] *= 0.5;
                        _step[1] *= 0.5;
                        _taken *= 0.5;
                        askStep();
                    }

                    return;
                }
            }

        private:
            // In stop radii. A rim crossing's landing is extrapolated from as little as a thousandth of a
            // mesh step, so this is far below that distance.
            static constexpr double kTolerance = 1e-6;
            // Rounding in a single-precision ray's stop crossing is a few of kTolerance: a residual this
            // small that no longer shrinks has nothing left to gain from a new jacobian.
            static constexpr double kRounding = 2e-5;
            // Where the stop crossing turns back near the edge of the glass, a target can be just out of
            // reach; the nearest ray found stands in for it when it is this close.
            static constexpr double kNear = 1e-3;
            static constexpr int kSteps = 12;
            static constexpr int kHalvings = 8;

            enum class Stage {
                First,
                Difference,
                Step,
            };

            void moveTo(const GridRay& ray)
            {
                std::copy(next, next + 2, _front);
                _ray = ray;
            }

            void judge()
            {
                const double residual = std::fabs(_target[0] - _ray.sx) + std::fabs(_target[1] - _ray.sy);
                if (residual < _bestResidual) {
                    _bestResidual = residual;
                    std::copy(_front, _front + 2, bestFront);
                    best = _ray;
                }
                // A failed trace halves the step, and on a flat stop that leaves half the residual; judging
                // against the step taken keeps rounding from deciding whether the search stops.
                const bool stalled = residual > (1. - 0.5 * _taken) * _lastResidual;
                if (residual < kTolerance || _steps == kSteps || (stalled && (_differenced || residual < kRounding))) {
                    finish();

                    return;
                }
                _lastResidual = residual;
                if (stalled || !_estimated) {
                    _stage = Stage::Difference;
                    _axis = 0;
                    askDifference(_difference[0]);
                } else {
                    solve();
                }
            }

            void askDifference(double offset)
            {
                _offset = offset;
                next[0] = _front[0] + (_axis == 0 ? offset : 0.);
                next[1] = _front[1] + (_axis == 1 ? offset : 0.);
            }

            void takeDifference(const GridRay& ray,
                                bool valid)
            {
                if (!valid) {
                    if (_offset < 0.) {
                        finish();
                    } else {
                        askDifference(-_offset);
                    }

                    return;
                }
                _jacobian[_axis] = (ray.sx - _ray.sx) / _offset;
                _jacobian[2 + _axis] = (ray.sy - _ray.sy) / _offset;
                if (_axis == 0) {
                    _axis = 1;
                    askDifference(_difference[1]);

                    return;
                }
                _estimated = true;
                _differenced = true;
                solve();
            }

            void solve()
            {
                const double* const J = _jacobian;
                const double det = J[0] * J[3] - J[1] * J[2];
                if (!(std::fabs(det) > 1e-300)) {
                    finish();

                    return;
                }
                const double rx = _target[0] - _ray.sx, ry = _target[1] - _ray.sy;
                _step[0] = (J[3] * rx - J[1] * ry) / det;
                _step[1] = (-J[2] * rx + J[0] * ry) / det;
                _stage = Stage::Step;
                _taken = 1.;
                _halvings = 0;
                ++_steps;
                askStep();
            }

            void askStep()
            {
                next[0] = _front[0] + _step[0];
                next[1] = _front[1] + _step[1];
            }

            void correctJacobian(const GridRay& ray)
            {
                const double dx = _step[0], dy = _step[1], n2 = dx * dx + dy * dy;
                if (!(n2 > 0.)) {
                    return;
                }
                double* const J = _jacobian;
                const double ex = (ray.sx - _ray.sx - (J[0] * dx + J[1] * dy)) / n2, ey = (ray.sy - _ray.sy - (J[2] * dx + J[3] * dy)) / n2;
                J[0] += ex * dx;
                J[1] += ex * dy;
                J[2] += ey * dx;
                J[3] += ey * dy;
            }

            void finish()
            {
                done = true;
                found = _bestResidual < kNear;
            }

            double _target[2] = { 0., 0. };
            double _difference[2] = { 0., 0. };
            double _jacobian[4] = { 0., 0., 0., 0. };
            // The point the search has come to, its ray, and the step it tries from there.
            double _front[2] = { 0., 0. };
            GridRay _ray;
            double _step[2] = { 0., 0. };
            double _bestResidual = 1e30, _lastResidual = 1e30;
            // The share of the solved step left after its halvings.
            double _taken = 1.;
            double _offset = 0.;
            int _axis = 0, _halvings = 0, _steps = 0;
            Stage _stage = Stage::First;
            // Whether _jacobian holds an estimate, and whether that came from finite differences.
            bool _estimated = false, _differenced = false;
        };

        // Runs the aims of independent jobs side by side, a ray of each at a time. start(job, aim) sets a
        // job's first aim, or returns false for a job without one. finish(job, aim) is given each aim once
        // done, and either sets the job's next one and returns true, or returns false. A job may not
        // read what another writes, as their order depends on how many rays each takes.
        template <typename Start, typename Finish>
        void
        runAims(const PointRays& pr,
                int jobs,
                const Start& start,
                const Finish& finish)
        {
            constexpr int kLanes = RayTracer::kLanes;
            const RayTracer tracer(pr, pr.base.get());
            Aim aims[kLanes];
            int job[kLanes];
            int lanes = 0, waiting = 0;
            for (;;) {
                for (; lanes < kLanes && waiting < jobs; ++waiting) {
                    if (start(waiting, &aims[lanes])) {
                        job[lanes++] = waiting;
                    }
                }
                if (lanes == 0) {
                    return;
                }
                double x[kLanes], y[kLanes];
                GridRay rays[kLanes];
                bool valid[kLanes];
                for (int l = 0; l < lanes; ++l) {
                    x[l] = aims[l].next[0];
                    y[l] = aims[l].next[1];
                }
                tracer.trace(lanes, x, y, rays, valid);
                for (int l = 0; l < lanes; ++l) {
                    aims[l].take(rays[l], valid[l]);
                }
                for (int l = 0; l < lanes;) {
                    if (!aims[l].done || finish(job[l], &aims[l])) {
                        ++l;
                    } else {
                        --lanes;
                        aims[l] = aims[lanes];
                        job[l] = job[lanes];
                    }
                }
            }
        }

        // Bilinear between the vertices of an n x n mesh over the stop, two values a vertex; false
        // where a vertex is missing.
        template <typename T>
        bool
        meshAt(const T* mesh,
               int meshN,
               double x,
               double y,
               double* hx,
               double* hy)
        {
            const double meshStep = 2. / (meshN - 1);
            const double fx = std::clamp((x + 1.) / meshStep, 0., meshN - 1.), fy = std::clamp((y + 1.) / meshStep, 0., meshN - 1.);
            const int i = std::min(meshN - 2, (int)fx), j = std::min(meshN - 2, (int)fy);
            const double a = fx - i, b = fy - j;
            const T* v00 = mesh + 2 * (j * meshN + i);
            const T* v10 = v00 + 2;
            const T* v01 = v00 + 2 * meshN;
            const T* v11 = v01 + 2;
            if (std::isnan(v00[0]) || std::isnan(v10[0]) || std::isnan(v01[0]) || std::isnan(v11[0])) {
                return false;
            }
            *hx = (1. - b) * ((1. - a) * v00[0] + a * v10[0]) + b * ((1. - a) * v01[0] + a * v11[0]);
            *hy = (1. - b) * ((1. - a) * v00[1] + a * v10[1]) + b * ((1. - a) * v01[1] + a * v11[1]);

            return true;
        }

        // Whether stop point (x, y) lies in the stop and inside the rim outline.
        bool
        insideStop(const RimOutline& rim,
                   double x,
                   double y)
        {
            return x * x + y * y <= 1. && (!rim.cuts || rim.edge(x, y) >= 0.);
        }

        // insideStop() of one outline asked many times, with the same answers: an outline's least and
        // greatest squared radius over ranges of direction settle nearly every point without an arc
        // tangent.
        class StopCut {
        public:
            explicit StopCut(const RimOutline* outline)
                : _rim(*outline)
            {
                const RimOutline& rim = *outline;
                if (!rim.cuts) {
                    return;
                }
                static const Spans spans;
                for (int side = 0; side < 2; ++side) {
                    const float* const radii = side ? rim.rLow : rim.r;
                    for (int b = 0; b < kBins; ++b) {
                        float lo = radii[spans.first[b]], hi = lo;
                        for (int i = spans.first[b] + 1; i <= spans.last[b]; ++i) {
                            lo = std::min(lo, radii[i]);
                            hi = std::max(hi, radii[i]);
                        }
                        const double least = std::max(0., lo - kRounding), most = hi + kRounding;
                        _least[side][b] = least * least;
                        _most[side][b] = most * most;
                    }
                }
                _inner = *std::min_element(&_least[0][0], &_least[0][0] + 2 * kBins);
            }

            // Whether (x, y), a point of the stop, is inside the outline.
            bool inside(double x,
                        double y) const
            {
                if (!_rim.cuts) {
                    return true;
                }
                const double dx = x - _rim.cx, dy = y - _rim.cy, squared = dx * dx + dy * dy;
                if (squared < _inner) {
                    return true;
                }
                const int side = dy < 0. ? 1 : 0, b = bin(dx, dy);
                if (squared < _least[side][b]) {
                    return true;
                }

                return squared <= _most[side][b] && _rim.edge(x, y) >= 0.;
            }

            enum class Side {
                Inside,
                Outside,
                Unsettled
            };

            // The side of the outline that every point of a box is on.
            Side sideOf(double x0,
                        double y0,
                        double x1,
                        double y1) const
            {
                if (!_rim.cuts) {
                    return Side::Inside;
                }
                const double left = x0 - _rim.cx, right = x1 - _rim.cx;
                y0 -= _rim.cy;
                y1 -= _rim.cy;
                const double farX = std::max(std::fabs(left), std::fabs(right)), farY = std::max(std::fabs(y0), std::fabs(y1));
                const double farthest = farX * farX + farY * farY;
                if (farthest < _inner) {
                    return Side::Inside;
                }
                if (y0 <= 0. && y1 >= 0.) {
                    return Side::Unsettled;
                }
                const double nearX = std::max(0., std::max(left, -right)), nearY = std::min(std::fabs(y0), std::fabs(y1));
                const double nearest = nearX * nearX + nearY * nearY;
                const int side = y1 < 0. ? 1 : 0;
                // Clear of the centre, a box's directions run between those of two of its corners.
                const int first = bin(right, right > 0. ? nearY : farY), last = bin(left, left > 0. ? farY : nearY);
                double least = _least[side][first], most = _most[side][first];
                for (int b = first + 1; b <= last; ++b) {
                    least = std::min(least, _least[side][b]);
                    most = std::max(most, _most[side][b]);
                }

                return farthest < least ? Side::Inside : nearest > most ? Side::Outside
                                                                        : Side::Unsettled;
            }

        private:
            static int bin(double dx,
                           double y)
            {
                return std::min(kBins - 1, (int)((1. - dx / (std::fabs(dx) + std::fabs(y) + 1e-300)) * (0.5 * kBins)));
            }

            // Equal steps of 1 - x / (|x| + |y|), which grows with the angle from 0 to 2 over a half turn.
            static constexpr int kBins = 256;
            // More than radius() rounds by, which interpolates differences of floats.
            static constexpr double kRounding = 1e-6;

            // The outline's samples that radius() reads over each bin.
            struct Spans {
                unsigned char first[kBins], last[kBins];

                Spans()
                {
                    const int S = RimOutline::kSamples;
                    const auto sampleAt = [&](double p) {
                        const double q = std::clamp(p, 0., 2.), x = 1. - q;

                        return std::atan2(1. - std::fabs(x), x) * ((S - 1) / 3.14159265358979323846);
                    };
                    for (int b = 0; b < kBins; ++b) {
                        first[b] = (unsigned char)std::clamp((int)sampleAt(2. * b / kBins - 1e-9), 0, S - 2);
                        last[b] = (unsigned char)std::clamp((int)sampleAt(2. * (b + 1) / kBins + 1e-9) + 1, 1, S - 1);
                    }
                }
            };

            const RimOutline& _rim;
            double _inner = 0.;
            double _least[2][kBins], _most[2][kBins];
        };

        // The rim outline: along each of its directions from the centre, the first stop point whose
        // ray a rim blocks. The grid's nearest rays bracket it, and rays aimed at the stop bisect the
        // bracket. A ray that cannot be aimed counts as blocked, and so does the outline's whole way
        // past the first crossing it finds, so the outline errs inwards.
        void
        traceOutline(const PointRays& pr,
                     RimOutline* out)
        {
            *out = RimOutline();
            const int G = pr.grid;
            const double reach = RimOutline::kReach;
            const double box = reach + 0.25;
            const int B = 40;
            std::vector<std::vector<int>> buckets((size_t)B * B);
            const auto bucketOf = [&](double v) {
                return std::clamp((int)((v + box) / (2. * box) * B), 0, B - 1);
            };
            bool cut = false;
            double sum = 0.;
            int nPass = 0;
            for (int i = 0; i < G * G; ++i) {
                const int gx = i % G, gy = i / G;
                if (!pr.val[i]) {
                    // A ray the trace loses next to one that reaches within the outline's reach.
                    const int nb[4] = { gx > 0 ? i - 1 : -1, gx + 1 < G ? i + 1 : -1, gy > 0 ? i - G : -1, gy + 1 < G ? i + G : -1 };
                    for (const int n : nb) {
                        cut = cut || (n >= 0 && pr.val[n] && pr.sx[n] * pr.sx[n] + pr.sy[n] * pr.sy[n] <= reach * reach);
                    }
                    continue;
                }
                const double r2 = pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i];
                cut = cut || (r2 <= reach * reach && pr.blk[i]);
                if (r2 <= 1. && !pr.blk[i]) {
                    sum += pr.sx[i];
                    ++nPass;
                }
                if (std::fabs(pr.sx[i]) < box && std::fabs(pr.sy[i]) < box) {
                    buckets[(size_t)bucketOf(pr.sy[i]) * B + bucketOf(pr.sx[i])].push_back(i);
                }
            }
            if (!cut || nPass == 0) {
                return;
            }
            out->cuts = true;
            const auto nearest = [&](double x, double y, double* dist) {
                const int bx = bucketOf(x), by = bucketOf(y);
                int best = -1;
                double bd = 1e30;
                for (int ring = 1; ring <= 3 && best < 0; ++ring) {
                    for (int j = std::max(0, by - ring); j <= std::min(B - 1, by + ring); ++j) {
                        for (int i = std::max(0, bx - ring); i <= std::min(B - 1, bx + ring); ++i) {
                            for (const int n : buckets[(size_t)j * B + i]) {
                                const double d = (pr.sx[n] - x) * (pr.sx[n] - x) + (pr.sy[n] - y) * (pr.sy[n] - y);
                                if (d < bd) {
                                    bd = d;
                                    best = n;
                                }
                            }
                        }
                    }
                }
                *dist = std::sqrt(bd);

                return best;
            };
            // d(stop)/d(front) at grid ray i, from its neighbours, laid out as Aim's jacobian.
            const auto jacobianAt = [&](int i, double J[4]) {
                const int gx = i % G, gy = i / G;
                const int ix = gx + 1 < G && pr.val[i + 1] ? i + 1 : (gx > 0 && pr.val[i - 1] ? i - 1 : -1);
                const int iy = gy + 1 < G && pr.val[i + G] ? i + G : (gy > 0 && pr.val[i - G] ? i - G : -1);
                if (ix < 0 || iy < 0) {
                    return false;
                }
                const double ex = (ix > i ? 1. : -1.) * pr.cellX, ey = (iy > i ? 1. : -1.) * pr.cellY;
                J[0] = (pr.sx[ix] - pr.sx[i]) / ex;
                J[1] = (pr.sx[iy] - pr.sx[i]) / ey;
                J[2] = (pr.sy[ix] - pr.sy[i]) / ex;
                J[3] = (pr.sy[iy] - pr.sy[i]) / ey;

                return std::fabs(J[0] * J[3] - J[1] * J[2]) > 1e-300;
            };
            // Sets the aim at stop point (x, y), from front-plane point f, or from the nearest grid ray's
            // estimate where f is NaN; false without a grid ray near.
            const double nan = std::numeric_limits<double>::quiet_NaN();
            const auto aimAt = [&](double x, double y, const double f[2], Aim* aim) {
                double dist, J[4], from[2] = { f[0], f[1] };
                const int i = nearest(x, y, &dist);
                const bool haveJ = i >= 0 && jacobianAt(i, J);
                if (std::isnan(from[0])) {
                    if (i < 0) {
                        return false;
                    }
                    from[0] = pr.fx[i];
                    from[1] = pr.fy[i];
                    if (haveJ) {
                        const double det = J[0] * J[3] - J[1] * J[2];
                        const double rx = x - pr.sx[i], ry = y - pr.sy[i];
                        from[0] += (J[3] * rx - J[1] * ry) / det;
                        from[1] += (-J[2] * rx + J[0] * ry) / det;
                    }
                }
                *aim = Aim(pr, x, y, haveJ ? J : nullptr, from);

                return true;
            };
            const auto centrePasses = [&]() {
                const double from[2] = { nan, nan };
                bool passes = false;
                runAims(
                    pr, 1, [&](int, Aim* aim) { return aimAt(out->cx, 0., from, aim); }, [&](int, Aim* aim) {
                        passes = aim->found && aim->best.blk == 0;

                        return false; });

                return passes;
            };
            // The centre: the passing rays' centroid, which a rim's cut, near a disc's, leaves inside.
            out->cx = sum / nPass;
            if (!centrePasses()) {
                int best = -1;
                for (int i = 0; i < G * G; ++i) {
                    if (pr.val[i] && !pr.blk[i] && pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] <= 1. && (best < 0 || std::fabs(pr.sy[i]) < std::fabs(pr.sy[best]))) {
                        best = i;
                    }
                }
                out->cx = pr.sx[best];
                if (!centrePasses()) {
                    std::fill(out->r, out->r + RimOutline::kSamples, 0.f);
                    std::fill(out->rLow, out->rLow + RimOutline::kSamples, 0.f);

                    return;
                }
            }
            // The march's step and the bracket's width, in stop radii: the grid's rays are about 0.05
            // apart in the stop.
            constexpr double step = 0.02, width = 0.08;
            const double pi = 3.14159265358979323846;
            // Down to 0.0025 stop radii, well under a pixel of the largest kernels.
            constexpr int kBisections = 5;
            // The search along direction (dx, dy) from the centre for where the first rim cuts: the ray
            // through lo passes and the one through hi does not, once each has been aimed.
            struct Direction {
                enum class Stage {
                    // Nothing on the grid cuts: whether the ray at the cap passes.
                    Cap,
                    // From the grid's first blocked ray, out while the rays pass and in while they do not.
                    Outward,
                    Inward,
                    Bisect,
                };

                double dx = 0., dy = 0., cap = 0.;
                double lo = -1., hi = 0.;
                // Their front-plane points; NaN for one not aimed, or without a ray.
                double loFront[2], hiFront[2];
                Stage stage = Stage::Cap;
                int bisections = 0;
                double radius = 0.;

                double tried() const
                {
                    return stage == Stage::Inward ? lo : (stage == Stage::Bisect ? 0.5 * (lo + hi) : hi);
                }

                // The front-plane point to start aiming at tried() from, or NaN.
                void startFrom(double f[2]) const
                {
                    for (int c = 0; c < 2; ++c) {
                        f[c] = stage == Stage::Outward ? loFront[c] : (stage == Stage::Bisect ? 0.5 * (loFront[c] + hiFront[c]) : std::numeric_limits<double>::quiet_NaN());
                    }
                }

                // Whether tried()'s ray, through front, passes every rim; false once radius is found.
                bool take(bool passes,
                          const double front[2])
                {
                    const double at = tried();
                    double* const kept = passes ? loFront : hiFront;
                    kept[0] = front[0];
                    kept[1] = front[1];
                    (passes ? lo : hi) = at;
                    switch (stage) {
                    case Stage::Cap:
                    case Stage::Outward:
                        if (passes) {
                            if (at >= cap) {
                                radius = cap;

                                return false;
                            }
                            hi = std::min(cap, at + width);
                        } else if (stage == Stage::Outward && lo >= 0.) {
                            stage = Stage::Bisect;
                        } else {
                            stage = Stage::Inward;
                            lo = std::max(0., at - width);
                        }

                        return true;
                    case Stage::Inward:
                        if (passes) {
                            stage = Stage::Bisect;
                        } else if (at <= 0.) {
                            radius = 0.;

                            return false;
                        } else {
                            lo = std::max(0., at - width);
                        }

                        return true;
                    case Stage::Bisect:
                        radius = lo;

                        return ++bisections < kBisections;
                    }

                    return false;
                }
            };
            const auto direction = [&](int job) {
                const double t = pi * (job % RimOutline::kSamples) / (RimOutline::kSamples - 1);
                Direction d;
                d.dx = std::cos(t);
                d.dy = job < RimOutline::kSamples ? std::sin(t) : -std::sin(t);
                const double b = out->cx * d.dx;
                d.cap = -b + std::sqrt(std::max(0., b * b - (out->cx * out->cx - reach * reach)));
                d.hi = d.cap;
                std::fill(d.loFront, d.loFront + 2, nan);
                std::fill(d.hiFront, d.hiFront + 2, nan);
                // The first point along the direction whose nearest grid ray is blocked, or that has none
                // near.
                for (double l = step; l < d.cap; l += step) {
                    double dist;
                    const int i = nearest(out->cx + l * d.dx, l * d.dy, &dist);
                    if (i < 0 || dist > 2. * width || pr.blk[i]) {
                        d.hi = l;
                        d.stage = Direction::Stage::Outward;
                        break;
                    }
                }

                return d;
            };
            std::vector<Direction> directions((pr.symmetric ? 1 : 2) * RimOutline::kSamples);
            // A point with no grid ray near counts as blocked without a ray.
            const auto aimNext = [&](Direction* d, Aim* aim) {
                for (;;) {
                    double from[2];
                    d->startFrom(from);
                    const double l = d->tried();
                    if (aimAt(out->cx + l * d->dx, l * d->dy, from, aim)) {
                        return true;
                    }
                    if (!d->take(false, from)) {
                        return false;
                    }
                }
            };
            runAims(
                pr, (int)directions.size(), [&](int job, Aim* aim) {
                    directions[job] = direction(job);

                    return aimNext(&directions[job], aim); }, [&](int job, Aim* aim) {
                    const double none[2] = { nan, nan };

                    return directions[job].take(aim->found && aim->best.blk == 0, aim->found ? aim->bestFront : none) && aimNext(&directions[job], aim); });
            for (int k = 0; k < RimOutline::kSamples; ++k) {
                out->r[k] = (float)directions[k].radius;
                out->rLow[k] = pr.symmetric ? out->r[k] : (float)directions[RimOutline::kSamples + k].radius;
            }
        }

        // The spot mesh: where a ray aimed at each vertex's stop point lands. Interpolating the grid's
        // rays instead overshoots the marginal rays wherever spherical aberration steepens towards the
        // rim. A vertex outside the stop holds the hit at the rim point in its direction, so the cells
        // the rim crosses reach no further than the marginal rays; vertices of cells wholly outside
        // are left out. The grid's quads, inverted bilinearly, give the first aim; a vertex they miss
        // starts from a solved neighbour, and one no ray reaches stays missing. slope and footprint,
        // either of which may be null, get the same rays' directions at the sensor and first-surface
        // crossings.
        void
        traceMesh(const PointRays& pr,
                  const RimOutline& rim,
                  int meshN,
                  int passes,
                  std::vector<float>* mesh,
                  std::vector<float>* slope,
                  std::vector<float>* footprint)
        {
            const double meshStep = 2. / (meshN - 1);
            const double nan = std::numeric_limits<double>::quiet_NaN();
            const int nV = meshN * meshN;
            std::vector<double> guess(2 * nV, nan), front(2 * nV, nan), jac(4 * nV, nan);
            const int G = pr.grid;
            for (int gy = 0; gy + 1 < G; ++gy) {
                for (int gx = 0; gx + 1 < G; ++gx) {
                    const int id[4] = { gy * G + gx, gy * G + gx + 1, (gy + 1) * G + gx, (gy + 1) * G + gx + 1 };
                    if (!pr.val[id[0]] || !pr.val[id[1]] || !pr.val[id[2]] || !pr.val[id[3]]) {
                        continue;
                    }
                    double x[4], y[4];
                    double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
                    for (int c = 0; c < 4; ++c) {
                        x[c] = pr.sx[id[c]];
                        y[c] = pr.sy[id[c]];
                        x0 = std::min(x0, x[c]);
                        x1 = std::max(x1, x[c]);
                        y0 = std::min(y0, y[c]);
                        y1 = std::max(y1, y[c]);
                    }
                    const int i0 = std::max(0, (int)std::ceil((x0 + 1.) / meshStep - 1e-9));
                    const int i1 = std::min(meshN - 1, (int)std::floor((x1 + 1.) / meshStep + 1e-9));
                    const int j0 = std::max(0, (int)std::ceil((y0 + 1.) / meshStep - 1e-9));
                    const int j1 = std::min(meshN - 1, (int)std::floor((y1 + 1.) / meshStep + 1e-9));
                    const double tol = 1e-9 * (1. + (x1 - x0) + (y1 - y0));
                    for (int j = j0; j <= j1; ++j) {
                        for (int i = i0; i <= i1; ++i) {
                            double* v = &guess[2 * (j * meshN + i)];
                            if (!std::isnan(v[0])) {
                                continue;
                            }
                            const double tx = -1. + i * meshStep, ty = -1. + j * meshStep;
                            double al = 0.5, be = 0.5;
                            bool ok = false;
                            for (int it = 0; it < 12; ++it) {
                                const double w00 = (1. - al) * (1. - be), w10 = al * (1. - be), w01 = (1. - al) * be, w11 = al * be;
                                const double rx = w00 * x[0] + w10 * x[1] + w01 * x[2] + w11 * x[3] - tx;
                                const double ry = w00 * y[0] + w10 * y[1] + w01 * y[2] + w11 * y[3] - ty;
                                if (std::fabs(rx) + std::fabs(ry) < tol) {
                                    ok = true;
                                    break;
                                }
                                const double dax = (1. - be) * (x[1] - x[0]) + be * (x[3] - x[2]);
                                const double day = (1. - be) * (y[1] - y[0]) + be * (y[3] - y[2]);
                                const double dbx = (1. - al) * (x[2] - x[0]) + al * (x[3] - x[1]);
                                const double dby = (1. - al) * (y[2] - y[0]) + al * (y[3] - y[1]);
                                const double det = dax * dby - dbx * day;
                                if (!(std::fabs(det) > 1e-300)) {
                                    break;
                                }
                                al -= (dby * rx - dbx * ry) / det;
                                be -= (-day * rx + dax * ry) / det;
                            }
                            const double e = 1e-6;
                            if (!ok || al < -e || al > 1. + e || be < -e || be > 1. + e) {
                                continue;
                            }
                            const double w00 = (1. - al) * (1. - be), w10 = al * (1. - be), w01 = (1. - al) * be, w11 = al * be;
                            v[0] = w00 * pr.fx[id[0]] + w10 * pr.fx[id[1]] + w01 * pr.fx[id[2]] + w11 * pr.fx[id[3]];
                            v[1] = w00 * pr.fy[id[0]] + w10 * pr.fy[id[1]] + w01 * pr.fy[id[2]] + w11 * pr.fy[id[3]];
                            double* jv = &jac[4 * (j * meshN + i)];
                            jv[0] = ((1. - be) * (x[1] - x[0]) + be * (x[3] - x[2])) / pr.cellX;
                            jv[1] = ((1. - al) * (x[2] - x[0]) + al * (x[3] - x[1])) / pr.cellY;
                            jv[2] = ((1. - be) * (y[1] - y[0]) + be * (y[3] - y[2])) / pr.cellX;
                            jv[3] = ((1. - al) * (y[2] - y[0]) + al * (y[3] - y[1])) / pr.cellY;
                        }
                    }
                }
            }
            // A vertex's own grid estimate, else a neighbour's.
            const auto jacobian = [&](int v) -> const double* {
                const int i = v % meshN, j = v / meshN;
                const int nb[5] = { v, i > 0 ? v - 1 : -1, i + 1 < meshN ? v + 1 : -1, j > 0 ? v - meshN : -1, j + 1 < meshN ? v + meshN : -1 };
                for (const int n : nb) {
                    if (n >= 0 && !std::isnan(jac[4 * n])) {
                        return &jac[4 * n];
                    }
                }

                return nullptr;
            };
            // A symmetric spot is mirror symmetric in y like the rays, so only rows from the middle up
            // are aimed and the rows below copy them.
            const int half = pr.symmetric ? (meshN - 1) / 2 : 0;
            // Of a vertex's ray: its landing, its slope and its first-surface crossing.
            constexpr int kValues = 6;
            typedef std::array<float, kValues> Values;
            const auto valuesOf = [](const GridRay& ray) {
                return Values { (float)ray.hx, (float)ray.hy, (float)ray.mx, (float)ray.my, (float)ray.qx, (float)ray.qy };
            };
            Values missing;
            missing.fill(std::numeric_limits<float>::quiet_NaN());
            std::vector<Values> values(nV, missing);
            const auto mirror = [&](std::vector<Values>* of) {
                for (int v = 0; v < half * meshN; ++v) {
                    const int w = (meshN - 1 - v / meshN) * meshN + v % meshN;
                    for (int c = 0; c < kValues; ++c) {
                        (*of)[v][c] = c % 2 ? -(*of)[w][c] : (*of)[w][c];
                    }
                    front[2 * v] = front[2 * w];
                    front[2 * v + 1] = -front[2 * w + 1];
                }
            };
            const auto neighbours = [&](int v) {
                const int i = v % meshN, j = v / meshN;

                return std::array<int, 4> { i > 0 ? v - 1 : -1, i + 1 < meshN ? v + 1 : -1, j > 0 ? v - meshN : -1, j + 1 < meshN ? v + meshN : -1 };
            };
            const double reach = 1. + std::sqrt(2.) * meshStep;
            std::vector<double> tgt(2 * nV, nan);
            for (int j = 0; j < meshN; ++j) {
                for (int i = 0; i < meshN; ++i) {
                    const int v = j * meshN + i;
                    const double x = -1. + i * meshStep, y = -1. + j * meshStep;
                    const double r = std::sqrt(x * x + y * y);
                    if (r > reach) {
                        continue;
                    }
                    const double k = r > 1. ? 1. / r : 1.;
                    tgt[2 * v] = k * x;
                    tgt[2 * v + 1] = k * y;
                }
            }
            const auto keep = [&](int v, const Aim& aim) {
                if (aim.found) {
                    front[2 * v] = aim.bestFront[0];
                    front[2 * v + 1] = aim.bestFront[1];
                    values[v] = valuesOf(aim.best);
                }
            };
            const int firstVertex = half * meshN;
            runAims(
                pr, nV - firstVertex, [&](int job, Aim* aim) {
                    const int v = firstVertex + job;
                    double f[2];
                    if (std::isnan(tgt[2 * v])) {
                        return false;
                    }
                    if (!meshAt(guess.data(), meshN, tgt[2 * v], tgt[2 * v + 1], &f[0], &f[1])) {
                        if (std::isnan(guess[2 * v])) {
                            return false;
                        }
                        f[0] = guess[2 * v];
                        f[1] = guess[2 * v + 1];
                    }
                    *aim = Aim(pr, tgt[2 * v], tgt[2 * v + 1], jacobian(v), f);

                    return true; }, [&](int job, Aim* aim) {
                    keep(firstVertex + job, *aim);

                    return false; });
            mirror(&values);
            // Each pass aims every missing vertex next to one an earlier pass solved, once, from that
            // neighbour's ray.
            std::vector<unsigned char> tried(nV, 0);
            for (int pass = 0; pass < passes; ++pass) {
                std::vector<std::pair<int, int>> starts;
                for (int v = firstVertex; v < nV; ++v) {
                    if (std::isnan(tgt[2 * v]) || !std::isnan(front[2 * v]) || tried[v]) {
                        continue;
                    }
                    for (const int n : neighbours(v)) {
                        if (n >= 0 && !std::isnan(front[2 * n])) {
                            tried[v] = 1;
                            starts.emplace_back(v, n);
                            break;
                        }
                    }
                }
                if (starts.empty()) {
                    break;
                }
                runAims(
                    pr, (int)starts.size(), [&](int job, Aim* aim) {
                        const int v = starts[job].first, n = starts[job].second;
                        *aim = Aim(pr, tgt[2 * v], tgt[2 * v + 1], jacobian(n), &front[2 * n]);

                        return true; }, [&](int job, Aim* aim) {
                        keep(starts[job].first, *aim);

                        return false; });
                mirror(&values);
            }
            // A vertex outside the stop or the rim outline is only ever reached partway along its edges,
            // where the nearer of the two crosses them, so its value is set for the edges from inside
            // neighbours to reach the traced crossing there. Holding the crossing's hit itself would
            // pull the outermost ring of the spot in wherever the edge cuts a cell rather than passing
            // through a vertex. Only the inside neighbour's ray is aimed, so a vertex whose own ray
            // cannot be traced, as past a heavy vignetting cut, is set all the same: left missing, its
            // cells would drop out whole and the spot's edge would step along the mesh.
            struct RimEdge {
                int vertex, inside;
                // Shares of the edge from the inside vertex: where it crosses, and where the ray is aimed.
                double crossing, aimed;
                bool found;
                Values values;
            };
            std::vector<RimEdge> edges;
            for (int v = firstVertex; v < nV; ++v) {
                const double vx = -1. + (v % meshN) * meshStep, vy = -1. + (v / meshN) * meshStep;
                if (std::isnan(tgt[2 * v]) || insideStop(rim, vx, vy)) {
                    continue;
                }
                for (const int m : neighbours(v)) {
                    if (m < 0 || std::isnan(front[2 * m])) {
                        continue;
                    }
                    const double mx = -1. + (m % meshN) * meshStep, my = -1. + (m / meshN) * meshStep;
                    if (!insideStop(rim, mx, my)) {
                        continue;
                    }
                    const double dx = vx - mx, dy = vy - my;
                    double t = 1.;
                    if (vx * vx + vy * vy > 1.) {
                        const double qa = dx * dx + dy * dy, qb = 2. * (mx * dx + my * dy), qc = mx * mx + my * my - 1.;
                        t = (-qb + std::sqrt(std::max(0., qb * qb - 4. * qa * qc))) / (2. * qa);
                    }
                    if (rim.cuts && rim.edge(mx + t * dx, my + t * dy) < 0.) {
                        double lo = 0., hi = t;
                        for (int it = 0; it < 30; ++it) {
                            const double mid = 0.5 * (lo + hi);
                            (rim.edge(mx + mid * dx, my + mid * dy) >= 0. ? lo : hi) = mid;
                        }
                        t = lo;
                    }
                    if (t > 1e-3) {
                        // A shorter step would divide the aim's error by next to nothing. Past a heavy cut no
                        // ray reaches the longer step's end: as long a step inwards comes next, and last the
                        // crossing itself.
                        edges.push_back(RimEdge { v, m, t, std::max(t, 0.1), false, missing });
                    }
                }
            }
            const auto aimEdge = [&](const RimEdge& e) {
                const double mx = -1. + (e.inside % meshN) * meshStep, my = -1. + (e.inside / meshN) * meshStep;
                const double vx = -1. + (e.vertex % meshN) * meshStep, vy = -1. + (e.vertex / meshN) * meshStep;

                return Aim(pr, mx + e.aimed * (vx - mx), my + e.aimed * (vy - my), jacobian(e.inside), &front[2 * e.inside]);
            };
            runAims(
                pr, (int)edges.size(), [&](int job, Aim* aim) {
                    *aim = aimEdge(edges[job]);

                    return true; }, [&](int job, Aim* aim) {
                    RimEdge& e = edges[job];
                    if (!aim->found && e.crossing != e.aimed) {
                        e.aimed = e.aimed == 0.1 ? -0.1 : e.crossing;
                        *aim = aimEdge(e);

                        return true;
                    }
                    e.found = aim->found;
                    if (e.found) {
                        e.values = valuesOf(aim->best);
                    }

                    return false; });
            std::vector<Values> rimmed(values);
            for (size_t e = 0; e < edges.size();) {
                const int v = edges[e].vertex;
                double sum[kValues] = {};
                int n = 0;
                for (; e < edges.size() && edges[e].vertex == v; ++e) {
                    if (!edges[e].found) {
                        continue;
                    }
                    for (int c = 0; c < kValues; ++c) {
                        const double a = values[edges[e].inside][c];
                        sum[c] += a + (edges[e].values[c] - a) / edges[e].aimed;
                    }
                    ++n;
                }
                for (int c = 0; c < kValues && n > 0; ++c) {
                    rimmed[v][c] = (float)(sum[c] / n);
                }
            }
            mirror(&rimmed);
            const auto store = [&](int first, std::vector<float>* to) {
                if (!to) {
                    return;
                }
                to->resize(2 * nV);
                for (int v = 0; v < nV; ++v) {
                    (*to)[2 * v] = rimmed[v][first];
                    (*to)[2 * v + 1] = rimmed[v][first + 1];
                }
            };
            store(0, mesh);
            store(2, slope);
            store(4, footprint);
        }

    } // namespace

    void
    extendMesh(std::vector<float>* mesh,
               int meshN,
               const RimOutline& own,
               const std::vector<const RimOutline*>& lit,
               std::vector<float>* feet)
    {
        const double meshStep = 2. / (meshN - 1);
        const double reach = 1. + std::sqrt(2.) * meshStep;
        const int nV = meshN * meshN;
        const std::vector<StopCut> cuts(lit.begin(), lit.end());
        std::vector<unsigned char> open(nV, 0);
        // Whether a vertex is inside an outline in lit, -1 until asked: up to 25 vertices ask of each.
        std::vector<signed char> litAt(nV, -1);
        const auto isLit = [&](int a, int b) {
            signed char& known = litAt[b * meshN + a];
            if (known < 0) {
                const double x = -1. + a * meshStep, y = -1. + b * meshStep;
                known = x * x + y * y <= 1. && std::any_of(cuts.begin(), cuts.end(), [&](const StopCut& cut) { return cut.inside(x, y); });
            }

            return known != 0;
        };
        bool any = false;
        for (int v = 0; v < nV; ++v) {
            const double x = -1. + (v % meshN) * meshStep, y = -1. + (v / meshN) * meshStep;
            if (!std::isnan((*mesh)[2 * v]) || (std::hypot(x, y) > reach) || insideStop(own, x, y)) {
                continue;
            }
            const int i = v % meshN, j = v / meshN;
            for (int dj = -2; dj <= 2 && !open[v]; ++dj) {
                for (int di = -2; di <= 2 && !open[v]; ++di) {
                    const int a = i + di, b = j + dj;
                    if ((a < 0) || (a >= meshN) || (b < 0) || (b >= meshN)) {
                        continue;
                    }
                    if (isLit(a, b)) {
                        open[v] = 1;
                        any = true;
                    }
                }
            }
        }
        if (!any) {
            return;
        }
        const int dir[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        std::vector<float> grown(*mesh);
        std::vector<float> grownFeet;
        if (feet) {
            grownFeet = *feet;
        }
        for (bool grew = true; grew;) {
            grew = false;
            for (int v = 0; v < nV; ++v) {
                if (!open[v]) {
                    continue;
                }
                const int i = v % meshN, j = v / meshN;
                double sum[2] = { 0., 0. }, sumFeet[2] = { 0., 0. };
                int n = 0;
                for (const auto& d : dir) {
                    const int i1 = i + d[0], j1 = j + d[1], i2 = i + 2 * d[0], j2 = j + 2 * d[1];
                    if ((i1 < 0) || (i1 >= meshN) || (j1 < 0) || (j1 >= meshN) || std::isnan((*mesh)[2 * (j1 * meshN + i1)])) {
                        continue;
                    }
                    const float* near = &(*mesh)[2 * (j1 * meshN + i1)];
                    const bool far = (i2 >= 0) && (i2 < meshN) && (j2 >= 0) && (j2 < meshN) && !std::isnan((*mesh)[2 * (j2 * meshN + i2)]);
                    for (int c = 0; c < 2; ++c) {
                        sum[c] += far ? 2. * near[c] - (*mesh)[2 * (j2 * meshN + i2) + c] : near[c];
                        if (feet) {
                            const float nearFoot = (*feet)[2 * (j1 * meshN + i1) + c];
                            sumFeet[c] += far ? 2. * nearFoot - (*feet)[2 * (j2 * meshN + i2) + c] : nearFoot;
                        }
                    }
                    ++n;
                }
                if (n > 0) {
                    grown[2 * v] = (float)(sum[0] / n);
                    grown[2 * v + 1] = (float)(sum[1] / n);
                    if (feet) {
                        grownFeet[2 * v] = (float)(sumFeet[0] / n);
                        grownFeet[2 * v + 1] = (float)(sumFeet[1] / n);
                    }
                    open[v] = 0;
                    grew = true;
                }
            }
            *mesh = grown;
            if (feet) {
                *feet = grownFeet;
            }
        }
    }

    double
    meshAgreement(const TracedKernel& k,
                  double rThin,
                  const std::vector<float>& mesh,
                  int meshN,
                  bool* draws)
    {
        const int S = 160, G = 64;
        const StopCut cut(&k.rim);
        const double meshStep = 2. / (meshN - 1);
        // Where the samples lie along either axis: their stop coordinate, mesh cell and place in it.
        double at[S], within[S];
        int cell[S];
        for (int i = 0; i < S; ++i) {
            at[i] = -1. + 2. * (i + 0.5) / S;
            const double f = std::clamp((at[i] + 1.) / meshStep, 0., meshN - 1.);
            cell[i] = std::min(meshN - 2, (int)f);
            within[i] = f - cell[i];
        }
        // Kept by the thread: the system would map and clear so large a block afresh for each entry.
        static thread_local std::vector<double> pts(4 * S * S);
        size_t used = 0;
        int missing = 0, inside = 0;
        double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
        for (int j = 0; j < S; ++j) {
            const double y = at[j], b = within[j];
            const float* const row = mesh.data() + 2 * (size_t)cell[j] * meshN;
            for (int i = 0; i < S; ++i) {
                const double x = at[i];
                if (x * x + y * y > 1. || !cut.inside(x, y)) {
                    continue;
                }
                ++inside;
                const double a = within[i];
                const float* const v0 = row + 2 * cell[i];
                const float* const v1 = v0 + 2 * meshN;
                if (std::isnan(v0[0]) || std::isnan(v0[2]) || std::isnan(v1[0]) || std::isnan(v1[2])) {
                    ++missing;
                    continue;
                }
                double* const p = &pts[used];
                used += 4;
                p[0] = rThin * (k.a[0] * x + k.a[1] * y + k.shiftX);
                p[1] = rThin * (k.a[2] * x + k.a[3] * y + k.shiftY);
                p[2] = (1. - b) * ((1. - a) * v0[0] + a * v0[2]) + b * ((1. - a) * v1[0] + a * v1[2]);
                p[3] = (1. - b) * ((1. - a) * v0[1] + a * v0[3]) + b * ((1. - a) * v1[1] + a * v1[3]);
                x0 = std::min(x0, std::min(p[0], p[2]));
                x1 = std::max(x1, std::max(p[0], p[2]));
                y0 = std::min(y0, std::min(p[1], p[3]));
                y1 = std::max(y1, std::max(p[1], p[3]));
            }
        }
        *draws = missing < inside;
        if (used == 0) {
            return 1.;
        }
        const double sx = G / std::max(1e-12, x1 - x0) * (1. - 1e-9), sy = G / std::max(1e-12, y1 - y0) * (1. - 1e-9);
        std::vector<unsigned char> cover(G * G, 0);
        for (size_t i = 0; i < used; i += 4) {
            for (int m = 0; m < 2; ++m) {
                const int cx = std::clamp((int)((pts[i + 2 * m] - x0) * sx), 0, G - 1);
                const int cy = std::clamp((int)((pts[i + 2 * m + 1] - y0) * sy), 0, G - 1);
                cover[cy * G + cx] |= (unsigned char)(1 << m);
            }
        }
        int both = 0, either = 0;
        for (unsigned char c : cover) {
            both += c == 3;
            either += c != 0;
        }

        return either > 0 ? (double)both / either : 1.;
    }

    namespace {

        Optics::Prescription
        scaled(const Optics::Prescription& lens,
               double scale)
        {
            Optics::Prescription out = lens;
            for (Optics::Surface& s : out.surfaces) {
                s.curvature /= scale;
                s.curvatureX /= scale;
                s.rotationRadius *= scale;
                s.spacing *= scale;
                s.semiDiameter *= scale;
                const bool odd = s.type == Optics::SurfaceType::ExtendedOddAsphere;
                for (size_t i = 0; i < s.coefficients.size(); ++i) {
                    s.coefficients[i] *= std::pow(scale, odd ? -(double)i : -(2. * i + 1.));
                }
            }
            if (out.imageDistance) {
                *out.imageDistance *= scale;
            }

            return out;
        }

        // Stop points a side of each spot mesh cell when its light is measured: every point then
        // stands for an equal share of the stop, as the kernel's own samples do.
        const int kReachSamples = 8;

        // Whether the cell from stop corner (x0, y0), step a side, can hold a point of the unit stop.
        bool
        cellMeetsStop(double x0,
                      double y0,
                      double step)
        {
            const double nx = std::min(std::max(0., x0 + step), std::max(x0, 0.));
            const double ny = std::min(std::max(0., y0 + step), std::max(y0, 0.));

            return nx * nx + ny * ny <= 1.;
        }

        // The lens characters a spot mesh's reach is measured at.
        const double kReachCharacters[] = { 1., 0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.1 };

        // The samples of a spot mesh cell: their places in it and the weights of its corners there.
        struct ReachSamples {
            static constexpr int kCount = kReachSamples * kReachSamples;
            double x[kCount], y[kCount], weight[kCount][4];

            ReachSamples()
            {
                for (int s = 0; s < kCount; ++s) {
                    const double al = (s % kReachSamples + 0.5) / kReachSamples, be = (s / kReachSamples + 0.5) / kReachSamples;
                    x[s] = al;
                    y[s] = be;
                    weight[s][0] = (1. - al) * (1. - be);
                    weight[s][1] = al * (1. - be);
                    weight[s][2] = (1. - al) * be;
                    weight[s][3] = al * be;
                }
            }
        };

        // meshEnergyReach() of an n x n mesh drawn through the outline rim.
        double
        energyReach(const std::vector<float>& mesh,
                    const RimOutline& rim,
                    int n,
                    double tail)
        {
            // Squared lengths are compared first; within this share of each other, the lengths decide.
            constexpr double kSquaredRounding = 1e-12;
            static const ReachSamples samples;
            struct Cell {
                double bound;
                double x0, y0;
                const float* corners[2];
                // Whether the whole cell lies in the stop.
                bool whole;
            };
            const double step = 2. / (n - 1);
            const StopCut cut(&rim);
            // The side of the outline a cell's samples are on at character ch, by a box a little wider
            // than theirs, but clear of the cell's edges and so of the axis.
            const auto sideOf = [&](double x0, double y0, double ch) {
                const double in = 0.25 / kReachSamples * step, out = step - in;

                return cut.sideOf(ch * (x0 + in), ch * (y0 + in), ch * (x0 + out), ch * (y0 + out));
            };
            // A landing's distance is the length of a bilinear blend of the cell's corners, so the
            // farthest corner bounds the cell: cells are visited farthest first, and only until no
            // nearer one can change the reach.
            std::vector<Cell> cells;
            cells.reserve((size_t)(n - 1) * (n - 1));
            size_t landings = 0;
            size_t lit = 0;
            for (int cj = 0; cj + 1 < n; ++cj) {
                for (int ci = 0; ci + 1 < n; ++ci) {
                    const double x0 = -1. + ci * step, y0 = -1. + cj * step;
                    if (!cellMeetsStop(x0, y0, step)) {
                        continue;
                    }
                    const float* const row = &mesh[2 * ((size_t)cj * n + ci)];
                    Cell cell { 0., x0, y0, { row, row + 2 * n }, false };
                    bool valid = true;
                    for (const float* v : { row, row + 2, row + 2 * n, row + 2 * n + 2 }) {
                        valid = valid && !std::isnan(v[0]) && !std::isnan(v[1]);
                        cell.bound = std::max(cell.bound, (double)v[0] * v[0] + (double)v[1] * v[1]);
                    }
                    if (!valid) {
                        continue;
                    }
                    cell.bound *= 1. + kSquaredRounding;
                    const double farX = std::max(std::fabs(x0), std::fabs(x0 + step)), farY = std::max(std::fabs(y0), std::fabs(y0 + step));
                    cell.whole = farX * farX + farY * farY <= 1.;
                    cells.push_back(cell);
                    if (cell.whole) {
                        landings += ReachSamples::kCount;
                    }
                    const StopCut::Side side = sideOf(x0, y0, 1.);
                    if (cell.whole && side != StopCut::Side::Unsettled) {
                        lit += side == StopCut::Side::Inside ? ReachSamples::kCount / 4 : 0;
                        continue;
                    }
                    for (int s = 0; s < ReachSamples::kCount; ++s) {
                        const double sx = x0 + samples.x[s] * step, sy = y0 + samples.y[s] * step;
                        if (!cell.whole) {
                            if (sx * sx + sy * sy > 1.) {
                                continue;
                            }
                            ++landings;
                        }
                        // The cut's light only sets how many landings the tail may leave out, a
                        // handful at most, so every other point a side counts it.
                        if (rim.cuts && (((s | (s / kReachSamples)) & 1) == 0)) {
                            lit += cut.inside(sx, sy);
                        }
                    }
                }
            }
            if (landings == 0) {
                return 0.;
            }
            // A cut that leaves no light is dropped, as the kernel then drops it.
            const bool cuts = rim.cuts && (lit > 0);
            const size_t kept = (size_t)std::floor(tail * (cuts ? 4 * lit : landings)) + 1;
            std::sort(cells.begin(), cells.end(), [](const Cell& p, const Cell& q) { return p.bound > q.bound; });
            // Gives land(s, squared) the lit samples of a cell at character ch that reach past the squared
            // distance *past, until it returns false.
            const auto visit = [&](const Cell& c, double ch, const double* past, const auto& land) {
                const StopCut::Side side = cuts ? sideOf(c.x0, c.y0, ch) : StopCut::Side::Inside;
                if (side == StopCut::Side::Outside) {
                    return true;
                }
                const float* const v0 = c.corners[0];
                const float* const v1 = c.corners[1];
                for (int s = 0; s < ReachSamples::kCount; ++s) {
                    const double* const w = samples.weight[s];
                    const double px = w[0] * v0[0] + w[1] * v0[2] + w[2] * v1[0] + w[3] * v1[2];
                    const double py = w[0] * v0[1] + w[1] * v0[3] + w[2] * v1[1] + w[3] * v1[3];
                    if (px * px + py * py < *past) {
                        continue;
                    }
                    const double sx = c.x0 + samples.x[s] * step, sy = c.y0 + samples.y[s] * step;
                    if ((!c.whole && sx * sx + sy * sy > 1.) || (side == StopCut::Side::Unsettled && !cut.inside(ch * sx, ch * sy))) {
                        continue;
                    }
                    if (!land(px, py)) {
                        return false;
                    }
                }

                return true;
            };
            double reach = 0.;
            std::vector<double> top;
            // Without a cut, a lower character only shrinks the reach.
            for (const double ch : kReachCharacters) {
                const double scale = ch / (1. - (1. - ch) / std::sqrt(2.));
                // Landings no farther than this leave the reach as the characters before have it.
                const double idle = reach / scale * (1. - kSquaredRounding);
                double past = idle * idle * (1. - kSquaredRounding);
                top.clear();
                for (const Cell& c : cells) {
                    if (c.bound < past) {
                        break;
                    }
                    visit(c, ch, &past, [&](double px, double py) {
                        const double r = std::hypot(px, py);
                        if (top.size() == kept) {
                            if (!(r > top.front())) {
                                return true;
                            }
                            std::pop_heap(top.begin(), top.end(), std::greater<double>());
                            top.back() = r;
                        } else {
                            top.push_back(r);
                        }
                        std::push_heap(top.begin(), top.end(), std::greater<double>());
                        if (top.size() == kept) {
                            past = top.front() * top.front() * (1. - kSquaredRounding);
                        }

                        return true;
                    });
                }
                if (top.empty()) {
                    continue;
                }
                if (top.size() < kept && reach > 0.) {
                    // Fewer landings than the tail leaves out: the nearest of all of them counts, which
                    // these hold only if none is idle.
                    const double all = 0.;
                    bool idled = false;
                    for (auto c = cells.rbegin(); c != cells.rend() && !idled; ++c) {
                        visit(*c, ch, &all, [&](double px, double py) {
                            idled = px * px + py * py < past;

                            return !idled;
                        });
                    }
                    if (idled) {
                        continue;
                    }
                }
                reach = std::max(reach, top.front() * ch / (1. - (1. - ch) / std::sqrt(2.)));
                if (!cuts) {
                    break;
                }
            }

            return reach;
        }

    } // namespace

    double
    meshEnergyReach(const TracedKernel& k,
                    int n,
                    double tail)
    {
        return energyReach(k.mesh, k.rim, n, tail);
    }

    AxialSpot::AxialSpot(const Optics::TraceSystem& system,
                         int wavelength,
                         double objectZ,
                         double pupilZ,
                         double halfWidth)
    {
        const int G = 24;
        rays.reserve(G * G);
        const bool parallel = std::isinf(objectZ) && (objectZ < 0.);
        // A spherical surface's sag within height h is at most h, so parallel rays start in front of
        // the first one wherever it curves.
        const double startZ = std::min(0., pupilZ) - 2. * halfWidth - 1.;
        for (int gy = 0; gy < G; ++gy) {
            for (int gx = 0; gx < G; ++gx) {
                const double fx = halfWidth * (2. * (gx + 0.5) / G - 1.), fy = halfWidth * (2. * (gy + 0.5) / G - 1.);
                const Optics::Ray ray = parallel ? Optics::Ray { Vec3 { fx, fy, startZ }, Vec3 { 0., 0., 1. } } : Optics::Ray { Vec3 { 0., 0., objectZ }, normalised(Vec3 { fx, fy, pupilZ - objectZ }) };
                const Optics::TraceResult r = system.traceSequential(ray, wavelength);
                if (!r.valid || r.ray.direction.z <= 1e-12 || r.vignettedBy || r.stopX * r.stopX + r.stopY * r.stopY > 1.) {
                    continue;
                }
                rays.push_back({ r.ray.position.x, r.ray.position.y, r.ray.position.z, r.ray.direction.x, r.ray.direction.y, r.ray.direction.z });
            }
        }
    }

    double
    AxialSpot::meanSquare(double sensorZ) const
    {
        double sum = 0.;
        for (const Ray& r : rays) {
            const double t = (sensorZ - r.z) / r.dz;
            const double x = r.x + t * r.dx, y = r.y + t * r.dy;
            sum += x * x + y * y;
        }

        return rays.size() > 4 ? sum / (double)rays.size() : std::numeric_limits<double>::infinity();
    }

    bool
    chiefRayFromAxis(const Optics::TraceSystem& system,
                     const LensGridJob& job,
                     LensGridJob::Task* task)
    {
        Channel channel;
        channel.system = std::shared_ptr<const Optics::TraceSystem>(std::shared_ptr<const Optics::TraceSystem>(), &system);
        channel.wavelength = task->wavelength;
        channel.sensorZ = job.sensorZ;
        channel.stopRadius = job.stopRadius;
        channel.cosine = task->cosine;
        channel.sine = task->sine;
        channel.terms = job.terms;
        channel.pupil = task->pupil;
        channel.field = task->heightMm / job.fieldRadiusMm;
        channel.index = task->channel;
        ChiefRay found;
        const double objectZ = job.entrancePupilZ - job.focusDistanceMm / (1. - task->u);
        task->chiefRays = 0;
        task->chiefFound = objectZ < 0. && followChiefRay(channel, objectZ, job.entrancePupilZ, job.frontSemiDiameter, task->heightMm, ChiefRay(), &found, &task->chiefRays);
        task->objectX = found.objectX;
        task->objectY = found.objectY;
        task->frontX = found.frontX;
        task->frontY = found.frontY;
        task->chiefX = found.imageX;
        task->chiefY = found.imageY;

        return task->chiefFound;
    }

    void
    LensGridPoint::unpack()
    {
        if (packed) {
            packed->unpack(packedAt, this);
            packed.reset();
        }
    }

    struct LensTableBuilder {
        // k from pr's rays, or, when measured is given, from what a tracer made of them.
        static void fitKernel(const PointRays& pr, double rThinMm, int rings, TracedKernel* k, const LensGridPoint* measured = nullptr);
    };

    namespace {

        // What fitKernel() needs of the rays of a grid.
        LensGridFit
        measureFit(const PointRays& pr,
                   int rings)
        {
            const std::vector<double>&sx = pr.sx, &sy = pr.sy, &hx = pr.hx, &hy = pr.hy;
            const std::vector<std::uint64_t>& blocked = pr.blk;
            const std::vector<unsigned char>& valid = pr.val;

            // 1. Affine map stop -> sensor by least squares over the rays that get through. A ray a rim
            // blocks is traced on regardless and lands anywhere, so it stays out of the fit.
            double S[3][3] = { { 0 } }, Bx[3] = { 0 }, By[3] = { 0 };
            LensGridFit fit;
            for (size_t i = 0; i < sx.size(); ++i) {
                if (!valid[i] || sx[i] * sx[i] + sy[i] * sy[i] > 1.) {
                    continue;
                }
                ++fit.inside;
                if (blocked[i]) {
                    continue;
                }
                const double f[3] = { sx[i], sy[i], 1. };
                for (int a = 0; a < 3; ++a) {
                    for (int b = 0; b < 3; ++b) {
                        S[a][b] += f[a] * f[b];
                    }
                    Bx[a] += f[a] * hx[i];
                    By[a] += f[a] * hy[i];
                }
                ++fit.lit;
            }
            if (fit.lit < kLeastFitRays) {
                return fit;
            }
            auto solve3 = [](const double M[3][3], const double v[3], double x[3]) {
                double a[3][4];
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        a[r][c] = M[r][c];
                    }
                    a[r][3] = v[r];
                }
                for (int c = 0; c < 3; ++c) {
                    int p = c;
                    for (int r = c + 1; r < 3; ++r) {
                        if (std::fabs(a[r][c]) > std::fabs(a[p][c])) {
                            p = r;
                        }
                    }
                    for (int q = 0; q < 4; ++q) {
                        std::swap(a[c][q], a[p][q]);
                    }
                    if (std::fabs(a[c][c]) < 1e-18) {
                        x[0] = x[1] = x[2] = 0.;
                        return;
                    }
                    for (int r = 0; r < 3; ++r) {
                        if (r != c) {
                            const double f = a[r][c] / a[c][c];
                            for (int q = 0; q < 4; ++q) {
                                a[r][q] -= f * a[c][q];
                            }
                        }
                    }
                }
                for (int r = 0; r < 3; ++r) {
                    x[r] = a[r][3] / a[r][r];
                }
            };
            double px[3], py[3];
            solve3(S, Bx, px);
            solve3(S, By, py);
            const double A[4] = { px[0], px[1], py[0], py[1] };
            const double det = A[0] * A[3] - A[1] * A[2];
            if (!(std::fabs(det) > 1e-18)) {
                return fit;
            }
            std::copy(A, A + 4, fit.map);
            fit.offset[0] = px[2];
            fit.offset[1] = py[2];
            const double inv[4] = { A[3] / det, -A[1] / det, -A[2] / det, A[0] / det };

            // 2. Radial profile: where the passing rays land in the affine frame, where q = 1 is the stop
            // rim under a perfect lens. Spherical aberration bunches them at the rim on one side of focus.
            std::vector<double> q;
            q.reserve(fit.lit);
            for (size_t i = 0; i < sx.size(); ++i) {
                if (!valid[i] || sx[i] * sx[i] + sy[i] * sy[i] > 1.) {
                    continue;
                }
                if (blocked[i]) {
                    continue;
                }
                const double ex = hx[i] - px[2], ey = hy[i] - py[2];
                const double ux = inv[0] * ex + inv[1] * ey, uy = inv[2] * ex + inv[3] * ey;
                q.push_back(std::sqrt(ux * ux + uy * uy));
            }
            if (!q.empty()) {
                std::vector<double> qs = q;
                const size_t i98 = std::min(qs.size() - 1, (size_t)(0.98 * (qs.size() - 1)));
                std::nth_element(qs.begin(), qs.begin() + i98, qs.end());
                fit.tail = std::clamp(qs[i98], 1., 1.6);
            }
            const int nb = rings;
            for (size_t i = 0, j = 0; i < sx.size(); ++i) {
                if (!valid[i]) {
                    continue;
                }
                const double rs = std::sqrt(sx[i] * sx[i] + sy[i] * sy[i]);
                if (rs > 1.) {
                    continue;
                }
                const int bs = std::min(nb - 1, (int)(rs / fit.tail * nb));
                fit.crossing[bs] += 1.;
                if (blocked[i]) {
                    continue;
                }
                fit.passing[bs] += 1.;
                fit.landing[std::min(nb - 1, (int)(q[j++] / fit.tail * nb))] += 1.;
            }

            return fit;
        }

    } // namespace

    void
    LensTableBuilder::fitKernel(const PointRays& pr,
                                double rThinMm,
                                int rings,
                                TracedKernel* k,
                                const LensGridPoint* measured)
    {
        const LensGridFit fit = measured ? measured->fit : measureFit(pr, rings);
        const double* const A = fit.map;
        const double bx = fit.offset[0], qm = fit.tail;
        const double det = A[0] * A[3] - A[1] * A[2];
        const int nb = rings;
        *k = TracedKernel();
        if (fit.lit < kLeastFitRays || !(std::fabs(rThinMm) > 1e-12) || !(std::fabs(det) > 1e-18)) {
            return;
        }
        k->energy = (double)fit.lit / fit.inside;
        // Density per annulus area, corrected for the part of each annulus the rims remove.
        // Regularised: the kernel changes from pixel to pixel, so a noisy or extreme profile shows as
        // uneven coverage where neighbouring pixels use different entries. Near a line focus the
        // affine map is nearly singular and q means little, so the profile is uniform there.
        double prof[TracedKernel::kMaxRings];
        const double nA2 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2] + A[3] * A[3];
        const bool degenerate = std::fabs(det) < 0.05 * nA2 || fit.lit < 200;
        for (int b = 0; b < nb; ++b) {
            const double area = ((b + 1.) * (b + 1.) - (double)b * b) / (nb * nb);
            const double kept = fit.crossing[b] > 0. ? fit.passing[b] / fit.crossing[b] : 1.;
            prof[b] = degenerate ? 1. : fit.landing[b] / area / std::max(0.15, kept);
        }
        double sm[TracedKernel::kMaxRings];
        for (int b = 0; b < nb; ++b) {
            const double l = prof[std::max(0, b - 1)], r = prof[std::min(nb - 1, b + 1)];
            sm[b] = 0.25 * l + 0.5 * prof[b] + 0.25 * r;
        }
        auto normalise = [&](double* d) {
            double tot = 0.;
            for (int b = 0; b < nb; ++b) {
                tot += d[b] * ((b + 1.) * (b + 1.) - (double)b * b) / (nb * nb);
            }
            for (int b = 0; b < nb; ++b) {
                d[b] = tot > 1e-12 ? d[b] / tot : 1.;
            }
        };
        normalise(sm);
        for (int b = 0; b < nb; ++b) {
            sm[b] = std::min(3., sm[b]);
        }
        normalise(sm);
        for (int b = 0; b < nb; ++b) {
            k->density[b] = sm[b];
            k->ringScale.push_back((b + 1.) / nb);
            k->ringWeight.push_back(sm[b] - (b + 1 < nb ? sm[b + 1] : 0.));
        }
        k->valid = true;

        // 3. What the other rims cut out of the stop.
        if (measured) {
            k->rim = measured->rim;
        } else {
            traceOutline(pr, &k->rim);
        }

        // Centre of the drawn outline: a centre that moves with depth and field leaves uneven
        // coverage wherever its rate of change steps, so callers keep each kernel centred on it.
        {
            double sw = 0., swx = 0., swy = 0.;
            const int g = 64;
            const StopCut cut(&k->rim);
            for (int gy = 0; gy < g; ++gy) {
                for (int gx = 0; gx < g; ++gx) {
                    const double x = 2. * (gx + 0.5) / g - 1., y = 2. * (gy + 0.5) / g - 1.;
                    if (x * x + y * y > 1. || !cut.inside(x, y)) {
                        continue;
                    }
                    const double rr = std::sqrt(x * x + y * y);
                    const double d = k->density[std::min(nb - 1, (int)(rr * nb))];
                    sw += d;
                    swx += d * x;
                    swy += d * y;
                }
            }
            k->centroidX = sw > 0. ? swx / sw : 0.;
            k->centroidY = !pr.symmetric && !pr.radial && sw > 0. ? swy / sw : 0.;
        }

        // 4. Relative to the thin-lens radius; the outline grows by qm so the profile fits inside.
        for (int i = 0; i < 4; ++i) {
            k->a[i] = A[i] * qm / rThinMm;
        }
        k->shiftX = bx / rThinMm;
        // Off a non-symmetric lens's axes the spot also leans sagittally, across its own field direction.
        k->shiftY = (pr.symmetric || pr.radial) ? 0. : fit.offset[1] / rThinMm;
    }

    LensGridJob::Surface
    LensGridJob::fromOptics(const Optics::Surface& s,
                            const Optics::SurfaceLayout& layout)
    {
        Surface js;
        if (s.isAspheric()) {
            js.kind = s.type == Optics::SurfaceType::ExtendedOddAsphere ? SurfaceKind::OddAsphere : SurfaceKind::EvenAsphere;
            js.coefficients = s.coefficients;
        } else if (s.type == Optics::SurfaceType::Biconic) {
            js.kind = SurfaceKind::Biconic;
        } else if (s.type == Optics::SurfaceType::Toroidal) {
            js.kind = SurfaceKind::Toroidal;
            js.coefficients = s.coefficients;
        } else if (s.curvature == 0.) {
            js.kind = SurfaceKind::Plane;
        } else if (s.type == Optics::SurfaceType::CylinderX) {
            js.kind = SurfaceKind::CylinderX;
        } else if (s.type == Optics::SurfaceType::CylinderY) {
            js.kind = SurfaceKind::CylinderY;
        } else {
            js.kind = SurfaceKind::Sphere;
        }
        js.stop = s.type == Optics::SurfaceType::Stop;
        js.vertexZ = layout.vertexZ;
        js.centreZ = layout.centreZ;
        js.curvature = s.curvature;
        js.conic = s.conic;
        js.semiDiameter = s.semiDiameter;
        js.curvatureX = s.curvatureX;
        js.conicX = s.conicX;
        js.rotationRadius = s.rotationRadius;

        return js;
    }

    LensTableParams
    focusedParams(const LensTableParams& p)
    {
        LensTableParams focused = p;
        if (!std::isfinite(p.filmbackOffsetMm)) {
            focused.filmbackOffsetMm = std::numeric_limits<double>::quiet_NaN();
        } else if (p.filmbackOffsetMm == 0.) {
            focused.filmbackOffsetMm = std::numeric_limits<double>::quiet_NaN();
            focused.focusDistanceMm = kFarthestFocusMm;
        }

        return focused;
    }

    namespace {

        using ObjectSampler = std::function<int(int, double, double, double, int, double, void*)>;

        // Rays from the object point at signed defocus u whose chief ray (through the stop centre)
        // images at (hx, hy) on the sensor, traced in the frame of that position's direction, for a
        // focus S with the entrance pupil at zEP.
        ObjectSampler
        objectSampler(const Channel (&ch)[3],
                      double zEP,
                      double S,
                      double focal,
                      double frontSemi,
                      bool aniso,
                      const Optics::PupilTerms& terms,
                      double fieldRadius)
        {
            const Channel chCopy[3] = { ch[0], ch[1], ch[2] };

            return [chCopy, zEP, S, focal, frontSemi, aniso, terms, fieldRadius](int c, double u, double hx, double hy, int grid, double reach, void* outv) -> int {
                PointRays& out = *static_cast<PointRays*>(outv);
                Channel oc = chCopy[c];
                const double hTarget = hy != 0. ? std::hypot(hx, hy) : hx;
                if (hy != 0.) {
                    oc.cosine = hx / hTarget;
                    oc.sine = hy / hTarget;
                }
                if (!out.plain && !terms.neutral()) {
                    oc.terms = terms;
                    oc.pupil = true;
                    oc.field = hTarget / fieldRadius;
                    oc.index = c;
                }
                // Off its axes an anamorphic lens bends the chief ray out of the plane through the axis,
                // and the bundle loses its mirror symmetry.
                const bool symmetric = (!aniso || hx == 0. || hy == 0.) && !oddPattern(terms);
                const double d = S / (1. - u);
                const double zObj = zEP - d;
                // An object point at or behind the front vertex, which a long lens's distant entrance
                // pupil puts the nearest u rows at, sends no ray into the lens.
                if (zObj >= 0.) {
                    return 3;
                }
                // Where the last chief ray solved crosses the plane z = zEP. Far off axis the paraxial
                // aim of a wide angle lens misses a surface, its pupil having moved with the field, while
                // the ray through the last solved one's crossing gets through from a nearby object point.
                double lastAimX = 0., lastX = 0.;
                bool lastAim = false;
                // The real chief ray's pupil crossing can run far from the paraxial pupil, and only a narrow
                // fan of slopes from a wide object point traces at all: no start reaches it from a solver
                // step's length away. Walking the object point out
                // from the last solved one in shorter steps, each solve starting from the one before, keeps
                // every start inside that fan. solveAt(t) solves the point a fraction t of the way. An object
                // point no ray leaves would otherwise halve the step to nothing, at every halving of the
                // caller's own step, so a walk that needs steps under kMinWalkStep has failed.
                constexpr double kMinWalkStep = 1. / 256.;
                const auto walkOut = [](const auto& solveAt) -> bool {
                    double t = 0., step = 0.5;
                    for (int k = 0; k < 32 && t < 1. && step >= kMinWalkStep; ++k) {
                        const double tn = std::min(1., t + step);
                        if (solveAt(tn)) {
                            t = tn;
                            step *= 2.;
                        } else {
                            step *= 0.5;
                        }
                    }

                    return t >= 1.;
                };
                // Solves the object height by secant, aiming each chief ray at the stop centre by secant
                // on its slope.
                auto chiefAt = [&](double X, double* hImg, Vec3* front) -> bool {
                    auto stopMm = [&](double slope, SensorHit* hit) {
                        if (!oc.trace(Vec3 { X, 0., zObj }, normalised(Vec3 { slope, 0., 1. }), hit)) {
                            return std::numeric_limits<double>::quiet_NaN();
                        }
                        return hit->stopX * oc.stopRadius;
                    };
                    double s0 = -X / (zEP - zObj);
                    SensorHit hit;
                    double f0 = stopMm(s0, &hit);
                    // Far off axis the paraxial aim can miss a surface of a strongly distorting lens: aim
                    // less steeply until a ray gets through.
                    for (int h = 0; h < 12 && !std::isfinite(f0); ++h) {
                        s0 *= 0.85;
                        f0 = stopMm(s0, &hit);
                    }
                    if (!std::isfinite(f0) && lastAim) {
                        s0 = (lastAimX - X) / (zEP - zObj);
                        f0 = stopMm(s0, &hit);
                    }
                    if (!std::isfinite(f0)) {
                        return false;
                    }
                    double s1 = s0 * 0.995 - 1e-6;
                    double f1 = stopMm(s1, &hit);
                    for (int h = 0; h < 20 && !std::isfinite(f1); ++h) {
                        s1 = 0.5 * (s0 + s1);
                        f1 = stopMm(s1, &hit);
                    }
                    for (int it = 0; it < 20 && std::isfinite(f1) && std::fabs(f1) > 1e-9; ++it) {
                        if (f1 == f0) {
                            break;
                        }
                        // A step that misses a surface is halved back towards the last good slope.
                        double s2 = s1 - f1 * (s1 - s0) / (f1 - f0);
                        double f2 = stopMm(s2, &hit);
                        for (int h = 0; h < 20 && !std::isfinite(f2); ++h) {
                            s2 = 0.5 * (s1 + s2);
                            f2 = stopMm(s2, &hit);
                        }
                        s0 = s1;
                        f0 = f1;
                        s1 = s2;
                        f1 = f2;
                    }
                    if (std::isfinite(f1)) {
                        f1 = stopMm(s1, &hit);
                    }
                    if (!std::isfinite(f1)) {
                        return false;
                    }
                    *hImg = hit.position.x;
                    const Vec3 dd = normalised(Vec3 { s1, 0., 1. });
                    const double tf = (0. - zObj) / dd.z;
                    *front = Vec3 { X + tf * dd.x, 0., 0. };
                    lastAimX = X + s1 * (zEP - zObj);
                    lastX = X;
                    lastAim = true;

                    return true;
                };
                auto chief = [&](double X, double* hImg, Vec3* front) -> bool {
                    if (chiefAt(X, hImg, front)) {
                        return true;
                    }
                    const double X0 = lastX;
                    const auto solveAt = [&](double t) { return chiefAt(t < 1. ? X0 + t * (X - X0) : X, hImg, front); };

                    return lastAim && walkOut(solveAt);
                };
                double X = 0., hc = 0., Y = 0., hcY = 0.;
                Vec3 front { 0., 0., 0. };
                if (!symmetric || aniso) {
                    const ChiefRay known = out.chief;
                    ChiefRay& chiefRay = out.chief;
                    chiefRay = ChiefRay();
                    if (!followChiefRay(oc, zObj, zEP, frontSemi, hTarget, known, &chiefRay, &out.chiefRays)) {
                        return 1;
                    }
                    X = chiefRay.objectX;
                    Y = chiefRay.objectY;
                    front = Vec3 { chiefRay.frontX, chiefRay.frontY, 0. };
                    hc = chiefRay.imageX;
                    hcY = chiefRay.imageY;
                    // The mirrored half of a symmetric bundle's grid is exact only about the axis itself.
                    if (symmetric) {
                        Y = 0.;
                        front.y = 0.;
                        hcY = 0.;
                    }
                } else if (hTarget > 0.) {
                    double X0 = hTarget * d / focal, X1 = X0 * 1.02;
                    double h0c, h1c;
                    Vec3 f0v, f1v;
                    bool ok0 = chief(X0, &h0c, &f0v);
                    // A strongly distorting lens's paraxial object height can be past where any ray from
                    // it is aimed through: start nearer the axis, where the secant walks out from.
                    for (int k = 0; k < 12 && !ok0; ++k) {
                        X0 *= 0.85;
                        ok0 = chief(X0, &h0c, &f0v);
                    }
                    X1 = X0 * 1.02;
                    if (!ok0 || !chief(X1, &h1c, &f1v)) {
                        return 1;
                    }
                    const double dir0 = (h1c - h0c) / (X1 - X0);
                    for (int it = 0; it < 20 && std::fabs(h1c - hTarget) > kImageHeightToleranceMm; ++it) {
                        if (h1c == h0c) {
                            break;
                        }
                        double X2 = X1 - (h1c - hTarget) * (X1 - X0) / (h1c - h0c);
                        double h2c;
                        Vec3 f2v;
                        bool ok = chief(X2, &h2c, &f2v);
                        for (int b = 0; b < 16 && !ok; ++b) {
                            X2 = 0.5 * (X1 + X2);
                            ok = chief(X2, &h2c, &f2v);
                        }
                        if (!ok) {
                            return 1;
                        }
                        X0 = X1;
                        h0c = h1c;
                        X1 = X2;
                        h1c = h2c;
                        f1v = f2v;
                    }
                    // Not reached, or reached past the lens's largest image height, where the image folds
                    // back: outside what the lens can image.
                    if (std::fabs(h1c - hTarget) > 1e-3 * std::max(1., hTarget) || (h1c - h0c) / (X1 - X0) * dir0 <= 0.) {
                        return 1;
                    }
                    X = X1;
                    hc = h1c;
                    front = f1v;
                } else {
                    Vec3 fv;
                    if (!chief(0., &hc, &fv)) {
                        return 1;
                    }
                }
                out.objX = X;
                out.objD = d;
                out.omega = 0.;
                out.origin = Vec3 { X, Y, zObj };
                out.chiefX = hc;
                out.chiefY = hcY;
                out.frontX = front.x;
                out.frontY = front.y;
                out.channel = oc;
                out.symmetric = symmetric;

                return grid > 0 ? traceWindow(out, frontSemi, grid, reach) : 0;
            };
        }

        // The air gap a front anamorphic group focuses by, -1 for a lens the sensor alone focuses,
        // the gap's travel from the lens's design state, which every focus shares, and its spacing for
        // infinity when that solves.
        struct FrontGroup {
            int gap = -1;
            double minSpacing = 0.;
            double maxSpacing = 0.;
            bool infinitySolved = false;
            double infinitySpacing = 0.;
            std::string infinityError;
        };

        // A build up to its sensor plane, which LensTable::focus() shares so that a lens diagram's
        // sensor is exactly the render's.
        struct FocusedBuild {
            LensTableParams p;
            bool aniso = false;
            std::vector<double> wavelengths;
            Optics::Prescription work;
            double squeeze = 1.;
            double widestF = 1.;
            double fNumber = 2.8;
            double stopR = 0.;
            double frontSemi = 0.;
            std::vector<Optics::SurfaceLayout> layout;
            double lastZ = 0.;
            std::shared_ptr<const Optics::TraceSystem> shared;
            double zEP = 0.;
            double S = 0.;
            double zBest = 0.;
            LensFocusClamp clamp;
            LensFocusReach reach;
            // By a Filmback Offset: infinity's best focus, and the offset below which the sensor is
            // inside the lens.
            double infinityZ = 0.;
            double insideBelowMm = std::numeric_limits<double>::quiet_NaN();
            // Entries a trace of the sensor's limit traced.
            int limitTraces = 0;
            // The air gap a front anamorphic group focuses by, or -1 for a lens the sensor alone
            // focuses, with its travel. By a Filmback Offset, the lens with that gap focused for
            // infinity, at its full aperture, and its last vertex, which the sensor stays the same
            // distance behind as the gap moves.
            FrontGroup front;
            int frontGap = -1;
            int stop = -1;
            Optics::Prescription infinityWork;
            double infinityLastZ = std::numeric_limits<double>::quiet_NaN();
            std::vector<double> greenIor;
            const Optics::GlassCatalogue* catalogue = nullptr;
        };

        // The lens at p's focal length, asphere setting and green wavelength, as a build focuses
        // it, with its paraxial facts and the green indices.
        bool
        paraxialWork(const Optics::Prescription& lens,
                     const Optics::GlassCatalogue& catalogue,
                     const LensTableParams& p,
                     Optics::Prescription* work,
                     Optics::ParaxialFacts* facts,
                     std::vector<double>* greenIor,
                     std::string* error)
        {
            Optics::Prescription design = lens;
            if (!p.useAspheric) {
                for (Optics::Surface& s : design.surfaces) {
                    if (s.isAspheric()) {
                        s.type = Optics::SurfaceType::Standard;
                        s.conic = 0.;
                        s.coefficients.clear();
                    }
                }
            }
            // Focal length, entrance pupil and focus come from the paraxial trace at the green
            // wavelength, so that focus and the traced green channel agree.
            greenIor->clear();
            {
                const Optics::TraceSystem media(design, catalogue, p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
                for (size_t i = 0; i < design.surfaces.size(); ++i) {
                    greenIor->push_back(media.ior((int)i, 0));
                }
            }
            Optics::ParaxialFacts unitFacts;
            if (!Optics::paraxialFacts(design, &unitFacts, error, *greenIor)) {
                return false;
            }
            if (!(unitFacts.effectiveFocalLength > 0.)) {
                *error = "the lens does not focus parallel light (diverging, or bad data)";

                return false;
            }
            *work = scaled(design, p.focalLengthMm / unitFacts.effectiveFocalLength);

            return Optics::paraxialFacts(*work, facts, error, *greenIor);
        }

        // How far behind its vertex a surface's rim reaches, by its base conic in either meridian:
        // 0 for a rim in front of the vertex.
        double
        rimSag(const Optics::Surface& s)
        {
            const double h = s.semiDiameter;
            const auto sag = [h](double c, double k) {
                const double q = 1. - (1. + k) * c * c * h * h;
                if (q > 0.) {
                    return c * h * h / (1. + std::sqrt(q));
                }

                return (c != 0.) ? 1. / c : 0.;
            };
            const double z = std::max(sag(s.curvature, s.conic), sag(s.curvatureX, s.conicX));

            return std::isfinite(z) ? std::max(0., z) : 0.;
        }

        bool
        reachOf(const Optics::Prescription& work,
                const Optics::ParaxialFacts& facts,
                double focalLengthMm,
                LensFocusReach* out,
                std::string* error)
        {
            const double f = focalLengthMm;
            LensFocusReach r;
            r.pupilToFrontFocusMm = facts.entrancePupilZ - facts.frontFocusZ;
            if (!std::isfinite(r.pupilToFrontFocusMm) || !std::isfinite(facts.backFocusZ)) {
                *error = "the lens does not focus parallel light (diverging, or bad data)";

                return false;
            }
            r.closestFocusMm = f + std::max(r.pupilToFrontFocusMm, f);
            r.largestOffsetMm = f * f / (r.closestFocusMm - r.pupilToFrontFocusMm);
            r.backFocusZ = facts.backFocusZ;
            r.clearZ = work.layout().back().vertexZ + rimSag(work.surfaces.back());
            r.smallestOffsetMm = r.clearZ - r.backFocusZ;
            *out = r;

            return true;
        }

        // The system a build traces work with. Its image plane is past any last-surface sag, so the
        // trace never ends behind its own last hit; hits are projected back to the sensor plane along
        // the exit ray.
        std::shared_ptr<const Optics::TraceSystem>
        traceSystem(const Optics::Prescription& work,
                    const Optics::GlassCatalogue& catalogue,
                    const LensTableParams& p,
                    const std::vector<double>& wavelengths)
        {
            double maxSemi = 0.;
            for (const Optics::Surface& s : work.surfaces) {
                maxSemi = std::max(maxSemi, s.semiDiameter);
            }
            auto system = std::make_shared<Optics::TraceSystem>(work, catalogue, p.glassVendor, p.abbeOffset, wavelengths);
            system->setImagePlaneZ(work.layout().back().vertexZ + maxSemi + 1.);

            return system;
        }

        template <typename T>
        void
        appendBytes(std::string* key,
                    const T& v)
        {
            key->append(reinterpret_cast<const char*>(&v), sizeof(v));
        }

        // work's front group, as the lens at a build's focal length and green indices gives it. The
        // gap search takes dozens of solves and the render's focus warning asks for it every frame,
        // so the last few lenses' answers are kept.
        FrontGroup
        frontGroupOf(const Optics::Prescription& work,
                     const std::vector<double>& ior)
        {
            std::string key;
            appendBytes(&key, work.surfaces.size());
            for (const Optics::Surface& s : work.surfaces) {
                appendBytes(&key, (int)s.type);
                appendBytes(&key, s.curvature);
                appendBytes(&key, s.spacing);
                appendBytes(&key, s.semiDiameter);
                appendBytes(&key, s.conic);
                appendBytes(&key, s.nd);
                appendBytes(&key, s.vd);
                appendBytes(&key, s.curvatureX);
                appendBytes(&key, s.conicX);
                appendBytes(&key, s.rotationRadius);
                appendBytes(&key, s.coefficients.size());
                for (const double c : s.coefficients) {
                    appendBytes(&key, c);
                }
            }
            appendBytes(&key, ior.size());
            for (const double n : ior) {
                appendBytes(&key, n);
            }

            static std::mutex mutex;
            static std::vector<std::pair<std::string, FrontGroup>> kept;
            {
                std::lock_guard<std::mutex> lock(mutex);
                for (auto it = kept.begin(); it != kept.end(); ++it) {
                    if (it->first == key) {
                        std::rotate(it, it + 1, kept.end());

                        return kept.back().second;
                    }
                }
            }

            FrontGroup g;
            g.gap = Optics::frontFocusGap(work, ior);
            Optics::ParaxialFacts y;
            if ((g.gap >= 0) && Optics::paraxialFacts(work, &y, &g.infinityError, ior)) {
                Optics::frontGroupTravel(work, g.gap, std::fabs(y.effectiveFocalLength), ior, &g.minSpacing, &g.maxSpacing);
                bool limited = false;
                g.infinitySolved = Optics::focusFrontGroup(work, std::numeric_limits<double>::infinity(), g.gap, ior, &g.infinitySpacing, &limited, &g.infinityError);
            }

            std::lock_guard<std::mutex> lock(mutex);
            for (const std::pair<std::string, FrontGroup>& entry : kept) {
                if (entry.first == key) {
                    return g;
                }
            }
            // The front is the least recently used: a hit moves its entry to the back.
            if (kept.size() >= 16) {
                kept.erase(kept.begin());
            }
            kept.emplace_back(key, g);

            return g;
        }

        // work with its front group's air gap focused at distanceMm, within the group's travel, and
        // its paraxial facts.
        bool
        moveFrontGroup(Optics::Prescription* work,
                       const FrontGroup& front,
                       double distanceMm,
                       const std::vector<double>& ior,
                       Optics::ParaxialFacts* facts,
                       bool* limited,
                       std::string* error)
        {
            double spacing = 0.;
            const auto at = [distanceMm](const Optics::Prescription&) { return distanceMm; };
            if (!Optics::focusFrontGroup(*work, at, front.gap, ior, front.minSpacing, front.maxSpacing, &spacing, limited, error)) {
                return false;
            }
            work->surfaces[front.gap].spacing = spacing;

            return Optics::paraxialFacts(*work, facts, error, ior);
        }

        // work focused for infinity by its front group, with its facts, and reach's sensor bounds
        // measured there: a Filmback Offset holds the sensor behind the back group, which the gap
        // carries with it. The closest focus stays the design's.
        bool
        infinityFocused(Optics::Prescription* work,
                        const FrontGroup& front,
                        const std::vector<double>& ior,
                        Optics::ParaxialFacts* facts,
                        LensFocusReach* reach,
                        std::string* error)
        {
            if (!front.infinitySolved) {
                *error = front.infinityError;

                return false;
            }
            work->surfaces[front.gap].spacing = front.infinitySpacing;
            if (!Optics::paraxialFacts(*work, facts, error, ior)) {
                return false;
            }
            reach->backFocusZ = facts->backFocusZ;
            reach->clearZ = work->layout().back().vertexZ + rimSag(work->surfaces.back());
            reach->smallestOffsetMm = reach->clearZ - reach->backFocusZ;

            return true;
        }

        // The distance from the entrance pupil of the object whose y-z image falls behindMm behind
        // work's last vertex, by Newton's equation: negative past infinity.
        double
        heldFocusDistance(const Optics::Prescription& work,
                          const Optics::ParaxialFacts& facts,
                          double behindMm)
        {
            const double f = facts.effectiveFocalLength;

            return (facts.entrancePupilZ - facts.frontFocusZ) + f * f / (work.layout().back().vertexZ + behindMm - facts.backFocusZ);
        }

        // A front group focused by a Filmback Offset. The sensor sits offsetMm past infinityWork's
        // paraxial focus for infinity and stays that far behind the last vertex as the gap moves;
        // the gap brings together the x-z and y-z images of the object whose y-z image is on the
        // sensor, *distanceMm from the entrance pupil. That object moves with the gap, so it is found
        // afresh for every spacing the one bracketed solve tries.
        bool
        frontGroupForOffset(const Optics::Prescription& infinityWork,
                            const FrontGroup& front,
                            const std::vector<double>& ior,
                            double offsetMm,
                            Optics::Prescription* work,
                            Optics::ParaxialFacts* facts,
                            double* distanceMm,
                            bool* limited,
                            std::string* error)
        {
            Optics::ParaxialFacts atInfinity;
            if (!Optics::paraxialFacts(infinityWork, &atInfinity, error, ior)) {
                return false;
            }
            const double behind = atInfinity.backFocusZ - infinityWork.layout().back().vertexZ + offsetMm;
            const auto held = [&ior, behind](const Optics::Prescription& trial) {
                Optics::ParaxialFacts trialFacts;
                std::string ignored;

                return Optics::paraxialFacts(trial, &trialFacts, &ignored, ior) ? heldFocusDistance(trial, trialFacts, behind) : std::numeric_limits<double>::quiet_NaN();
            };
            double spacing = 0.;
            if (!Optics::focusFrontGroup(infinityWork, held, front.gap, ior, front.minSpacing, front.maxSpacing, &spacing, limited, error)) {
                return false;
            }
            *work = infinityWork;
            work->surfaces[front.gap].spacing = spacing;
            if (!Optics::paraxialFacts(*work, facts, error, ior)) {
                return false;
            }
            *distanceMm = heldFocusDistance(*work, *facts, behind);

            return true;
        }

        // The focus p asks for, within the lens's reach: a focus distance nearer than the closest
        // focus moves out to it, and a Filmback Offset past the largest comes back to it, with
        // nearFocus set. The sensor's own limit is the build's to apply.
        void
        reachableFocus(const LensTableParams& p,
                       const LensFocusReach& reach,
                       double* distanceMm,
                       double* offsetMm,
                       LensFocusClamp* clamp)
        {
            *distanceMm = p.focusDistanceMm;
            *offsetMm = p.filmbackOffsetMm;
            if (!std::isnan(p.filmbackOffsetMm)) {
                if (*offsetMm > reach.largestOffsetMm) {
                    *offsetMm = reach.largestOffsetMm;
                    clamp->nearFocus = true;
                }
            } else if ((*distanceMm > 0.) && (*distanceMm < reach.closestFocusMm)) {
                *distanceMm = reach.closestFocusMm;
                clamp->nearFocus = true;
            }
        }

        // A table's defocus rows, taking every stride-th.
        std::vector<double>
        defocusAxis(bool virtualFocus,
                    int stride)
        {
            std::vector<double> u;
            if (virtualFocus) {
                u = { 1.03, 1.08, 1.15, 1.25, 1.35, 1.5, 1.7, 2., 2.5, 3., 4., kVirtualFocusReach };
            } else {
                u = { -4., -3., -2., -1.5, -1., -0.7, -0.5, -0.35, -0.25, -0.15, -0.08, 0.08, 0.15, 0.25, 0.35, 0.5, 0.65, 0.8, 0.9, 0.97 };
            }
            if (stride > 1) {
                std::vector<double> some;
                for (size_t i = 0; i < u.size(); i += stride) {
                    some.push_back(u[i]);
                }
                u.swap(some);
            }

            return u;
        }

        // The channels of f's trace with the sensor at sensorZ.
        void
        focusChannels(const FocusedBuild& f,
                      double sensorZ,
                      Channel ch[3])
        {
            for (int c = 0; c < 3; ++c) {
                ch[c].system = f.shared;
                ch[c].wavelength = f.p.colour ? c : 0;
                ch[c].stopRadius = f.stopR;
                ch[c].sensorZ = sensorZ;
                ch[c].doubleGrids = f.p.doubleGrids;
            }
        }

        // Where f, a build by a Filmback Offset, traces at offsetMm past infinity's best focus: its
        // lens, system and entrance pupil, the focus distance and the sensor plane. A lens the sensor
        // alone focuses keeps f's own system, with Newton's focus distance for the offset.
        struct OffsetFocus {
            Optics::Prescription work;
            std::shared_ptr<const Optics::TraceSystem> shared;
            double zEP = 0.;
            double S = 0.;
            double sensorZ = 0.;
            bool limited = false;
        };

        bool
        offsetFocus(const FocusedBuild& f,
                    double offsetMm,
                    OffsetFocus* out,
                    std::string* error)
        {
            if (f.frontGap < 0) {
                out->shared = f.shared;
                out->zEP = f.zEP;
                out->S = f.reach.focusDistanceForOffsetMm(offsetMm, f.p.focalLengthMm);
                out->sensorZ = f.infinityZ + offsetMm;
                out->limited = false;

                return true;
            }
            Optics::ParaxialFacts facts;
            if (!frontGroupForOffset(f.infinityWork, f.front, f.greenIor, offsetMm, &out->work, &facts, &out->S, &out->limited, error)) {
                return false;
            }
            out->work.surfaces[f.stop].semiDiameter = f.stopR;
            out->shared = traceSystem(out->work, *f.catalogue, f.p, f.wavelengths);
            out->zEP = facts.entrancePupilZ;
            out->sensorZ = out->work.layout().back().vertexZ + (f.infinityZ - f.infinityLastZ) + offsetMm;

            return true;
        }

        // An entry of a table the sensor's limit probes: the first or last defocus row, on the axis or
        // at the corner of the coverage, the entries a sensor moved towards the lens loses first.
        struct HoldProbe {
            int channel = 1;
            bool lastRow = false;
            bool edge = false;
        };

        // Whether every probe traces with the sensor offsetMm past infinity's best focus, as a
        // build's entry traces: a chief ray, a grid of rays reaching the stop, a kernel fitted to them
        // and, with spot meshes, a mesh that draws. The pupil terms are left out, since they only
        // reshape kernels. Stops at the first probe that fails unless passed is given, which gets
        // every probe's result. A negative offset whose Newton focus is not virtual fails: past
        // -f^2 / pupilToFrontFocusMm a retrofocus lens's focus turns real again, and a build there
        // would take the real focus's rows, which breaks the pass and fail order the limit bisects.
        bool
        probesTrace(const FocusedBuild& f,
                    double offsetMm,
                    const std::vector<HoldProbe>& probes,
                    std::vector<uint8_t>* passed,
                    int* traces)
        {
            const LensTableParams& p = f.p;
            if (passed) {
                passed->assign(probes.size(), 0);
            }
            OffsetFocus at;
            std::string ignored;
            if (!offsetFocus(f, offsetMm, &at, &ignored)) {
                return false;
            }
            const double S = at.S;
            const double rInfMm = 0.5 * p.focalLengthMm * p.focalLengthMm / (std::max(0.1, p.fNumber) * (S - p.focalLengthMm));
            if (!std::isfinite(S) || (S == 0.) || ((offsetMm < 0.) && (S > 0.)) || !std::isfinite(rInfMm) || (rInfMm == 0.)) {
                return false;
            }
            Channel ch[3];
            focusChannels(f, at.sensorZ, ch);
            for (Channel& c : ch) {
                c.system = at.shared;
            }
            const ObjectSampler sampler = objectSampler(ch, at.zEP, S, p.focalLengthMm, f.frontSemi, f.aniso, Optics::PupilTerms(), std::max(1e-9, p.fieldRadiusMm));
            const std::vector<double> u = defocusAxis(S < 0., p.defocusStride);
            const bool fieldGrid = f.aniso || p.fieldGrid;
            const double coverage = (std::isfinite(p.fieldCoverage) && (p.fieldCoverage > 1.)) ? std::min(p.fieldCoverage, 2.) : 1.;
            const double edge = coverage * p.fieldRadiusMm;
            const int meshN = (p.quality == LensTableQuality::High) ? TracedKernel::kMeshHigh : TracedKernel::kMeshDraft;
            bool all = true;
            for (size_t i = 0; i < probes.size() && (all || passed); ++i) {
                const HoldProbe& probe = probes[i];
                const double row = probe.lastRow ? u.back() : u.front();
                const double h = probe.edge ? edge : 0.;
                PointRays pr;
                pr.radial = !fieldGrid;
                pr.plain = true;
                ++*traces;
                bool ok = sampler(probe.channel, row, h, fieldGrid ? h : 0., kCoarseGrid, kBakeReach, &pr) == 0;
                TracedKernel k;
                if (ok) {
                    LensTableBuilder::fitKernel(pr, rInfMm * row, TracedKernel::kRings, &k);
                    ok = k.valid;
                }
                if (ok && p.spotMeshes) {
                    std::vector<float> mesh;
                    traceMesh(pr, k.rim, meshN, p.meshPasses, &mesh, nullptr, nullptr);
                    bool draws = false;
                    (void)meshAgreement(k, rInfMm * row, mesh, meshN, &draws);
                    ok = draws;
                }
                if (passed) {
                    (*passed)[i] = ok;
                }
                all = all && ok;
            }

            return all;
        }

        // Bisection steps of the sensor's limit: it is at most a 2^-kHoldSteps part of the inside
        // bound past the nearest offset that traces.
        constexpr int kHoldSteps = 12;

        // The nearest offset to infinity's focus the limit can be: the inside bound's 2^-kHoldSteps
        // part. No offset at or above it is held.
        double
        limitCeiling(const FocusedBuild& f)
        {
            return std::ldexp(f.insideBelowMm, -kHoldSteps);
        }

        // The limit's probes that trace at limitCeiling(): those that fail even there fail for the
        // lens's own coverage, which no sensor position brings back.
        std::vector<HoldProbe>
        heldProbes(const FocusedBuild& f,
                   int* traces)
        {
            std::vector<HoldProbe> probes;
            const int firstChannel = f.p.colour ? 0 : 1, lastChannel = f.p.colour ? 2 : 1;
            for (int c = firstChannel; c <= lastChannel; ++c) {
                for (bool lastRow : { false, true }) {
                    for (bool edge : { false, true }) {
                        HoldProbe probe;
                        probe.channel = c;
                        probe.lastRow = lastRow;
                        probe.edge = edge;
                        probes.push_back(probe);
                    }
                }
            }
            std::vector<uint8_t> passed;
            probesTrace(f, limitCeiling(f), probes, &passed, traces);
            std::vector<HoldProbe> kept;
            for (size_t i = 0; i < probes.size(); ++i) {
                if (passed[i]) {
                    kept.push_back(probes[i]);
                }
            }

            return kept;
        }

        // The sensor's limit for f: the offset nearest f's inside bound, towards infinity, at which
        // the limit's probes trace. The paraxial bound just clear of the last surface can still leave
        // the nearest rows' object points behind the front vertex and the field corners' rays outside
        // the last rim, so the limit is traced. The bound itself when it traces, or when no probe
        // traces at all; NaN when cancelled() stops it.
        double
        tracedLimit(const FocusedBuild& f,
                    const std::function<bool()>& cancelled,
                    int* traces)
        {
            const auto stopped = [&cancelled]() { return cancelled && cancelled(); };
            const std::vector<HoldProbe> probes = heldProbes(f, traces);
            if (stopped()) {
                return std::numeric_limits<double>::quiet_NaN();
            }
            if (probes.empty() || probesTrace(f, f.insideBelowMm, probes, nullptr, traces)) {
                return f.insideBelowMm;
            }
            double lo = f.insideBelowMm, hi = limitCeiling(f);
            for (int it = 0; it < kHoldSteps; ++it) {
                if (stopped()) {
                    return std::numeric_limits<double>::quiet_NaN();
                }
                const double mid = 0.5 * (lo + hi);
                if (probesTrace(f, mid, probes, nullptr, traces)) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }

            return hi;
        }

        bool
        focusBuild(const Optics::Prescription& lens,
                   const Optics::GlassCatalogue& catalogue,
                   const LensTableParams& params,
                   FocusedBuild* out,
                   std::string* error,
                   const std::function<bool()>& cancelled = {})
        {
            LensTableParams p = focusedParams(params);
            if (p.terms.chromatic()) {
                p.colour = true;
            }
            auto fail = [&](const std::string& m) {
                if (error) {
                    *error = m;
                }
                return false;
            };
            if (lens.surfaces.size() < 2) {
                return fail("the lens has no surfaces");
            }
            const bool aniso = LensTable::anamorphic(lens);
            const int stop = lens.stopIndex();
            if (stop < 0) {
                return fail("the lens has no aperture stop");
            }
            if (!(p.focalLengthMm > 0.)) {
                return fail("the focal length must be positive");
            }

            std::vector<double> wavelengths;
            if (p.colour) {
                wavelengths = { p.wavelengthNm[0], p.wavelengthNm[1], p.wavelengthNm[2] };
            } else {
                wavelengths = { p.wavelengthNm[1] };
            }

            std::string why;
            Optics::Prescription work;
            Optics::ParaxialFacts facts;
            std::vector<double> greenIor;
            if (!paraxialWork(lens, catalogue, p, &work, &facts, &greenIor, &why)) {
                return fail(why);
            }
            LensFocusReach reach;
            if (!reachOf(work, facts, p.focalLengthMm, &reach, &why)) {
                return fail(why);
            }
            const double maxStop = work.surfaces[stop].semiDiameter;
            if (!(maxStop > 0.) || !(facts.entrancePupilSemiDiameter > 0.)) {
                return fail("the aperture stop has no semi-diameter");
            }

            double squeeze = 1.;
            if (aniso) {
                if (!Optics::squeeze(work, &squeeze, &why, greenIor)) {
                    return fail(why);
                }
                if (!(squeeze > 0.)) {
                    return fail("the lens does not focus parallel light in x (diverging, or bad data)");
                }
            }

            // Iris: entrance pupil radius f / 2N, mapped to the stop by the paraxial pupil ratio.
            const double ratio = maxStop / facts.entrancePupilSemiDiameter;
            double stopR = p.focalLengthMm / (2. * std::max(0.1, p.fNumber)) * ratio;
            const double widestF = p.focalLengthMm / (2. * maxStop / ratio);
            stopR = std::min(stopR, maxStop);
            const double fNumber = p.focalLengthMm / (2. * stopR / ratio);
            const double frontSemi = work.surfaces[0].semiDiameter;

            // Focus: the sensor where an axial point at the focus distance images in green, or, by a
            // filmback offset, that far past where infinity does. The offset's focus distance is the
            // object its paraxial image plane is conjugate to, by Newton's equation: past infinity
            // (negative) for a negative offset. Out of the lens's reach the focus moves to the
            // nearest it reaches, the kernels' shape untouched.
            const bool byOffset = !std::isnan(p.filmbackOffsetMm);
            LensFocusClamp clamp;
            double offset = 0., S = 0.;
            reachableFocus(p, reach, &S, &offset, &clamp);
            if (!byOffset && (!std::isfinite(S) || (S == 0.))) {
                return fail("cannot focus at that distance");
            }

            // A front anamorphic group focuses by its air gap, so that its x-z and y-z images meet at
            // every distance, and the sensor then focuses the back group as for any lens. The gap's
            // travel is a mechanical bound, so it is solved at the full aperture. By a Filmback
            // Offset the lens starts from its focus for infinity, which the offset is measured from.
            const FrontGroup front = aniso ? frontGroupOf(work, greenIor) : FrontGroup();
            const int frontGap = front.gap;
            Optics::Prescription infinityWork;
            if (frontGap >= 0) {
                Optics::Prescription atInfinity = work;
                Optics::ParaxialFacts infinityFacts;
                // A focus distance never reads the infinity focus, only the reach measured there, so
                // its failure fails only a Filmback Offset's build.
                const bool infinity = infinityFocused(&atInfinity, front, greenIor, &infinityFacts, &reach, &why);
                if (byOffset) {
                    if (!infinity) {
                        return fail(why);
                    }
                    work = atInfinity;
                    facts = infinityFacts;
                } else {
                    bool limited = false;
                    if (!moveFrontGroup(&work, front, S, greenIor, &facts, &limited, &why)) {
                        return fail(why);
                    }
                    clamp.frontGroupLimit = limited;
                }
                if (infinity) {
                    infinityWork = atInfinity;
                }
            }
            work.surfaces[stop].semiDiameter = stopR;

            const std::vector<Optics::SurfaceLayout> layout = work.layout();
            const double lastZ = layout.back().vertexZ;
            const std::shared_ptr<const Optics::TraceSystem> shared = traceSystem(work, catalogue, p, wavelengths);

            const double zEP = facts.entrancePupilZ;

            out->p = p;
            out->aniso = aniso;
            out->wavelengths = wavelengths;
            out->work = work;
            out->squeeze = squeeze;
            out->widestF = widestF;
            out->fNumber = fNumber;
            out->stopR = stopR;
            out->frontSemi = frontSemi;
            out->layout = layout;
            out->lastZ = lastZ;
            out->shared = shared;
            out->zEP = zEP;
            out->reach = reach;
            out->front = front;
            out->frontGap = frontGap;
            out->stop = stop;
            out->infinityWork = infinityWork;
            if (!infinityWork.surfaces.empty()) {
                out->infinityLastZ = infinityWork.layout().back().vertexZ;
            }
            out->greenIor = greenIor;
            out->catalogue = &catalogue;

            double zBest = 0.;
            {
                double zc = 0.;
                if (byOffset) {
                    zc = facts.backFocusZ;
                } else {
                    if (!Optics::focusTo(work, S, &zc, &why, greenIor)) {
                        return fail("cannot focus at that distance: " + why);
                    }
                    if (!std::isfinite(zc) || zc <= lastZ) {
                        return fail("cannot focus at that distance");
                    }
                }
                // Best focus, not paraxial: a camera focuses on the sharpest image, which with spherical
                // aberration sits in front of the paraxial focus. Golden section on the RMS spot of the
                // axial point over the open stop, around the paraxial position.
                const double objectZ = byOffset ? -std::numeric_limits<double>::infinity() : zEP - S;
                const AxialSpot spot(*shared, p.colour ? 1 : 0, objectZ, zEP, 1.25 * p.focalLengthMm / (2. * fNumber));
                double lo = zc - 0.03 * (zc - lastZ + p.focalLengthMm * 0.2), hi = zc + 0.01 * p.focalLengthMm;
                const double gr = 0.6180339887;
                double x1 = hi - gr * (hi - lo), x2 = lo + gr * (hi - lo);
                double f1 = spot.meanSquare(x1), f2 = spot.meanSquare(x2);
                for (int it = 0; it < 40; ++it) {
                    if (f1 < f2) {
                        hi = x2;
                        x2 = x1;
                        f2 = f1;
                        x1 = hi - gr * (hi - lo);
                        f1 = spot.meanSquare(x1);
                    } else {
                        lo = x1;
                        x1 = x2;
                        f1 = f2;
                        x2 = lo + gr * (hi - lo);
                        f2 = spot.meanSquare(x2);
                    }
                }
                zBest = std::isfinite(f1) ? 0.5 * (lo + hi) : zc;
                if (byOffset) {
                    const double infinityZ = zBest;
                    out->infinityZ = infinityZ;
                    // The best focus for infinity sits a little in front of the paraxial one that
                    // the smallest offset is measured from.
                    out->insideBelowMm = std::max(reach.smallestOffsetMm, reach.clearZ - infinityZ);
                    double limit = out->insideBelowMm;
                    if ((out->insideBelowMm < 0.) && (offset < limitCeiling(*out))) {
                        if (std::isnan(p.sensorLimitMm)) {
                            limit = tracedLimit(*out, cancelled, &out->limitTraces);
                            if (std::isnan(limit)) {
                                return fail("cancelled");
                            }
                        } else {
                            limit = std::max(limit, p.sensorLimitMm);
                        }
                    }
                    if (offset < limit) {
                        offset = limit;
                        clamp.sensorInside = true;
                    }
                    OffsetFocus at;
                    if (!offsetFocus(*out, offset, &at, &why)) {
                        return fail(why);
                    }
                    zBest = at.sensorZ;
                    S = at.S;
                    if (!std::isfinite(S) || (S == 0.)) {
                        return fail("cannot focus at that distance");
                    }
                    if (frontGap >= 0) {
                        clamp.frontGroupLimit = at.limited;
                        out->work = at.work;
                        out->layout = at.work.layout();
                        out->lastZ = out->layout.back().vertexZ;
                        out->shared = at.shared;
                        out->zEP = at.zEP;
                    }
                }
            }
            clamp.focusDistanceMm = S;
            if (byOffset) {
                clamp.filmbackOffsetMm = offset;
            }

            out->S = S;
            out->zBest = zBest;
            out->clamp = clamp;

            return true;
        }

    } // namespace

    bool
    LensTable::focus(const Optics::Prescription& lens,
                     const Optics::GlassCatalogue& catalogue,
                     const LensTableParams& params,
                     LensFocus* out,
                     std::string* error)
    {
        FocusedBuild f;
        if (!focusBuild(lens, catalogue, params, &f, error)) {
            return false;
        }
        out->lens = f.work;
        out->sensorZ = f.zBest;
        out->clamp = f.clamp;

        return true;
    }

    bool
    LensTable::sensorLimit(const Optics::Prescription& lens,
                           const Optics::GlassCatalogue& catalogue,
                           const LensTableParams& p,
                           LensSensorLimit* out,
                           std::string* error,
                           const std::function<bool()>& cancelled)
    {
        LensTableParams inside = p;
        inside.filmbackOffsetMm = -std::numeric_limits<double>::max();
        inside.sensorLimitMm = std::numeric_limits<double>::quiet_NaN();
        FocusedBuild f;
        if (!focusBuild(lens, catalogue, inside, &f, error, cancelled)) {
            return false;
        }
        out->insideBelowMm = f.insideBelowMm;
        out->limitMm = f.clamp.filmbackOffsetMm;
        out->traces = f.limitTraces;

        return true;
    }

    bool
    LensTable::holdProbesTraceForTests(const Optics::Prescription& lens,
                                       const Optics::GlassCatalogue& catalogue,
                                       const LensTableParams& p,
                                       std::string* error)
    {
        LensTableParams unheld = p;
        unheld.sensorLimitMm = -std::numeric_limits<double>::infinity();
        FocusedBuild f;
        if (!focusBuild(lens, catalogue, unheld, &f, error)) {
            return false;
        }
        if (std::isnan(f.p.filmbackOffsetMm) || !(p.filmbackOffsetMm < 0.)) {
            if (error) {
                *error = "the sensor's limit probes a negative Filmback Offset";
            }

            return false;
        }
        int traces = 0;
        const std::vector<HoldProbe> probes = heldProbes(f, &traces);

        return !probes.empty() && probesTrace(f, p.filmbackOffsetMm, probes, nullptr, &traces);
    }

    double
    LensFocusReach::focusDistanceForOffsetMm(double offsetMm,
                                             double focalLengthMm) const
    {
        if (offsetMm == 0.) {
            return std::numeric_limits<double>::infinity();
        }

        return pupilToFrontFocusMm + focalLengthMm * focalLengthMm / offsetMm;
    }

    bool
    LensTable::focusReach(const Optics::Prescription& lens,
                          const Optics::GlassCatalogue& catalogue,
                          const LensTableParams& p,
                          LensFocusReach* out,
                          std::string* error)
    {
        std::string why;
        if (lens.stopIndex() < 0) {
            why = "the lens has no aperture stop";
        } else if (!(p.focalLengthMm > 0.)) {
            why = "the focal length must be positive";
        } else {
            Optics::Prescription work;
            Optics::ParaxialFacts facts;
            std::vector<double> greenIor;
            if (paraxialWork(lens, catalogue, p, &work, &facts, &greenIor, &why) && reachOf(work, facts, p.focalLengthMm, out, &why)) {
                const FrontGroup front = anamorphic(lens) ? frontGroupOf(work, greenIor) : FrontGroup();
                if (front.gap < 0) {
                    return true;
                }
                // As in a build: a focus distance only reads the infinity focus's sensor bounds, so
                // without it the design's stand, and only a Filmback Offset fails.
                LensFocusReach atInfinity = *out;
                if (infinityFocused(&work, front, greenIor, &facts, &atInfinity, &why)) {
                    *out = atInfinity;

                    return true;
                }
                if (std::isnan(focusedParams(p).filmbackOffsetMm)) {
                    return true;
                }
            }
        }
        if (error) {
            *error = why;
        }

        return false;
    }

    bool
    LensTable::frontGroupLimited(const Optics::Prescription& lens,
                                 const Optics::GlassCatalogue& catalogue,
                                 const LensTableParams& params,
                                 bool* limited,
                                 std::string* error)
    {
        *limited = false;
        const LensTableParams p = focusedParams(params);
        std::string why;
        Optics::Prescription work;
        Optics::ParaxialFacts facts;
        std::vector<double> greenIor;
        LensFocusReach reach;
        if ((lens.stopIndex() < 0) || !(p.focalLengthMm > 0.)) {
            why = "the lens has no focus";
        } else if (paraxialWork(lens, catalogue, p, &work, &facts, &greenIor, &why) && reachOf(work, facts, p.focalLengthMm, &reach, &why)) {
            const FrontGroup front = anamorphic(lens) ? frontGroupOf(work, greenIor) : FrontGroup();
            if (front.gap < 0) {
                return true;
            }
            LensFocusClamp clamp;
            double S = 0., offset = 0.;
            reachableFocus(p, reach, &S, &offset, &clamp);
            if (std::isnan(p.filmbackOffsetMm)) {
                if (moveFrontGroup(&work, front, S, greenIor, &facts, limited, &why)) {
                    return true;
                }
            } else if (infinityFocused(&work, front, greenIor, &facts, &reach, &why)) {
                Optics::Prescription moved;
                if (frontGroupForOffset(work, front, greenIor, offset, &moved, &facts, &S, limited, &why)) {
                    return true;
                }
            }
        }
        if (error) {
            *error = why;
        }

        return false;
    }

    std::shared_ptr<LensTable>
    LensTable::buildTable(const Optics::Prescription& lens,
                          const Optics::GlassCatalogue& catalogue,
                          const LensTableParams& params,
                          std::string* error,
                          const std::function<bool()>& cancelled,
                          const LensGridTracer& gridTracer)
    {
        auto fail = [&](const std::string& m) {
            if (error) {
                *error = m;
            }
            return std::shared_ptr<LensTable>();
        };
        LensStageLog* const stages = LensStageLog::current();
        LensStageLog::Timer focusTimer(stages, LensStageLog::Focus);
        FocusedBuild focused;
        if (!focusBuild(lens, catalogue, params, &focused, error, cancelled)) {
            return std::shared_ptr<LensTable>();
        }
        focusTimer.stop();
        const LensTableParams& p = focused.p;
        const bool aniso = focused.aniso;
        const std::vector<double>& wavelengths = focused.wavelengths;
        const Optics::Prescription& work = focused.work;
        const double stopR = focused.stopR;
        const double frontSemi = focused.frontSemi;
        const std::vector<Optics::SurfaceLayout>& layout = focused.layout;
        const std::shared_ptr<const Optics::TraceSystem>& shared = focused.shared;
        const double zEP = focused.zEP;
        const double S = focused.S;

        std::shared_ptr<LensTable> tab(new LensTable());
        static std::atomic<uint64_t> serials { 0 };
        tab->_serial = ++serials;
        tab->_p = p;
        tab->_chromatic = p.colour;
        if (p.terms.zonalRipple != 0.) {
            // About 4 annuli to the period of the ripple's fastest cycle, at the iris edge.
            const double n = std::isfinite(p.terms.rippleRings) ? std::fabs(p.terms.rippleRings) : 0.;
            tab->_rings = std::clamp((int)std::ceil(8. * n), (int)TracedKernel::kRings, (int)TracedKernel::kMaxRings);
        }
        tab->_fieldGrid = aniso || p.fieldGrid;
        // A lookup blends more entries of a field grid than of a radius, so each may leave less light out.
        const double tailShare = tab->_fieldGrid ? 0.125 : 0.25;
        if (aniso) {
            tab->_squeeze = focused.squeeze;
        }
        tab->_widestF = focused.widestF;
        tab->_fNumber = focused.fNumber;

        Channel ch[3];
        focusChannels(focused, focused.zBest, ch);
        Channel& g = ch[1];
        tab->_bfd = focused.zBest - focused.lastZ;
        tab->_sensorZ = focused.zBest;
        tab->_focusClamp = focused.clamp;

        // u = r / rInf, the depth S / (1 - u): far side (0, 1), near side (-inf, 0). A virtual focus
        // (S < 0) has a negative rInf and every depth on its near side, from infinity at u = 1 to the
        // camera as u grows.
        const bool virtualFocus = S < 0.;
        tab->_u = defocusAxis(virtualFocus, p.defocusStride);
        if (p.quality == LensTableQuality::High) {
            tab->_rho = { 0., 0.15, 0.3, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65, 0.7, 0.75, 0.8, 0.85, 0.9, 0.95, 1. };
            tab->_meshN = TracedKernel::kMeshHigh;
        } else {
            tab->_rho = { 0., 0.15, 0.3, 0.45, 0.6, 0.7, 0.8, 0.9, 1. };
            tab->_meshN = TracedKernel::kMeshDraft;
        }
        if (std::isfinite(p.fieldCoverage) && (p.fieldCoverage > 1.)) {
            const double coverage = std::min(p.fieldCoverage, 2.);
            const double step = (p.quality == LensTableQuality::High) ? 0.1 : 0.2;
            for (int i = 1; 1. + i * step < coverage - 1e-9; ++i) {
                tab->_rho.push_back(1. + i * step);
            }
            tab->_rho.push_back(coverage);
        }
        if (tab->_fieldGrid) {
            tab->_field.clear();
            for (int i = 0; i <= 8; ++i) {
                tab->_field.push_back(i / 8.);
            }
            if (std::isfinite(p.fieldCoverage) && (p.fieldCoverage > 1.)) {
                const double coverage = std::min(p.fieldCoverage, 2.);
                const double step = (p.quality == LensTableQuality::High) ? 0.125 : 0.25;
                for (int i = 1; 1. + i * step < coverage - 1e-9; ++i) {
                    tab->_field.push_back(1. + i * step);
                }
                tab->_field.push_back(coverage);
            }
            tab->_rho = tab->_field;
        }
        const double rInfMm = 0.5 * p.focalLengthMm * p.focalLengthMm / (std::max(0.1, p.fNumber) * (S - p.focalLengthMm));
        if (!std::isfinite(rInfMm) || (rInfMm == 0.)) {
            return fail("cannot focus at that distance");
        }
        tab->_rInfMm = rInfMm;
        const double rInfAbs = std::fabs(rInfMm);
        const size_t nU = tab->_u.size(), nF = tab->_field.size();
        // Entries a u row: the radii, or the field grid's positions row by row.
        const size_t nR = tab->_fieldGrid ? nF * nF : tab->_rho.size();
        tab->_perU = nR;
        tab->_k->resize(3 * nU * nR);
        tab->_entryFailed.assign(3 * nU * nR, 0);
        tab->_entryDark.assign(3 * nU * nR, 0);

        const double focal = p.focalLengthMm;
        const Optics::PupilTerms terms = p.terms;
        const double fieldRadius = std::max(1e-9, p.fieldRadiusMm);
        tab->_sampler = objectSampler(ch, zEP, S, focal, frontSemi, aniso, terms, fieldRadius);

        // Colour off traces green only and copies it to red and blue below.
        const int firstChannel = p.colour ? 0 : 1, lastChannel = p.colour ? 2 : 1;
        const int nChannels = lastChannel - firstChannel + 1;
        const int grid = kCoarseGrid;
        const int meshN = tab->_meshN;
        std::atomic<int> failChief(0), failSample(0), failFit(0), retried(0), missed(0);
        std::atomic<bool> stopped(false);
        const auto stopping = [&]() {
            if (!stopped.load(std::memory_order_relaxed) && cancelled && cancelled()) {
                stopped = true;
            }

            return stopped.load(std::memory_order_relaxed);
        };
        // Filled when gridTracer traced the tasks, one an entry in the pool's order.
        std::vector<LensGridPoint> gridPoints;
        LensGridJob job;
        // Per task of job, the failure of its chief ray search, or 0.
        std::vector<uint8_t> searchFailed;
        // Per task of job, whether the build made its entry although the tracer was given it.
        std::vector<uint8_t> remade;
        // The entry's object point and chief ray, which the build solved ahead of the pool.
        const auto fromTask = [&](const LensGridJob::Task& t, int c, PointRays* out) {
            const double d = S / (1. - t.u);
            out->objX = t.objectX;
            out->objD = d;
            out->origin = Vec3 { t.objectX, t.objectY, zEP - d };
            out->chiefX = t.chiefX;
            out->chiefY = t.chiefY;
            out->frontX = t.frontX;
            out->frontY = t.frontY;
            out->base = t.base;
            out->channel = ch[c];
            out->channel.cosine = t.cosine;
            out->channel.sine = t.sine;
            if (t.pupil) {
                out->channel.terms = terms;
                out->channel.pupil = true;
                out->channel.field = t.heightMm / fieldRadius;
                out->channel.index = c;
            }
            out->symmetric = t.symmetric;
        };
        const auto keepMesh = [](std::vector<float>* mesh, std::vector<float>* footprint, std::vector<float>* slope, TracedKernel* k) {
            k->mesh.swap(*mesh);
            k->footprint.swap(*footprint);
            k->slope.swap(*slope);
        };
        auto entry = [&](int c, int iu, int ir, int task) {
            const double u = tab->_u[iu];
            PointRays pr;
            pr.radial = !tab->_fieldGrid;
            int r = 0;
            LensGridPoint* pt = nullptr;
            const LensGridPoint* measured = nullptr;
            if (!gridPoints.empty()) {
                const LensStageLog::Timer unpackTimer(stages, LensStageLog::UnpackThreads);
                gridPoints[task].unpack();
            }
            if (job.tasks.empty()) {
                if (tab->_fieldGrid) {
                    r = tab->_sampler(c, u, tab->_field[ir % nF] * p.fieldRadiusMm, tab->_field[ir / nF] * p.fieldRadiusMm, grid, kBakeReach, &pr);
                } else {
                    r = tab->_sampler(c, u, tab->_rho[ir] * p.fieldRadiusMm, 0., grid, kBakeReach, &pr);
                }
            } else if (!job.tasks[task].chiefFound) {
                r = std::max<int>(1, searchFailed[task]);
            } else {
                fromTask(job.tasks[task], c, &pr);
                pt = gridPoints.empty() ? nullptr : &gridPoints[task];
                if (pt && pt->status == 0 && pt->fitted) {
                    measured = pt;
                } else {
                    const bool failed = pt && pt->status != 4;
                    remade[task] = 1;
                    if (stages && pt) {
                        stages->addRemade(failed ? LensStageLog::NoRays : LensStageLog::NoBase);
                    }
                    r = traceWindow(pr, frontSemi, grid, kBakeReach);
                    retried += failed ? 1 : 0;
                    missed += failed && r == 0 ? 1 : 0;
                }
            }
            const size_t at = ((size_t)c * nU + iu) * nR + ir;
            // Out of the lens's reach rather than failed: the kernel stays invalid.
            if (r == 3) {
                return;
            }
            if (r == 1) {
                ++failChief;
                tab->_entryFailed[at] = 1;
                return;
            }
            if (r == 2) {
                ++failSample;
                tab->_entryFailed[at] = 1;
                return;
            }
            TracedKernel& k = (*tab->_k)[at];
            LensTableBuilder::fitKernel(pr, rInfMm * u, tab->_rings, &k, measured);
            if (!k.valid && measured && measured->fit.lit > 0) {
                measured = nullptr;
                remade[task] = 1;
                if (stages) {
                    stages->addRemade(LensStageLog::Sliver);
                }
                // What little light there is needs the rays' own landings.
                if (traceWindow(pr, frontSemi, grid, kBakeReach) != 0) {
                    ++failSample;
                    tab->_entryFailed[at] = 1;
                    return;
                }
                LensTableBuilder::fitKernel(pr, rInfMm * u, tab->_rings, &k);
            }
            if (!k.valid) {
                double fx0 = std::numeric_limits<double>::infinity(), fx1 = -fx0, fy0 = fx0, fy1 = -fx0;
                int nIn = 0;
                for (size_t i = 0; i < pr.sx.size(); ++i) {
                    if (!pr.val[i] || pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] > 1.) {
                        continue;
                    }
                    ++nIn;
                    if (!pr.blk[i]) {
                        fx0 = std::min(fx0, pr.fx[i]);
                        fx1 = std::max(fx1, pr.fx[i]);
                        fy0 = std::min(fy0, pr.fy[i]);
                        fy1 = std::max(fy1, pr.fy[i]);
                    }
                }
                const bool lit = fx1 >= fx0;
                if (lit) {
                    // Too few of the grid's rays get past the rims to fit: a bundle cut to a sliver
                    // at the edge of what the lens covers. A grid over the sliver alone traces enough
                    // of it; the light is the share of the stop it passes on the first grid.
                    PointRays z = pr;
                    const double cx = 0.5 * (fx0 + fx1), hx = 0.5 * (fx1 - fx0) + pr.cellX;
                    const double cy = pr.symmetric ? 0. : 0.5 * (fy0 + fy1);
                    const double hy = (pr.symmetric ? std::max(std::fabs(fy0), std::fabs(fy1)) : 0.5 * (fy1 - fy0)) + pr.cellY;
                    traceGrid(z, pr.grid, cx, cy, hx, hy);
                    LensTableBuilder::fitKernel(z, rInfMm * u, tab->_rings, &k);
                    if (k.valid) {
                        int nPass = 0;
                        for (size_t i = 0; i < z.sx.size(); ++i) {
                            nPass += z.val[i] && !z.blk[i] && z.sx[i] * z.sx[i] + z.sy[i] * z.sy[i] <= 1.;
                        }
                        k.energy = nPass * z.cellX * z.cellY / (nIn * pr.cellX * pr.cellY);
                        pr = std::move(z);
                    }
                }
            }
            if (!k.valid) {
                bool lit = false;
                for (size_t i = 0; i < pr.sx.size() && !lit; ++i) {
                    lit = pr.val[i] && !pr.blk[i] && pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] <= 1.;
                }
                if (lit) {
                    ++failFit;
                    tab->_entryFailed[at] = 1;
                } else {
                    k.dark = true;
                    k.energy = 0.;
                    tab->_entryDark[at] = 1;
                }
                return;
            }
            if (measured) {
                k.agreement = p.spotMeshes ? measured->agreement : k.agreement;
                if (p.spotMeshes && measured->draws) {
                    keepMesh(&pt->mesh, &pt->footprint, &pt->slope, &k);
                }
            } else if (p.spotMeshes) {
                LensStageLog::Timer meshTimer(stages, LensStageLog::MeshThreads);
                std::vector<float> mesh, footprint, slope;
                traceMesh(pr, k.rim, meshN, p.meshPasses, &mesh, p.phaseSlopes ? &slope : nullptr, p.frontFootprint ? &footprint : nullptr);
                bool draws = false;
                k.agreement = meshAgreement(k, rInfMm * u, mesh, meshN, &draws);
                if (draws) {
                    keepMesh(&mesh, &footprint, &slope, &k);
                }
            }
        };

        // Field maps at the focus distance (u = 0), traced in the same pool ahead of the entries: n
        // field positions a channel, the green one with a grid for the illumination.
        const int nMap = 33;
        tab->_mapRhoMax = 1.05;
        // The centre itself has no ratio: its limit.
        const double rho0 = 0.01;
        struct MapSample {
            int result = 1;
            double objX = 0., objD = 0., omega = 0.;
        };
        std::vector<MapSample> mapSamples((size_t)6 * nMap);
        // The maps are the image at the focus distance, or for a virtual focus at the farthest row.
        const double mapU = virtualFocus ? tab->_u.front() : 0.;
        const auto mapHeight = [&](int i) { return std::max(rho0, tab->_mapRhoMax * i / (nMap - 1.)) * p.fieldRadiusMm; };
        // The 2D table's second set of samples runs along the y axis, in the frame turned a quarter.
        const auto mapSample = [&](int c, int i, bool alongY) {
            PointRays pr;
            pr.plain = true;
            MapSample& m = mapSamples[(size_t)((alongY ? 3 : 0) + c) * nMap + i];
            m.result = tab->_sampler(c, mapU, alongY ? 0. : mapHeight(i), alongY ? mapHeight(i) : 0., c == 1 && !alongY ? grid : 0, kBakeReach, &pr);
            m.objX = pr.objX;
            m.objD = pr.objD;
            m.omega = pr.omega;
        };
        const int nMapTasksX = nChannels * nMap;
        const int nMapTasks = tab->_fieldGrid ? 2 * nMapTasksX : nMapTasksX;

        const int nEntries = (int)(nChannels * nU * nR);
        if (gridTracer) {
            for (size_t i = 0; i < work.surfaces.size(); ++i) {
                job.surfaces.push_back(LensGridJob::fromOptics(work.surfaces[i], layout[i]));
            }
            job.wavelengths = (int)wavelengths.size();
            for (size_t i = 0; i < work.surfaces.size(); ++i) {
                for (int w = 0; w < job.wavelengths; ++w) {
                    job.ior.push_back(shared->ior((int)i, w));
                }
            }
            job.imagePlaneZ = shared->imagePlaneZ();
            job.sensorZ = g.sensorZ;
            job.stopRadius = stopR;
            job.entrancePupilZ = zEP;
            job.focusDistanceMm = S;
            job.frontSemiDiameter = frontSemi;
            job.reach = kBakeReach;
            job.grid = grid;
            job.rings = tab->_rings;
            job.meshN = p.spotMeshes ? meshN : 0;
            job.meshPasses = p.meshPasses;
            job.slopes = p.phaseSlopes;
            job.footprints = p.frontFootprint;
            job.fieldPositions = (int)nR;
            job.fieldSide = tab->_fieldGrid ? (int)nF : 0;
            job.reachTail = tailShare * kReachTail;
            job.terms = p.terms;
            job.fieldRadiusMm = fieldRadius;
            // Every chief ray is solved here, on the build's threads: the tracer gets it recorded in
            // double precision, and an entry it leaves to the build does not search again.
            struct Given {
                int c;
                double hx, hy;
            };
            std::vector<Given> given;
            for (int c = firstChannel; c <= lastChannel; ++c) {
                for (size_t iu = 0; iu < nU; ++iu) {
                    for (size_t ir = 0; ir < nR; ++ir) {
                        if (!tab->_fieldGrid) {
                            LensGridJob::Task t { ch[c].wavelength, tab->_u[iu], tab->_rho[ir] * p.fieldRadiusMm, true };
                            t.pupil = !p.terms.neutral();
                            t.channel = c;
                            t.symmetric = !oddPattern(p.terms);
                            t.radial = true;
                            given.push_back(Given { c, t.heightMm, 0. });
                            job.tasks.push_back(t);
                            continue;
                        }
                        const double hx = tab->_field[ir % nF] * p.fieldRadiusMm, hy = tab->_field[ir / nF] * p.fieldRadiusMm;
                        LensGridJob::Task t { ch[c].wavelength, tab->_u[iu], hy != 0. ? std::hypot(hx, hy) : hx, true };
                        if (hy != 0.) {
                            t.cosine = hx / t.heightMm;
                            t.sine = hy / t.heightMm;
                        }
                        t.symmetric = (!aniso || hx == 0. || hy == 0.) && !oddPattern(p.terms);
                        t.pupil = !p.terms.neutral();
                        t.channel = c;
                        given.push_back(Given { c, hx, hy });
                        job.tasks.push_back(t);
                    }
                }
            }
            searchFailed.assign(job.tasks.size(), 0);
            remade.assign(job.tasks.size(), 0);
            LensStageLog::Timer searchTimer(stages, LensStageLog::Search);
            std::atomic<size_t> nextPosition(0);
            std::vector<std::thread> solvers;
            const size_t positions = nChannels * nR;
            // The path from the axis is the same inside the lens for every object plane, so where it ends
            // well short of a field position no plane has a ray there. Nearer than this, rounding decides which
            // planes' paths get through, and each is followed. The farthest plane has to agree, as the
            // glass can stand in the way of a near one.
            constexpr double kWellShort = 0.98;
            for (int w = 0, n = std::clamp((int)std::thread::hardware_concurrency(), 1, 16); w < n; ++w) {
                solvers.emplace_back([&]() {
                    for (size_t at = nextPosition.fetch_add(1); at < positions; at = nextPosition.fetch_add(1)) {
                        ChiefRay known;
                        bool judged = false, outOfReach = false;
                        for (size_t iu = 0; iu < nU; ++iu) {
                            if (cancelled && cancelled()) {
                                return;
                            }
                            const size_t i = (at / nR * nU + iu) * nR + at % nR;
                            if (outOfReach) {
                                searchFailed[i] = 1;
                                continue;
                            }
                            const Given& one = given[i];
                            LensGridJob::Task& t = job.tasks[i];
                            PointRays pr;
                            pr.chief = known;
                            const int failure = tab->_sampler(one.c, t.u, one.hx, one.hy, 0, kBakeReach, &pr);
                            t.chiefRays = pr.chiefRays;
                            known = pr.chief;
                            if (!judged && (failure == 0 || pr.chiefRays > 0)) {
                                judged = true;
                                if (failure != 0 && pr.chief.reached < kWellShort) {
                                    const size_t last = (at / nR * nU + nU - 1) * nR + at % nR;
                                    PointRays farthest;
                                    outOfReach = tab->_sampler(given[last].c, job.tasks[last].u, given[last].hx, given[last].hy, 0, kBakeReach, &farthest) == 1
                                        && farthest.chief.reached < kWellShort;
                                    job.tasks[last].chiefRays = farthest.chiefRays;
                                }
                            }
                            if (failure != 0) {
                                searchFailed[i] = (uint8_t)failure;
                                continue;
                            }
                            t.chiefFound = true;
                            t.base = recordBase(pr);
                            t.objectX = pr.origin.x;
                            t.objectY = pr.origin.y;
                            t.frontX = pr.frontX;
                            t.frontY = pr.frontY;
                            t.chiefX = pr.chiefX;
                            t.chiefY = pr.chiefY;
                        }
                    }
                });
            }
            for (std::thread& t : solvers) {
                t.join();
            }
            searchTimer.stop();
            const auto complete = [&](const LensGridPoint& pt) {
                const size_t values = 2 * (size_t)job.meshN * job.meshN;

                return pt.packed || (pt.mesh.empty() && !pt.draws)
                    || (pt.mesh.size() == values && (!job.slopes || pt.slope.size() == values) && (!job.footprints || pt.footprint.size() == values));
            };
            LensStageLog::Timer tracerTimer(stages, LensStageLog::Tracer);
            if (cancelled && cancelled()) {
                gridPoints.clear();
            } else if (gridTracer(job, &gridPoints, cancelled) && gridPoints.size() == job.tasks.size()) {
                for (size_t t = 0; t < job.tasks.size() && !gridPoints.empty(); ++t) {
                    if (!complete(gridPoints[t])) {
                        gridPoints.clear();
                    }
                }
            } else {
                gridPoints.clear();
            }
            tracerTimer.stop();
            tab->_gridsFromTracer = !gridPoints.empty();
            tab->_tracerPoints = (int)std::count_if(gridPoints.begin(), gridPoints.end(), [](const LensGridPoint& pt) { return pt.status == 0; });
        }
        LensStageLog::Timer poolTimer(stages, LensStageLog::Pool);
        const int nT = std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
        std::vector<std::thread> pool;
        std::atomic<int> next(0);
        for (int t = 0; t < nT; ++t) {
            pool.emplace_back([&]() {
                for (;;) {
                    if (stopping()) {
                        return;
                    }
                    const int task = next.fetch_add(1);
                    LensStageLog::Timer taskTimer(stages, LensStageLog::PoolThreads);
                    if (task < nMapTasks) {
                        const bool alongY = task >= nMapTasksX;
                        const int along = alongY ? task - nMapTasksX : task;
                        mapSample(firstChannel + along / nMap, along % nMap, alongY);
                        continue;
                    }
                    const int e = task - nMapTasks;
                    if (e >= nEntries) {
                        return;
                    }
                    const int c = firstChannel + e / (int)(nU * nR), rem = e % (int)(nU * nR);
                    entry(c, rem / (int)nR, rem % (int)nR, e);
                }
            });
        }
        for (std::thread& t : pool) {
            t.join();
        }
        poolTimer.stop();
        if (stopped) {
            return fail("cancelled");
        }
        tab->_failChief = failChief;
        tab->_failSample = failSample;
        tab->_failFit = failFit;
        tab->_retriedPoints = retried;
        tab->_missedPoints = missed;
        // Of every entry the field position its kernel was copied from, its own if from none.
        std::vector<size_t> copied(tab->_k->size());
        for (size_t e = 0; e < copied.size(); ++e) {
            copied[e] = e % nR;
        }
        // Field positions outside the lens's image circle on this film back hold the outermost traced
        // one rather than a plain disc: on the 2D grid the nearest traced one inwards along the same
        // direction, the grid's rings filled from the centre out. Past a dark one they are dark too.
        for (int c = firstChannel; c <= lastChannel && tab->_fieldGrid; ++c) {
            for (size_t iu = 0; iu < nU; ++iu) {
                for (size_t ring = 1; ring < nF; ++ring) {
                    for (size_t e = 0; e < nF * nF; ++e) {
                        const size_t ix = e % nF, iy = e / nF;
                        const size_t at = ((size_t)c * nU + iu) * nR + e;
                        TracedKernel& k = (*tab->_k)[at];
                        if (std::max(ix, iy) != ring || k.valid || k.dark) {
                            continue;
                        }
                        for (size_t m = ring; m-- > 0;) {
                            const int jx = (int)std::lround((double)ix * m / ring), jy = (int)std::lround((double)iy * m / ring);
                            const TracedKernel& n = tab->at(c, (int)iu, jx, jy);
                            if (n.valid || n.dark) {
                                k = n;
                                copied[at] = (size_t)jy * nF + jx;
                                break;
                            }
                        }
                    }
                }
            }
        }
        for (int c = firstChannel; c <= lastChannel && !tab->_fieldGrid; ++c) {
            for (size_t iu = 0; iu < nU; ++iu) {
                int lastGood = -1;
                for (size_t ir = 0; ir < nR; ++ir) {
                    TracedKernel& k = (*tab->_k)[((size_t)c * nU + iu) * nR + ir];
                    if (k.valid || k.dark) {
                        lastGood = (int)ir;
                    } else if (lastGood >= 0) {
                        k = tab->at(c, (int)iu, lastGood);
                        copied[((size_t)c * nU + iu) * nR + ir] = ir - 1;
                    }
                }
            }
        }
        const size_t firstEntry = (size_t)firstChannel * nU * nR, endEntry = firstEntry + (size_t)nEntries;
        // Each entry's reach in thin-lens radii at infinity: the image of the unit stop through its
        // outline, which draws the kernel wherever the radius at infinity is unknown, and through its
        // spot mesh the radius holding all but kReachTail of its light. A lookup blends at most 4
        // entries' absolute kernels (8 on the 2D grid) with convex weights, so each stop point lands
        // within the farthest of its landings: an entry leaves a quarter (an eighth) of the tail, and
        // no lookup puts more than kReachTail of its light past the farthest entry's reach.
        std::vector<double> entryReach(tab->_k->size(), 0.), entryMapReach(tab->_k->size(), 0.);
        // Calls f with every entry around e in defocus and field that a lookup can blend it with, and with e.
        const auto around = [&](size_t e, const auto& f) {
            const size_t iu = (e / nR) % nU, ir = e % nR, row = e - iu * nR - ir;
            for (size_t ju = (iu > 0 ? iu - 1 : 0); ju <= std::min(nU - 1, iu + 1); ++ju) {
                if (tab->_fieldGrid) {
                    const size_t ix = ir % nF, iy = ir / nF;
                    for (size_t jy = (iy > 0 ? iy - 1 : 0); jy <= std::min(nF - 1, iy + 1); ++jy) {
                        for (size_t jx = (ix > 0 ? ix - 1 : 0); jx <= std::min(nF - 1, ix + 1); ++jx) {
                            f(row + ju * nR + jy * nF + jx);
                        }
                    }
                    continue;
                }
                for (size_t jr = (ir > 0 ? ir - 1 : 0); jr <= std::min(nR - 1, ir + 1); ++jr) {
                    f(row + ju * nR + jr);
                }
            }
        };
        const auto copiedFrom = [&](size_t e) { return e - e % nR + copied[e]; };
        // Whether the tracer extended each entry's mesh by the very light the table has around it.
        std::vector<uint8_t> finished(tab->_k->size(), 0);
        for (size_t e = firstEntry; e < endEntry && !gridPoints.empty(); ++e) {
            bool same = gridPoints[e - firstEntry].finished;
            around(e, [&](size_t n) {
                while (same && copiedFrom(n) != n && !remade[n - firstEntry]) {
                    n = copiedFrom(n);
                }
                same = same && !remade[n - firstEntry];
            });
            finished[e] = same ? 1 : 0;
        }
        // The mesh that e's kernel was made with, wherever its copies on the way to e left it: the tracer has
        // extended a finished entry's by the light around that one, which need not be next to e.
        const auto unextended = [&](size_t e, std::vector<float>* mesh, std::vector<float>* footprint, std::vector<float>* slope) {
            while (copiedFrom(e) != e) {
                const LensGridPoint* const pt = gridPoints.empty() ? nullptr : &gridPoints[e - firstEntry];
                if (pt && !pt->finished && !pt->mesh.empty()) {
                    *mesh = pt->mesh;
                    *footprint = pt->footprint;
                    *slope = pt->slope;
                    return;
                }
                e = copiedFrom(e);
            }
            const TracedKernel& k = (*tab->_k)[e];
            *mesh = k.mesh;
            *footprint = k.footprint;
            *slope = k.slope;
        };
        {
            std::vector<std::vector<float>> extended(tab->_k->size()), extendedFeet(tab->_k->size()), extendedSlope(tab->_k->size());
            std::atomic<size_t> nextEntry(firstEntry);
            // Of all the threads the calling one alone has a log, whose stages add up to the wall time.
            const auto extendAndReach = [&](LensStageLog* log) {
                while (!stopping()) {
                    const size_t e = nextEntry++;
                    if (e >= endEntry) {
                        return;
                    }
                    const TracedKernel& k = (*tab->_k)[e];
                    double& reach = entryReach[e];
                    reach = std::fabs(tab->_u[(e / nR) % nU]) * (largestSingularValue(k.a) + std::hypot(k.shiftX, k.shiftY));
                    entryMapReach[e] = reach;
                    if (k.mesh.empty()) {
                        continue;
                    }
                    if (finished[e]) {
                        // A held entry's mesh is its own, extended by the light around it.
                        LensGridPoint& pt = gridPoints[e - firstEntry];
                        const bool held = !pt.mesh.empty();
                        extended[e] = held ? std::move(pt.mesh) : k.mesh;
                        extendedFeet[e] = held ? std::move(pt.footprint) : k.footprint;
                        extendedSlope[e] = held ? std::move(pt.slope) : k.slope;
                        reach = std::max(reach, pt.reachMm / rInfAbs);
                        continue;
                    }
                    LensStageLog::Timer extendTimer(log, LensStageLog::Extend);
                    std::vector<const RimOutline*> lit;
                    around(e, [&](size_t at) {
                        const TracedKernel& n = (*tab->_k)[at];
                        if (!n.mesh.empty()) {
                            lit.push_back(&n.rim);
                        }
                    });
                    unextended(e, &extended[e], &extendedFeet[e], &extendedSlope[e]);
                    extendMesh(&extended[e], meshN, k.rim, lit, k.footprint.empty() ? nullptr : &extendedFeet[e]);
                    if (!k.slope.empty()) {
                        extendMesh(&extendedSlope[e], meshN, k.rim, lit);
                    }
                    extendTimer.stop();
                    {
                        const LensStageLog::Timer reachTimer(log, LensStageLog::Reach);
                        reach = std::max(reach, energyReach(extended[e], k.rim, meshN, tailShare * kReachTail) / rInfAbs);
                    }
                }
            };
            std::vector<std::thread> helpers;
            for (int t = 1; t < nT; ++t) {
                helpers.emplace_back(extendAndReach, nullptr);
            }
            extendAndReach(stages);
            for (std::thread& t : helpers) {
                t.join();
            }
            if (stopped) {
                return fail("cancelled");
            }
            for (size_t e = firstEntry; e < endEntry; ++e) {
                if (!(*tab->_k)[e].mesh.empty()) {
                    (*tab->_k)[e].mesh.swap(extended[e]);
                    (*tab->_k)[e].footprint.swap(extendedFeet[e]);
                    if (!extendedSlope[e].empty()) {
                        (*tab->_k)[e].slope.swap(extendedSlope[e]);
                    }
                }
            }
        }
        if (!p.colour) {
            for (const int c : { 0, 2 }) {
                std::copy(tab->_k->begin() + nU * nR, tab->_k->begin() + 2 * nU * nR, tab->_k->begin() + (size_t)c * nU * nR);
            }
        }
        for (const TracedKernel& k : *tab->_k) {
            if (!k.mesh.empty()) {
                tab->_meshBytes += (k.mesh.size() + k.footprint.size() + k.slope.size()) * sizeof(float);
                ++tab->_meshEntries;
            }
        }
        tab->_rowReach.assign(nU, 0.);
        tab->_rowMapReach.assign(nU, 0.);
        tab->_rowAxialReach.assign(nU, 0.);
        tab->_rowAxialMapReach.assign(nU, 0.);
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            const double reach = entryReach[e];
            if (!std::isfinite(reach)) {
                continue;
            }
            // Entry 0 of a row is at the field's centre, radially and on the grid alike.
            const bool axial = (e % nR) == 0;
            tab->_absMax = std::max(tab->_absMax, reach);
            tab->_rowReach[iu] = std::max(tab->_rowReach[iu], reach);
            if (axial) {
                tab->_axialAbsMax = std::max(tab->_axialAbsMax, reach);
                tab->_rowAxialReach[iu] = std::max(tab->_rowAxialReach[iu], reach);
            }
            if (std::isfinite(entryMapReach[e])) {
                tab->_rowMapReach[iu] = std::max(tab->_rowMapReach[iu], entryMapReach[e]);
                if (axial) {
                    tab->_rowAxialMapReach[iu] = std::max(tab->_rowAxialMapReach[iu], entryMapReach[e]);
                }
            }
            if ((iu == 0) || (iu + 1 == nU)) {
                tab->_relEnd = std::max(tab->_relEnd, reach / std::fabs(tab->_u[iu]));
                if (axial) {
                    tab->_axialRelEnd = std::max(tab->_axialRelEnd, reach / std::fabs(tab->_u[iu]));
                }
            }
        }

        // The field maps, along x. A field position the lens can't reach holds the last one it can.
        // An anamorphic lens images x with its x focal length.
        {
            const double mapFocal = p.focalLengthMm / tab->_squeeze;
            const int n = nMap;
            std::vector<double> X(n, 0.), om(n, 0.);
            bool ok = true;
            for (int c = firstChannel; c <= lastChannel && ok; ++c) {
                std::vector<double>& sc = tab->_mapScale[c];
                sc.assign(n, 1.);
                int lastGood = -1;
                for (int i = 0; i < n; ++i) {
                    const double rho = std::max(rho0, tab->_mapRhoMax * i / (n - 1.));
                    const double h = rho * p.fieldRadiusMm;
                    const MapSample& pr = mapSamples[(size_t)c * n + i];
                    const bool illum = c == 1;
                    if (pr.result == 0 && pr.objD > 0.) {
                        sc[i] = mapFocal * std::fabs(pr.objX) / (pr.objD * h);
                        if (illum) {
                            X[i] = std::fabs(pr.objX);
                            om[i] = pr.omega;
                        }
                        lastGood = i;
                    } else if (lastGood >= 0) {
                        sc[i] = sc[lastGood];
                        if (illum) {
                            X[i] = X[lastGood] * h / (tab->_mapRhoMax * lastGood / (n - 1.) * p.fieldRadiusMm);
                            om[i] = om[lastGood];
                        }
                    } else {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok) {
                if (!p.colour) {
                    tab->_mapScale[0] = tab->_mapScale[1];
                    tab->_mapScale[2] = tab->_mapScale[1];
                }
                // Irradiance ~ solid angle of the passing rays x object area per image area
                // (X dX / h dh, which is where distortion's stretching dims or brightens).
                tab->_mapIllum.assign(n, 1.);
                for (int i = 0; i < n; ++i) {
                    const int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
                    const double ha = std::max(rho0, tab->_mapRhoMax * a / (n - 1.)) * p.fieldRadiusMm;
                    const double hb = std::max(rho0, tab->_mapRhoMax * b / (n - 1.)) * p.fieldRadiusMm;
                    const double hi = std::max(rho0, tab->_mapRhoMax * i / (n - 1.)) * p.fieldRadiusMm;
                    const double dXdh = (X[b] - X[a]) / std::max(1e-12, hb - ha);
                    tab->_mapIllum[i] = om[i] * (X[i] * dXdh) / hi;
                }
                // The centre's share of the light the widest stop would pass from the same object
                // point: both are solid angles, the reference the cone of an ideal pupil of
                // radius f / (2 widest f-number) at the object distance.
                {
                    const double d = mapSamples[(size_t)1 * n].objD;
                    const double rp = p.focalLengthMm / (2. * tab->_widestF);
                    const double ref = 6.283185307179586 * (1. - d / std::sqrt(d * d + rp * rp));
                    tab->_mapExposure = (d > 0. && ref > 0.) ? std::clamp(om[0] / ref, 0., 1.) : 1.;
                }
                const double c0 = tab->_mapIllum[0];
                for (int i = 0; i < n; ++i) {
                    tab->_mapIllum[i] = c0 > 0. ? std::clamp(tab->_mapIllum[i] / c0, 0., 1.5) : 1.;
                }
            } else {
                for (int c = 0; c < 3; ++c) {
                    tab->_mapScale[c].clear();
                }
                tab->_mapIllum.clear();
            }
            // The 2D table's y axis images with the lens's y focal length, which is the table's.
            if (ok && tab->_fieldGrid) {
                bool okY = true;
                for (int c = firstChannel; c <= lastChannel && okY; ++c) {
                    std::vector<double>& sc = tab->_mapScaleY[c];
                    sc.assign(n, 1.);
                    int lastGood = -1;
                    for (int i = 0; i < n; ++i) {
                        const double h = std::max(rho0, tab->_mapRhoMax * i / (n - 1.)) * p.fieldRadiusMm;
                        const MapSample& pr = mapSamples[(size_t)(3 + c) * n + i];
                        if (pr.result == 0 && pr.objD > 0.) {
                            sc[i] = p.focalLengthMm * std::fabs(pr.objX) / (pr.objD * h);
                            lastGood = i;
                        } else if (lastGood >= 0) {
                            sc[i] = sc[lastGood];
                        } else {
                            okY = false;
                            break;
                        }
                    }
                }
                if (okY && !p.colour) {
                    tab->_mapScaleY[0] = tab->_mapScaleY[1];
                    tab->_mapScaleY[2] = tab->_mapScaleY[1];
                }
                if (!okY) {
                    for (int c = 0; c < 3; ++c) {
                        tab->_mapScaleY[c].clear();
                    }
                }
            }
        }

        return tab;
    }

    std::shared_ptr<const LensTable>
    LensTable::build(const Optics::Prescription& lens,
                     const Optics::GlassCatalogue& catalogue,
                     const LensTableParams& params,
                     std::string* error,
                     const std::function<bool()>& cancelled,
                     const LensGridTracer& gridTracer)
    {
        // The phase image is not baked: the table keeps each mesh vertex's slope instead, and a
        // lookup moves the mesh by the image in the sensor's frame, which a table of field
        // directions' own frames could not hold for an arbitrary image.
        const Optics::PupilPhase phase = params.terms.phase;
        LensTableParams baked = params;
        baked.terms.phase = Optics::PupilPhase();
        baked.phaseSlopes = params.spotMeshes && (params.phaseSlopes || phase.active());
        std::shared_ptr<LensTable> built = buildWithLobes(lens, catalogue, baked, error, cancelled, gridTracer);
        if (built && baked.phaseSlopes) {
            built->_plainAbsMax = built->_absMax;
            built->_plainRelEnd = built->_relEnd;
            built->_plainRowReach = built->_rowReach;
            built->_plainAxialAbsMax = built->_axialAbsMax;
            built->_plainAxialRelEnd = built->_axialRelEnd;
            built->_plainRowAxialReach = built->_rowAxialReach;
            for (const TracedKernel& k : *built->_k) {
                for (const float v : k.slope) {
                    if (std::isfinite(v)) {
                        built->_slopeMax = std::max(built->_slopeMax, (double)std::fabs(v));
                    }
                }
            }
        }
        if (built && phase.active()) {
            built->_p.terms.phase = phase;
            if (baked.phaseSlopes) {
                built->widenReachForPhase();
            }
        }

        return built;
    }

    std::shared_ptr<LensTable>
    LensTable::buildWithLobes(const Optics::Prescription& lens,
                              const Optics::GlassCatalogue& catalogue,
                              const LensTableParams& params,
                              std::string* error,
                              const std::function<bool()>& cancelled,
                              const LensGridTracer& gridTracer)
    {
        const Optics::PupilTerms& terms = params.terms;
        if (!(terms.lobes != 0.)) {
            return buildTable(lens, catalogue, params, error, cancelled, gridTracer);
        }
        // The lobes sit at a fixed angle on the sensor, so the angle in a cell's own frame depends on
        // the cell's direction, which the table's radial entries don't have. The plain table, the
        // lobes' cosine and their sine are baked once and a lookup mixes them per cell, so neither
        // lobeAngle nor lobesFaceCenter changes the bake.
        LensTableParams plainParams = params;
        plainParams.terms.lobes = 0.;
        plainParams.terms.lobeAngle = 0.;
        plainParams.terms.lobesFaceCenter = false;
        std::shared_ptr<LensTable> tab = buildTable(lens, catalogue, plainParams, error, cancelled, gridTracer);
        if (!tab) {
            return nullptr;
        }
        std::shared_ptr<const LensTable> pattern[2];
        for (int i = 0; i < 2; ++i) {
            LensTableParams q = params;
            q.phaseSlopes = false;
            q.terms.lobeAngle = i == 0 ? 0. : 0.5 * 3.14159265358979323846 / terms.lobeCount;
            q.terms.lobesFaceCenter = false;
            pattern[i] = buildTable(lens, catalogue, q, error, cancelled, gridTracer);
            if (!pattern[i]) {
                return nullptr;
            }
            if (pattern[i]->_k->size() != tab->_k->size() || pattern[i]->_meshN != tab->_meshN || pattern[i]->_u != tab->_u || pattern[i]->_rho != tab->_rho
                || pattern[i]->_fieldGrid != tab->_fieldGrid || pattern[i]->_field != tab->_field || pattern[i]->_rings != tab->_rings) {
                if (error) {
                    *error = "The lobe tables do not match the plain table.";
                }

                return nullptr;
            }
        }
        tab->_lobeCos = pattern[0];
        tab->_lobeSin = pattern[1];
        tab->_p.terms = terms;
        tab->_meshBytes += pattern[0]->_meshBytes + pattern[1]->_meshBytes;
        tab->_meshEntries += pattern[0]->_meshEntries + pattern[1]->_meshEntries;

        // The kernels' reach over every lobe orientation. A lookup lands a stop point at the plain
        // landing plus cos(m psi) times the cosine offset plus sin(m psi) times the sine offset, so
        // its distance from the centre is at most |plain| + hypot(|cosine offset|, |sine offset|),
        // whatever psi and however the field direction's frame turns the mesh. A mesh holding that
        // bound at each vertex, as a distance along x, has every landing at least as far as any
        // orientation's, so its reach (see buildTable) bounds them all.
        const size_t nU = tab->_u.size();
        const size_t nR = tab->_perU;
        const double tailShare = tab->_fieldGrid ? 0.125 : 0.25;
        std::vector<double> entryReach(tab->_k->size(), 0.), entryMapReach(tab->_k->size(), 0.);
        // Without colour the red and blue entries are copies of the green ones.
        const size_t perChannel = nU * nR;
        const size_t endEntry = tab->_p.colour ? tab->_k->size() : 2 * perChannel;
        std::atomic<size_t> nextEntry(tab->_p.colour ? 0 : perChannel);
        std::atomic<bool> stopped(false);
        const auto reachOf = [&]() {
            while (!stopped) {
                if (cancelled && cancelled()) {
                    stopped = true;
                    return;
                }
                const size_t e = nextEntry++;
                if (e >= endEntry) {
                    return;
                }
                const TracedKernel& k0 = (*tab->_k)[e];
                // The map and shift take the lobes the way the mesh does, so the same bound holds them.
                {
                    const TracedKernel& kc = (*pattern[0]->_k)[e];
                    const TracedKernel& ks = (*pattern[1]->_k)[e];
                    double dc[4], ds[4];
                    for (int i = 0; i < 4; ++i) {
                        dc[i] = kc.a[i] - k0.a[i];
                        ds[i] = ks.a[i] - k0.a[i];
                    }
                    const double au = std::fabs(tab->_u[(e / nR) % nU]);
                    const double c = largestSingularValue(dc) + std::hypot(kc.shiftX - k0.shiftX, kc.shiftY - k0.shiftY);
                    const double sn = largestSingularValue(ds) + std::hypot(ks.shiftX - k0.shiftX, ks.shiftY - k0.shiftY);
                    entryMapReach[e] = au * (largestSingularValue(k0.a) + std::hypot(k0.shiftX, k0.shiftY) + std::hypot(c, sn));
                }
                const std::vector<float>& mc = (*pattern[0]->_k)[e].mesh;
                const std::vector<float>& ms = (*pattern[1]->_k)[e].mesh;
                if (k0.mesh.empty() || mc.size() != k0.mesh.size() || ms.size() != k0.mesh.size() || !(tab->_rInfMm != 0.)) {
                    continue;
                }
                std::vector<float> bound(k0.mesh);
                for (size_t v = 0; v + 1 < k0.mesh.size(); v += 2) {
                    const double px = k0.mesh[v], py = k0.mesh[v + 1];
                    if (std::isnan(px) || std::isnan(py)) {
                        continue;
                    }
                    const bool hasCos = !std::isnan(mc[v]) && !std::isnan(mc[v + 1]);
                    const bool hasSin = !std::isnan(ms[v]) && !std::isnan(ms[v + 1]);
                    const double c = hasCos ? std::hypot(mc[v] - px, mc[v + 1] - py) : 0.;
                    const double s = hasSin ? std::hypot(ms[v] - px, ms[v + 1] - py) : 0.;
                    bound[v] = (float)(std::hypot(px, py) + std::hypot(c, s));
                    bound[v + 1] = 0.f;
                }
                entryReach[e] = energyReach(bound, k0.rim, tab->_meshN, tailShare * kReachTail) / std::fabs(tab->_rInfMm);
            }
        };
        const int nT = std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
        std::vector<std::thread> pool;
        for (int t = 0; t < nT; ++t) {
            pool.emplace_back(reachOf);
        }
        for (std::thread& t : pool) {
            t.join();
        }
        if (stopped) {
            if (error) {
                *error = "cancelled";
            }

            return nullptr;
        }
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            const double reach = entryReach[e];
            if (!std::isfinite(reach)) {
                continue;
            }
            const bool axial = (e % nR) == 0;
            tab->_absMax = std::max(tab->_absMax, reach);
            tab->_rowReach[iu] = std::max(tab->_rowReach[iu], reach);
            if (axial) {
                tab->_axialAbsMax = std::max(tab->_axialAbsMax, reach);
                tab->_rowAxialReach[iu] = std::max(tab->_rowAxialReach[iu], reach);
            }
            if ((iu == 0) || (iu + 1 == nU)) {
                tab->_relEnd = std::max(tab->_relEnd, reach / std::fabs(tab->_u[iu]));
                if (axial) {
                    tab->_axialRelEnd = std::max(tab->_axialRelEnd, reach / std::fabs(tab->_u[iu]));
                }
            }
        }
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            if (std::isfinite(entryMapReach[e])) {
                const bool axial = (e % nR) == 0;
                tab->_rowReach[iu] = std::max(tab->_rowReach[iu], entryMapReach[e]);
                tab->_rowMapReach[iu] = std::max(tab->_rowMapReach[iu], entryMapReach[e]);
                if (axial) {
                    tab->_rowAxialReach[iu] = std::max(tab->_rowAxialReach[iu], entryMapReach[e]);
                    tab->_rowAxialMapReach[iu] = std::max(tab->_rowAxialMapReach[iu], entryMapReach[e]);
                }
                if ((iu == 0) || (iu + 1 == nU)) {
                    tab->_relEnd = std::max(tab->_relEnd, entryMapReach[e] / std::fabs(tab->_u[iu]));
                    if (axial) {
                        tab->_axialRelEnd = std::max(tab->_axialRelEnd, entryMapReach[e] / std::fabs(tab->_u[iu]));
                    }
                }
            }
        }

        return tab;
    }

    std::shared_ptr<const LensTable>
    LensTable::withLookupTerms(const std::shared_ptr<const LensTable>& baked,
                               const Optics::PupilTerms& terms)
    {
        if (!baked) {
            return baked;
        }
        // A table without the slopes cannot move its meshes, and keeps the phase only as a key.
        const bool samePhase = !baked->_p.phaseSlopes || (baked->_p.terms.phase == terms.phase && baked->_p.terms.phase.image == terms.phase.image);
        if ((baked->_p.terms.lobeAngle == terms.lobeAngle) && (baked->_p.terms.lobesFaceCenter == terms.lobesFaceCenter) && samePhase) {
            return baked;
        }
        std::shared_ptr<LensTable> view = std::make_shared<LensTable>(*baked);
        view->_gpuLayout = std::make_shared<GpuLayoutCache>();
        view->_p.terms.lobeAngle = terms.lobeAngle;
        view->_p.terms.lobesFaceCenter = terms.lobesFaceCenter;
        if (!samePhase) {
            view->_p.terms.phase = terms.phase;
            view->widenReachForPhase();
        }

        return view;
    }

    std::shared_ptr<const LensTable>
    LensTable::withSensorHeld(const std::shared_ptr<const LensTable>& atLimit)
    {
        if (!atLimit) {
            return atLimit;
        }
        // Keeps atLimit's GPU layout: the kernels are the same, so one upload serves both.
        std::shared_ptr<LensTable> view = std::make_shared<LensTable>(*atLimit);
        view->_focusClamp.sensorInside = true;

        return view;
    }

    std::shared_ptr<const LensTable>
    LensTable::buildTraced(const Optics::Prescription& lens,
                           const Optics::GlassCatalogue& catalogue,
                           const LensTableParams& params,
                           std::string* error,
                           bool tracePhase)
    {
        LensTableParams p = params;
        if (!tracePhase) {
            p.terms.phase = Optics::PupilPhase();
        }
        p.terms.lobesFaceCenter = false;
        p.phaseSlopes = false;

        return buildTable(lens, catalogue, p, error, {}, {});
    }

    void
    LensTable::widenReachForPhase()
    {
        const Optics::PupilPhase& phase = _p.terms.phase;
        _absMax = _plainAbsMax;
        _relEnd = _plainRelEnd;
        _rowReach = _plainRowReach;
        _axialAbsMax = _plainAxialAbsMax;
        _axialRelEnd = _plainAxialRelEnd;
        _rowAxialReach = _plainRowAxialReach;
        if (!phase.active() || !(_rInfMm != 0.) || !(_slopeMax > 0.)) {
            return;
        }
        // A vertex moves by the image's travel at its stop point times its slope, less the chief ray's:
        // at most twice the largest travel times the largest slope component, along each axis. The
        // shift is in mm whatever u is, so past the table's ends it adds to the relative reach as its
        // share of the nearest row's thin-lens radius.
        const double extra = 2. * phase.maxTravel() * _slopeMax * std::sqrt(2.) / std::fabs(_rInfMm);
        _absMax += extra;
        _axialAbsMax += extra;
        for (double& r : _rowReach) {
            r += extra;
        }
        for (double& r : _rowAxialReach) {
            r += extra;
        }
        const double endU = std::min(std::fabs(_u.front()), std::fabs(_u.back()));
        if (endU > 0.) {
            _relEnd += extra / endU;
            _axialRelEnd += extra / endU;
        }
    }

    namespace {

        double
        rowsReach(const std::vector<double>& us,
                  const std::vector<double>& rowReach,
                  const std::vector<double>& rowMapReach,
                  double absMax,
                  double relEnd,
                  double u,
                  double radius,
                  double radiusAtInfinity)
        {
            const double r = std::fabs(radius);
            const double inf = std::fabs(radiusAtInfinity);
            const size_t nU = us.size();
            if (!std::isfinite(u) || (nU < 2) || (rowReach.size() != nU) || (rowMapReach.size() != nU)) {
                return std::max(absMax * inf, relEnd * r);
            }
            const double a = std::fabs(u);
            if ((u < us.front()) || (u > us.back())) {
                // Past the ends the lookup is the end row's relative kernel: a mesh scaled by u against
                // the radius at infinity, a map by the thin-lens radius.
                return relEnd * std::max(r, a * inf);
            }
            size_t iu = 0;
            while ((iu + 2 < nU) && (u > us[iu + 1])) {
                ++iu;
            }
            // Within the table the blend is of the two rows' absolute kernels, so each stop point lands
            // within the farther row's reach. A mesh draws it against the radius at infinity; a map is
            // made relative to u again and drawn against the thin-lens radius, which Max Size or a lens
            // scale may hold away from u times the radius at infinity.
            const double meshReach = std::max(rowReach[iu], rowReach[iu + 1]) * inf;
            const double mapReach = std::max(rowMapReach[iu], rowMapReach[iu + 1]) * r / std::max(a, 1e-6);

            return std::max(meshReach, mapReach);
        }

    } // namespace

    double
    LensTable::reach(double u,
                     double radius,
                     double radiusAtInfinity) const
    {
        return rowsReach(_u, _rowReach, _rowMapReach, _absMax, _relEnd, u, radius, radiusAtInfinity);
    }

    double
    LensTable::axialReach(double u,
                          double radius,
                          double radiusAtInfinity) const
    {
        return rowsReach(_u, _rowAxialReach, _rowAxialMapReach, _axialAbsMax, _axialRelEnd, u, radius, radiusAtInfinity);
    }

    double
    LensTable::withinImageCircle(int channel,
                                 int iu,
                                 double rho) const
    {
        if (rho <= 1.) {
            return rho;
        }
        double last = -1.;
        for (int row = iu; row <= iu + 1; ++row) {
            int ir = (int)_rho.size() - 1;
            while ((ir >= 0) && !at(channel, row, ir).dark && !(at(channel, row, ir).valid && (at(channel, row, ir).energy > 0.))) {
                --ir;
            }
            if (ir >= 0) {
                last = (last < 0.) ? _rho[ir] : std::min(last, _rho[ir]);
            }
        }

        return (last >= 0.) ? std::min(rho, last) : rho;
    }

    bool
    LensTable::anamorphic(const Optics::Prescription& lens)
    {
        return lens.isAnamorphic();
    }

    namespace {
        // Bilinear between the vertices of an n x n mesh over the stop like meshAt(), over the
        // vertices that are present; NaN where under a quarter of the weight is.
        bool
        meshAtPresent(const std::vector<float>& mesh,
                      int meshN,
                      double x,
                      double y,
                      double h[2])
        {
            const double meshStep = 2. / (meshN - 1);
            const double fx = (x + 1.) / meshStep, fy = (y + 1.) / meshStep;
            if (fx < -1e-9 || fy < -1e-9 || fx > meshN - 1. + 1e-9 || fy > meshN - 1. + 1e-9) {
                return false;
            }
            const int i = std::clamp((int)fx, 0, meshN - 2), j = std::clamp((int)fy, 0, meshN - 2);
            const double a = std::clamp(fx - i, 0., 1.), b = std::clamp(fy - j, 0., 1.);
            const double w[4] = { (1. - a) * (1. - b), a * (1. - b), (1. - a) * b, a * b };
            const int v[4] = { j * meshN + i, j * meshN + i + 1, (j + 1) * meshN + i, (j + 1) * meshN + i + 1 };
            double sw = 0., hx = 0., hy = 0.;
            for (int c = 0; c < 4; ++c) {
                const float vx = mesh[2 * v[c]], vy = mesh[2 * v[c] + 1];
                if (std::isnan(vx) || !(w[c] > 0.)) {
                    continue;
                }
                sw += w[c];
                hx += w[c] * vx;
                hy += w[c] * vy;
            }
            if (sw < 0.25) {
                return false;
            }
            h[0] = hx / sw;
            h[1] = hy / sw;

            return true;
        }

        // Outline e in a frame turned delta from its own: the centre turns about the stop's, and the
        // radius at each angle is e's at that angle less delta.
        void
        turnOutline(const RimOutline& e,
                    double delta,
                    RimOutline* out)
        {
            const double c = std::cos(delta), s = std::sin(delta);
            const double pi = 3.14159265358979323846;
            out->cx = c * e.cx - s * e.cy;
            out->cy = s * e.cx + c * e.cy;
            out->cuts = e.cuts;
            for (int i = 0; i < RimOutline::kSamples; ++i) {
                const double t = pi * i / (RimOutline::kSamples - 1);
                out->r[i] = (float)e.around(std::remainder(t - delta, 2. * pi));
                out->rLow[i] = (float)e.around(std::remainder(-t - delta, 2. * pi));
            }
        }

        // Entry e, traced in the frame of its own field direction, in a frame turned delta from it:
        // the map, the shift, the centroid, the rim outline and the spot mesh turn with the frame.
        void
        toFrame(const TracedKernel& e,
                double delta,
                int meshN,
                TracedKernel* out)
        {
            *out = e;
            if (delta == 0.) {
                return;
            }
            const double c = std::cos(delta), s = std::sin(delta);
            const double r00 = c * e.a[0] - s * e.a[2], r01 = c * e.a[1] - s * e.a[3];
            const double r10 = s * e.a[0] + c * e.a[2], r11 = s * e.a[1] + c * e.a[3];
            out->a[0] = r00 * c - r01 * s;
            out->a[1] = r00 * s + r01 * c;
            out->a[2] = r10 * c - r11 * s;
            out->a[3] = r10 * s + r11 * c;
            out->shiftX = c * e.shiftX - s * e.shiftY;
            out->shiftY = s * e.shiftX + c * e.shiftY;
            out->centroidX = c * e.centroidX - s * e.centroidY;
            out->centroidY = s * e.centroidX + c * e.centroidY;
            turnOutline(e.rim, delta, &out->rim);
            if (e.mesh.empty()) {
                return;
            }
            const double meshStep = 2. / (meshN - 1);
            for (int j = 0; j < meshN; ++j) {
                for (int i = 0; i < meshN; ++i) {
                    const int v = j * meshN + i;
                    const double x = -1. + i * meshStep, y = -1. + j * meshStep;
                    double h[2];
                    if (!meshAtPresent(e.mesh, meshN, c * x + s * y, -s * x + c * y, h)) {
                        out->mesh[2 * v] = out->mesh[2 * v + 1] = std::numeric_limits<float>::quiet_NaN();
                        continue;
                    }
                    out->mesh[2 * v] = (float)(c * h[0] - s * h[1]);
                    out->mesh[2 * v + 1] = (float)(s * h[0] + c * h[1]);
                    if (!e.footprint.empty()) {
                        double q[2];
                        if (meshAtPresent(e.footprint, meshN, c * x + s * y, -s * x + c * y, q)) {
                            out->footprint[2 * v] = (float)(c * q[0] - s * q[1]);
                            out->footprint[2 * v + 1] = (float)(s * q[0] + c * q[1]);
                        } else {
                            out->footprint[2 * v] = out->footprint[2 * v + 1] = std::numeric_limits<float>::quiet_NaN();
                        }
                    }
                    if (!e.slope.empty()) {
                        double q[2];
                        if (meshAtPresent(e.slope, meshN, c * x + s * y, -s * x + c * y, q)) {
                            out->slope[2 * v] = (float)(c * q[0] - s * q[1]);
                            out->slope[2 * v + 1] = (float)(s * q[0] + c * q[1]);
                        } else {
                            out->slope[2 * v] = out->slope[2 * v + 1] = std::numeric_limits<float>::quiet_NaN();
                        }
                    }
                }
            }
        }

        // base plus wc times (c - base) plus ws times (s - base), per value; a value missing from any
        // of the three keeps base's.
        void
        addLobeOffsets(double wc,
                       double ws,
                       const float* c,
                       const float* s,
                       int n,
                       float* base)
        {
            for (int i = 0; i < n; ++i) {
                const float b = base[i];
                if (std::isnan(b) || std::isnan(c[i]) || std::isnan(s[i])) {
                    continue;
                }
                base[i] = (float)(b + wc * (c[i] - b) + ws * (s[i] - b));
            }
        }

        double
        lobed(double wc,
              double ws,
              double base,
              double c,
              double s)
        {
            return base + wc * (c - base) + ws * (s - base);
        }

        // The ring profile is not linear in the spot, so it is not added like the rest: it moves from
        // the plain profile towards the patterns' by the lobes' strength |w|, each pattern by its
        // share wc^2 / |w|^2 of it. The three weights are convex, so the profile stays positive.
        void
        lobedProfileWeights(double wc,
                            double ws,
                            double* plain,
                            double* c,
                            double* s)
        {
            const double len = std::hypot(wc, ws);
            if (!(len > 1e-12)) {
                *plain = 1.;
                *c = *s = 0.;

                return;
            }
            const double strength = std::min(1., len);
            *c = strength * wc * wc / (len * len);
            *s = strength * ws * ws / (len * len);
            *plain = 1. - strength;
        }

        // Entry p of the plain table with the lobes at weights (wc, ws) in its own frame, from the
        // same entry c and s of the lobe tables.
        void
        lobedEntry(const TracedKernel& p,
                   const TracedKernel& c,
                   const TracedKernel& s,
                   double wc,
                   double ws,
                   TracedKernel* out)
        {
            *out = p;
            for (int i = 0; i < 4; ++i) {
                out->a[i] = lobed(wc, ws, p.a[i], c.a[i], s.a[i]);
            }
            out->shiftX = lobed(wc, ws, p.shiftX, c.shiftX, s.shiftX);
            out->shiftY = lobed(wc, ws, p.shiftY, c.shiftY, s.shiftY);
            out->centroidX = lobed(wc, ws, p.centroidX, c.centroidX, s.centroidX);
            out->centroidY = lobed(wc, ws, p.centroidY, c.centroidY, s.centroidY);
            out->energy = lobed(wc, ws, p.energy, c.energy, s.energy);
            double wp, wcp, wsp;
            lobedProfileWeights(wc, ws, &wp, &wcp, &wsp);
            for (int i = 0; i < TracedKernel::kMaxRings; ++i) {
                out->density[i] = wp * p.density[i] + wcp * c.density[i] + wsp * s.density[i];
            }
            if (!p.mesh.empty() && c.mesh.size() == p.mesh.size() && s.mesh.size() == p.mesh.size()) {
                addLobeOffsets(wc, ws, c.mesh.data(), s.mesh.data(), (int)p.mesh.size(), out->mesh.data());
            }
            if (!p.footprint.empty() && c.footprint.size() == p.footprint.size() && s.footprint.size() == p.footprint.size()) {
                addLobeOffsets(wc, ws, c.footprint.data(), s.footprint.data(), (int)p.footprint.size(), out->footprint.data());
            }
        }

        // Mirrors a kernel in y, from a field position to its mirror image across one of the lens's
        // axes, both in their own frames.
        void
        mirrorMesh(float* mesh,
                   int meshN)
        {
            for (int j = 0; j < meshN / 2; ++j) {
                for (int i = 0; i < meshN; ++i) {
                    std::swap(mesh[2 * (j * meshN + i)], mesh[2 * ((meshN - 1 - j) * meshN + i)]);
                    std::swap(mesh[2 * (j * meshN + i) + 1], mesh[2 * ((meshN - 1 - j) * meshN + i) + 1]);
                }
            }
            for (int v = 0; v < meshN * meshN; ++v) {
                mesh[2 * v + 1] = -mesh[2 * v + 1];
            }
        }

        // Where v lies on axis ax: the cell [i0, i0 + 1] and the fraction f across it, clamped.
        void
        locateOn(const std::vector<double>& ax,
                 double v,
                 int* i0,
                 double* f)
        {
            if (v <= ax.front()) {
                *i0 = 0;
                *f = 0.;
                return;
            }
            if (v >= ax.back()) {
                *i0 = (int)ax.size() - 2;
                *f = 1.;
                return;
            }
            int i = 0;
            while (i + 2 < (int)ax.size() && v > ax[i + 1]) {
                ++i;
            }
            *i0 = i;
            *f = (v - ax[i]) / (ax[i + 1] - ax[i]);
        }
    } // namespace

    void
    LensTable::kernel(double u,
                      double rho,
                      int channel,
                      TracedKernel* out) const
    {
        if (_fieldGrid) {
            kernel(u, rho, 0., channel, out);
            return;
        }
        channel = std::clamp(channel, 0, 2);
        int iu, ir;
        double fu, fr;
        locateOn(_u, u, &iu, &fu);
        // The near and far sides of focus are different kernels.
        if (_u[iu] < 0. && _u[iu + 1] > 0.) {
            fu = u < 0. ? 0. : 1.;
        }
        rho = std::max(0., rho);
        if (_rho.back() > 1.) {
            rho = withinImageCircle(channel, iu, rho);
        }
        locateOn(_rho, rho, &ir, &fr);
        const TracedKernel* k[4] = { &at(channel, iu, ir), &at(channel, iu + 1, ir), &at(channel, iu, ir + 1), &at(channel, iu + 1, ir + 1) };
        const double w[4] = { (1 - fu) * (1 - fr), fu * (1 - fr), (1 - fu) * fr, fu * fr };
        blendKernel(4, k, w, out);
    }

    void
    LensTable::kernel(double u,
                      double x,
                      double y,
                      int channel,
                      TracedKernel* out) const
    {
        if (!_fieldGrid) {
            kernel(u, std::hypot(x, y), channel, out);
            return;
        }
        channel = std::clamp(channel, 0, 2);
        int iu, ix, iy;
        double fu, fx, fy;
        locateOn(_u, u, &iu, &fu);
        if (_u[iu] < 0. && _u[iu + 1] > 0.) {
            fu = u < 0. ? 0. : 1.;
        }
        const double ax = std::fabs(x), ay = std::fabs(y);
        locateOn(_field, ax, &ix, &fx);
        locateOn(_field, ay, &iy, &fy);
        const double phi = std::atan2(ay, ax);
        TracedKernel turned[8];
        const TracedKernel* k[8];
        double w[8];
        for (int b = 0; b < 8; ++b) {
            const int du = b & 1, dx = (b >> 1) & 1, dy = (b >> 2) & 1;
            w[b] = (du ? fu : 1. - fu) * (dx ? fx : 1. - fx) * (dy ? fy : 1. - fy);
            const TracedKernel& e = at(channel, iu + du, ix + dx, iy + dy);
            toFrame(e, std::atan2(_field[iy + dy], _field[ix + dx]) - phi, _meshN, &turned[b]);
            k[b] = &turned[b];
        }
        blendKernel(8, k, w, out);
        if ((x < 0.) != (y < 0.)) {
            out->a[1] = -out->a[1];
            out->a[2] = -out->a[2];
            out->shiftY = -out->shiftY;
            out->centroidY = -out->centroidY;
            out->rim.mirror();
            if (!out->mesh.empty()) {
                mirrorMesh(out->mesh.data(), _meshN);
            }
            if (!out->footprint.empty()) {
                mirrorMesh(out->footprint.data(), _meshN);
            }
            if (!out->slope.empty()) {
                mirrorMesh(out->slope.data(), _meshN);
            }
        }
    }

    void
    LensTable::blendKernel(int n,
                           const TracedKernel* const* k,
                           const double* w,
                           TracedKernel* out) const
    {
        TracedKernel r;
        for (int i = 0; i < 4; ++i) {
            r.a[i] = 0.;
        }
        r.shiftX = 0.;
        r.shiftY = 0.;
        r.energy = 0.;
        r.centroidX = 0.;
        r.centroidY = 0.;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < 4; ++i) {
                r.a[i] += w[j] * k[j]->a[i];
            }
            r.shiftX += w[j] * k[j]->shiftX;
            r.shiftY += w[j] * k[j]->shiftY;
            r.energy += w[j] * k[j]->energy;
            r.centroidX += w[j] * k[j]->centroidX;
            r.centroidY += w[j] * k[j]->centroidY;
        }
        // The rim outline and the profile come from the nearest.
        int best = 0;
        for (int j = 1; j < n; ++j) {
            if (w[j] > w[best]) {
                best = j;
            }
        }
        r.rim = k[best]->rim;
        for (int i = 0; i < TracedKernel::kMaxRings; ++i) {
            r.density[i] = k[best]->density[i];
        }
        r.ringScale = k[best]->ringScale;
        r.ringWeight = k[best]->ringWeight;
        r.valid = k[best]->valid;
        r.dark = k[best]->dark;
        r.agreement = k[best]->agreement;
        r.mesh = k[best]->mesh;
        r.footprint = k[best]->footprint;
        r.slope = k[best]->slope;
        *out = r;
    }

    void
    LensTable::lookup(double u,
                      double rho,
                      int channel,
                      KernelLookup* out) const
    {
        lookupAtAngle(u, rho, channel, 0., out);
    }

    void
    LensTable::lookup(double u,
                      double x,
                      double y,
                      int channel,
                      KernelLookup* out,
                      const LobeLookup& lobes) const
    {
        if (!_fieldGrid) {
            lookupAtAngle(u, std::hypot(x, y), channel, std::atan2(y, x), out, lobes);
            return;
        }
        if (_lobeCos) {
            double w[2];
            lobeWeightsAt(std::hypot(x, y), std::atan2(y, x), lobes, w);
            lookupPlain(u, x, y, channel, out, w);
        } else {
            lookupPlain(u, x, y, channel, out);
        }
        addPhase(std::atan2(y, x), lobes, out);
    }

    void
    LensTable::lookupAtAngle(double u,
                             double rho,
                             int channel,
                             double fieldAngle,
                             KernelLookup* out,
                             const LobeLookup& lobes) const
    {
        if (_fieldGrid) {
            lookup(u, rho * std::cos(fieldAngle), rho * std::sin(fieldAngle), channel, out, lobes);
            return;
        }
        lookupPlain(u, rho, channel, out);
        if (_lobeCos) {
            std::unique_ptr<KernelLookup> cosine(new KernelLookup());
            std::unique_ptr<KernelLookup> sine(new KernelLookup());
            _lobeCos->lookupPlain(u, rho, channel, cosine.get());
            _lobeSin->lookupPlain(u, rho, channel, sine.get());
            double w[2];
            lobeWeightsAt(rho, fieldAngle, lobes, w);
            addLobes(w[0], w[1], *cosine, *sine, out);
        }
        addPhase(fieldAngle, lobes, out);
    }

    void
    LensTable::lobeWeightsAt(double rho,
                             double fieldAngle,
                             const LobeLookup& lobes,
                             double* w) const
    {
        const double h = lobes.frameRadius >= 0. ? lobes.frameRadius : rho;
        _p.terms.lobeWeights(fieldAngle, h, fieldAngle, &w[0], &w[1]);
        if (lobes.halfTurn && ((int)std::lround(_p.terms.lobeCount) % 2 != 0)) {
            w[0] = -w[0];
            w[1] = -w[1];
        }
    }

    void
    LensTable::chiefSlope(double x,
                          double y,
                          double* slopeX,
                          double* slopeY) const
    {
        const auto scaleAt = [this](const std::vector<double>& map, double rho) {
            const int n = (int)map.size();
            if ((n < 2) || !(_mapRhoMax > 0.)) {
                return 1.;
            }
            const double t = std::clamp(rho / _mapRhoMax, 0., 1.) * (n - 1);
            const int i = std::min((int)t, n - 2);

            return map[i] + (map[i + 1] - map[i]) * (t - i);
        };
        const double toMm = _p.fieldRadiusMm / std::max(_p.focalLengthMm, 1e-9);
        if (perAxisMaps()) {
            *slopeX = scaleAt(_mapScale[1], std::fabs(x)) * x * toMm * _squeeze;
            *slopeY = scaleAt(_mapScaleY[1], std::fabs(y)) * y * toMm;

            return;
        }
        const double scale = scaleAt(_mapScale[1], std::hypot(x, y));
        *slopeX = scale * x * toMm * _squeeze;
        *slopeY = scale * y * toMm;
    }

    void
    LensTable::addPhase(double fieldAngle,
                        const LobeLookup& lobes,
                        KernelLookup* out) const
    {
        const Optics::PupilPhase& phase = _p.terms.phase;
        if (!phase.active() || !out->useMesh || !out->useSlope || !(_rInfMm != 0.)) {
            return;
        }
        const int n = out->meshSize;
        const int centre = (n / 2) * n + n / 2;
        // The chief ray, through the stop's centre, moves too: the kernel is placed relative to
        // where it lands.
        const float k0x = out->slope[2 * centre], k0y = out->slope[2 * centre + 1];
        const double z0 = phase.deltaZ(0., 0.);
        const double c0x = (std::isnan(k0x) || std::isnan(k0y)) ? 0. : z0 * k0x;
        const double c0y = (std::isnan(k0x) || std::isnan(k0y)) ? 0. : z0 * k0y;
        // In a kernel the caller turns half a turn, the vertex of stop point p ends where -p's
        // would, so the image, which is fixed in the sensor's frame, is read at -p.
        const double angle = lobes.halfTurn ? fieldAngle + 3.14159265358979323846 : fieldAngle;
        const double c = std::cos(angle), s = std::sin(angle);
        const double step = 2. / (n - 1);
        const double toRInf = 1. / _rInfMm;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const int v = j * n + i;
                if (std::isnan(out->mesh[2 * v]) || std::isnan(out->slope[2 * v])) {
                    continue;
                }
                const double x = -1. + i * step, y = -1. + j * step;
                const double z = phase.deltaZ(c * x - s * y, s * x + c * y);
                const double dx = z * out->slope[2 * v] - c0x, dy = z * out->slope[2 * v + 1] - c0y;
                if (dx != 0.) {
                    out->mesh[2 * v] = (float)(out->mesh[2 * v] + dx * toRInf);
                }
                if (dy != 0.) {
                    out->mesh[2 * v + 1] = (float)(out->mesh[2 * v + 1] + dy * toRInf);
                }
            }
        }
    }

    void
    LensTable::addLobes(double wc,
                        double ws,
                        const KernelLookup& cosine,
                        const KernelLookup& sine,
                        KernelLookup* out)
    {
        for (int i = 0; i < 4; ++i) {
            out->a[i] = lobed(wc, ws, out->a[i], cosine.a[i], sine.a[i]);
        }
        out->shiftX = lobed(wc, ws, out->shiftX, cosine.shiftX, sine.shiftX);
        out->shiftY = lobed(wc, ws, out->shiftY, cosine.shiftY, sine.shiftY);
        out->centroidX = lobed(wc, ws, out->centroidX, cosine.centroidX, sine.centroidX);
        out->centroidY = lobed(wc, ws, out->centroidY, cosine.centroidY, sine.centroidY);
        out->energy = lobed(wc, ws, out->energy, cosine.energy, sine.energy);
        if (cosine.nRings == out->nRings && sine.nRings == out->nRings) {
            double wp, wcp, wsp;
            lobedProfileWeights(wc, ws, &wp, &wcp, &wsp);
            for (int i = 0; i < out->nRings; ++i) {
                out->ringS[i] = out->ringScale[i];
                out->ringW[i] = wp * out->ringWeight[i] + wcp * cosine.ringWeight[i] + wsp * sine.ringWeight[i];
            }
            out->ringScale = out->ringS;
            out->ringWeight = out->ringW;
        }
        if (!out->useMesh || !cosine.useMesh || !sine.useMesh) {
            return;
        }
        const int n = 2 * out->meshSize * out->meshSize;
        addLobeOffsets(wc, ws, cosine.mesh, sine.mesh, n, out->mesh);
        if (out->useFootprint && cosine.useFootprint && sine.useFootprint) {
            addLobeOffsets(wc, ws, cosine.footprint, sine.footprint, n, out->footprint);
        }
    }

    void
    LensTable::lookupPlain(double u,
                           double rho,
                           int channel,
                           KernelLookup* out) const
    {
        if (_fieldGrid) {
            lookupPlain(u, rho, 0., channel, out);
            return;
        }
        channel = std::clamp(channel, 0, 2);
        int iu = 0;
        while (iu + 2 < (int)_u.size() && u > _u[iu + 1]) {
            ++iu;
        }
        const double fu = std::clamp((u - _u[iu]) / (_u[iu + 1] - _u[iu]), 0., 1.);
        rho = std::max(0., rho);
        if (_rho.back() > 1.) {
            rho = withinImageCircle(channel, iu, rho);
        }
        int ir = 0;
        while (ir + 2 < (int)_rho.size() && rho > _rho[ir + 1]) {
            ++ir;
        }
        const double fr = std::clamp((rho - _rho[ir]) / (_rho[ir + 1] - _rho[ir]), 0., 1.);
        const TracedKernel* k[4] = { &at(channel, iu, ir), &at(channel, iu + 1, ir), &at(channel, iu, ir + 1), &at(channel, iu + 1, ir + 1) };
        const double w[4] = { (1 - fu) * (1 - fr), fu * (1 - fr), (1 - fu) * fr, fu * fr };
        const int row[4] = { iu, iu + 1, iu, iu + 1 };
        blendLookup(u, 4, k, w, row, out);
    }

    void
    LensTable::lookupPlain(double u,
                           double x,
                           double y,
                           int channel,
                           KernelLookup* out,
                           const double* lobeW) const
    {
        if (!_fieldGrid) {
            lookupPlain(u, std::hypot(x, y), channel, out);
            return;
        }
        channel = std::clamp(channel, 0, 2);
        int iu = 0;
        while (iu + 2 < (int)_u.size() && u > _u[iu + 1]) {
            ++iu;
        }
        const double fu = std::clamp((u - _u[iu]) / (_u[iu + 1] - _u[iu]), 0., 1.);
        const double ax = std::fabs(x), ay = std::fabs(y);
        int ix = 0, iy = 0;
        while (ix + 2 < (int)_field.size() && ax > _field[ix + 1]) {
            ++ix;
        }
        while (iy + 2 < (int)_field.size() && ay > _field[iy + 1]) {
            ++iy;
        }
        const double fx = std::clamp((ax - _field[ix]) / (_field[ix + 1] - _field[ix]), 0., 1.);
        const double fy = std::clamp((ay - _field[iy]) / (_field[iy + 1] - _field[iy]), 0., 1.);
        const double phi = std::atan2(ay, ax);
        const bool mirrored = (x < 0.) != (y < 0.);
        // The lobes in the folded lookup's frame, before the mirror below undoes the fold.
        const double m = _p.terms.lobeCount;
        const double lc = lobeW ? lobeW[0] : 0., ls = lobeW ? (mirrored ? -lobeW[1] : lobeW[1]) : 0.;
        TracedKernel turned[8], withLobes[8];
        const TracedKernel* k[8];
        double w[8];
        int row[8];
        for (int b = 0; b < 8; ++b) {
            const int du = b & 1, dx = (b >> 1) & 1, dy = (b >> 2) & 1;
            w[b] = (du ? fu : 1. - fu) * (dx ? fx : 1. - fx) * (dy ? fy : 1. - fy);
            row[b] = iu + du;
            const TracedKernel* e = &at(channel, iu + du, ix + dx, iy + dy);
            const double delta = std::atan2(_field[iy + dy], _field[ix + dx]) - phi;
            if (lobeW && (w[b] > 0.)) {
                const double c = std::cos(m * delta), sn = std::sin(m * delta);
                lobedEntry(*e,
                           _lobeCos->at(channel, iu + du, ix + dx, iy + dy),
                           _lobeSin->at(channel, iu + du, ix + dx, iy + dy),
                           lc * c + ls * sn,
                           ls * c - lc * sn,
                           &withLobes[b]);
                e = &withLobes[b];
            }
            if (delta == 0. || !(w[b] > 0.)) {
                k[b] = e;
            } else {
                toFrame(*e, delta, _meshN, &turned[b]);
                k[b] = &turned[b];
            }
        }
        blendLookup(u, 8, k, w, row, out);
        if (mirrored) {
            out->a[1] = -out->a[1];
            out->a[2] = -out->a[2];
            out->shiftY = -out->shiftY;
            out->centroidY = -out->centroidY;
            out->rim.mirror();
            if (out->useMesh) {
                mirrorMesh(out->mesh, out->meshSize);
            }
            if (out->useFootprint) {
                mirrorMesh(out->footprint, out->meshSize);
            }
            if (out->useSlope) {
                mirrorMesh(out->slope, out->meshSize);
            }
        }
    }

    void
    LensTable::blendLookup(double u,
                           int n,
                           const TracedKernel* const* k,
                           const double* w,
                           const int* row,
                           KernelLookup* out) const
    {
        // A dark entry holds no fit to blend: the lit entries blend among themselves.
        double total = 0., dark = 0.;
        for (int j = 0; j < n; ++j) {
            total += w[j];
            dark += k[j]->dark ? w[j] : 0.;
        }
        if (dark > 0. && dark < total) {
            const TracedKernel* lk[8];
            double lw[8];
            int lr[8], m = 0;
            for (int j = 0; j < n; ++j) {
                if (!k[j]->dark) {
                    lk[m] = k[j];
                    lw[m] = w[j] * total / (total - dark);
                    lr[m] = row[j];
                    ++m;
                }
            }
            blendLookup(u, m, lk, lw, lr, out);
            out->dark = dark > 0.5 * total;
            return;
        }
        out->dark = dark > 0.;
        // The map and the shift are relative to the thin-lens radius, which goes through zero at
        // focus while the kernel itself doesn't (the lens's own blur at best focus). So the absolute
        // kernel (relative x u) is interpolated, also across focus, then made relative to this u
        // again, and the kernel stays continuous through the focus plane. Beyond the ends of the table
        // the relative kernel is held, since it keeps growing with the blur.
        const double uq = std::fabs(u) > 1e-6 ? u : (u < 0. ? -1e-6 : 1e-6);
        const bool inTable = u >= _u.front() && u <= _u.back();
        double uu[8], uE[8];
        for (int j = 0; j < n; ++j) {
            uE[j] = _u[row[j]];
            uu[j] = inTable ? uE[j] : uq;
        }
        for (int i = 0; i < 4; ++i) {
            double b = 0.;
            for (int j = 0; j < n; ++j) {
                b += w[j] * k[j]->a[i] * uu[j];
            }
            out->a[i] = b / uq;
        }
        {
            double bx = 0., by = 0.;
            for (int j = 0; j < n; ++j) {
                bx += w[j] * k[j]->shiftX * uu[j];
                by += w[j] * k[j]->shiftY * uu[j];
            }
            out->shiftX = bx / uq;
            out->shiftY = by / uq;
        }
        out->energy = w[0] * k[0]->energy;
        out->centroidX = w[0] * k[0]->centroidX;
        out->centroidY = w[0] * k[0]->centroidY;
        for (int j = 1; j < n; ++j) {
            out->energy += w[j] * k[j]->energy;
            out->centroidX += w[j] * k[j]->centroidX;
            out->centroidY += w[j] * k[j]->centroidY;
        }
        // The densities blend, staying positive, then become nested-disc weights.
        const int nb = _rings;
        double d[TracedKernel::kMaxRings + 1];
        for (int i = 0; i < nb; ++i) {
            d[i] = w[0] * k[0]->density[i];
            for (int j = 1; j < n; ++j) {
                d[i] += w[j] * k[j]->density[i];
            }
        }
        d[nb] = 0.;
        for (int i = 0; i < nb; ++i) {
            out->ringS[i] = (i + 1.) / nb;
            out->ringW[i] = d[i] - d[i + 1];
        }
        out->nRings = nb;
        out->ringScale = out->ringS;
        out->ringWeight = out->ringW;
        // Centre and radius at each angle blend; an entry no rim cuts holds the circle at the
        // outline's reach, so a cut grows in from there.
        out->rim.cx = 0.;
        out->rim.cy = 0.;
        out->rim.cuts = false;
        for (int i = 0; i < RimOutline::kSamples; ++i) {
            out->rim.r[i] = 0.f;
            out->rim.rLow[i] = 0.f;
        }
        for (int j = 0; j < n; ++j) {
            if (!(w[j] > 0.)) {
                continue;
            }
            const RimOutline& rj = k[j]->rim;
            out->rim.cuts = out->rim.cuts || rj.cuts;
            out->rim.cx += w[j] * rj.cx;
            out->rim.cy += w[j] * rj.cy;
            for (int i = 0; i < RimOutline::kSamples; ++i) {
                out->rim.r[i] += (float)(w[j] * rj.r[i]);
                out->rim.rLow[i] += (float)(w[j] * rj.rLow[i]);
            }
        }

        out->useMesh = false;
        out->useFootprint = false;
        out->useSlope = false;
        for (int j = 0; j < n; ++j) {
            out->useMesh = out->useMesh || (w[j] > 0. && !k[j]->mesh.empty());
            out->useFootprint = out->useFootprint || (w[j] > 0. && !k[j]->footprint.empty());
            out->useSlope = out->useSlope || (w[j] > 0. && !k[j]->slope.empty());
        }
        if (!out->useMesh) {
            out->useFootprint = false;
            out->useSlope = false;

            return;
        }
        // Absolute sensor offsets blend, as the map does above. An entry without a mesh gives its
        // outline's, and a mesh scales with u beyond the ends of the table.
        const int meshN = _meshN;
        const double meshStep = 2. / (meshN - 1);
        out->meshSize = meshN;
        for (int jv = 0; jv < meshN; ++jv) {
            for (int iv = 0; iv < meshN; ++iv) {
                const int v = jv * meshN + iv;
                const double x = -1. + iv * meshStep, y = -1. + jv * meshStep;
                double sw = 0., hx = 0., hy = 0.;
                for (int j = 0; j < n; ++j) {
                    if (!(w[j] > 0.)) {
                        continue;
                    }
                    double ex, ey;
                    if (k[j]->mesh.empty()) {
                        const double r = _rInfMm * uu[j];
                        ex = r * (k[j]->a[0] * x + k[j]->a[1] * y + k[j]->shiftX);
                        ey = r * (k[j]->a[2] * x + k[j]->a[3] * y + k[j]->shiftY);
                    } else {
                        ex = k[j]->mesh[2 * v];
                        ey = k[j]->mesh[2 * v + 1];
                        if (std::isnan(ex)) {
                            continue;
                        }
                        const double f = uu[j] / uE[j];
                        ex *= f;
                        ey *= f;
                    }
                    sw += w[j];
                    hx += w[j] * ex;
                    hy += w[j] * ey;
                }
                const double toRInf = 1. / (sw * _rInfMm);
                out->mesh[2 * v] = sw > 0. ? (float)(hx * toRInf) : std::numeric_limits<float>::quiet_NaN();
                out->mesh[2 * v + 1] = sw > 0. ? (float)(hy * toRInf) : std::numeric_limits<float>::quiet_NaN();
                if (out->useFootprint) {
                    double fw = 0., fx = 0., fy = 0.;
                    for (int j = 0; j < n; ++j) {
                        if (!(w[j] > 0.) || k[j]->footprint.empty() || std::isnan(k[j]->footprint[2 * v])) {
                            continue;
                        }
                        fw += w[j];
                        fx += w[j] * k[j]->footprint[2 * v];
                        fy += w[j] * k[j]->footprint[2 * v + 1];
                    }
                    out->footprint[2 * v] = fw > 0. ? (float)(fx / fw) : std::numeric_limits<float>::quiet_NaN();
                    out->footprint[2 * v + 1] = fw > 0. ? (float)(fy / fw) : std::numeric_limits<float>::quiet_NaN();
                }
                if (out->useSlope) {
                    double kw = 0., kx = 0., ky = 0.;
                    for (int j = 0; j < n; ++j) {
                        if (!(w[j] > 0.) || k[j]->slope.empty() || std::isnan(k[j]->slope[2 * v])) {
                            continue;
                        }
                        kw += w[j];
                        kx += w[j] * k[j]->slope[2 * v];
                        ky += w[j] * k[j]->slope[2 * v + 1];
                    }
                    out->slope[2 * v] = kw > 0. ? (float)(kx / kw) : std::numeric_limits<float>::quiet_NaN();
                    out->slope[2 * v + 1] = kw > 0. ? (float)(ky / kw) : std::numeric_limits<float>::quiet_NaN();
                }
            }
        }
    }

    int
    LensTable::countEntries(const std::vector<uint8_t>& flags,
                            const std::function<bool(double, double)>& inside) const
    {
        int n = 0;
        for (size_t i = 0; i < flags.size(); ++i) {
            if (!flags[i]) {
                continue;
            }
            const size_t ir = i % _perU;
            const double fx = _fieldGrid ? _field[ir % _field.size()] : _rho[ir];
            const double fy = _fieldGrid ? _field[ir / _field.size()] : 0.;
            n += inside(fx, fy) ? 1 : 0;
        }

        return n;
    }

    int
    LensTable::failedEntriesWithin(double rho) const
    {
        return countEntries(_entryFailed, [rho](double fx, double fy) { return std::hypot(fx, fy) <= rho + 1e-9; });
    }

    int
    LensTable::darkEntriesWithin(double rho) const
    {
        return countEntries(_entryDark, [rho](double fx, double fy) { return std::hypot(fx, fy) <= rho + 1e-9; });
    }

    int
    LensTable::darkEntriesInFrame(double halfWidthMm,
                                  double halfHeightMm) const
    {
        const double r = _p.fieldRadiusMm;
        return countEntries(_entryDark, [=](double fx, double fy) { return std::abs(fx) * r <= halfWidthMm + 1e-9 && std::abs(fy) * r <= halfHeightMm + 1e-9; });
    }

    bool
    LensTable::tracePoint(double u,
                          double rho,
                          int channel,
                          int grid,
                          std::vector<double>* hx,
                          std::vector<double>* hy) const
    {
        if (!_sampler) {
            return false;
        }
        PointRays pr;
        // Only rays inside the stop are kept, so the fine grid need only cover them, with a margin for
        // the coarse grid's guess at where they enter.
        if (_sampler(std::clamp(channel, 0, 2), u, std::max(0., rho) * _p.fieldRadiusMm, 0., grid, 1.05, &pr) != 0) {
            return false;
        }
        hx->clear();
        hy->clear();
        for (size_t i = 0; i < pr.val.size(); ++i) {
            if (pr.val[i] && !pr.blk[i] && pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] <= 1.) {
                hx->push_back(pr.hx[i]);
                hy->push_back(pr.hy[i]);
            }
        }

        return true;
    }

    namespace {
        uint32_t
        floatWord(double v)
        {
            return std::bit_cast<uint32_t>((float)v);
        }

        // Appends n floats, returning where they start.
        uint32_t
        appendFloats(std::vector<uint32_t>* words,
                     const float* v,
                     size_t n)
        {
            const size_t at = words->size();
            words->resize(at + n);
            std::memcpy(words->data() + at, v, n * sizeof(float));

            return (uint32_t)at;
        }
    } // namespace

    bool
    LensTable::appendGpuBlock(std::vector<uint32_t>* words) const
    {
        namespace G = LensTableGpu;
        const size_t nU = _u.size();
        const std::vector<double>& axis = _fieldGrid ? _field : _rho;
        const size_t nA = axis.size();
        if ((nU < 2) || (nU > G::kMaxAxis) || (nA < 2) || (nA > G::kMaxAxis) || (_k->size() != 3 * nU * _perU)) {
            return false;
        }
        const size_t meshFloats = 2 * (size_t)_meshN * (size_t)_meshN;
        const size_t block = words->size();
        words->resize(block + G::kBlockWords, 0u);
        (*words)[block + G::kBlkU] = (uint32_t)nU;
        (*words)[block + G::kBlkAxis] = (uint32_t)nA;
        (*words)[block + G::kBlkPerU] = (uint32_t)_perU;
        (*words)[block + G::kBlkRings] = (uint32_t)_rings;
        (*words)[block + G::kBlkMeshN] = (uint32_t)_meshN;
        (*words)[block + G::kBlkRInf] = floatWord(_rInfMm);
        (*words)[block + G::kBlkGrid] = _fieldGrid ? 1u : 0u;
        (*words)[block + G::kBlkBeyond] = (!_fieldGrid && (_rho.back() > 1.)) ? 1u : 0u;

        (*words)[block + G::kBlkUOffset] = (uint32_t)words->size();
        for (double u : _u) {
            words->push_back(floatWord(u));
        }
        (*words)[block + G::kBlkAxisOffset] = (uint32_t)words->size();
        for (double a : axis) {
            words->push_back(floatWord(a));
        }
        (*words)[block + G::kBlkLastLit] = (uint32_t)words->size();
        for (int ch = 0; ch < 3; ++ch) {
            for (size_t iu = 0; iu < nU; ++iu) {
                int ir = _fieldGrid ? -1 : (int)_rho.size() - 1;
                while ((ir >= 0) && !(at(ch, (int)iu, ir).valid && (at(ch, (int)iu, ir).energy > 0.))) {
                    --ir;
                }
                words->push_back(std::bit_cast<uint32_t>((int32_t)ir));
            }
        }
        (*words)[block + G::kBlkDirections] = (uint32_t)words->size();
        if (_fieldGrid) {
            // In double, as the CPU's frame turn takes the angle, so that only the lookup's own
            // direction rounds on the device.
            for (size_t iy = 0; iy < nA; ++iy) {
                for (size_t ix = 0; ix < nA; ++ix) {
                    const double angle = std::atan2(_field[iy], _field[ix]);
                    words->push_back(floatWord(std::cos(angle)));
                    words->push_back(floatWord(std::sin(angle)));
                }
            }
        }

        const size_t entries = words->size();
        (*words)[block + G::kBlkEntries] = (uint32_t)entries;
        words->resize(entries + _k->size() * G::kEntryWords, 0u);
        for (size_t e = 0; e < _k->size(); ++e) {
            const TracedKernel& k = (*_k)[e];
            const size_t w = entries + e * G::kEntryWords;
            for (int i = 0; i < 4; ++i) {
                (*words)[w + G::kEntA + i] = floatWord(k.a[i]);
            }
            (*words)[w + G::kEntShift] = floatWord(k.shiftX);
            (*words)[w + G::kEntShiftY] = floatWord(k.shiftY);
            (*words)[w + G::kEntCentroid] = floatWord(k.centroidX);
            (*words)[w + G::kEntCentroidY] = floatWord(k.centroidY);
            (*words)[w + G::kEntEnergy] = floatWord(k.energy);
            (*words)[w + G::kEntRimCx] = floatWord(k.rim.cx);
            (*words)[w + G::kEntRimCuts] = k.rim.cuts ? 1u : 0u;
            for (int i = 0; i < TracedKernel::kMaxRings; ++i) {
                (*words)[w + G::kEntDensity + i] = floatWord(k.density[i]);
            }
            for (int i = 0; i < RimOutline::kSamples; ++i) {
                (*words)[w + G::kEntRimR + i] = std::bit_cast<uint32_t>(k.rim.r[i]);
                (*words)[w + G::kEntRimRLow + i] = std::bit_cast<uint32_t>(k.rim.rLow[i]);
            }
            const std::vector<float>* fields[3] = { &k.mesh, &k.footprint, &k.slope };
            const uint32_t slotEntries[3] = { G::kEntMesh, G::kEntFootprint, G::kEntSlope };
            for (int f = 0; f < 3; ++f) {
                if (fields[f]->empty()) {
                    (*words)[w + slotEntries[f]] = G::kNone;
                    continue;
                }
                if (fields[f]->size() != meshFloats) {
                    return false;
                }
                const uint32_t at = appendFloats(words, fields[f]->data(), meshFloats);
                (*words)[w + slotEntries[f]] = at;
            }
        }

        return true;
    }

    const LensTableGpuLayout&
    LensTable::gpuLayout() const
    {
        std::call_once(_gpuLayout->once, [this] {
            namespace G = LensTableGpu;
            std::vector<uint32_t> words(G::kHeaderWords, 0u);
            const Optics::PupilTerms& terms = _p.terms;
            const bool lobes = _lobeCos && _lobeSin;
            const bool phase = terms.phase.active() && (_rInfMm != 0.);
            const double m = terms.lobeCount;
            bool ok = !lobes || ((m == std::floor(m)) && (m >= 0.) && (m <= G::kMaxLobeCount));
            words[G::kHdrMagic] = G::kMagic;
            words[G::kHdrFlags] = (_fieldGrid ? G::kFlagGrid : 0u) | (lobes ? G::kFlagLobes : 0u) | (terms.lobesFaceCenter ? G::kFlagFaceCenter : 0u) | (phase ? G::kFlagPhase : 0u);
            words[G::kHdrLobeCount] = (ok && lobes) ? (uint32_t)m : 0u;
            words[G::kHdrLobeX] = floatWord(std::cos(m * terms.lobeAngle));
            words[G::kHdrLobeY] = floatWord(std::sin(m * terms.lobeAngle));
            words[G::kHdrRInf] = floatWord(_rInfMm);
            words[G::kHdrCos] = G::kNone;
            words[G::kHdrSin] = G::kNone;
            words[G::kHdrPhaseImage] = G::kNone;
            words[G::kHdrPlain] = (uint32_t)words.size();
            ok = ok && appendGpuBlock(&words);
            if (ok && lobes) {
                // The device reads a 2D table's lobe entries at the plain table's indices, as
                // lookupPlain() does, and blends every block's meshes vertex for vertex.
                const auto sameShape = [this](const LensTable& t) {
                    return (t._meshN == _meshN) && (t._fieldGrid == _fieldGrid) && (!_fieldGrid || ((t._u.size() == _u.size()) && (t._field.size() == _field.size()) && (t._perU == _perU)));
                };
                ok = sameShape(*_lobeCos) && sameShape(*_lobeSin);
                words[G::kHdrCos] = (uint32_t)words.size();
                ok = ok && _lobeCos->appendGpuBlock(&words);
                words[G::kHdrSin] = (uint32_t)words.size();
                ok = ok && _lobeSin->appendGpuBlock(&words);
            }
            if (ok && phase) {
                const Optics::PupilPhase& image = terms.phase;
                words[G::kHdrPhaseStrength] = floatWord(image.strength);
                words[G::kHdrPhaseSize] = floatWord(image.size);
                words[G::kHdrPhaseMean] = floatWord(image.mean);
                words[G::kHdrPhaseWidth] = (uint32_t)image.width;
                words[G::kHdrPhaseHeight] = (uint32_t)image.height;
                words[G::kHdrPhaseImage] = appendFloats(&words, image.image->data(), (size_t)image.width * (size_t)image.height);
            }
            ok = ok && (words.size() <= (size_t)UINT32_MAX);
            LensTableGpuLayout& layout = _gpuLayout->layout;
            if (ok) {
                words[G::kHdrWords] = (uint32_t)words.size();
                layout.hash = XXH3_64bits(words.data(), words.size() * sizeof(uint32_t));
                layout.words = std::move(words);
            }
        });

        return _gpuLayout->layout;
    }

} // namespace LensTrace
} // namespace Natron
