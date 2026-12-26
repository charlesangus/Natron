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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Optics/TraceDelta.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <xmmintrin.h>

namespace Natron {
namespace Optics {

    namespace {

        // Long enough to start the chief ray in front of any first surface, short enough for its
        // intersection not to round as one from a distant object point does.
        constexpr double kStartBehindFront = 100.;

        // The most an asphere's terms may add up to at 1.1 semi-diameters, in mm, their signs aside, as a
        // polynomial about mid-aperture. Single precision cannot hold more; terms within it that run to
        // thousands of mm about the axis, and cancel, are no trouble there.
        constexpr double kLargestTermSum = 300.;

        // The coefficients, by rising powers from 0 of u = v / middle - 1, of the polynomial with
        // coefficients by rising powers from 0 of v.
        std::vector<double>
        aboutMiddle(const std::vector<double>& coefficients,
                    double middle)
        {
            std::vector<double> out(coefficients.size(), 0.);
            double power = 1.;
            for (size_t j = 0; j < coefficients.size(); ++j) {
                double binomial = 1.;
                for (size_t k = 0; k <= j; ++k) {
                    out[k] += coefficients[j] * power * binomial;
                    binomial = binomial * (double)(j - k) / (double)(k + 1);
                }
                power *= middle;
            }

            return out;
        }

        // Of the polynomial p, the quotient (p(u) - p(at)) / (u - at): one coefficient fewer than p, by
        // rising powers from 0 of u. Dividing here keeps the change of p exact near at, while powers of
        // u stay small over the whole aperture, as those of u - at would not.
        void
        appendQuotient(const std::vector<double>& p,
                       double at,
                       std::vector<float>* out)
        {
            std::vector<double> quotient(p.size() - 1);
            double sum = 0.;
            for (size_t k = quotient.size(); k-- > 0;) {
                sum = sum * at + p[k + 1];
                quotient[k] = sum;
            }
            out->insert(out->end(), quotient.begin(), quotient.end());
        }

        bool
        recordAsphere(const Surface& s,
                      double x,
                      double y,
                      DeltaSurface* out,
                      std::vector<float>* terms)
        {
            const bool odd = s.type == SurfaceType::ExtendedOddAsphere;
            const size_t n = s.coefficients.size();
            if (odd && s.coefficient(0) != 0.) {
                return false;
            }
            // The sag's terms, and the slope's divided by twice the radius, which stays finite on the
            // axis; both in powers of the radius (odd) or of its square.
            std::vector<double> sag(n + 1, 0.), slope(n + 1, 0.);
            for (size_t i = 0; i < n; ++i) {
                sag[i + 1] = s.coefficients[i];
                if (!odd) {
                    slope[i] = (i + 1.) * s.coefficients[i];
                } else if (i > 0) {
                    slope[i - 1] = 0.5 * (i + 1.) * s.coefficients[i];
                }
            }
            const double c = s.curvature, squared = x * x + y * y, radius = std::sqrt(squared);
            const double conic = (1. + s.conic) * c * c, root = std::sqrt(1. - conic * squared);
            const double semi = s.semiDiameter > 0. ? s.semiDiameter : 10.;
            const double edge = 1.1 * semi, middle = 0.5 * (odd ? edge : edge * edge), at = odd ? radius : squared;
            const std::vector<double> centred = aboutMiddle(sag, middle);
            double termSum = 0.;
            for (size_t k = 1; k <= n; ++k) {
                termSum += std::fabs(centred[k]);
            }
            if (!(termSum <= kLargestTermSum)) {
                return false;
            }
            double half = 0.;
            for (size_t i = slope.size(); i-- > 0;) {
                half = half * at + slope[i];
            }
            half += 0.5 * c / root;

            out->kind = DeltaSurfaceKind::Asphere;
            out->flags |= odd ? kDeltaOddTerms : 0;
            out->firstTerm = (std::int32_t)terms->size();
            out->termCount = (std::int32_t)n;
            const double origin = at / middle - 1.;
            appendQuotient(centred, origin, terms);
            appendQuotient(aboutMiddle(slope, middle), origin, terms);
            out->curvatureX = out->curvatureY = (float)c;
            out->curvatureZ = (float)((1. + s.conic) * c);
            out->conicX = out->conicY = (float)conic;
            out->root = (float)root;
            out->numerator = (float)squared;
            out->slopeX = out->slopeY = (float)(2. * half);
            out->radius = (float)radius;
            out->termScale = (float)(1. / middle);
            out->termOrigin = (float)origin;

            return std::isfinite(root) && root > 0.;
        }

        bool
        recordBiconic(const Surface& s,
                      double x,
                      double y,
                      DeltaSurface* out)
        {
            const double cx = s.curvatureX, cy = s.curvature;
            const double conicX = (1. + s.conicX) * cx * cx, conicY = (1. + s.conic) * cy * cy;
            const double numerator = cx * x * x + cy * y * y;
            const double root = std::sqrt(1. - conicX * x * x - conicY * y * y);
            const double spread = numerator / (root * (1. + root) * (1. + root));

            out->kind = DeltaSurfaceKind::Biconic;
            out->curvatureX = (float)cx;
            out->curvatureY = (float)cy;
            out->curvatureZ = (float)(std::fabs(cx) > std::fabs(cy) ? (1. + s.conicX) * cx : (1. + s.conic) * cy);
            out->conicX = (float)conicX;
            out->conicY = (float)conicY;
            out->root = (float)root;
            out->numerator = (float)numerator;
            out->slopeX = (float)(2. * cx / (1. + root) + conicX * spread);
            out->slopeY = (float)(2. * cy / (1. + root) + conicY * spread);

            return std::isfinite(root) && root > 0.;
        }

        void
        recordQuadric(double curvature,
                      bool flatX,
                      bool flatY,
                      DeltaSurface* out)
        {
            out->kind = DeltaSurfaceKind::Quadric;
            out->curvatureX = flatX ? 0.f : (float)curvature;
            out->curvatureY = flatY ? 0.f : (float)curvature;
            out->curvatureZ = (float)curvature;
            out->flatX = flatX ? 1.f : 0.f;
            out->flatY = flatY ? 1.f : 0.f;
        }

        // The surface kinds as TraceSystem::intersect() tells them apart.
        bool
        recordShape(const Surface& s,
                    bool useAspheric,
                    const Vec3& point,
                    DeltaSurface* out,
                    std::vector<float>* terms)
        {
            if (useAspheric && s.isAspheric()) {
                return recordAsphere(s, point.x, point.y, out, terms);
            }
            if (s.type == SurfaceType::Toroidal) {
                return false;
            }
            if (s.type == SurfaceType::Biconic) {
                if (s.conic == 0. && s.conicX == 0. && (s.curvature == 0.) != (s.curvatureX == 0.)) {
                    recordQuadric(s.curvature + s.curvatureX, s.curvatureX == 0., s.curvature == 0., out);

                    return true;
                }

                return recordBiconic(s, point.x, point.y, out);
            }
            if (s.curvature != 0.) {
                recordQuadric(s.curvature, s.type == SurfaceType::CylinderX, s.type == SurfaceType::CylinderY, out);
            }

            return true;
        }

    } // namespace

    bool
    recordChiefRay(const TraceSystem& system,
                   int wavelengthIndex,
                   const Vec3& origin,
                   double frontX,
                   double frontY,
                   double sensorZ,
                   DeltaChief* chief)
    {
        *chief = DeltaChief();
        const std::vector<Surface>& surfaces = system.prescription().surfaces;
        const std::vector<SurfaceLayout> layout = system.prescription().layout();
        const Vec3 along { frontX - origin.x, frontY - origin.y, -origin.z };
        const double distance = std::sqrt(along.x * along.x + along.y * along.y + along.z * along.z);
        if (!(along.z > 0.)) {
            return false;
        }
        Vec3 d { along.x / distance, along.y / distance, along.z / distance };
        chief->direction[0] = (float)d.x;
        chief->direction[1] = (float)d.y;
        chief->direction[2] = (float)d.z;
        chief->perDistance = (float)(1. / distance);
        chief->front[0] = frontX;
        chief->front[1] = frontY;

        const double back = std::min(distance, kStartBehindFront);
        Ray ray { Vec3 { frontX - back * d.x, frontY - back * d.y, -back * d.z }, d };
        double fromZ = 0.;
        chief->surfaces.reserve(surfaces.size());
        for (size_t i = 0; i < surfaces.size(); ++i) {
            const Surface& s = surfaces[i];
            SurfaceHit hit;
            if (!system.intersect((int)i, ray, &hit)) {
                return false;
            }
            const Vec3& n = hit.normal;
            const double cosine = n.x * d.x + n.y * d.y + n.z * d.z;
            // A ray that meets the surface from its far side: the equations take the normal's sign as
            // given.
            if (!(d.z > 0.) || !(n.z < 0.) || !(cosine < 0.)) {
                return false;
            }
            const Vec3 p { hit.position.x, hit.position.y, hit.position.z - layout[i].vertexZ };
            const bool stop = s.type == SurfaceType::Stop;
            const double perSemi = s.semiDiameter > 0. ? 1. / s.semiDiameter : 1.;

            DeltaSurface out;
            if (!recordShape(s, system.useAspheric(), p, &out, &chief->terms)) {
                return false;
            }
            out.flags |= stop ? kDeltaStop : s.semiDiameter > 0. ? kDeltaRim
                                                                 : 0;
            const double before = system.ior((int)i - 1, wavelengthIndex), after = system.ior((int)i, wavelengthIndex);
            if (out.kind == DeltaSurfaceKind::Plane && i > 0 && layout[i].vertexZ < layout[i - 1].vertexZ
                && (stop || system.ior((int)i - 1, 0) == system.ior((int)i, 0))) {
                out.flags |= kDeltaVirtual;
            }
            out.point[0] = (float)p.x;
            out.point[1] = (float)p.y;
            out.point[2] = (float)p.z;
            out.travel = (float)((hit.position.z - fromZ) / d.z);
            out.direction[0] = (float)d.x;
            out.direction[1] = (float)d.y;
            out.direction[2] = (float)d.z;
            out.cosine = (float)cosine;
            out.normal[0] = (float)n.x;
            out.normal[1] = (float)n.y;
            out.normal[2] = (float)n.z;
            out.gradientLength = (float)(-1. / n.z);
            out.rimExcess = (float)(p.x * p.x + p.y * p.y - s.semiDiameter * s.semiDiameter);
            out.perSemi = (float)perSemi;
            if (i == 0) {
                chief->firstSurface[0] = p.x * perSemi;
                chief->firstSurface[1] = p.y * perSemi;
            }
            if (stop) {
                chief->stop[0] = p.x * perSemi;
                chief->stop[1] = p.y * perSemi;
            }
            fromZ = hit.position.z;
            ray.position = hit.position;
            if (before != after) {
                const double eta = before / after;
                if (!refract(d, n, eta, &d)) {
                    return false;
                }
                const double refracted = std::sqrt(1. - eta * eta * (1. - cosine * cosine));
                out.flags |= kDeltaRefracts;
                out.eta = (float)eta;
                out.refractedCosine = (float)refracted;
                out.bend = (float)(eta * cosine + refracted);
                ray.direction = d;
            }
            chief->surfaces.push_back(out);
        }
        if (!(d.z > 0.)) {
            return false;
        }
        const double exitTravel = (sensorZ - fromZ) / d.z;
        chief->exitDirection[0] = (float)d.x;
        chief->exitDirection[1] = (float)d.y;
        chief->exitDirection[2] = (float)d.z;
        chief->exitTravel = (float)exitTravel;
        chief->landing[0] = ray.position.x + exitTravel * d.x;
        chief->landing[1] = ray.position.y + exitTravel * d.y;
        for (int a = 0; a < 2; ++a) {
            chief->slope[a] = (a == 0 ? d.x : d.y) / d.z;
            chief->exitSlope[a] = (float)chief->slope[a];
        }

        return true;
    }

    namespace {

// Every function below is inlined into the two instruction sets' entry points, so no vector crosses a
// call whose convention would depend on them.
#define DELTA_INLINE [[gnu::always_inline]] inline

        typedef float Lanes __attribute__((vector_size(4 * kDeltaLanes)));
        typedef std::int32_t Mask __attribute__((vector_size(4 * kDeltaLanes)));

        // A solve is done when it is this near the surface, in mm, and takes one more step, which
        // leaves rounding only.
        constexpr float kConverged = 1e-4f;
        constexpr int kChiefEvaluations = 6;
        constexpr int kBaseEvaluations = 20;
        constexpr float kLeastRate = 1e-6f;
        constexpr float kLargestStep = 10.f;
        // Rounding on a ray that starts on the surface, not a miss.
        constexpr float kBehindTolerance = 1e-5f;

        // Two halves for either instruction set: an eight-wide root would need code of its own.
        DELTA_INLINE void
        squareRoot(const Lanes& a,
                   Lanes* out)
        {
            __m128 half[2];
            std::memcpy(half, &a, sizeof half);
            half[0] = _mm_sqrt_ps(half[0]);
            half[1] = _mm_sqrt_ps(half[1]);
            std::memcpy(out, half, sizeof half);
        }

        DELTA_INLINE bool
        any(const Mask& a)
        {
            __m128 half[2];
            std::memcpy(half, &a, sizeof half);

            return (_mm_movemask_ps(half[0]) | _mm_movemask_ps(half[1])) != 0;
        }

        // The change of a surface's sag from the chief ray's hit, and of its gradient.
        struct SagChange {
            Lanes sag, gradientX, gradientY;
            // False past the edge of the conic, where the sag has no value.
            Mask inside;
        };

        // At offset (x, y) from the chief ray's hit.
        DELTA_INLINE void
        asphereChange(const DeltaSurface& f,
                      const float* terms,
                      const Lanes& x,
                      const Lanes& y,
                      SagChange* out)
        {
            const Lanes zero {};
            const float c = f.curvatureY, conic = f.conicY, root0 = f.root;
            const Lanes atX = f.point[0] + x, atY = f.point[1] + y;
            const Lanes squared = x * (2.f * f.point[0] + x) + y * (2.f * f.point[1] + y);
            const Lanes radicand = 1.f - conic * (f.numerator + squared);
            out->inside = radicand > 0.f;
            Lanes root;
            squareRoot(out->inside ? radicand : zero + 1.f, &root);
            const Lanes rootFell = conic * squared / (root + root0);
            Lanes sag = c * (squared * (1.f + root0) + f.numerator * rootFell) / ((1.f + root) * (1.f + root0));
            Lanes half = 0.5f * c * rootFell / (root * root0);

            Lanes w = squared * f.termScale;
            if (f.flags & kDeltaOddTerms) {
                Lanes radius;
                squareRoot(atX * atX + atY * atY, &radius);
                // On the axis both radii are 0, and so is the change.
                w = w / (radius + f.radius + 1e-20f);
            }
            const Lanes u = f.termOrigin + w;
            Lanes sagTerms {}, slopeTerms {};
            for (int k = f.termCount; k-- > 0;) {
                sagTerms = sagTerms * u + terms[k];
                slopeTerms = slopeTerms * u + terms[f.termCount + k];
            }
            sag += sagTerms * w;
            half += slopeTerms * w;
            out->sag = sag;
            out->gradientX = 2.f * half * atX + f.slopeX * x;
            out->gradientY = 2.f * half * atY + f.slopeY * y;
        }

        DELTA_INLINE void
        biconicChange(const DeltaSurface& f,
                      const Lanes& x,
                      const Lanes& y,
                      SagChange* out)
        {
            const Lanes zero {};
            const float root0 = f.root;
            const Lanes atX = f.point[0] + x, atY = f.point[1] + y;
            const Lanes squaredX = x * (2.f * f.point[0] + x), squaredY = y * (2.f * f.point[1] + y);
            const Lanes numerator = f.curvatureX * squaredX + f.curvatureY * squaredY;
            const Lanes fall = f.conicX * squaredX + f.conicY * squaredY;
            const Lanes radicand = root0 * root0 - fall;
            out->inside = radicand > 0.f;
            Lanes root;
            squareRoot(out->inside ? radicand : zero + 1.f, &root);
            const Lanes rootRise = -fall / (root + root0);
            const Lanes perDepths = 1.f / ((1.f + root) * (1.f + root0));
            out->sag = (numerator * (1.f + root0) - f.numerator * rootRise) * perDepths;
            // The gradient is x (2 curvatureX / (1 + root) + conicX numerator / q), q = root (1 + root)^2.
            const float q0 = root0 * (1.f + root0) * (1.f + root0);
            const Lanes q = root * (1.f + root) * (1.f + root);
            const Lanes qRise = rootRise * (1.f + 2.f * (root + root0) + root * root + root * root0 + root0 * root0);
            const Lanes spread = (numerator - f.numerator * qRise / q0) / q;
            const Lanes slopeX = f.conicX * spread - 2.f * f.curvatureX * rootRise * perDepths;
            const Lanes slopeY = f.conicY * spread - 2.f * f.curvatureY * rootRise * perDepths;
            out->gradientX = slopeX * atX + f.slopeX * x;
            out->gradientY = slopeY * atY + f.slopeY * y;
        }

        // From (x, y, z) from the chief ray's hit, along direction d: how far the surface's base conic
        // is, or the closest approach to it. As the double-precision tracer's restart.
        DELTA_INLINE void
        distanceToBase(const DeltaSurface& f,
                       const Lanes& x,
                       const Lanes& y,
                       const Lanes& z,
                       const Lanes& dx,
                       const Lanes& dy,
                       const Lanes& dz,
                       Lanes* out)
        {
            const Lanes toPlane = -(f.point[2] + z) / dz;
            const Lanes atX = f.point[0] + x + toPlane * dx, atY = f.point[1] + y + toPlane * dy;
            const Lanes a = f.curvatureX * dx * dx + f.curvatureY * dy * dy + f.curvatureZ * dz * dz;
            const Lanes b = f.curvatureX * atX * dx + f.curvatureY * atY * dy - dz;
            const Lanes g = f.curvatureX * atX * atX + f.curvatureY * atY * atY;
            const Lanes discriminant = b * b - a * g, zero {};
            const Mask meets = discriminant >= 0.f;
            Lanes root;
            squareRoot(meets ? discriminant : zero, &root);
            const Lanes q = b > 0.f ? -b - root : root - b;
            const Lanes hit = q != 0.f ? g / q : zero;
            *out = toPlane + (meets ? hit : -b / a);
        }

        // Newton's method for the distance along the ray to a surface with no closed form, first from
        // the chief ray's own path length and, for the lanes that lose their way from there, from the
        // base conic, where a step out of the conic is halved. Only a crossing from the vertex's side
        // of the surface counts. *valid loses the lanes with none.
        template <typename ChangeAt>
        DELTA_INLINE void
        solve(const DeltaSurface& f,
              const ChangeAt& changeAt,
              const Lanes& x,
              const Lanes& y,
              const Lanes& z,
              const Lanes& dx,
              const Lanes& dy,
              const Lanes& dz,
              Lanes* distance,
              Mask* valid)
        {
            const Lanes zero {};
            const float gradientX0 = f.normal[0] * f.gradientLength, gradientY0 = f.normal[1] * f.gradientLength;
            Lanes s = zero, residual, rate;
            SagChange change;
            const auto evaluate = [&](const Lanes& at) __attribute__((always_inline)) {
                changeAt(x + at * dx, y + at * dy, &change);
                residual = z + at * dz - change.sag;
                rate = dz - (gradientX0 + change.gradientX) * dx - (gradientY0 + change.gradientY) * dy;
            };
            Mask found {}, live = *valid;
            for (int i = 0; i < kChiefEvaluations && any(live); ++i) {
                evaluate(s);
                live &= change.inside & (rate > kLeastRate);
                Lanes step = -residual / rate;
                step = step > kLargestStep ? zero + kLargestStep : step;
                step = step < -kLargestStep ? zero - kLargestStep : step;
                s = live ? s + step : s;
                const Mask close = live & (residual < kConverged) & (residual > -kConverged);
                found |= close;
                live &= ~close;
            }
            live = *valid & ~found;
            if (any(live)) {
                Lanes start;
                distanceToBase(f, x, y, z, dx, dy, dz, &start);
                s = live ? start : s;
                Lanes step = zero;
                for (int i = 0; i < kBaseEvaluations && any(live); ++i) {
                    evaluate(s + step);
                    const Mask outside = ~change.inside;
                    live &= change.inside | (step != 0.f);
                    s = live & change.inside ? s + step : s;
                    live &= outside | (rate > kLeastRate) | (rate < -kLeastRate);
                    Lanes next = -residual / rate;
                    const Mask close = live & change.inside & (residual < kConverged) & (residual > -kConverged);
                    s = close ? s + next : s;
                    found |= close & (rate > 0.f);
                    live &= ~close;
                    next = next > kLargestStep ? zero + kLargestStep : next;
                    next = next < -kLargestStep ? zero - kLargestStep : next;
                    step = outside ? 0.5f * step : next;
                }
            }
            *distance = s;
            *valid &= found;
        }

        DELTA_INLINE void
        traceLanes(const DeltaChief& chief,
                   const float* offsetX,
                   const float* offsetY,
                   DeltaHits* hits)
        {
            const Lanes zero {};
            // The ray's offset from the chief ray's hit, and the change of its direction.
            Lanes x, y, z {}, ex, ey, ez;
            std::memcpy(&x, offsetX, sizeof x);
            std::memcpy(&y, offsetY, sizeof y);
            {
                const float* const d = chief.direction;
                const float per = chief.perDistance;
                // How much longer the ray's way from the object point is, relative to the chief ray's.
                const Lanes q = (2.f * (d[0] * x + d[1] * y) + (x * x + y * y) * per) * per;
                Lanes root;
                squareRoot(1.f + q, &root);
                const Lanes longer = q / (1.f + root), scale = 1.f / (1.f + longer);
                ex = (x * per - d[0] * longer) * scale;
                ey = (y * per - d[1] * longer) * scale;
                ez = -(d[2] * longer) * scale;
            }
            Lanes stopX {}, stopY {}, firstX {}, firstY {};
            Mask valid = zero == zero, blocked {};
            const size_t count = chief.surfaces.size();
            for (size_t i = 0; i < count; ++i) {
                const DeltaSurface& f = chief.surfaces[i];
                const Lanes dx = f.direction[0] + ex, dy = f.direction[1] + ey, dz = f.direction[2] + ez;
                x += f.travel * ex;
                y += f.travel * ey;
                z += f.travel * ez;
                valid &= dz > 0.f;
                // The path length beyond the chief ray's, and the change of the normal.
                Lanes s, nx {}, ny {}, nz {};
                if (f.kind == DeltaSurfaceKind::Plane) {
                    s = -z / dz;
                    x += s * dx;
                    y += s * dy;
                    z = zero;
                } else if (f.kind == DeltaSurfaceKind::Quadric) {
                    const float cx = f.curvatureX, cy = f.curvatureY, cz = f.curvatureZ;
                    const Lanes g = 2.f * (f.normal[0] * x + f.normal[1] * y + f.normal[2] * z)
                        + (cx * x * x + cy * y * y + cz * z * z);
                    const Lanes b = (f.normal[0] + cx * x) * dx + (f.normal[1] + cy * y) * dy + (f.normal[2] + cz * z) * dz;
                    const Lanes a = cz * (1.f - f.flatX * dx * dx - f.flatY * dy * dy);
                    const Lanes discriminant = b * b - a * g;
                    const Mask meets = discriminant >= 0.f;
                    Lanes root;
                    squareRoot(meets ? discriminant : zero, &root);
                    s = -g / (b - root);
                    x += s * dx;
                    y += s * dy;
                    z += s * dz;
                    nx = cx * x;
                    ny = cy * y;
                    nz = cz * z;
                    valid &= meets & (f.normal[2] + nz <= 0.f);
                } else {
                    SagChange change;
                    if (f.kind == DeltaSurfaceKind::Asphere) {
                        const float* const terms = chief.terms.data() + f.firstTerm;
                        const auto changeAt = [&](const Lanes& atX, const Lanes& atY, SagChange* out) __attribute__((always_inline)) {
                            asphereChange(f, terms, atX, atY, out);
                        };
                        solve(f, changeAt, x, y, z, dx, dy, dz, &s, &valid);
                        x += s * dx;
                        y += s * dy;
                        changeAt(x, y, &change);
                    } else {
                        const auto changeAt = [&](const Lanes& atX, const Lanes& atY, SagChange* out) __attribute__((always_inline)) {
                            biconicChange(f, atX, atY, out);
                        };
                        solve(f, changeAt, x, y, z, dx, dy, dz, &s, &valid);
                        x += s * dx;
                        y += s * dy;
                        changeAt(x, y, &change);
                    }
                    z += s * dz;
                    valid &= change.inside;
                    const Lanes &ux = change.gradientX, &uy = change.gradientY;
                    const float length0 = f.gradientLength;
                    const Lanes q = 2.f * length0 * (f.normal[0] * ux + f.normal[1] * uy) + ux * ux + uy * uy;
                    Lanes length;
                    squareRoot(length0 * length0 + q, &length);
                    const Lanes longer = q / (length + length0);
                    nx = (ux - f.normal[0] * longer) / length;
                    ny = (uy - f.normal[1] * longer) / length;
                    nz = -(f.normal[2] * longer) / length;
                }
                if (i > 0 && !(f.flags & kDeltaVirtual)) {
                    valid &= f.travel + s > -kBehindTolerance;
                }
                if (!any(valid)) {
                    break;
                }
                if (i == 0) {
                    firstX = x * f.perSemi;
                    firstY = y * f.perSemi;
                }
                if (f.flags & kDeltaStop) {
                    stopX = x * f.perSemi;
                    stopY = y * f.perSemi;
                }
                if (f.flags & kDeltaRim) {
                    blocked |= f.rimExcess + x * (2.f * f.point[0] + x) + y * (2.f * f.point[1] + y) > 0.f;
                }
                if (f.flags & kDeltaRefracts) {
                    // The refracted direction is eta d - bend n with bend = eta cosine + refracted.
                    const Lanes cosine = f.normal[0] * ex + f.normal[1] * ey + f.normal[2] * ez + nx * dx + ny * dy + nz * dz;
                    const Lanes squared = f.eta * f.eta * cosine * (2.f * f.cosine + cosine);
                    const Lanes refractedSquared = f.refractedCosine * f.refractedCosine + squared;
                    const Mask refracts = refractedSquared >= 0.f;
                    Lanes refracted;
                    squareRoot(refracts ? refractedSquared : zero, &refracted);
                    const Lanes bendMore = f.eta * cosine + squared / (refracted + f.refractedCosine);
                    const Lanes bend = f.bend + bendMore;
                    valid &= refracts & (f.cosine + cosine <= 0.f);
                    ex = f.eta * ex - nx * bend - f.normal[0] * bendMore;
                    ey = f.eta * ey - ny * bend - f.normal[1] * bendMore;
                    ez = f.eta * ez - nz * bend - f.normal[2] * bendMore;
                }
            }
            const float* const d = chief.exitDirection;
            const Lanes dz = d[2] + ez;
            valid &= dz > kLeastRate;
            x += chief.exitTravel * ex;
            y += chief.exitTravel * ey;
            z += chief.exitTravel * ez;
            const Lanes s = -z / dz;
            x += s * (d[0] + ex);
            y += s * (d[1] + ey);
            const Lanes slopeX = (ex - chief.exitSlope[0] * ez) / dz, slopeY = (ey - chief.exitSlope[1] * ez) / dz;
            std::memcpy(hits->landingX, &x, sizeof x);
            std::memcpy(hits->landingY, &y, sizeof y);
            std::memcpy(hits->slopeX, &slopeX, sizeof slopeX);
            std::memcpy(hits->slopeY, &slopeY, sizeof slopeY);
            std::memcpy(hits->stopX, &stopX, sizeof stopX);
            std::memcpy(hits->stopY, &stopY, sizeof stopY);
            std::memcpy(hits->firstSurfaceX, &firstX, sizeof firstX);
            std::memcpy(hits->firstSurfaceY, &firstY, sizeof firstY);
            std::memcpy(hits->blocked, &blocked, sizeof blocked);
            std::memcpy(hits->valid, &valid, sizeof valid);
        }

#undef DELTA_INLINE

        void
        traceBaseline(const DeltaChief& chief,
                      const float* x,
                      const float* y,
                      DeltaHits* hits)
        {
            traceLanes(chief, x, y, hits);
        }

        // Without FMA, so that every operation rounds as the baseline's does.
        [[gnu::target("avx,avx2")]] void
        traceAvx2(const DeltaChief& chief,
                  const float* x,
                  const float* y,
                  DeltaHits* hits)
        {
            traceLanes(chief, x, y, hits);
        }

        typedef void (*TraceFn)(const DeltaChief&, const float*, const float*, DeltaHits*);

    } // namespace

    bool
    deltaCodeSupported(DeltaCode code)
    {
        static const bool avx2 = [] {
            __builtin_cpu_init();

            return __builtin_cpu_supports("avx2") != 0;
        }();

        return code != DeltaCode::Avx2 || avx2;
    }

    void
    traceDeltas(const DeltaChief& chief,
                const float x[kDeltaLanes],
                const float y[kDeltaLanes],
                DeltaHits* hits,
                DeltaCode code)
    {
        static const TraceFn best = deltaCodeSupported(DeltaCode::Avx2) ? &traceAvx2 : &traceBaseline;
        const TraceFn trace = code == DeltaCode::Best ? best : code == DeltaCode::Avx2 ? &traceAvx2
                                                                                       : &traceBaseline;
        trace(chief, x, y, hits);
    }

} // namespace Optics
} // namespace Natron
