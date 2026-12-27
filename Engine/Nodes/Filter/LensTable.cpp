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
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <thread>
#include <vector>

#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"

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
            // Returns the ray's direction at the sensor, dx / dz and dy / dz, as the landing: how far
            // the landing moves for each mm the sensor plane moves along the axis.
            bool slope = false;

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
                hit->position = slope ? Vec3 { r.ray.direction.x / r.ray.direction.z, r.ray.direction.y / r.ray.direction.z, sensorZ }
                                      : Vec3 { r.ray.position.x + t * r.ray.direction.x, r.ray.position.y + t * r.ray.direction.y, sensorZ };
                hit->blocked = r.vignettedBy;
                if (turned()) {
                    const Vec3 p = hit->position;
                    hit->position = Vec3 { cosine * p.x + sine * p.y, -sine * p.x + cosine * p.y, p.z };
                }

                return true;
            }
        };

        // Rays a side of the grid that finds where the bundle enters the lens, and of the bake's grid.
        constexpr int kCoarseGrid = 56;
        // The bake's rays reach past the stop so the spot mesh's rim cells and the rim outline have
        // rays to aim from.
        constexpr double kBakeReach = RimOutline::kReach;

        // How near its image height a chief ray has to land. Two searches that stop at different
        // points inside this must still draw the same kernel, and at the edge of a wide lens's
        // image circle 1e-4 is too coarse for that.
        constexpr double kImageHeightToleranceMm = 1e-6;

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
            Channel channel;
            // Set by the caller: the sampler leaves the pupil terms out of the field maps.
            bool plain = false;
            // False when the bundle is not mirror symmetric in y (an anamorphic lens off its axes),
            // and every row of the grid was traced.
            bool symmetric = true;
        };

        // One ray of a grid: where it crosses the stop (stop radii), where it lands relative to the
        // chief ray (mm) and the rims it crosses outside.
        struct GridRay {
            double sx = 0., sy = 0., hx = 0., hy = 0., qx = 0., qy = 0.;
            std::uint64_t blk = 0;
        };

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
                    const double fx = cx + hx * (2. * (gx + 0.5) / n - 1.);
                    double fy = hy * (2. * (gy + 0.5) / n - 1.);
                    if (full) {
                        fy += cy;
                    }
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

        // The ray from the object point through front-plane point (fx, fy): where it crosses the stop
        // and where it lands relative to the chief ray.
        bool
        traceFront(const PointRays& pr,
                   double fx,
                   double fy,
                   double s[2],
                   double h[2],
                   std::uint64_t* blocked = nullptr,
                   double q[2] = nullptr)
        {
            SensorHit hit;
            if (!pr.channel.trace(pr.origin, normalised(Vec3 { fx - pr.origin.x, fy - pr.origin.y, 0. - pr.origin.z }), &hit)) {
                return false;
            }
            s[0] = hit.stopX;
            s[1] = hit.stopY;
            h[0] = hit.position.x - pr.chiefX;
            h[1] = hit.position.y - pr.chiefY;
            if (q) {
                q[0] = hit.frontX;
                q[1] = hit.frontY;
            }
            if (blocked) {
                *blocked = hit.blocked;
            }

            return true;
        }

        // Broyden on the front-plane point f until its ray crosses the stop at (tx, ty); h is where that
        // ray lands. J0, d(stop)/d(front) row by row, is the grid's local estimate, so most aims take
        // one or two rays; without one, and wherever it stops converging, J is by finite differences.
        // A step whose ray fails is halved. *blocked gets the rims the returned ray misses and q the
        // first-surface crossing of the returned ray.
        bool
        aimAtStop(const PointRays& pr,
                  double tx,
                  double ty,
                  const double J0[4],
                  double f[2],
                  double h[2],
                  std::uint64_t* blocked = nullptr,
                  double q[2] = nullptr)
        {
            // In stop radii. A rim crossing can lie 1e-3 of a mesh step from the ray it is aimed from,
            // and its landing is extrapolated over the whole step, so tol is far below that distance.
            const double tol = 1e-6;
            // Where the stop crossing turns back near the edge of the glass, a target can be just out
            // of reach; the nearest ray found stands in for it when it is this close.
            const double nearTol = 1e-3;
            double s[2];
            std::uint64_t blk = 0;
            double front[2] = { 0., 0. };
            if (!traceFront(pr, f[0], f[1], s, h, &blk, front)) {
                return false;
            }
            double J[4];
            const auto differences = [&]() {
                const double eps[2] = { 0.25 * pr.cellX, 0.25 * pr.cellY };
                for (int a = 0; a < 2; ++a) {
                    double e = eps[a], sd[2], hd[2];
                    bool ok = traceFront(pr, f[0] + (a == 0 ? e : 0.), f[1] + (a == 1 ? e : 0.), sd, hd);
                    if (!ok) {
                        e = -e;
                        ok = traceFront(pr, f[0] + (a == 0 ? e : 0.), f[1] + (a == 1 ? e : 0.), sd, hd);
                    }
                    if (!ok) {
                        return false;
                    }
                    J[a] = (sd[0] - s[0]) / e;
                    J[2 + a] = (sd[1] - s[1]) / e;
                }

                return true;
            };
            bool fresh = !J0;
            if (J0) {
                std::copy(J0, J0 + 4, J);
            } else if (!differences()) {
                return false;
            }
            struct AimedRay {
                double f[2], h[2], front[2];
                std::uint64_t blocked;
                double res;
            };
            AimedRay best = { { f[0], f[1] }, { h[0], h[1] }, { front[0], front[1] }, blk, 1e30 };
            const auto finish = [&]() {
                if (!(best.res < nearTol)) {
                    return false;
                }
                std::copy(best.f, best.f + 2, f);
                std::copy(best.h, best.h + 2, h);
                if (blocked) {
                    *blocked = best.blocked;
                }
                if (q) {
                    std::copy(best.front, best.front + 2, q);
                }

                return true;
            };
            double lastRes = 1e30, taken = 1.;
            for (int it = 0; it < 12; ++it) {
                const double rx = tx - s[0], ry = ty - s[1];
                const double res = std::fabs(rx) + std::fabs(ry);
                if (res < best.res) {
                    best = { { f[0], f[1] }, { h[0], h[1] }, { front[0], front[1] }, blk, res };
                }
                if (res < tol) {
                    return finish();
                }
                // A failed trace halves the step, and on a flat stop that leaves half the residual; judging
                // against the step taken keeps rounding from deciding whether the search stops.
                if (res > (1. - 0.5 * taken) * lastRes) {
                    if (fresh || !differences()) {
                        return finish();
                    }
                    fresh = true;
                }
                lastRes = res;
                const double det = J[0] * J[3] - J[1] * J[2];
                if (!(std::fabs(det) > 1e-300)) {
                    return finish();
                }
                double dx = (J[3] * rx - J[1] * ry) / det, dy = (-J[2] * rx + J[0] * ry) / det;
                bool moved = false;
                taken = 1.;
                for (int b = 0; b < 8 && !moved; ++b) {
                    double s2[2], h2[2];
                    std::uint64_t b2 = 0;
                    double q2[2];
                    if (traceFront(pr, f[0] + dx, f[1] + dy, s2, h2, &b2, q2)) {
                        const double ds[2] = { s2[0] - s[0], s2[1] - s[1] };
                        const double n2 = dx * dx + dy * dy;
                        if (n2 > 0.) {
                            const double ex = (ds[0] - (J[0] * dx + J[1] * dy)) / n2, ey = (ds[1] - (J[2] * dx + J[3] * dy)) / n2;
                            J[0] += ex * dx;
                            J[1] += ex * dy;
                            J[2] += ey * dx;
                            J[3] += ey * dy;
                        }
                        f[0] += dx;
                        f[1] += dy;
                        s[0] = s2[0];
                        s[1] = s2[1];
                        h[0] = h2[0];
                        h[1] = h2[1];
                        front[0] = q2[0];
                        front[1] = q2[1];
                        blk = b2;
                        moved = true;
                    } else {
                        dx *= 0.5;
                        dy *= 0.5;
                        taken *= 0.5;
                    }
                }
                if (!moved) {
                    return finish();
                }
            }

            return finish();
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
                   double y,
                   double inner = 0.)
        {
            if (x * x + y * y > 1.) {
                return false;
            }
            const double dx = x - rim.cx;

            return !rim.cuts || dx * dx + y * y < inner * inner || rim.edge(x, y) >= 0.;
        }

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
            // d(stop)/d(front) at grid ray i, from its neighbours, laid out as aimAtStop's J0.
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
            // Whether the ray through stop point (x, y) passes every rim; f is the front-plane point to
            // start from, or NaN for the nearest grid ray's estimate, and gets the aimed one.
            const auto passes = [&](double x, double y, double f[2]) {
                double dist, J[4];
                const int i = nearest(x, y, &dist);
                const bool haveJ = i >= 0 && jacobianAt(i, J);
                if (std::isnan(f[0])) {
                    if (i < 0) {
                        return false;
                    }
                    f[0] = pr.fx[i];
                    f[1] = pr.fy[i];
                    if (haveJ) {
                        const double det = J[0] * J[3] - J[1] * J[2];
                        const double rx = x - pr.sx[i], ry = y - pr.sy[i];
                        f[0] += (J[3] * rx - J[1] * ry) / det;
                        f[1] += (-J[2] * rx + J[0] * ry) / det;
                    }
                }
                double h[2];
                std::uint64_t blk = 0;
                if (!aimAtStop(pr, x, y, haveJ ? J : nullptr, f, h, &blk)) {
                    f[0] = f[1] = std::numeric_limits<double>::quiet_NaN();

                    return false;
                }

                return blk == 0;
            };
            const double nan = std::numeric_limits<double>::quiet_NaN();
            // The centre: the passing rays' centroid, which a rim's cut, near a disc's, leaves inside.
            out->cx = sum / nPass;
            {
                double f[2] = { nan, nan };
                if (!passes(out->cx, 0., f)) {
                    int best = -1;
                    for (int i = 0; i < G * G; ++i) {
                        if (pr.val[i] && !pr.blk[i] && pr.sx[i] * pr.sx[i] + pr.sy[i] * pr.sy[i] <= 1. && (best < 0 || std::fabs(pr.sy[i]) < std::fabs(pr.sy[best]))) {
                            best = i;
                        }
                    }
                    out->cx = pr.sx[best];
                    f[0] = f[1] = nan;
                    if (!passes(out->cx, 0., f)) {
                        std::fill(out->r, out->r + RimOutline::kSamples, 0.f);
                        std::fill(out->rLow, out->rLow + RimOutline::kSamples, 0.f);

                        return;
                    }
                }
            }
            // The march's step and the bracket's width, in stop radii: the grid's rays are about 0.05
            // apart in the stop.
            const double step = 0.02, width = 0.08;
            const double pi = 3.14159265358979323846;
            // Along direction (dx, dy) from the centre: where the first rim cuts.
            const auto radiusAlong = [&](double dx, double dy) -> double {
                const double b = out->cx * dx;
                const double cap = -b + std::sqrt(std::max(0., b * b - (out->cx * out->cx - reach * reach)));
                const auto at = [&](double l, double f[2]) {
                    return passes(out->cx + l * dx, l * dy, f);
                };
                // The first point along the direction whose nearest grid ray is blocked, or that has
                // none near.
                double hi = cap;
                bool marked = false;
                for (double l = step; l < cap; l += step) {
                    double dist;
                    const int i = nearest(out->cx + l * dx, l * dy, &dist);
                    if (i < 0 || dist > 2. * width || pr.blk[i]) {
                        hi = l;
                        marked = true;
                        break;
                    }
                }
                double lo = -1.;
                double fLo[2] = { nan, nan }, fHi[2] = { nan, nan };
                if (!marked) {
                    if (at(cap, fHi)) {
                        return cap;
                    }
                } else {
                    bool open = false;
                    while (at(hi, fHi)) {
                        lo = hi;
                        std::copy(fHi, fHi + 2, fLo);
                        if (hi >= cap) {
                            open = true;
                            break;
                        }
                        hi = std::min(cap, hi + width);
                    }
                    if (open) {
                        return cap;
                    }
                }
                if (lo < 0.) {
                    lo = std::max(0., hi - width);
                    while (!at(lo, fLo)) {
                        hi = lo;
                        std::copy(fLo, fLo + 2, fHi);
                        fLo[0] = fLo[1] = nan;
                        if (lo <= 0.) {
                            break;
                        }
                        lo = std::max(0., lo - width);
                    }
                    if (hi <= 0.) {
                        return 0.;
                    }
                }
                // Down to 0.0025 stop radii, well under a pixel of the largest kernels.
                for (int it = 0; it < 5; ++it) {
                    const double mid = 0.5 * (lo + hi);
                    double f[2] = { nan, nan };
                    if (!std::isnan(fLo[0]) && !std::isnan(fHi[0])) {
                        f[0] = 0.5 * (fLo[0] + fHi[0]);
                        f[1] = 0.5 * (fLo[1] + fHi[1]);
                    }
                    if (at(mid, f)) {
                        lo = mid;
                        std::copy(f, f + 2, fLo);
                    } else {
                        hi = mid;
                        std::copy(f, f + 2, fHi);
                    }
                }

                return lo;
            };
            for (int k = 0; k < RimOutline::kSamples; ++k) {
                const double t = pi * k / (RimOutline::kSamples - 1);
                const double dx = std::cos(t), dy = std::sin(t);
                const double r = radiusAlong(dx, dy);
                out->r[k] = (float)r;
                out->rLow[k] = pr.symmetric ? (float)r : (float)radiusAlong(dx, -dy);
            }
        }

        // The spot mesh: where a ray aimed at each vertex's stop point lands. Interpolating the grid's
        // rays instead overshoots the marginal rays wherever spherical aberration steepens towards the
        // rim. A vertex outside the stop holds the hit at the rim point in its direction, so the cells
        // the rim crosses reach no further than the marginal rays; vertices of cells wholly outside
        // are left out. The grid's quads, inverted bilinearly, give the first aim; a vertex they miss
        // starts from a solved neighbour, and one no ray reaches stays missing.
        void
        traceMesh(const PointRays& pr,
                  const RimOutline& rim,
                  int meshN,
                  std::vector<float>* mesh,
                  std::vector<float>* footprint = nullptr)
        {
            const double meshStep = 2. / (meshN - 1);
            const double nan = std::numeric_limits<double>::quiet_NaN();
            const int nV = meshN * meshN;
            mesh->assign(2 * nV, std::numeric_limits<float>::quiet_NaN());
            if (footprint) {
                footprint->assign(2 * nV, std::numeric_limits<float>::quiet_NaN());
            }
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
            const auto mirror = [&](std::vector<float>* values, std::vector<double>* fronts, std::vector<float>* feet) {
                if (!pr.symmetric) {
                    return;
                }
                for (int j = 0; j < meshN - 1 - half; ++j) {
                    for (int i = 0; i < meshN; ++i) {
                        const int v = j * meshN + i, w = (meshN - 1 - j) * meshN + i;
                        (*values)[2 * v] = (*values)[2 * w];
                        (*values)[2 * v + 1] = -(*values)[2 * w + 1];
                        if (feet) {
                            (*feet)[2 * v] = (*feet)[2 * w];
                            (*feet)[2 * v + 1] = -(*feet)[2 * w + 1];
                        }
                        if (fronts) {
                            (*fronts)[2 * v] = (*fronts)[2 * w];
                            (*fronts)[2 * v + 1] = -(*fronts)[2 * w + 1];
                        }
                    }
                }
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
                    if (j < half) {
                        continue;
                    }
                    double f[2];
                    if (!meshAt(guess.data(), meshN, tgt[2 * v], tgt[2 * v + 1], &f[0], &f[1])) {
                        if (std::isnan(guess[2 * v])) {
                            continue;
                        }
                        f[0] = guess[2 * v];
                        f[1] = guess[2 * v + 1];
                    }
                    double h[2], q[2];
                    if (aimAtStop(pr, tgt[2 * v], tgt[2 * v + 1], jacobian(v), f, h, nullptr, q)) {
                        front[2 * v] = f[0];
                        front[2 * v + 1] = f[1];
                        (*mesh)[2 * v] = (float)h[0];
                        (*mesh)[2 * v + 1] = (float)h[1];
                        if (footprint) {
                            (*footprint)[2 * v] = (float)q[0];
                            (*footprint)[2 * v + 1] = (float)q[1];
                        }
                    }
                }
            }
            mirror(mesh, &front, footprint);
            std::vector<unsigned char> tried(nV, 0);
            for (int sweep = 0; sweep < 3; ++sweep) {
                bool grew = false;
                for (int v = half * meshN; v < nV; ++v) {
                    if (std::isnan(tgt[2 * v]) || !std::isnan(front[2 * v]) || tried[v]) {
                        continue;
                    }
                    const int i = v % meshN, j = v / meshN;
                    const int nb[4] = { i > 0 ? v - 1 : -1, i + 1 < meshN ? v + 1 : -1, j > 0 ? v - meshN : -1, j + 1 < meshN ? v + meshN : -1 };
                    for (const int n : nb) {
                        if (n < 0 || std::isnan(front[2 * n])) {
                            continue;
                        }
                        tried[v] = 1;
                        double f[2] = { front[2 * n], front[2 * n + 1] }, h[2], q[2];
                        if (aimAtStop(pr, tgt[2 * v], tgt[2 * v + 1], jacobian(n), f, h, nullptr, q)) {
                            front[2 * v] = f[0];
                            front[2 * v + 1] = f[1];
                            (*mesh)[2 * v] = (float)h[0];
                            (*mesh)[2 * v + 1] = (float)h[1];
                            if (footprint) {
                                (*footprint)[2 * v] = (float)q[0];
                                (*footprint)[2 * v + 1] = (float)q[1];
                            }
                            grew = true;
                        }
                        break;
                    }
                }
                mirror(mesh, &front, footprint);
                if (!grew) {
                    break;
                }
            }
            // A vertex outside the stop or the rim outline is only ever reached partway along its edges,
            // where the nearer of the two crosses them, so its value is set for the edges from inside
            // neighbours to reach the traced crossing there. Holding the crossing's hit itself would
            // pull the outermost ring of the spot in wherever the edge cuts a cell rather than passing
            // through a vertex. Only the inside neighbour's ray is aimed, so a vertex whose own ray
            // cannot be traced, as past a heavy vignetting cut, is set all the same: left missing, its
            // cells would drop out whole and the spot's edge would step along the mesh.
            std::vector<float> rimmed(*mesh);
            std::vector<float> rimmedFeet;
            if (footprint) {
                rimmedFeet = *footprint;
            }
            for (int v = half * meshN; v < nV; ++v) {
                const int i = v % meshN, j = v / meshN;
                const double vx = -1. + i * meshStep, vy = -1. + j * meshStep;
                if (std::isnan(tgt[2 * v]) || insideStop(rim, vx, vy)) {
                    continue;
                }
                const int nb[4] = { i > 0 ? v - 1 : -1, i + 1 < meshN ? v + 1 : -1, j > 0 ? v - meshN : -1, j + 1 < meshN ? v + meshN : -1 };
                double sum[2] = { 0., 0. }, feet[2] = { 0., 0. };
                int n = 0;
                for (const int m : nb) {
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
                    if (!(t > 1e-3)) {
                        continue;
                    }
                    double f[2] = { front[2 * m], front[2 * m + 1] }, h[2], q[2];
                    if (!aimAtStop(pr, mx + t * dx, my + t * dy, jacobian(m), f, h, nullptr, q)) {
                        continue;
                    }
                    for (int c = 0; c < 2; ++c) {
                        const double a = (*mesh)[2 * m + c];
                        sum[c] += a + (h[c] - a) / t;
                        if (footprint) {
                            const double b = (*footprint)[2 * m + c];
                            feet[c] += b + (q[c] - b) / t;
                        }
                    }
                    ++n;
                }
                if (n > 0) {
                    rimmed[2 * v] = (float)(sum[0] / n);
                    rimmed[2 * v + 1] = (float)(sum[1] / n);
                    if (footprint) {
                        rimmedFeet[2 * v] = (float)(feet[0] / n);
                        rimmedFeet[2 * v + 1] = (float)(feet[1] / n);
                    }
                }
            }
            mirror(&rimmed, nullptr, footprint ? &rimmedFeet : nullptr);
            mesh->swap(rimmed);
            if (footprint) {
                footprint->swap(rimmedFeet);
            }
        }

        // Continues a spot mesh past its own cut, one ring of vertices at a time, each the mean of its
        // neighbours' linear extrapolations. Its light is cut away here, but lookup() blends the entry
        // with neighbours whose cut lies further out; were these vertices missing, the blend would
        // take the neighbour's vertex alone and fold the spot along a staircase of cells. Only
        // vertices within two of one inside an outline in lit are set, so the far stop stays missing
        // and the kernel's window doesn't grow with it.
        void
        extendMesh(std::vector<float>* mesh,
                   int meshN,
                   const RimOutline& own,
                   const std::vector<const RimOutline*>& lit,
                   std::vector<float>* feet = nullptr)
        {
            const double meshStep = 2. / (meshN - 1);
            const double reach = 1. + std::sqrt(2.) * meshStep;
            const int nV = meshN * meshN;
            std::vector<unsigned char> open(nV, 0);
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
                        const double ax = -1. + a * meshStep, ay = -1. + b * meshStep;
                        for (const RimOutline* r : lit) {
                            if (insideStop(*r, ax, ay)) {
                                open[v] = 1;
                                any = true;
                                break;
                            }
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

        // Area IoU, on a 64 x 64 grid over both, of where the stop inside the rim outline lands through
        // the outline's map at thin-lens radius rThin and through the mesh. Both are drawn by the same
        // stop samples, so their edges are rasterised alike. *draws is false when the mesh holds none
        // of the stop. Where it misses part of the stop no ray reaches, so that part stays dark.
        double
        meshAgreement(const TracedKernel& k,
                      double rThin,
                      const std::vector<float>& mesh,
                      int meshN,
                      bool* draws)
        {
            const int S = 160, G = 64;
            const double inner = k.rim.inner();
            std::vector<double> pts;
            pts.reserve(4 * S * S);
            int missing = 0, inside = 0;
            for (int j = 0; j < S; ++j) {
                for (int i = 0; i < S; ++i) {
                    const double x = -1. + 2. * (i + 0.5) / S, y = -1. + 2. * (j + 0.5) / S;
                    if (!insideStop(k.rim, x, y, inner)) {
                        continue;
                    }
                    ++inside;
                    double mx, my;
                    if (!meshAt(mesh.data(), meshN, x, y, &mx, &my)) {
                        ++missing;
                        continue;
                    }
                    pts.push_back(rThin * (k.a[0] * x + k.a[1] * y + k.shift));
                    pts.push_back(rThin * (k.a[2] * x + k.a[3] * y));
                    pts.push_back(mx);
                    pts.push_back(my);
                }
            }
            *draws = missing < inside;
            if (pts.empty()) {
                return 1.;
            }
            double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
            for (size_t i = 0; i < pts.size(); i += 2) {
                x0 = std::min(x0, pts[i]);
                x1 = std::max(x1, pts[i]);
                y0 = std::min(y0, pts[i + 1]);
                y1 = std::max(y1, pts[i + 1]);
            }
            const double sx = G / std::max(1e-12, x1 - x0) * (1. - 1e-9), sy = G / std::max(1e-12, y1 - y0) * (1. - 1e-9);
            std::vector<unsigned char> cover(G * G, 0);
            for (size_t i = 0; i < pts.size(); i += 4) {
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

        // A spot mesh's reach in mm from the chief ray, rInfMm to the thin-lens radius at infinity:
        // within it, at every lens character, the kernel keeps all but the fraction tail of the light
        // through the round stop inside k's rim outline, which at character ch cuts stop point s where
        // it cuts ch s. Below full character the kernel's halo is (1 - ch) r plus the reach times
        // (1 - (1 - ch) / sqrt(2)), r the thin-lens radius (BokehKernel::tracedExtent()), and a stop
        // point lands within (1 - ch) r + ch |m| of the centre, m its mesh offset in thin-lens radii at
        // infinity, so at ch the halo cuts only points whose |m| passes the reach times
        // (1 - (1 - ch) / sqrt(2)) / ch, whatever r. The cut leaves the least light at ch = 1, so the
        // tail is counted against that. The kernel splats the same stop points through the same
        // cells, so outlying vertices that carry no light leave the reach alone.
        double
        meshEnergyReach(const TracedKernel& k,
                        int n,
                        double tail)
        {
            struct Cell {
                double bound;
                int ci, cj;
            };
            const std::vector<float>& mesh = k.mesh;
            const double step = 2. / (n - 1);
            const int m = kReachSamples;
            // A landing's distance is the length of a bilinear blend of the cell's corners, so the
            // farthest corner bounds the cell: cells are visited farthest first, and only until no
            // nearer one can change the reach.
            std::vector<Cell> cells;
            size_t landings = 0;
            size_t lit = 0;
            for (int cj = 0; cj + 1 < n; ++cj) {
                for (int ci = 0; ci + 1 < n; ++ci) {
                    const double x0 = -1. + ci * step, y0 = -1. + cj * step;
                    if (!cellMeetsStop(x0, y0, step)) {
                        continue;
                    }
                    const size_t id[4] = { (size_t)cj * n + ci, (size_t)cj * n + ci + 1, (size_t)(cj + 1) * n + ci, (size_t)(cj + 1) * n + ci + 1 };
                    bool valid = true;
                    double bound = 0.;
                    for (size_t v : id) {
                        valid = valid && !std::isnan(mesh[2 * v]) && !std::isnan(mesh[2 * v + 1]);
                        bound = std::max(bound, std::hypot((double)mesh[2 * v], (double)mesh[2 * v + 1]));
                    }
                    if (!valid) {
                        continue;
                    }
                    cells.push_back({ bound, ci, cj });
                    for (int b = 0; b < m; ++b) {
                        const double sy = y0 + (b + 0.5) / m * step;
                        for (int a = 0; a < m; ++a) {
                            const double sx = x0 + (a + 0.5) / m * step;
                            if (sx * sx + sy * sy > 1.) {
                                continue;
                            }
                            ++landings;
                            // The cut's light only sets how many landings the tail may leave out, a
                            // handful at most, so every other point a side counts it.
                            if (k.rim.cuts && (((a | b) & 1) == 0)) {
                                lit += k.rim.edge(sx, sy) >= 0.;
                            }
                        }
                    }
                }
            }
            if (landings == 0) {
                return 0.;
            }
            // A cut that leaves no light is dropped, as the kernel then drops it.
            const bool cuts = k.rim.cuts && (lit > 0);
            const size_t kept = (size_t)std::floor(tail * (cuts ? 4 * lit : landings)) + 1;
            std::sort(cells.begin(), cells.end(), [](const Cell& p, const Cell& q) { return p.bound > q.bound; });
            double reach = 0.;
            // Without a cut, a lower character only shrinks the reach.
            for (const double ch : kReachCharacters) {
                std::vector<double> top;
                for (const Cell& c : cells) {
                    if ((top.size() == kept) && (c.bound <= top.front())) {
                        break;
                    }
                    const double x0 = -1. + c.ci * step, y0 = -1. + c.cj * step;
                    const size_t id[4] = { (size_t)c.cj * n + c.ci, (size_t)c.cj * n + c.ci + 1, (size_t)(c.cj + 1) * n + c.ci, (size_t)(c.cj + 1) * n + c.ci + 1 };
                    for (int b = 0; b < m; ++b) {
                        const double be = (b + 0.5) / m;
                        for (int a = 0; a < m; ++a) {
                            const double al = (a + 0.5) / m;
                            const double sx = x0 + al * step, sy = y0 + be * step;
                            if ((sx * sx + sy * sy > 1.) || (cuts && !(k.rim.edge(ch * sx, ch * sy) >= 0.))) {
                                continue;
                            }
                            const double w[4] = { (1. - al) * (1. - be), al * (1. - be), (1. - al) * be, al * be };
                            double px = 0., py = 0.;
                            for (int q = 0; q < 4; ++q) {
                                px += w[q] * mesh[2 * id[q]];
                                py += w[q] * mesh[2 * id[q] + 1];
                            }
                            const double r = std::hypot(px, py);
                            if (top.size() < kept) {
                                top.push_back(r);
                                std::push_heap(top.begin(), top.end(), std::greater<double>());
                            } else if (r > top.front()) {
                                std::pop_heap(top.begin(), top.end(), std::greater<double>());
                                top.back() = r;
                                std::push_heap(top.begin(), top.end(), std::greater<double>());
                            }
                        }
                    }
                }
                const double r = top.empty() ? 0. : top.front();
                reach = std::max(reach, r * ch / (1. - (1. - ch) / std::sqrt(2.)));
                if (!cuts) {
                    break;
                }
            }

            return reach;
        }

    } // namespace

    struct LensTableBuilder {
        static void fitKernel(const PointRays& pr, double rThinMm, int rings, TracedKernel* k);
    };

    void
    LensTableBuilder::fitKernel(const PointRays& pr,
                                double rThinMm,
                                int rings,
                                TracedKernel* k)
    {
        const std::vector<double>&sx = pr.sx, &sy = pr.sy, &hx = pr.hx, &hy = pr.hy;
        const std::vector<std::uint64_t>& blocked = pr.blk;
        const std::vector<unsigned char>& valid = pr.val;

        // 1. Affine map stop -> sensor by least squares over the rays that get through. A ray a rim
        // blocks is traced on regardless and lands anywhere, so it stays out of the fit.
        double S[3][3] = { { 0 } }, Bx[3] = { 0 }, By[3] = { 0 };
        int nIn = 0, nFit = 0;
        for (size_t i = 0; i < sx.size(); ++i) {
            if (!valid[i] || sx[i] * sx[i] + sy[i] * sy[i] > 1.) {
                continue;
            }
            ++nIn;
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
            ++nFit;
        }
        *k = TracedKernel();
        if (nFit < 12 || !(std::fabs(rThinMm) > 1e-12)) {
            return;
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
        const double bx = px[2];
        const double det = A[0] * A[3] - A[1] * A[2];
        if (!(std::fabs(det) > 1e-18)) {
            return;
        }
        const double inv[4] = { A[3] / det, -A[1] / det, -A[2] / det, A[0] / det };

        // 2. Radial profile: where the passing rays land in the affine frame, where q = 1 is the stop
        // rim under a perfect lens. Spherical aberration bunches them at the rim on one side of focus.
        std::vector<double> q;
        q.reserve(nIn);
        int nPass = 0;
        for (size_t i = 0; i < sx.size(); ++i) {
            if (!valid[i] || sx[i] * sx[i] + sy[i] * sy[i] > 1.) {
                continue;
            }
            if (blocked[i]) {
                continue;
            }
            ++nPass;
            const double ex = hx[i] - bx, ey = hy[i] - py[2];
            const double ux = inv[0] * ex + inv[1] * ey, uy = inv[2] * ex + inv[3] * ey;
            q.push_back(std::sqrt(ux * ux + uy * uy));
        }
        k->energy = (double)nPass / nIn;
        double qm = 1.;
        if (!q.empty()) {
            std::vector<double> qs = q;
            const size_t i98 = std::min(qs.size() - 1, (size_t)(0.98 * (qs.size() - 1)));
            std::nth_element(qs.begin(), qs.begin() + i98, qs.end());
            qm = std::clamp(qs[i98], 1., 1.6);
        }
        const int nb = rings;
        std::vector<double> cntQ(nb, 0.), cntS(nb, 0.), allS(nb, 0.);
        for (size_t i = 0, j = 0; i < sx.size(); ++i) {
            if (!valid[i]) {
                continue;
            }
            const double rs = std::sqrt(sx[i] * sx[i] + sy[i] * sy[i]);
            if (rs > 1.) {
                continue;
            }
            const int bs = std::min(nb - 1, (int)(rs / qm * nb));
            allS[bs] += 1.;
            if (blocked[i]) {
                continue;
            }
            cntS[bs] += 1.;
            cntQ[std::min(nb - 1, (int)(q[j++] / qm * nb))] += 1.;
        }
        // Density per annulus area, corrected for the part of each annulus the rims remove.
        // Regularised: the kernel changes from pixel to pixel, so a noisy or extreme profile shows as
        // uneven coverage where neighbouring pixels use different entries. Near a line focus the
        // affine map is nearly singular and q means little, so the profile is uniform there.
        double prof[TracedKernel::kMaxRings];
        const double nA2 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2] + A[3] * A[3];
        const bool degenerate = std::fabs(det) < 0.05 * nA2 || q.size() < 200;
        for (int b = 0; b < nb; ++b) {
            const double area = ((b + 1.) * (b + 1.) - (double)b * b) / (nb * nb);
            const double kept = allS[b] > 0. ? cntS[b] / allS[b] : 1.;
            prof[b] = degenerate ? 1. : cntQ[b] / area / std::max(0.15, kept);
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
        traceOutline(pr, &k->rim);

        // Centre of the drawn outline: a centre that moves with depth and field leaves uneven
        // coverage wherever its rate of change steps, so callers keep each kernel centred on it.
        {
            double sw = 0., swx = 0.;
            const int g = 64;
            const double inner = k->rim.inner();
            for (int gy = 0; gy < g; ++gy) {
                for (int gx = 0; gx < g; ++gx) {
                    const double x = 2. * (gx + 0.5) / g - 1., y = 2. * (gy + 0.5) / g - 1.;
                    if (!insideStop(k->rim, x, y, inner)) {
                        continue;
                    }
                    const double rr = std::sqrt(x * x + y * y);
                    const double d = k->density[std::min(nb - 1, (int)(rr * nb))];
                    sw += d;
                    swx += d * x;
                }
            }
            k->centroid = sw > 0. ? swx / sw : 0.;
        }

        // 4. Relative to the thin-lens radius; the outline grows by qm so the profile fits inside.
        for (int i = 0; i < 4; ++i) {
            k->a[i] = A[i] * qm / rThinMm;
        }
        k->shift = bx / rThinMm;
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

    namespace {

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
            // The x-z meridian's, the same as the y-z ones unless aniso.
            double zEPX = 0.;
            double focalX = 0.;
            double S = 0.;
            double zBest = 0.;
        };

        bool
        focusBuild(const Optics::Prescription& lens,
                   const Optics::GlassCatalogue& catalogue,
                   const LensTableParams& params,
                   FocusedBuild* out,
                   std::string* error)
        {
            LensTableParams p = params;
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
            std::vector<double> wavelengths;
            if (p.colour) {
                wavelengths = { p.wavelengthNm[0], p.wavelengthNm[1], p.wavelengthNm[2] };
            } else {
                wavelengths = { p.wavelengthNm[1] };
            }

            // Focal length, entrance pupil and focus come from the paraxial trace at the green
            // wavelength, so that focus and the traced green channel agree.
            std::vector<double> greenIor;
            {
                const Optics::TraceSystem media(design, catalogue, p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
                for (size_t i = 0; i < design.surfaces.size(); ++i) {
                    greenIor.push_back(media.ior((int)i, 0));
                }
            }
            std::string why;
            Optics::ParaxialFacts unitFacts;
            if (!Optics::paraxialFacts(design, &unitFacts, &why, greenIor)) {
                return fail(why);
            }
            if (!(unitFacts.effectiveFocalLength > 0.)) {
                return fail("the lens does not focus parallel light (diverging, or bad data)");
            }
            Optics::Prescription work = scaled(design, p.focalLengthMm / unitFacts.effectiveFocalLength);
            Optics::ParaxialFacts facts;
            if (!Optics::paraxialFacts(work, &facts, &why, greenIor)) {
                return fail(why);
            }
            const double maxStop = work.surfaces[stop].semiDiameter;
            if (!(maxStop > 0.) || !(facts.entrancePupilSemiDiameter > 0.)) {
                return fail("the aperture stop has no semi-diameter");
            }

            double squeeze = 1.;
            // An anamorphic lens's x-z entrance pupil can sit tens of mm from its y-z one: a chief ray
            // in x aimed at the y-z pupil misses the stop by more than its radius, and far enough off
            // axis misses a surface outright.
            double zEPX = facts.entrancePupilZ, focalX = p.focalLengthMm;
            if (aniso) {
                if (!Optics::squeeze(work, &squeeze, &why, greenIor)) {
                    return fail(why);
                }
                if (!(squeeze > 0.)) {
                    return fail("the lens does not focus parallel light in x (diverging, or bad data)");
                }
                Optics::ParaxialFacts factsX;
                if (!Optics::paraxialFacts(work, &factsX, &why, greenIor, Optics::Meridian::XZ)) {
                    return fail(why);
                }
                zEPX = factsX.entrancePupilZ;
                focalX = factsX.effectiveFocalLength;
            }

            // Iris: entrance pupil radius f / 2N, mapped to the stop by the paraxial pupil ratio.
            const double ratio = maxStop / facts.entrancePupilSemiDiameter;
            double stopR = p.focalLengthMm / (2. * std::max(0.1, p.fNumber)) * ratio;
            const double widestF = p.focalLengthMm / (2. * maxStop / ratio);
            stopR = std::min(stopR, maxStop);
            const double fNumber = p.focalLengthMm / (2. * stopR / ratio);
            const double frontSemi = work.surfaces[0].semiDiameter;
            work.surfaces[stop].semiDiameter = stopR;

            const std::vector<Optics::SurfaceLayout> layout = work.layout();
            const double lastZ = layout.back().vertexZ;
            double maxSemi = 0.;
            for (const Optics::Surface& s : work.surfaces) {
                maxSemi = std::max(maxSemi, s.semiDiameter);
            }
            auto system = std::make_shared<Optics::TraceSystem>(work, catalogue, p.glassVendor, p.abbeOffset, wavelengths);
            // Past any last-surface sag, so the trace never ends behind its own last hit; hits are
            // projected back to the sensor plane along the exit ray.
            system->setImagePlaneZ(lastZ + maxSemi + 1.);
            const std::shared_ptr<const Optics::TraceSystem> shared = system;

            Channel g;
            g.system = shared;
            g.wavelength = p.colour ? 1 : 0;
            g.stopRadius = stopR;
            const double zEP = facts.entrancePupilZ;

            // Focus: the sensor where an axial point at the focus distance images in green.
            const double S = std::max(p.focusDistanceMm, 1.01 * p.focalLengthMm);
            double zBest = 0.;
            {
                const Vec3 o { 0., 0., zEP - S };
                double zc = 0.;
                if (!Optics::focusTo(work, S, &zc, &why, greenIor)) {
                    return fail("cannot focus at that distance: " + why);
                }
                if (!std::isfinite(zc) || zc <= lastZ) {
                    return fail("cannot focus at that distance");
                }
                // Best focus, not paraxial: a camera focuses on the sharpest image, which with spherical
                // aberration sits in front of the paraxial focus. Golden section on the RMS spot of the
                // axial point over the open stop, around the paraxial position.
                auto spotRms = [&](double zs) {
                    Channel t = g;
                    t.sensorZ = zs;
                    double sum = 0.;
                    int n = 0;
                    const int G = 24;
                    const double rep = 1.25 * p.focalLengthMm / (2. * fNumber);
                    for (int gy = 0; gy < G; ++gy) {
                        for (int gx = 0; gx < G; ++gx) {
                            const double fx = rep * (2. * (gx + 0.5) / G - 1.), fy = rep * (2. * (gy + 0.5) / G - 1.);
                            SensorHit hit;
                            if (!t.trace(o, normalised(Vec3 { fx, fy, zEP - o.z }), &hit) || hit.blocked || hit.stopX * hit.stopX + hit.stopY * hit.stopY > 1.) {
                                continue;
                            }
                            sum += hit.position.x * hit.position.x + hit.position.y * hit.position.y;
                            ++n;
                        }
                    }
                    return n > 4 ? sum / n : std::numeric_limits<double>::infinity();
                };
                double lo = zc - 0.03 * (zc - lastZ + p.focalLengthMm * 0.2), hi = zc + 0.01 * p.focalLengthMm;
                const double gr = 0.6180339887;
                double x1 = hi - gr * (hi - lo), x2 = lo + gr * (hi - lo);
                double f1 = spotRms(x1), f2 = spotRms(x2);
                for (int it = 0; it < 40; ++it) {
                    if (f1 < f2) {
                        hi = x2;
                        x2 = x1;
                        f2 = f1;
                        x1 = hi - gr * (hi - lo);
                        f1 = spotRms(x1);
                    } else {
                        lo = x1;
                        x1 = x2;
                        f1 = f2;
                        x2 = lo + gr * (hi - lo);
                        f2 = spotRms(x2);
                    }
                }
                zBest = std::isfinite(f1) ? 0.5 * (lo + hi) : zc;
            }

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
            out->zEPX = zEPX;
            out->focalX = focalX;
            out->S = S;
            out->zBest = zBest;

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

        return true;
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
        FocusedBuild focused;
        if (!focusBuild(lens, catalogue, params, &focused, error)) {
            return std::shared_ptr<LensTable>();
        }
        const LensTableParams& p = focused.p;
        const bool aniso = focused.aniso;
        const std::vector<double>& wavelengths = focused.wavelengths;
        const Optics::Prescription& work = focused.work;
        const double stopR = focused.stopR;
        const double frontSemi = focused.frontSemi;
        const std::vector<Optics::SurfaceLayout>& layout = focused.layout;
        const std::shared_ptr<const Optics::TraceSystem>& shared = focused.shared;
        const double zEP = focused.zEP;
        const double zEPX = focused.zEPX;
        const double focalX = focused.focalX;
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
        if (aniso) {
            tab->_squeeze = focused.squeeze;
        }
        tab->_widestF = focused.widestF;
        tab->_fNumber = focused.fNumber;

        Channel ch[3];
        for (int c = 0; c < 3; ++c) {
            ch[c].system = shared;
            ch[c].wavelength = p.colour ? c : 0;
            ch[c].stopRadius = stopR;
            ch[c].sensorZ = focused.zBest;
        }
        Channel& g = ch[1];
        tab->_bfd = focused.zBest - focused.lastZ;
        tab->_sensorZ = focused.zBest;

        // u = r / rInf: far side (0, 1), near side (-inf, 0).
        tab->_u = { -4., -3., -2., -1.5, -1., -0.7, -0.5, -0.35, -0.25, -0.15, -0.08,
                    0.08, 0.15, 0.25, 0.35, 0.5, 0.65, 0.8, 0.9, 0.97 };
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
        tab->_rInfMm = rInfMm;
        const size_t nU = tab->_u.size(), nF = tab->_field.size();
        // Entries a u row: the radii, or the field grid's positions row by row.
        const size_t nR = tab->_fieldGrid ? nF * nF : tab->_rho.size();
        tab->_perU = nR;
        tab->_k->resize(3 * nU * nR);
        tab->_entryFailed.assign(3 * nU * nR, 0);
        tab->_entryDark.assign(3 * nU * nR, 0);

        // Rays from the object point at signed defocus u whose chief ray (through the stop centre)
        // images at (hx, hy) on the sensor, traced in the frame of that position's direction. Held by
        // the table so tracePoint() traces with the same optics.
        const Channel chCopy[3] = { ch[0], ch[1], ch[2] };
        const double focal = p.focalLengthMm;
        const Optics::PupilTerms terms = p.terms;
        const double fieldRadius = std::max(1e-9, p.fieldRadiusMm);
        tab->_sampler = [chCopy, zEP, zEPX, S, focal, focalX, frontSemi, aniso, terms, fieldRadius](int c, double u, double hx, double hy, int grid, double reach, void* outv) -> int {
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
            // A field position on the x axis traces in the lens's own frame, in its x-z meridian.
            const bool alongX = hy == 0.;
            const double zAim = alongX ? zEPX : zEP;
            const double focalAim = alongX ? focalX : focal;
            // Where the last chief ray solved crosses the plane z = zAim. Far off axis the paraxial
            // aim of a wide angle lens misses a surface, its pupil having moved with the field, while
            // the ray through the last solved one's crossing gets through from a nearby object point.
            double lastAimX = 0., lastX = 0.;
            bool lastAim = false;
            // Behind a front anamorphic attachment the real chief ray's pupil crossing runs far from
            // both paraxial pupils, and only a narrow fan of slopes from a wide object point traces at
            // all: no start reaches it from a solver step's length away. Walking the object point out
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
                double s0 = -X / (zAim - zObj);
                SensorHit hit;
                double f0 = stopMm(s0, &hit);
                // Far off axis the paraxial aim can miss a surface of a strongly distorting lens: aim
                // less steeply until a ray gets through.
                for (int h = 0; h < 12 && !std::isfinite(f0); ++h) {
                    s0 *= 0.85;
                    f0 = stopMm(s0, &hit);
                }
                if (!std::isfinite(f0) && lastAim) {
                    s0 = (lastAimX - X) / (zAim - zObj);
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
                lastAimX = X + s1 * (zAim - zObj);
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
            if (!symmetric) {
                // Where the last chief ray solved crosses the plane z = zEP, for a start the paraxial aim
                // misses from.
                double warmPX = 0., warmPY = 0., warmX = 0., warmY = 0.;
                bool warm = false;
                // Newton on the slopes (a, b) until the chief ray crosses the stop centre.
                auto chief2At = [&](double X, double Y, double h[2], Vec3* front) -> bool {
                    SensorHit hit;
                    auto stopMm = [&](double a, double b, double st[2], SensorHit* hit) {
                        if (!oc.trace(Vec3 { X, Y, zObj }, normalised(Vec3 { a, b, 1. }), hit)) {
                            return false;
                        }
                        st[0] = hit->stopX * oc.stopRadius;
                        st[1] = hit->stopY * oc.stopRadius;

                        return true;
                    };
                    double a = -X / (zEP - zObj), b = -Y / (zEP - zObj), st[2];
                    if (aniso) {
                        // Aimed at each meridian's own pupil in the lens's frame, then turned back.
                        const double lx = oc.cosine * X - oc.sine * Y, ly = oc.sine * X + oc.cosine * Y;
                        const double la = -lx / (zEPX - zObj), lb = -ly / (zEP - zObj);
                        a = oc.cosine * la + oc.sine * lb;
                        b = -oc.sine * la + oc.cosine * lb;
                    }
                    const auto solve = [&](double a, double b) -> bool {
                        bool ok = stopMm(a, b, st, &hit);
                        for (int k = 0; k < 12 && !ok; ++k) {
                            a *= 0.85;
                            b *= 0.85;
                            ok = stopMm(a, b, st, &hit);
                        }
                        if (!ok) {
                            return false;
                        }
                        for (int it = 0; it < 20 && std::fabs(st[0]) + std::fabs(st[1]) > 1e-9; ++it) {
                            double J[4];
                            for (int v = 0; v < 2; ++v) {
                                double e = 1e-6, sd[2];
                                SensorHit t;
                                bool fine = stopMm(a + (v == 0 ? e : 0.), b + (v == 1 ? e : 0.), sd, &t);
                                if (!fine) {
                                    e = -e;
                                    fine = stopMm(a + (v == 0 ? e : 0.), b + (v == 1 ? e : 0.), sd, &t);
                                }
                                if (!fine) {
                                    return false;
                                }
                                J[v] = (sd[0] - st[0]) / e;
                                J[2 + v] = (sd[1] - st[1]) / e;
                            }
                            const double det = J[0] * J[3] - J[1] * J[2];
                            if (!(std::fabs(det) > 1e-300)) {
                                return false;
                            }
                            double da = -(J[3] * st[0] - J[1] * st[1]) / det, db = -(-J[2] * st[0] + J[0] * st[1]) / det;
                            bool moved = false;
                            for (int k = 0; k < 20 && !moved; ++k) {
                                double s2[2];
                                SensorHit h2;
                                if (stopMm(a + da, b + db, s2, &h2)) {
                                    a += da;
                                    b += db;
                                    std::copy(s2, s2 + 2, st);
                                    hit = h2;
                                    moved = true;
                                } else {
                                    da *= 0.5;
                                    db *= 0.5;
                                }
                            }
                            if (!moved) {
                                return false;
                            }
                        }
                        if (!(std::fabs(st[0]) + std::fabs(st[1]) <= 1e-6)) {
                            return false;
                        }
                        h[0] = hit.position.x;
                        h[1] = hit.position.y;
                        *front = Vec3 { X - a * zObj, Y - b * zObj, 0. };
                        warmPX = X + a * (zEP - zObj);
                        warmPY = Y + b * (zEP - zObj);
                        warmX = X;
                        warmY = Y;
                        warm = true;

                        return true;
                    };
                    // Off axis the pupil of a strongly anamorphic lens moves away from the paraxial aim;
                    // the last solved chief ray's pupil crossing is nearer.
                    return solve(a, b) || (warm && solve((warmPX - X) / (zEP - zObj), (warmPY - Y) / (zEP - zObj)));
                };
                auto chief2 = [&](double X, double Y, double h[2], Vec3* front) -> bool {
                    if (chief2At(X, Y, h, front)) {
                        return true;
                    }
                    const double X0 = warmX, Y0 = warmY;
                    const auto solveAt = [&](double t) {
                        return t < 1. ? chief2At(X0 + t * (X - X0), Y0 + t * (Y - Y0), h, front) : chief2At(X, Y, h, front);
                    };

                    return warm && walkOut(solveAt);
                };
                // Newton on the object point until its chief ray lands at (hTarget, 0), from the axis,
                // with the Jacobian by differences at each step.
                double h[2];
                if (!chief2(0., 0., h, &front)) {
                    return 1;
                }
                const double e = std::max(1e-6, 1e-3 * hTarget * d / focal);
                double det0 = 0.;
                for (int it = 0; it < 30 && std::hypot(h[0] - hTarget, h[1]) > kImageHeightToleranceMm; ++it) {
                    double J[4], hd[2];
                    Vec3 fd;
                    for (int v = 0; v < 2; ++v) {
                        if (!chief2(X + (v == 0 ? e : 0.), Y + (v == 1 ? e : 0.), hd, &fd)) {
                            return 1;
                        }
                        J[v] = (hd[0] - h[0]) / e;
                        J[2 + v] = (hd[1] - h[1]) / e;
                    }
                    const double det = J[0] * J[3] - J[1] * J[2];
                    if (it == 0) {
                        det0 = det;
                    }
                    // Past the lens's largest image height the image folds back.
                    if (!(std::fabs(det) > 1e-300) || det * det0 <= 0.) {
                        return 1;
                    }
                    const double rx = hTarget - h[0], ry = -h[1];
                    double dX = (J[3] * rx - J[1] * ry) / det, dY = (-J[2] * rx + J[0] * ry) / det;
                    bool moved = false;
                    for (int k = 0; k < 16 && !moved; ++k) {
                        double h2[2];
                        Vec3 f2;
                        if (chief2(X + dX, Y + dY, h2, &f2)) {
                            X += dX;
                            Y += dY;
                            std::copy(h2, h2 + 2, h);
                            front = f2;
                            moved = true;
                        } else {
                            dX *= 0.5;
                            dY *= 0.5;
                        }
                    }
                    if (!moved) {
                        return 1;
                    }
                }
                if (std::hypot(h[0] - hTarget, h[1]) > 1e-3 * std::max(1., hTarget)) {
                    return 1;
                }
                hc = h[0];
                hcY = h[1];
            } else if (hTarget > 0.) {
                double X0 = hTarget * d / focalAim, X1 = X0 * 1.02;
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
            if (grid <= 0) {
                return 0;
            }
            // Rays from the object point to a grid on the front vertex plane. Two passes: a coarse grid
            // over the whole front element finds where the rays that reach the stop enter (a small
            // patch for a fisheye), then the fine grid covers the patch whose rays cross the stop within
            // reach stop radii.
            auto sample = [&](int n, double cx, double cy, double hx, double hy) {
                fillGrid(out, n, cx, cy, hx, hy, X, Y, zObj, [&](int, double fx, double fy, GridRay* r) {
                    SensorHit hit;
                    if (!oc.trace(Vec3 { X, Y, zObj }, normalised(Vec3 { fx - X, fy - Y, 0. - zObj }), &hit)) {
                        return false;
                    }
                    r->sx = hit.stopX;
                    r->sy = hit.stopY;
                    r->hx = hit.position.x - hc;
                    r->hy = hit.position.y - hcY;
                    r->qx = hit.frontX;
                    r->qy = hit.frontY;
                    r->blk = hit.blocked;

                    return true;
                });
            };
            double gr = 1.6 * frontSemi;
            const int coarse = std::min(grid, kCoarseGrid);
            double bx0 = 1e30, bx1 = -1e30, by0 = 1e30, by1 = symmetric ? 0. : -1e30;
            // An object point just in front of the lens sends the rays that reach the stop through a
            // patch of the front element narrower than a coarse cell: narrow the grid around the
            // chief ray until it lands rays in the patch.
            for (int pass = 0; pass < 8 && bx1 < bx0; ++pass) {
                gr *= pass > 0 ? 0.25 : 1.;
                sample(coarse, front.x, front.y, gr, gr);
                for (int i = 0; i < coarse * coarse; ++i) {
                    if (out.val[i] && out.sx[i] * out.sx[i] + out.sy[i] * out.sy[i] <= reach * reach) {
                        bx0 = std::min(bx0, out.fx[i]);
                        bx1 = std::max(bx1, out.fx[i]);
                        if (symmetric) {
                            by1 = std::max(by1, std::fabs(out.fy[i]));
                        } else {
                            by0 = std::min(by0, out.fy[i]);
                            by1 = std::max(by1, out.fy[i]);
                        }
                    }
                }
            }
            if (bx1 < bx0) {
                return 2;
            }
            const double cell = 2. * gr / coarse;
            if (symmetric) {
                sample(grid, 0.5 * (bx0 + bx1), 0., 0.5 * (bx1 - bx0) + cell, by1 + cell);
            } else {
                sample(grid, 0.5 * (bx0 + bx1), 0.5 * (by0 + by1), 0.5 * (bx1 - bx0) + cell, 0.5 * (by1 - by0) + cell);
            }

            return 0;
        };

        // Colour off traces green only and copies it to red and blue below.
        const int firstChannel = p.colour ? 0 : 1, lastChannel = p.colour ? 2 : 1;
        const int nChannels = lastChannel - firstChannel + 1;
        const int grid = kCoarseGrid;
        const int meshN = tab->_meshN;
        std::atomic<int> failChief(0), failSample(0), failFit(0), retried(0), missed(0);
        std::atomic<bool> stopped(false);
        // Filled when gridTracer traced every task (map samples first, then entries, both channel by
        // channel), which then stand in for the sampler's.
        std::vector<LensGridPoint> gridPoints;
        LensGridJob job;
        // Per task of job, the failure of the sampler's own chief ray search, or 0.
        std::vector<uint8_t> searchFailed;
        const auto fromTracer = [&](int task, int c, double u, bool wantGrid, PointRays* out) -> int {
            const LensGridPoint& pt = gridPoints[task];
            if (pt.status != 0) {
                return pt.status;
            }
            const LensGridJob::Task& t = job.tasks[task];
            const double d = S / (1. - u);
            const double zObj = zEP - d;
            out->objX = pt.objectX;
            out->objD = d;
            out->omega = 0.;
            if (!wantGrid) {
                return 0;
            }
            out->origin = Vec3 { pt.objectX, pt.objectY, zObj };
            out->chiefX = pt.chiefX;
            out->chiefY = pt.chiefY;
            out->channel = chCopy[c];
            out->channel.cosine = t.cosine;
            out->channel.sine = t.sine;
            if (t.pupil) {
                out->channel.terms = terms;
                out->channel.pupil = true;
                out->channel.field = t.heightMm / fieldRadius;
                out->channel.index = c;
            }
            out->symmetric = t.symmetric;
            fillGrid(*out, grid, pt.centreX, pt.centreY, pt.halfX, pt.halfY, pt.objectX, pt.objectY, zObj, [&](int k, double, double, GridRay* r) {
                if (!pt.valid[k]) {
                    return false;
                }
                r->sx = pt.stopX[k];
                r->sy = pt.stopY[k];
                r->hx = pt.hitX[k];
                r->hy = pt.hitY[k];
                r->qx = pt.frontX[k];
                r->qy = pt.frontY[k];
                r->blk = pt.blocked[k];

                return true;
            });

            return 0;
        };
        auto entry = [&](int c, int iu, int ir, int task) {
            const double u = tab->_u[iu];
            PointRays pr;
            int r;
            r = gridPoints.empty() ? 1 : fromTracer(task, c, u, true, &pr);
            // The grid tracer gives up on a long search for the chief ray and has no narrowing coarse
            // grid: what it fails the sampler retries, unless the sampler's own search, which would
            // only run the same way again, is what failed.
            if (!searchFailed.empty() && searchFailed[task] != 0) {
                r = searchFailed[task];
            } else if (r != 0) {
                retried += gridPoints.empty() ? 0 : 1;
                pr = PointRays();
                if (tab->_fieldGrid) {
                    r = tab->_sampler(c, u, tab->_field[ir % nF] * p.fieldRadiusMm, tab->_field[ir / nF] * p.fieldRadiusMm, grid, kBakeReach, &pr);
                } else {
                    r = tab->_sampler(c, u, tab->_rho[ir] * p.fieldRadiusMm, 0., grid, kBakeReach, &pr);
                }
                missed += (gridPoints.empty() || r != 0) ? 0 : 1;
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
            LensTableBuilder::fitKernel(pr, rInfMm * u, tab->_rings, &k);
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
                    fillGrid(z, pr.grid, cx, cy, hx, hy, pr.origin.x, pr.origin.y, pr.origin.z, [&](int, double fx, double fy, GridRay* g) {
                        double st[2], h[2], q[2];
                        std::uint64_t blocked = 0;
                        if (!traceFront(pr, fx, fy, st, h, &blocked, q)) {
                            return false;
                        }
                        g->sx = st[0];
                        g->sy = st[1];
                        g->hx = h[0];
                        g->hy = h[1];
                        g->qx = q[0];
                        g->qy = q[1];
                        g->blk = blocked;

                        return true;
                    });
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
            if (p.spotMeshes) {
                std::vector<float> mesh, footprint, slope;
                traceMesh(pr, k.rim, meshN, &mesh, p.frontFootprint ? &footprint : nullptr);
                if (p.phaseSlopes) {
                    // The same aims, returning each ray's direction at the sensor as its landing.
                    PointRays directions = pr;
                    directions.channel.slope = true;
                    directions.chiefX = 0.;
                    directions.chiefY = 0.;
                    traceMesh(directions, k.rim, meshN, &slope);
                }
                bool draws = false;
                k.agreement = meshAgreement(k, rInfMm * u, mesh, meshN, &draws);
                if (draws) {
                    k.mesh.swap(mesh);
                    k.footprint.swap(footprint);
                    k.slope.swap(slope);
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
        const auto mapHeight = [&](int i) { return std::max(rho0, tab->_mapRhoMax * i / (nMap - 1.)) * p.fieldRadiusMm; };
        // The 2D table's second set of samples runs along the y axis, in the frame turned a quarter.
        const auto mapSample = [&](int c, int i, int task, bool alongY) {
            PointRays pr;
            pr.plain = true;
            MapSample& m = mapSamples[(size_t)((alongY ? 3 : 0) + c) * nMap + i];
            if (alongY) {
                m.result = gridPoints.empty() ? tab->_sampler(c, 0., 0., mapHeight(i), 0, kBakeReach, &pr) : fromTracer(task, c, 0., false, &pr);
            } else {
                m.result = gridPoints.empty() ? tab->_sampler(c, 0., mapHeight(i), 0., c == 1 ? grid : 0, kBakeReach, &pr)
                                              : fromTracer(task, c, 0., c == 1, &pr);
            }
            if (m.result != 0 && !gridPoints.empty()) {
                ++retried;
                pr = PointRays();
                pr.plain = true;
                m.result = tab->_sampler(c, 0., alongY ? 0. : mapHeight(i), alongY ? mapHeight(i) : 0., c == 1 && !alongY ? grid : 0, kBakeReach, &pr);
                missed += m.result == 0 ? 1 : 0;
            }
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
            job.focalLengthMm = focal;
            job.entrancePupilZX = zEPX;
            job.focalLengthMmX = focalX;
            job.frontSemiDiameter = frontSemi;
            job.reach = kBakeReach;
            job.grid = grid;
            job.terms = p.terms;
            job.fieldRadiusMm = fieldRadius;
            for (int c = firstChannel; c <= lastChannel; ++c) {
                for (int i = 0; i < nMap; ++i) {
                    job.tasks.push_back(LensGridJob::Task { chCopy[c].wavelength, 0., mapHeight(i), c == 1 });
                }
            }
            for (int c = firstChannel; c <= lastChannel && tab->_fieldGrid; ++c) {
                for (int i = 0; i < nMap; ++i) {
                    LensGridJob::Task t { chCopy[c].wavelength, 0., mapHeight(i), false };
                    t.cosine = 0.;
                    t.sine = 1.;
                    job.tasks.push_back(t);
                }
            }
            // The tracer solves the chief rays it can by secant, as the sampler does; the build solves
            // those of bundles that are not mirror symmetric itself, which takes little of its time.
            struct Given {
                size_t task;
                int c;
                double hx, hy;
            };
            std::vector<Given> given;
            for (int c = firstChannel; c <= lastChannel; ++c) {
                for (size_t iu = 0; iu < nU; ++iu) {
                    for (size_t ir = 0; ir < nR; ++ir) {
                        if (!tab->_fieldGrid) {
                            LensGridJob::Task t { chCopy[c].wavelength, tab->_u[iu], tab->_rho[ir] * p.fieldRadiusMm, true };
                            t.pupil = !p.terms.neutral();
                            t.channel = c;
                            if (oddPattern(p.terms)) {
                                t.symmetric = false;
                                given.push_back(Given { job.tasks.size(), c, t.heightMm, 0. });
                            }
                            job.tasks.push_back(t);
                            continue;
                        }
                        const double hx = tab->_field[ir % nF] * p.fieldRadiusMm, hy = tab->_field[ir / nF] * p.fieldRadiusMm;
                        LensGridJob::Task t { chCopy[c].wavelength, tab->_u[iu], hy != 0. ? std::hypot(hx, hy) : hx, true };
                        if (hy != 0.) {
                            t.cosine = hx / t.heightMm;
                            t.sine = hy / t.heightMm;
                        }
                        t.symmetric = (!aniso || hx == 0. || hy == 0.) && !oddPattern(p.terms);
                        t.pupil = !p.terms.neutral();
                        t.channel = c;
                        if (!t.symmetric) {
                            given.push_back(Given { job.tasks.size(), c, hx, hy });
                        }
                        job.tasks.push_back(t);
                    }
                }
            }
            searchFailed.assign(job.tasks.size(), 0);
            std::atomic<size_t> nextGiven(0);
            std::vector<std::thread> solvers;
            for (int w = 0, n = std::clamp((int)std::thread::hardware_concurrency(), 1, 16); w < n && !given.empty(); ++w) {
                solvers.emplace_back([&]() {
                    for (size_t i = nextGiven.fetch_add(1); i < given.size(); i = nextGiven.fetch_add(1)) {
                        if (cancelled && cancelled()) {
                            return;
                        }
                        const Given& one = given[i];
                        LensGridJob::Task& t = job.tasks[one.task];
                        PointRays pr;
                        const int failure = tab->_sampler(one.c, t.u, one.hx, one.hy, 0, kBakeReach, &pr);
                        if (failure != 0) {
                            searchFailed[one.task] = (uint8_t)failure;
                            continue;
                        }
                        t.chiefFound = true;
                        t.objectX = pr.origin.x;
                        t.objectY = pr.origin.y;
                        t.frontX = pr.frontX;
                        t.frontY = pr.frontY;
                        t.chiefX = pr.chiefX;
                        t.chiefY = pr.chiefY;
                    }
                });
            }
            for (std::thread& t : solvers) {
                t.join();
            }
            const size_t upper = (size_t)(grid - grid / 2) * grid, every = (size_t)grid * grid;
            const auto complete = [&](const LensGridPoint& pt, const LensGridJob::Task& t) {
                const size_t rays = t.symmetric ? upper : every;
                return pt.status != 0 || !t.grid
                    || (pt.stopX.size() == rays && pt.stopY.size() == rays && pt.hitX.size() == rays && pt.hitY.size() == rays && pt.frontX.size() == rays && pt.frontY.size() == rays
                        && pt.blocked.size() == rays && pt.valid.size() == rays);
            };
            if (cancelled && cancelled()) {
                gridPoints.clear();
            } else if (gridTracer(job, &gridPoints, cancelled) && gridPoints.size() == job.tasks.size()) {
                for (size_t t = 0; t < job.tasks.size() && !gridPoints.empty(); ++t) {
                    if (!complete(gridPoints[t], job.tasks[t])) {
                        gridPoints.clear();
                    }
                }
            } else {
                gridPoints.clear();
            }
            tab->_gridsFromTracer = !gridPoints.empty();
            tab->_tracerPoints = (int)std::count_if(gridPoints.begin(), gridPoints.end(), [](const LensGridPoint& pt) { return pt.status == 0; });
        }
        const int nT = std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
        std::vector<std::thread> pool;
        std::atomic<int> next(0);
        for (int t = 0; t < nT; ++t) {
            pool.emplace_back([&]() {
                for (;;) {
                    if (stopped.load(std::memory_order_relaxed)) {
                        return;
                    }
                    if (cancelled && cancelled()) {
                        stopped = true;
                        return;
                    }
                    const int task = next.fetch_add(1);
                    if (task < nMapTasks) {
                        const bool alongY = task >= nMapTasksX;
                        const int along = alongY ? task - nMapTasksX : task;
                        mapSample(firstChannel + along / nMap, along % nMap, task, alongY);
                        continue;
                    }
                    const int e = task - nMapTasks;
                    if (e >= nEntries) {
                        return;
                    }
                    const int c = firstChannel + e / (int)(nU * nR), rem = e % (int)(nU * nR);
                    entry(c, rem / (int)nR, rem % (int)nR, task);
                }
            });
        }
        for (std::thread& t : pool) {
            t.join();
        }
        if (stopped) {
            return fail("cancelled");
        }
        tab->_failChief = failChief;
        tab->_failSample = failSample;
        tab->_failFit = failFit;
        tab->_retriedPoints = retried;
        tab->_missedPoints = missed;
        if (!p.colour) {
            for (const int c : { 0, 2 }) {
                std::copy(tab->_k->begin() + nU * nR, tab->_k->begin() + 2 * nU * nR, tab->_k->begin() + (size_t)c * nU * nR);
            }
        }
        // Field positions outside the lens's image circle on this film back hold the outermost traced
        // one rather than a plain disc: on the 2D grid the nearest traced one inwards along the same
        // direction, the grid's rings filled from the centre out. Past a dark one they are dark too.
        for (int c = 0; c < 3 && tab->_fieldGrid; ++c) {
            for (size_t iu = 0; iu < nU; ++iu) {
                for (size_t ring = 1; ring < nF; ++ring) {
                    for (size_t e = 0; e < nF * nF; ++e) {
                        const size_t ix = e % nF, iy = e / nF;
                        TracedKernel& k = (*tab->_k)[((size_t)c * nU + iu) * nR + e];
                        if (std::max(ix, iy) != ring || k.valid || k.dark) {
                            continue;
                        }
                        for (size_t m = ring; m-- > 0;) {
                            const int jx = (int)std::lround((double)ix * m / ring), jy = (int)std::lround((double)iy * m / ring);
                            const TracedKernel& n = tab->at(c, (int)iu, jx, jy);
                            if (n.valid || n.dark) {
                                k = n;
                                break;
                            }
                        }
                    }
                }
            }
        }
        for (int c = 0; c < 3 && !tab->_fieldGrid; ++c) {
            for (size_t iu = 0; iu < nU; ++iu) {
                int lastGood = -1;
                for (size_t ir = 0; ir < nR; ++ir) {
                    TracedKernel& k = (*tab->_k)[((size_t)c * nU + iu) * nR + ir];
                    if (k.valid || k.dark) {
                        lastGood = (int)ir;
                    } else if (lastGood >= 0) {
                        k = tab->at(c, (int)iu, lastGood);
                    }
                }
            }
        }
        {
            std::vector<std::vector<float>> extended(tab->_k->size()), extendedFeet(tab->_k->size()), extendedSlope(tab->_k->size());
            std::atomic<size_t> nextEntry(0);
            const auto extend = [&]() {
                for (size_t e = nextEntry++; e < tab->_k->size(); e = nextEntry++) {
                    const TracedKernel& k = (*tab->_k)[e];
                    if (k.mesh.empty()) {
                        continue;
                    }
                    const size_t c = e / (nU * nR), iu = (e / nR) % nU, ir = e % nR;
                    std::vector<const RimOutline*> lit;
                    for (size_t ju = (iu > 0 ? iu - 1 : 0); ju <= std::min(nU - 1, iu + 1); ++ju) {
                        if (tab->_fieldGrid) {
                            const size_t ix = ir % nF, iy = ir / nF;
                            for (size_t jy = (iy > 0 ? iy - 1 : 0); jy <= std::min(nF - 1, iy + 1); ++jy) {
                                for (size_t jx = (ix > 0 ? ix - 1 : 0); jx <= std::min(nF - 1, ix + 1); ++jx) {
                                    const TracedKernel& n = tab->at((int)c, (int)ju, (int)jx, (int)jy);
                                    if (!n.mesh.empty()) {
                                        lit.push_back(&n.rim);
                                    }
                                }
                            }
                            continue;
                        }
                        for (size_t jr = (ir > 0 ? ir - 1 : 0); jr <= std::min(nR - 1, ir + 1); ++jr) {
                            const TracedKernel& n = tab->at((int)c, (int)ju, (int)jr);
                            if (!n.mesh.empty()) {
                                lit.push_back(&n.rim);
                            }
                        }
                    }
                    extended[e] = k.mesh;
                    extendedFeet[e] = k.footprint;
                    extendMesh(&extended[e], meshN, k.rim, lit, k.footprint.empty() ? nullptr : &extendedFeet[e]);
                    if (!k.slope.empty()) {
                        extendedSlope[e] = k.slope;
                        extendMesh(&extendedSlope[e], meshN, k.rim, lit);
                    }
                }
            };
            std::vector<std::thread> extendPool;
            for (int t = 0; t < nT; ++t) {
                extendPool.emplace_back(extend);
            }
            for (std::thread& t : extendPool) {
                t.join();
            }
            for (size_t e = 0; e < tab->_k->size(); ++e) {
                if (!(*tab->_k)[e].mesh.empty()) {
                    (*tab->_k)[e].mesh.swap(extended[e]);
                    (*tab->_k)[e].footprint.swap(extendedFeet[e]);
                    if (!extendedSlope[e].empty()) {
                        (*tab->_k)[e].slope.swap(extendedSlope[e]);
                    }
                }
            }
        }
        // Each entry's reach in thin-lens radii at infinity: the image of the unit stop through its
        // outline, which draws the kernel wherever the radius at infinity is unknown, and through its
        // spot mesh the radius holding all but kReachTail of its light. A lookup blends at most 4
        // entries' absolute kernels (8 on the 2D grid) with convex weights, so each stop point lands
        // within the farthest of its landings: an entry leaves a quarter (an eighth) of the tail, and
        // no lookup puts more than kReachTail of its light past the farthest entry's reach.
        std::vector<double> entryReach(tab->_k->size(), 0.), entryMapReach(tab->_k->size(), 0.);
        const double tailShare = tab->_fieldGrid ? 0.125 : 0.25;
        {
            std::atomic<size_t> nextEntry(0);
            const auto reachOf = [&]() {
                for (size_t e = nextEntry++; e < tab->_k->size(); e = nextEntry++) {
                    const TracedKernel& k = (*tab->_k)[e];
                    const double au = std::fabs(tab->_u[(e / nR) % nU]);
                    double reach = au * (largestSingularValue(k.a) + std::fabs(k.shift));
                    entryMapReach[e] = reach;
                    if (!k.mesh.empty() && (rInfMm > 0.)) {
                        reach = std::max(reach, meshEnergyReach(k, meshN, tailShare * kReachTail) / rInfMm);
                    }
                    entryReach[e] = reach;
                }
            };
            std::vector<std::thread> reachPool;
            for (int t = 0; t < nT; ++t) {
                reachPool.emplace_back(reachOf);
            }
            for (std::thread& t : reachPool) {
                t.join();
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
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            const double reach = entryReach[e];
            if (!std::isfinite(reach)) {
                continue;
            }
            tab->_absMax = std::max(tab->_absMax, reach);
            tab->_rowReach[iu] = std::max(tab->_rowReach[iu], reach);
            if (std::isfinite(entryMapReach[e])) {
                tab->_rowMapReach[iu] = std::max(tab->_rowMapReach[iu], entryMapReach[e]);
            }
            if ((iu == 0) || (iu + 1 == nU)) {
                tab->_relEnd = std::max(tab->_relEnd, reach / std::fabs(tab->_u[iu]));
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
        std::atomic<size_t> nextEntry(0);
        const auto reachOf = [&]() {
            for (size_t e = nextEntry++; e < tab->_k->size(); e = nextEntry++) {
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
                    const double c = largestSingularValue(dc) + std::fabs(kc.shift - k0.shift);
                    const double sn = largestSingularValue(ds) + std::fabs(ks.shift - k0.shift);
                    entryMapReach[e] = au * (largestSingularValue(k0.a) + std::fabs(k0.shift) + std::hypot(c, sn));
                }
                const std::vector<float>& mc = (*pattern[0]->_k)[e].mesh;
                const std::vector<float>& ms = (*pattern[1]->_k)[e].mesh;
                if (k0.mesh.empty() || mc.size() != k0.mesh.size() || ms.size() != k0.mesh.size() || !(tab->_rInfMm > 0.)) {
                    continue;
                }
                TracedKernel bound = k0;
                for (size_t v = 0; v + 1 < k0.mesh.size(); v += 2) {
                    const double px = k0.mesh[v], py = k0.mesh[v + 1];
                    if (std::isnan(px) || std::isnan(py)) {
                        continue;
                    }
                    const bool hasCos = !std::isnan(mc[v]) && !std::isnan(mc[v + 1]);
                    const bool hasSin = !std::isnan(ms[v]) && !std::isnan(ms[v + 1]);
                    const double c = hasCos ? std::hypot(mc[v] - px, mc[v + 1] - py) : 0.;
                    const double s = hasSin ? std::hypot(ms[v] - px, ms[v + 1] - py) : 0.;
                    bound.mesh[v] = (float)(std::hypot(px, py) + std::hypot(c, s));
                    bound.mesh[v + 1] = 0.f;
                }
                entryReach[e] = meshEnergyReach(bound, tab->_meshN, tailShare * kReachTail) / tab->_rInfMm;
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
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            const double reach = entryReach[e];
            if (!std::isfinite(reach)) {
                continue;
            }
            tab->_absMax = std::max(tab->_absMax, reach);
            tab->_rowReach[iu] = std::max(tab->_rowReach[iu], reach);
            if ((iu == 0) || (iu + 1 == nU)) {
                tab->_relEnd = std::max(tab->_relEnd, reach / std::fabs(tab->_u[iu]));
            }
        }
        for (size_t e = 0; e < tab->_k->size(); ++e) {
            const size_t iu = (e / nR) % nU;
            if (std::isfinite(entryMapReach[e])) {
                tab->_rowReach[iu] = std::max(tab->_rowReach[iu], entryMapReach[e]);
                tab->_rowMapReach[iu] = std::max(tab->_rowMapReach[iu], entryMapReach[e]);
                if ((iu == 0) || (iu + 1 == nU)) {
                    tab->_relEnd = std::max(tab->_relEnd, entryMapReach[e] / std::fabs(tab->_u[iu]));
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
        if (!phase.active() || !(_rInfMm > 0.) || !(_slopeMax > 0.)) {
            return;
        }
        // A vertex moves by the image's travel at its stop point times its slope, less the chief ray's:
        // at most twice the largest travel times the largest slope component, along each axis. The
        // shift is in mm whatever u is, so past the table's ends it adds to the relative reach as its
        // share of the nearest row's thin-lens radius.
        const double extra = 2. * phase.maxTravel() * _slopeMax * std::sqrt(2.) / _rInfMm;
        _absMax += extra;
        for (double& r : _rowReach) {
            r += extra;
        }
        const double endU = std::min(std::fabs(_u.front()), std::fabs(_u.back()));
        if (endU > 0.) {
            _relEnd += extra / endU;
        }
    }

    double
    LensTable::reach(double u,
                     double radius,
                     double radiusAtInfinity) const
    {
        const double r = std::fabs(radius);
        const double inf = std::fabs(radiusAtInfinity);
        const size_t nU = _u.size();
        if (!std::isfinite(u) || (nU < 2) || (_rowReach.size() != nU) || (_rowMapReach.size() != nU)) {
            return std::max(_absMax * inf, _relEnd * r);
        }
        const double a = std::fabs(u);
        if ((u < _u.front()) || (u > _u.back())) {
            // Past the ends the lookup is the end row's relative kernel: a mesh scaled by u against
            // the radius at infinity, a map by the thin-lens radius.
            return _relEnd * std::max(r, a * inf);
        }
        size_t iu = 0;
        while ((iu + 2 < nU) && (u > _u[iu + 1])) {
            ++iu;
        }
        // Within the table the blend is of the two rows' absolute kernels, so each stop point lands
        // within the farther row's reach. A mesh draws it against the radius at infinity; a map is
        // made relative to u again and drawn against the thin-lens radius, which Max Size or a lens
        // scale may hold away from u times the radius at infinity.
        const double meshReach = std::max(_rowReach[iu], _rowReach[iu + 1]) * inf;
        const double mapReach = std::max(_rowMapReach[iu], _rowMapReach[iu + 1]) * r / std::max(a, 1e-6);

        return std::max(meshReach, mapReach);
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

        // Entry e, traced in the frame of its own field direction, in a frame turned delta from it:
        // the map and the spot mesh turn with the frame. The shift, the centroid and the rim outline
        // stay in the neighbour's own frame; turning them needs a vector shift and rim centre.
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
            out->shift = lobed(wc, ws, p.shift, c.shift, s.shift);
            out->centroid = lobed(wc, ws, p.centroid, c.centroid, s.centroid);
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
        r.shift = 0.;
        r.energy = 0.;
        r.centroid = 0.;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < 4; ++i) {
                r.a[i] += w[j] * k[j]->a[i];
            }
            r.shift += w[j] * k[j]->shift;
            r.energy += w[j] * k[j]->energy;
            r.centroid += w[j] * k[j]->centroid;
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
        if (!phase.active() || !out->useMesh || !out->useSlope || !(_rInfMm > 0.)) {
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
        out->shift = lobed(wc, ws, out->shift, cosine.shift, sine.shift);
        out->centroid = lobed(wc, ws, out->centroid, cosine.centroid, sine.centroid);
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
            double b = 0.;
            for (int j = 0; j < n; ++j) {
                b += w[j] * k[j]->shift * uu[j];
            }
            out->shift = b / uq;
        }
        out->energy = w[0] * k[0]->energy;
        out->centroid = w[0] * k[0]->centroid;
        for (int j = 1; j < n; ++j) {
            out->energy += w[j] * k[j]->energy;
            out->centroid += w[j] * k[j]->centroid;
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
                        ex = r * (k[j]->a[0] * x + k[j]->a[1] * y + k[j]->shift);
                        ey = r * (k[j]->a[2] * x + k[j]->a[3] * y);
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
            (*words)[w + G::kEntShift] = floatWord(k.shift);
            (*words)[w + G::kEntCentroid] = floatWord(k.centroid);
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
            const bool phase = terms.phase.active() && (_rInfMm > 0.);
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
