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
 * Ported from realflare (https://github.com/beatreichenbach/realflare v1.0.3,
 * flare/engine/tasks/shaders/raytracing.comp), GPL-3.0-or-later; this port is GPL-3.0-or-later.
 * Departures: a ray travelling backwards between its two bounces refracts from the medium after
 * a surface into the one before it (realflare uses the forward pair on both passes); spheres and
 * cylinders take the root on the vertex side of the centre, so concave surfaces and backward
 * passes hit the lens cap instead of the far side; an asphere with zero vertex curvature is still
 * solved as an asphere; every aspheric coefficient is used; an intersection behind the ray
 * is a miss; the stop refracts when its two media differ; and enumerateGhosts() also honours a
 * stop on the first surface and skips surfaces with the same medium on both sides, which reflect
 * nothing.
 */

#include "Engine/Optics/Trace.h"

#include <algorithm>
#include <cmath>

#include "Engine/Optics/Paraxial.h"

namespace Natron {
namespace Optics {

    namespace {

        Vec3
        operator+(const Vec3& a,
                  const Vec3& b)
        {
            return Vec3 { a.x + b.x, a.y + b.y, a.z + b.z };
        }

        Vec3
        operator-(const Vec3& a,
                  const Vec3& b)
        {
            return Vec3 { a.x - b.x, a.y - b.y, a.z - b.z };
        }

        Vec3
        operator*(const Vec3& a,
                  double s)
        {
            return Vec3 { a.x * s, a.y * s, a.z * s };
        }

        double
        dot(const Vec3& a,
            const Vec3& b)
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        Vec3
        normalised(const Vec3& a)
        {
            const double l = std::sqrt(dot(a, a));

            return l > 0. ? a * (1. / l) : a;
        }

        // An intersection this little behind the ray's origin is rounding on a ray that starts on the
        // surface, not a miss. Far more than doubles round by, for a ray to hit what it hits in the
        // single-precision TraceDelta.
        constexpr double kBehindTolerance = 1e-5;
        constexpr int kAsphereIterations = 12;
        constexpr double kAsphereTolerance = 1e-7;
        constexpr int kBaseEvaluations = 20;
        // The least distance the Newton solvers can converge to. intersectCylinder() keeps it, so a
        // biconic misses the same rays whichever of the two solves it.
        constexpr double kNewtonMinDistance = 1e-6;

        void
        faceAgainst(const Vec3& direction,
                    SurfaceHit* hit)
        {
            if (dot(hit->normal, direction) > 0.) {
                hit->normal = hit->normal * -1.;
            }
        }

        // A virtual plane takes the ray's crossing on either side of its position: it does not
        // refract, so a gap printed negative can put it behind the surface before.
        bool
        intersectPlane(const Ray& ray,
                       double z,
                       SurfaceHit* hit,
                       bool virtualPlane = false)
        {
            if (ray.direction.z == 0.) {
                return false;
            }
            const double t = (z - ray.position.z) / ray.direction.z;
            if (t < -kBehindTolerance && !virtualPlane) {
                return false;
            }
            hit->position = ray.position + ray.direction * t;
            hit->normal = Vec3 { 0., 0., 1. };
            faceAgainst(ray.direction, hit);

            return true;
        }

        // Sphere (mask 1, 1) or cylinder (mask 0, 1 for curvature in y-z; 1, 0 for x-z) of signed
        // radius centred on the axis at centreZ: of the two roots, the one on the vertex's side of the
        // centre.
        bool
        intersectQuadric(const Ray& ray,
                         double centreZ,
                         double radius,
                         double maskX,
                         double maskY,
                         SurfaceHit* hit)
        {
            const Vec3 o { ray.position.x * maskX, ray.position.y * maskY, ray.position.z - centreZ };
            const Vec3 d { ray.direction.x * maskX, ray.direction.y * maskY, ray.direction.z };
            const double a = dot(d, d);
            if (a < 1e-16) {
                return false;
            }
            const double b = dot(o, d) / a;
            const double c = (dot(o, o) - radius * radius) / a;
            const double disc = b * b - c;
            if (disc < 0.) {
                return false;
            }
            const double root = std::sqrt(disc);
            for (const double t : { -b - root, -b + root }) {
                if (t < -kBehindTolerance) {
                    continue;
                }
                const Vec3 p = ray.position + ray.direction * t;
                if ((p.z - centreZ) * radius > 0.) {
                    continue;
                }
                hit->position = p;
                hit->normal = normalised(Vec3 { p.x * maskX, p.y * maskY, p.z - centreZ });
                faceAgainst(ray.direction, hit);

                return true;
            }

            return false;
        }

        double
        asphereSag(const Surface& s,
                   double r)
        {
            const double c = s.curvature, r2 = r * r;
            double sag = 0.;
            if (c != 0.) {
                const double radicand = std::max(0., 1. - (1. + s.conic) * c * c * r2);
                sag = c * r2 / (1. + std::sqrt(radicand));
            }
            const bool odd = s.type == SurfaceType::ExtendedOddAsphere;
            const double x = odd ? r : r2;
            double poly = 0.;
            for (size_t i = s.coefficients.size(); i-- > 0;) {
                poly = poly * x + s.coefficients[i];
            }

            return sag + poly * x;
        }

        double
        asphereSlope(const Surface& s,
                     double r)
        {
            const double c = s.curvature, r2 = r * r;
            double slope = 0.;
            if (c != 0.) {
                const double root = std::sqrt(std::max(0., 1. - (1. + s.conic) * c * c * r2));
                slope = c * r / std::max(root, 1e-9);
            }
            const bool odd = s.type == SurfaceType::ExtendedOddAsphere;
            const double x = odd ? r : r2;
            double poly = 0.;
            for (size_t i = s.coefficients.size(); i-- > 0;) {
                poly = poly * x + (odd ? i + 1. : 2. * i + 2.) * s.coefficients[i];
            }

            return slope + (odd ? poly : poly * r);
        }

        struct SagSlope {
            double sag = 0.;
            double dx = 0.;
            double dy = 0.;
            // False past the edge of the conic, where the sag has no value and is clamped.
            bool inside = true;
        };

        SagSlope
        asphereSagSlope(const Surface& s,
                        double x,
                        double y)
        {
            const double r = std::hypot(x, y);
            const double slope = r > 1e-12 ? asphereSlope(s, r) / r : 0.;
            SagSlope out;
            out.sag = asphereSag(s, r);
            out.dx = slope * x;
            out.dy = slope * y;
            out.inside = (1. + s.conic) * s.curvature * s.curvature * r * r < 1.;

            return out;
        }

        // The least root, from the vertex plane, of base.x x^2 + base.y y^2 + base.z z^2 = 2 z, with z
        // from the vertex: the distance to a surface's conic without its polynomial terms, or to the
        // ray's closest approach when it misses that conic.
        double
        distanceToBase(const Ray& ray,
                       double vertexZ,
                       const Vec3& base)
        {
            const Vec3& d = ray.direction;
            const double toPlane = (vertexZ - ray.position.z) / d.z;
            const double x = ray.position.x + toPlane * d.x, y = ray.position.y + toPlane * d.y;
            const double a = base.x * d.x * d.x + base.y * d.y * d.y + base.z * d.z * d.z;
            const double b = base.x * x * d.x + base.y * y * d.y - d.z;
            const double g = base.x * x * x + base.y * y * y;
            const double disc = b * b - a * g;
            if (disc < 0.) {
                return toPlane - b / a;
            }
            const double q = b > 0. ? -b - std::sqrt(disc) : -b + std::sqrt(disc);

            return q != 0. ? toPlane + g / q : toPlane;
        }

        // Newton's method from the base conic, for a ray it loses from the vertex plane: on a deep
        // surface that crossing can lie past the conic's edge, where the clamped slope stalls it, and
        // a step can pass behind the ray's start on the way to a hit in front. A step out of the conic
        // is halved. Only a crossing from the vertex's side of the surface is a hit: past the rim a
        // strong polynomial folds back, and the ray leaves again through the fold.
        template <typename SagAt>
        bool
        intersectFromBase(const Ray& ray,
                          double vertexZ,
                          const Vec3& base,
                          const SagAt& sagAt,
                          double* distance)
        {
            const Vec3& d = ray.direction;
            double t = distanceToBase(ray, vertexZ, base);
            double step = 0.;
            for (int evaluation = 0; evaluation < kBaseEvaluations; ++evaluation) {
                const Vec3 p = ray.position + d * (t + step);
                const SagSlope f = sagAt(p.x, p.y);
                if (!f.inside) {
                    if (step == 0.) {
                        return false;
                    }
                    step *= 0.5;
                    continue;
                }
                t += step;
                const double residual = p.z - (vertexZ + f.sag);
                const double rate = d.z - (f.dx * d.x + f.dy * d.y);
                if (std::fabs(rate) < 1e-12) {
                    return false;
                }
                step = -residual / rate;
                if (std::fabs(residual) < kAsphereTolerance) {
                    *distance = t + step;

                    return *distance >= kNewtonMinDistance && rate * d.z > 0.;
                }
                step = std::clamp(step, -10., 10.);
            }

            return false;
        }

        // Newton's method on f(t) = z(t) - (vertex + sag(r(t))), from the vertex plane; a converged t
        // takes one more step, so the hit is exact to rounding rather than to the tolerance.
        bool
        intersectAsphere(const Ray& ray,
                         const Surface& s,
                         double vertexZ,
                         SurfaceHit* hit)
        {
            if (ray.direction.z == 0.) {
                return false;
            }
            double t = std::max(kNewtonMinDistance, (vertexZ - ray.position.z) / ray.direction.z);
            bool converged = false;
            for (int iteration = 0; iteration < kAsphereIterations; ++iteration) {
                const Vec3 p = ray.position + ray.direction * t;
                const double r = std::hypot(p.x, p.y);
                const double residual = p.z - (vertexZ + asphereSag(s, r));
                const double radiusRate = r > 1e-12 ? (p.x * ray.direction.x + p.y * ray.direction.y) / r : 0.;
                const double rate = ray.direction.z - asphereSlope(s, r) * radiusRate;
                const bool close = std::fabs(residual) < kAsphereTolerance;
                if (std::fabs(rate) < 1e-12) {
                    converged = close;
                    break;
                }
                double next = t - residual / rate;
                // Large steps overshoot into the region where the conic is undefined.
                if (std::fabs(next - t) > 10.) {
                    next = t + (next > t ? 10. : -10.);
                }
                if (close) {
                    converged = true;
                    if (next >= kNewtonMinDistance) {
                        t = next;
                    }
                    break;
                }
                if (next < kNewtonMinDistance) {
                    break;
                }
                t = next;
            }
            if (!converged) {
                const Vec3 p = ray.position + ray.direction * t;
                converged = std::fabs(p.z - (vertexZ + asphereSag(s, std::hypot(p.x, p.y)))) < kAsphereTolerance;
            }
            if (!converged) {
                const Vec3 base { s.curvature, s.curvature, (1. + s.conic) * s.curvature };
                const auto sagAt = [&](double x, double y) { return asphereSagSlope(s, x, y); };
                if (!intersectFromBase(ray, vertexZ, base, sagAt, &t)) {
                    return false;
                }
            }
            const Vec3 p = ray.position + ray.direction * t;
            const double r = std::hypot(p.x, p.y);
            hit->position = p;
            if (r < 1e-12) {
                hit->normal = Vec3 { 0., 0., 1. };
            } else {
                const double slope = asphereSlope(s, r);
                hit->normal = normalised(Vec3 { -slope * p.x / r, -slope * p.y / r, 1. });
            }
            faceAgainst(ray.direction, hit);

            return true;
        }

        SagSlope
        biconicSag(const Surface& s,
                   double x,
                   double y)
        {
            const double cx = s.curvatureX, cy = s.curvature, x2 = x * x, y2 = y * y;
            const double numerator = cx * x2 + cy * y2;
            const double radicand = 1. - (1. + s.conicX) * cx * cx * x2 - (1. + s.conic) * cy * cy * y2;
            const double root = std::sqrt(std::max(0., radicand));
            const double denominator = 1. + root;
            const double rootFloor = std::max(root, 1e-9);
            const double spread = numerator / (rootFloor * denominator * denominator);
            SagSlope out;
            out.sag = numerator / denominator;
            out.inside = radicand > 0.;
            out.dx = 2. * cx * x / denominator + spread * (1. + s.conicX) * cx * cx * x;
            out.dy = 2. * cy * y / denominator + spread * (1. + s.conic) * cy * cy * y;

            return out;
        }

        SagSlope
        toroidalSag(const Surface& s,
                    double x,
                    double y)
        {
            const double c = s.curvature, y2 = y * y;
            double curve = 0.;
            double curveSlope = 0.;
            SagSlope out;
            if (c != 0.) {
                const double radicand = 1. - (1. + s.conic) * c * c * y2;
                const double root = std::sqrt(std::max(0., radicand));
                out.inside = radicand > 0.;
                curve = c * y2 / (1. + root);
                curveSlope = c * y / std::max(root, 1e-9);
            }
            double poly = 0.;
            double polySlope = 0.;
            for (size_t i = s.coefficients.size(); i-- > 0;) {
                poly = poly * y2 + s.coefficients[i];
                polySlope = polySlope * y2 + (2. * i + 2.) * s.coefficients[i];
            }
            curve = curve + poly * y2;
            curveSlope = curveSlope + polySlope * y;
            const double R = s.rotationRadius;
            if (R == 0.) {
                out.sag = curve;
                out.dy = curveSlope;

                return out;
            }
            // The y-z curve's point at height y sits rho from the axis; rotating it sweeps a circle in x.
            const double rho = R - curve;
            const double root = std::sqrt(std::max(0., rho * rho - x * x));
            const double side = R > 0. ? 1. : -1.;
            const double rootFloor = std::max(root, 1e-9);
            out.sag = R - side * root;
            out.inside = out.inside && rho * R > 0. && rho * rho > x * x;
            out.dx = side * x / rootFloor;
            out.dy = side * rho * curveSlope / rootFloor;

            return out;
        }

        SagSlope
        freeformSag(const Surface& s,
                    double x,
                    double y)
        {
            return s.type == SurfaceType::Biconic ? biconicSag(s, x, y) : toroidalSag(s, x, y);
        }

        // One quadric cannot hold both sections' conics, so its depth follows the more curved one.
        Vec3
        freeformBase(const Surface& s)
        {
            const bool biconic = s.type == SurfaceType::Biconic;
            const double cy = s.curvature;
            const double cx = biconic ? s.curvatureX : s.rotationRadius != 0. ? 1. / s.rotationRadius
                                                                              : 0.;
            const double conicX = biconic ? s.conicX : 0.;

            return Vec3 { cx, cy, std::fabs(cx) > std::fabs(cy) ? (1. + conicX) * cx : (1. + s.conic) * cy };
        }

        // Newton's method on f(t) = z(t) - (vertex + sag(x(t), y(t))), from the vertex plane, as for
        // the asphere; a converged t takes one more step, so the hit is exact to rounding rather than
        // to the tolerance.
        bool
        intersectFreeform(const Ray& ray,
                          const Surface& s,
                          double vertexZ,
                          SurfaceHit* hit)
        {
            if (ray.direction.z == 0.) {
                return false;
            }
            double t = std::max(kNewtonMinDistance, (vertexZ - ray.position.z) / ray.direction.z);
            bool converged = false;
            for (int iteration = 0; iteration < kAsphereIterations; ++iteration) {
                const Vec3 p = ray.position + ray.direction * t;
                const SagSlope f = freeformSag(s, p.x, p.y);
                const double residual = p.z - (vertexZ + f.sag);
                const double rate = ray.direction.z - (f.dx * ray.direction.x + f.dy * ray.direction.y);
                const bool close = std::fabs(residual) < kAsphereTolerance;
                if (std::fabs(rate) < 1e-12) {
                    converged = close;
                    break;
                }
                double next = t - residual / rate;
                // Large steps overshoot into the region where the conic is undefined.
                if (std::fabs(next - t) > 10.) {
                    next = t + (next > t ? 10. : -10.);
                }
                if (close) {
                    converged = true;
                    if (next >= kNewtonMinDistance) {
                        t = next;
                    }
                    break;
                }
                if (next < kNewtonMinDistance) {
                    break;
                }
                t = next;
            }
            if (!converged) {
                const Vec3 p = ray.position + ray.direction * t;
                converged = std::fabs(p.z - (vertexZ + freeformSag(s, p.x, p.y).sag)) < kAsphereTolerance;
            }
            if (!converged) {
                const auto sagAt = [&](double x, double y) { return freeformSag(s, x, y); };
                if (!intersectFromBase(ray, vertexZ, freeformBase(s), sagAt, &t)) {
                    return false;
                }
            }
            const Vec3 p = ray.position + ray.direction * t;
            const SagSlope f = freeformSag(s, p.x, p.y);
            hit->position = p;
            hit->normal = normalised(Vec3 { -f.dx, -f.dy, 1. });
            faceAgainst(ray.direction, hit);

            return true;
        }

        // A circular cylinder of signed radius through the axis at vertexZ, curved in x-z or in y-z.
        // Of the two roots, the one nearest the vertex plane: a steep ray can cross the vertex's half
        // of a concave cylinder twice, and the first crossing is then the wall far outside the lens.
        bool
        intersectCylinder(const Ray& ray,
                          double vertexZ,
                          double radius,
                          bool curvedInX,
                          SurfaceHit* hit)
        {
            const Vec3& d = ray.direction;
            if (d.z == 0.) {
                return false;
            }
            const double toPlane = (vertexZ - ray.position.z) / d.z;
            const double du = curvedInX ? d.x : d.y;
            const double u0 = (curvedInX ? ray.position.x : ray.position.y) + toPlane * du;
            const double a = du * du + d.z * d.z;
            const double b = u0 * du - radius * d.z;
            const double disc = b * b - a * u0 * u0;
            if (!(disc >= 0.)) {
                return false;
            }
            // Adding magnitudes of one sign: the textbook form cancels for the smaller root.
            const double root = std::sqrt(disc);
            const double q = b > 0. ? -b - root : -b + root;
            const double fromPlane = u0 * u0 / q;
            const double t = toPlane + fromPlane;
            const double z = fromPlane * d.z;
            if (!(t >= kNewtonMinDistance) || (z - radius) * radius > 0.) {
                return false;
            }
            const double u = u0 + fromPlane * du;
            const double nu = u / radius, nz = (z - radius) / radius;
            hit->position = Vec3 { ray.position.x + d.x * t, ray.position.y + d.y * t, vertexZ + z };
            hit->normal = curvedInX ? Vec3 { nu, 0., nz } : Vec3 { 0., nu, nz };
            faceAgainst(d, hit);

            return true;
        }

        Vec3
        reflect(const Vec3& d,
                const Vec3& n)
        {
            return d - n * (2. * dot(n, d));
        }

    } // namespace

    bool
    refract(const Vec3& d,
            const Vec3& n,
            double eta,
            Vec3* out)
    {
        const double cosi = dot(n, d);
        const double k = 1. - eta * eta * (1. - cosi * cosi);
        if (k < 0.) {
            return false;
        }
        *out = normalised(d * eta - n * (eta * cosi + std::sqrt(k)));

        return true;
    }

    std::vector<GhostPath>
    enumerateGhosts(const Prescription& lens)
    {
        std::vector<GhostPath> paths;
        const int n = (int)lens.surfaces.size();
        const auto reflects = [&](int i) {
            const Surface& after = lens.surfaces[i];
            const bool airBefore = i == 0 || lens.surfaces[i - 1].nd <= 1.;
            if (airBefore || after.nd <= 1.) {
                return airBefore != (after.nd <= 1.);
            }
            const Surface& before = lens.surfaces[i - 1];

            return before.nd != after.nd || before.vd != after.vd;
        };
        int first = 0;
        for (int bounce1 = 0; bounce1 < n; ++bounce1) {
            if (lens.surfaces[bounce1].type == SurfaceType::Stop) {
                first = bounce1 + 1;
            }
            if (!reflects(bounce1)) {
                continue;
            }
            for (int bounce2 = first; bounce2 < bounce1; ++bounce2) {
                if (reflects(bounce2)) {
                    paths.push_back(GhostPath { bounce1, bounce2 });
                }
            }
        }

        return paths;
    }

    TraceSystem::TraceSystem(const Prescription& lens,
                             const GlassCatalogue& catalogue,
                             const std::string& vendor,
                             double abbeOffset,
                             std::vector<double> wavelengthsNm)
        : _lens(lens)
        , _layout(lens.layout())
        , _wavelengths(std::move(wavelengthsNm))
    {
        const size_t n = _lens.surfaces.size(), w = _wavelengths.size();
        _media.reserve(n);
        _iors.resize(n * w);
        std::vector<double> dLine(n);
        for (size_t i = 0; i < n; ++i) {
            const Surface& s = _lens.surfaces[i];
            _media.push_back(matchGlass(catalogue, vendor, s.nd, s.vd, abbeOffset));
            for (size_t j = 0; j < w; ++j) {
                _iors[i * w + j] = _media[i].ior(_wavelengths[j]);
            }
            dLine[i] = _media[i].ior(kWavelengthDNm);
        }
        if (n == 0) {
            return;
        }
        if (_lens.imageDistance) {
            _imagePlaneZ = _layout.back().vertexZ + *_lens.imageDistance;
        } else {
            ParaxialFacts facts;
            std::string error;
            _imagePlaneZ = paraxialFacts(_lens, &facts, &error, dLine) ? facts.backFocusZ : _layout.back().vertexZ;
        }
    }

    double
    TraceSystem::ior(int surface,
                     int wavelengthIndex) const
    {
        if (surface < 0) {
            return 1.;
        }

        return _iors[(size_t)surface * _wavelengths.size() + (size_t)wavelengthIndex];
    }

    Ray
    TraceSystem::rayAtFrontSurface(double x,
                                   double y,
                                   const Vec3& direction) const
    {
        Ray probe { Vec3 { x, y, -1. }, Vec3 { 0., 0., 1. } };
        SurfaceHit hit;
        Ray out;
        out.direction = normalised(direction);
        if (!_lens.surfaces.empty() && intersect(0, probe, &hit)) {
            out.position = hit.position - out.direction;
        } else {
            out.position = Vec3 { x, y, 0. };
        }

        return out;
    }

    bool
    TraceSystem::intersect(int surface,
                           const Ray& ray,
                           SurfaceHit* hit) const
    {
        const Surface& s = _lens.surfaces[surface];
        const SurfaceLayout& l = _layout[surface];
        if (_useAspheric && s.isAspheric()) {
            return intersectAsphere(ray, s, l.vertexZ, hit);
        }
        if (s.type == SurfaceType::Biconic && s.conic == 0. && s.conicX == 0. && (s.curvature == 0.) != (s.curvatureX == 0.)) {
            const bool curvedInX = s.curvature == 0.;
            return intersectCylinder(ray, l.vertexZ, 1. / (curvedInX ? s.curvatureX : s.curvature), curvedInX, hit);
        }
        if (s.type == SurfaceType::Biconic || s.type == SurfaceType::Toroidal) {
            return intersectFreeform(ray, s, l.vertexZ, hit);
        }
        if (s.curvature == 0.) {
            const bool behind = surface > 0 && l.vertexZ < _layout[surface - 1].vertexZ;
            return intersectPlane(ray, l.vertexZ, hit, behind && (s.type == SurfaceType::Stop || ior(surface - 1, 0) == ior(surface, 0)));
        }
        const double radius = 1. / s.curvature;
        if (s.type == SurfaceType::CylinderX) {
            return intersectQuadric(ray, l.centreZ, radius, 0., 1., hit);
        }
        if (s.type == SurfaceType::CylinderY) {
            return intersectQuadric(ray, l.centreZ, radius, 1., 0., hit);
        }

        return intersectQuadric(ray, l.centreZ, radius, 1., 1., hit);
    }

    TraceResult
    TraceSystem::traceSequential(const Ray& ray,
                                 int wavelengthIndex,
                                 const PupilTerms* terms,
                                 double fieldX,
                                 double fieldY,
                                 int channel) const
    {
        return trace(ray, wavelengthIndex, -1, -1, terms, fieldX, fieldY, channel);
    }

    TraceResult
    TraceSystem::traceGhost(const Ray& ray,
                            int wavelengthIndex,
                            int bounce1,
                            int bounce2) const
    {
        return trace(ray, wavelengthIndex, bounce1, bounce2, nullptr, 0., 0., 1);
    }

    TraceResult
    TraceSystem::trace(const Ray& start,
                       int wavelengthIndex,
                       int bounce1,
                       int bounce2,
                       const PupilTerms* terms,
                       double fieldX,
                       double fieldY,
                       int channel) const
    {
        TraceResult result;
        Ray ray = start;
        ray.direction = normalised(ray.direction);
        const int n = (int)_lens.surfaces.size();
        const double wavelength = _wavelengths[wavelengthIndex];
        int step = bounce1 >= 0 ? 0 : 2;
        int delta = 1;
        int i = 0;
        while (i >= 0 && i < n) {
            const Surface& s = _lens.surfaces[i];
            SurfaceHit hit;
            if (!intersect(i, ray, &hit)) {
                return result;
            }
            ray.position = hit.position;
            if (i == 0) {
                const double front = s.semiDiameter > 0. ? s.semiDiameter : 1.;
                result.frontX = hit.position.x / front;
                result.frontY = hit.position.y / front;
            }
            if (s.type == SurfaceType::Stop) {
                const double h = s.semiDiameter > 0. ? s.semiDiameter : 1.;
                result.stopX = hit.position.x / h;
                result.stopY = hit.position.y / h;
            } else if (s.semiDiameter > 0.) {
                const double rrel = std::hypot(hit.position.x, hit.position.y) / s.semiDiameter;
                result.rrel = std::max(result.rrel, rrel);
                if (rrel > 1. && i < 64) {
                    result.vignettedBy |= std::uint64_t(1) << i;
                }
            }
            const bool forward = delta > 0;
            const double n1 = forward ? ior(i - 1, wavelengthIndex) : ior(i, wavelengthIndex);
            const double n2 = forward ? ior(i, wavelengthIndex) : ior(i - 1, wavelengthIndex);
            const bool bounce = (step == 0 && i == bounce1) || (step == 1 && i == bounce2);
            if (bounce) {
                const double incidence = std::acos(std::clamp(-dot(ray.direction, hit.normal), -1., 1.));
                ray.direction = reflect(ray.direction, hit.normal);
                const Coating coating = (size_t)i < _coatings.size() ? _coatings[i] : Coating();
                result.reflectance *= surfaceReflectance(coating, incidence, wavelength, n1, n2);
                ++step;
                delta = -delta;
            } else if (n1 != n2 && !refract(ray.direction, hit.normal, n1 / n2, &ray.direction)) {
                return result;
            }
            i += delta;
        }
        if (i < 0 || step == 0 || step == 1) {
            return result;
        }
        SurfaceHit image;
        double planeZ = _imagePlaneZ;
        if (terms != nullptr && !terms->neutral()) {
            planeZ += terms->deltaZAt(result.stopX, result.stopY, fieldX, fieldY, channel);
        }
        if (!intersectPlane(ray, planeZ, &image)) {
            return result;
        }
        result.ray.position = image.position;
        result.ray.direction = ray.direction;
        result.valid = true;

        return result;
    }

} // namespace Optics
} // namespace Natron
