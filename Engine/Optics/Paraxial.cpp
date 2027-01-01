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

#include "Engine/Optics/Paraxial.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace Natron {
namespace Optics {

    namespace {

        struct YNu {
            double y = 0.;
            // Reduced angle: index times the ray's slope.
            double nu = 0.;
        };

        class ParaxialSystem {
        public:
            ParaxialSystem(const Prescription& lens,
                           const std::vector<double>& mediumIndex,
                           Meridian meridian)
                : _lens(lens)
            {
                const size_t n = lens.surfaces.size();
                _index.resize(n);
                _power.resize(n);
                for (size_t i = 0; i < n; ++i) {
                    const Surface& s = lens.surfaces[i];
                    _index[i] = i < mediumIndex.size() ? mediumIndex[i] : (s.nd > 1. ? s.nd : 1.);
                    _power[i] = curvature(s, meridian);
                }
            }

            size_t size() const { return _lens.surfaces.size(); }
            double indexBefore(size_t i) const { return i == 0 ? 1. : _index[i - 1]; }
            double indexAfter(size_t i) const { return _index[i]; }
            double power(size_t i) const { return _power[i] * (indexAfter(i) - indexBefore(i)); }

            // Traces from the first vertex plane in object space through surfaces [0, end); when end is
            // less than the surface count the ray is left at vertex end, before it refracts there.
            YNu trace(YNu r, size_t end) const
            {
                for (size_t i = 0; i < end; ++i) {
                    r.nu -= r.y * _power[i] * (indexAfter(i) - indexBefore(i));
                    if (i + 1 < end) {
                        r.y += _lens.surfaces[i].spacing * r.nu / indexAfter(i);
                    }
                }
                if (end < size() && end > 0) {
                    r.y += _lens.surfaces[end - 1].spacing * r.nu / indexAfter(end - 1);
                }

                return r;
            }

        private:
            const Prescription& _lens;
            std::vector<double> _index;
            std::vector<double> _power;

            // Paraxial curvature: an r^2 aspheric term adds 2 a to the vertex curvature.
            static double curvature(const Surface& s,
                                    Meridian meridian)
            {
                if ((s.type == SurfaceType::CylinderX && meridian == Meridian::XZ) || (s.type == SurfaceType::CylinderY && meridian == Meridian::YZ)) {
                    return 0.;
                }
                if (s.type == SurfaceType::Biconic && meridian == Meridian::XZ) {
                    return s.curvatureX;
                }
                if (s.type == SurfaceType::Toroidal && meridian == Meridian::XZ) {
                    return s.rotationRadius == 0. ? 0. : 1. / s.rotationRadius;
                }
                double c = s.curvature;
                if (s.type == SurfaceType::EvenAsphere || s.type == SurfaceType::ExtendedAsphere || s.type == SurfaceType::Toroidal) {
                    c += 2. * s.coefficient(0);
                } else if (s.type == SurfaceType::ExtendedOddAsphere) {
                    c += 2. * s.coefficient(1);
                }

                return c;
            }
        };

        // z of the paraxial image of the axial point at objectZ.
        double
        imageZOf(const Prescription& lens,
                 const ParaxialSystem& system,
                 double objectZ)
        {
            const size_t n = system.size();
            // A ray from the axial object point reaching the first vertex at unit height; a point on
            // the first vertex leaves it at unit angle instead. Behind the vertex (a negative
            // distance, past infinity) it is the point the ray converges towards.
            const YNu r = (objectZ == 0.) ? system.trace(YNu { 0., 1. }, n) : system.trace(YNu { 1., 1. / -objectZ }, n);
            if (r.nu == 0.) {
                // From the front focal point the light leaves parallel: the image is at infinity.
                return std::numeric_limits<double>::infinity();
            }

            // Inside the front focal point the light leaves diverging, and this is the virtual image
            // in front of the last vertex.
            return lens.layout().back().vertexZ - r.y * system.indexAfter(n - 1) / r.nu;
        }

        // How far behind its vertex a surface reaches at height h in one meridian, polynomial terms
        // included; negative in front of the vertex.
        double
        sagAt(const Surface& s,
              Meridian meridian,
              double h)
        {
            double c = s.curvature, k = s.conic;
            if ((s.type == SurfaceType::CylinderX && meridian == Meridian::XZ) || (s.type == SurfaceType::CylinderY && meridian == Meridian::YZ)) {
                c = 0.;
                k = 0.;
            } else if (s.type == SurfaceType::Biconic && meridian == Meridian::XZ) {
                c = s.curvatureX;
                k = s.conicX;
            } else if (s.type == SurfaceType::Toroidal && meridian == Meridian::XZ) {
                c = s.rotationRadius == 0. ? 0. : 1. / s.rotationRadius;
                k = 0.;
            }
            double z = 0.;
            if (c != 0.) {
                const double q = 1. - (1. + k) * c * c * h * h;
                // Past the conic's edge the surface reaches no further than its vertex radius.
                z = q > 0. ? c * h * h / (1. + std::sqrt(q)) : 1. / c;
            }
            const bool polynomial = s.isAspheric() || (s.type == SurfaceType::Toroidal && meridian == Meridian::YZ);
            for (size_t i = 0; polynomial && i < s.coefficients.size(); ++i) {
                const double power = s.type == SurfaceType::ExtendedOddAsphere ? (double)(i + 1) : (double)(2 * i + 2);
                z += s.coefficients[i] * std::pow(h, power);
            }

            return std::isfinite(z) ? z : 0.;
        }

        // Per surface, the height in one meridian that light reaches: the axial marginal ray at full
        // aperture plus the chief ray of the widest field whose chief ray clears every semi-diameter,
        // capped by the semi-diameter. The lens carries no field of its own, so its apertures set
        // one. Where the lens has no paraxial focus, the semi-diameters alone.
        std::vector<double>
        beamFootprint(const Prescription& lens,
                      const std::vector<double>& mediumIndex,
                      Meridian meridian)
        {
            const size_t n = lens.surfaces.size();
            std::vector<double> out(n);
            for (size_t i = 0; i < n; ++i) {
                out[i] = lens.surfaces[i].semiDiameter;
            }
            ParaxialFacts f;
            std::string ignored;
            if (!paraxialFacts(lens, &f, &ignored, mediumIndex, meridian)) {
                return out;
            }
            const ParaxialSystem system(lens, mediumIndex, meridian);
            std::vector<double> marginal(n), chief(n);
            double field = std::numeric_limits<double>::infinity();
            for (size_t i = 0; i < n; ++i) {
                marginal[i] = std::fabs(system.trace(YNu { f.entrancePupilSemiDiameter, 0. }, i).y);
                // Per unit slope in object space, through the centre of the entrance pupil.
                chief[i] = std::fabs(system.trace(YNu { -f.entrancePupilZ, 1. }, i).y);
                if (chief[i] > 0. && lens.surfaces[i].semiDiameter > 0.) {
                    field = std::min(field, lens.surfaces[i].semiDiameter / chief[i]);
                }
            }
            if (!std::isfinite(field)) {
                field = 0.;
            }
            for (size_t i = 0; i < n; ++i) {
                const double reach = marginal[i] + field * chief[i];
                const double semi = lens.surfaces[i].semiDiameter;
                out[i] = semi > 0. ? std::min(semi, reach) : reach;
            }

            return out;
        }

        // The x-z image less the y-z image of the object distanceMm in front of the y-z entrance
        // pupil; NaN where either meridian has no paraxial image.
        double
        meridianSplit(const Prescription& lens,
                      double distanceMm,
                      const std::vector<double>& mediumIndex)
        {
            ParaxialFacts y;
            std::string ignored;
            if (!paraxialFacts(lens, &y, &ignored, mediumIndex, Meridian::YZ)) {
                return std::numeric_limits<double>::quiet_NaN();
            }
            const double objectZ = y.entrancePupilZ - distanceMm;
            const ParaxialSystem ySystem(lens, mediumIndex, Meridian::YZ);
            const ParaxialSystem xSystem(lens, mediumIndex, Meridian::XZ);
            const double split = imageZOf(lens, xSystem, objectZ) - imageZOf(lens, ySystem, objectZ);

            return std::isfinite(split) ? split : std::numeric_limits<double>::quiet_NaN();
        }

    } // namespace

    bool
    paraxialFacts(const Prescription& lens,
                  ParaxialFacts* out,
                  std::string* error,
                  const std::vector<double>& mediumIndex,
                  Meridian meridian)
    {
        const int stop = lens.stopIndex();
        if (stop < 0) {
            *error = "the lens has no stop";

            return false;
        }
        const ParaxialSystem system(lens, mediumIndex, meridian);
        const size_t n = system.size();
        const double nImage = system.indexAfter(n - 1);

        const YNu marginal = system.trace(YNu { 1., 0. }, n);
        if (!(std::fabs(marginal.nu) > 1e-12)) {
            *error = "the lens does not focus parallel light";

            return false;
        }
        const std::vector<SurfaceLayout> layout = lens.layout();
        const double lastZ = layout.back().vertexZ;
        ParaxialFacts f;
        // A unit-height ray leaving with reduced angle nu' has EFL = -1 / nu' (image-space index
        // included), and crosses the axis -y n / nu' after the last vertex.
        f.effectiveFocalLength = -1. / marginal.nu;
        f.backFocalDistance = -marginal.y * nImage / marginal.nu;
        f.backFocusZ = lastZ + f.backFocalDistance;

        // An image-space ray parallel to the axis, traced backwards, is the forward ray that leaves
        // parallel; by linearity it is the combination of the unit height and unit angle rays that
        // exits with nu' = 0.
        const YNu angular = system.trace(YNu { 0., 1. }, n);
        // y0 + t u0 with u0 chosen so that marginal.nu * 1 + angular.nu * u0 = 0.
        const double u0 = -marginal.nu / angular.nu;
        f.frontFocusZ = std::isfinite(u0) && u0 != 0. ? -1. / u0 : -std::numeric_limits<double>::infinity();

        // At the stop vertex: y_stop = A y0 + B u0, with y0 and u0 at the first vertex.
        const double A = system.trace(YNu { 1., 0. }, (size_t)stop).y;
        const double B = system.trace(YNu { 0., 1. }, (size_t)stop).y;
        if (!(std::fabs(A) > 1e-12)) {
            *error = "the stop is at a focus of the front group";

            return false;
        }
        // The chief ray through the stop centre crosses the axis in object space at z = B / A.
        f.entrancePupilZ = B / A;
        const double stopSemi = lens.surfaces[stop].semiDiameter;
        f.entrancePupilSemiDiameter = stopSemi / std::fabs(A);
        f.paraxialFNumber = f.entrancePupilSemiDiameter > 0.
            ? std::fabs(f.effectiveFocalLength) / (2. * f.entrancePupilSemiDiameter)
            : 0.;
        f.fNumber = lens.fNumber > 0. ? lens.fNumber : f.paraxialFNumber;
        *out = f;

        return true;
    }

    bool
    focusTo(const Prescription& lens,
            double distanceMm,
            double* imagePlaneZ,
            std::string* error,
            const std::vector<double>& mediumIndex,
            Meridian meridian)
    {
        ParaxialFacts f;
        if (!paraxialFacts(lens, &f, error, mediumIndex, meridian)) {
            return false;
        }
        const double objectZ = f.entrancePupilZ - distanceMm;
        const ParaxialSystem system(lens, mediumIndex, meridian);
        *imagePlaneZ = imageZOf(lens, system, objectZ);

        return true;
    }

    bool
    squeeze(const Prescription& lens,
            double* out,
            std::string* error,
            const std::vector<double>& mediumIndex)
    {
        ParaxialFacts y, x;
        if (!paraxialFacts(lens, &y, error, mediumIndex, Meridian::YZ) || !paraxialFacts(lens, &x, error, mediumIndex, Meridian::XZ)) {
            return false;
        }
        if (!(std::fabs(x.effectiveFocalLength) > 1e-12)) {
            *error = "the lens has no focal length in x";

            return false;
        }
        *out = y.effectiveFocalLength / x.effectiveFocalLength;

        return true;
    }

    bool
    frontGroupTravel(const Prescription& lens,
                     int gap,
                     double focalLengthMm,
                     const std::vector<double>& mediumIndex,
                     double* minSpacing,
                     double* maxSpacing)
    {
        if (gap < 0 || (size_t)gap + 1 >= lens.surfaces.size()) {
            return false;
        }
        const Surface& front = lens.surfaces[gap];
        const Surface& back = lens.surfaces[gap + 1];
        const int samples = 64;
        double clearance = 0.;
        for (const Meridian meridian : { Meridian::YZ, Meridian::XZ }) {
            const std::vector<double> footprint = beamFootprint(lens, mediumIndex, meridian);
            const double height = std::max(footprint[gap], footprint[gap + 1]);
            // Where the beam spreads past one surface's rim, that surface's rim stands in for it.
            const double frontRim = front.semiDiameter > 0. ? front.semiDiameter : height;
            const double backRim = back.semiDiameter > 0. ? back.semiDiameter : height;
            for (int k = 1; k <= samples; ++k) {
                const double h = height * k / samples;
                clearance = std::max(clearance, sagAt(front, meridian, std::min(h, frontRim)) - sagAt(back, meridian, std::min(h, backRim)));
            }
        }
        const double design = front.spacing;
        *minSpacing = std::min(design, clearance + 0.05);
        *maxSpacing = design + std::fabs(focalLengthMm);

        return true;
    }

    bool
    focusFrontGroup(const Prescription& lens,
                    double distanceMm,
                    int gap,
                    const std::vector<double>& mediumIndex,
                    double* spacing,
                    bool* limited,
                    std::string* error)
    {
        if (gap < 0 || (size_t)gap + 1 >= lens.surfaces.size()) {
            *error = "the focus gap has no surface behind it";

            return false;
        }
        ParaxialFacts y;
        if (!paraxialFacts(lens, &y, error, mediumIndex, Meridian::YZ)) {
            return false;
        }
        double lo = 0., hi = 0.;
        frontGroupTravel(lens, gap, std::fabs(y.effectiveFocalLength), mediumIndex, &lo, &hi);

        return focusFrontGroup(lens, [distanceMm](const Prescription&) { return distanceMm; }, gap, mediumIndex, lo, hi, spacing, limited, error);
    }

    bool
    focusFrontGroup(const Prescription& lens,
                    const std::function<double(const Prescription&)>& distanceOf,
                    int gap,
                    const std::vector<double>& mediumIndex,
                    double minSpacing,
                    double maxSpacing,
                    double* spacing,
                    bool* limited,
                    std::string* error)
    {
        if (gap < 0 || (size_t)gap + 1 >= lens.surfaces.size()) {
            *error = "the focus gap has no surface behind it";

            return false;
        }
        ParaxialFacts y, x;
        if (!paraxialFacts(lens, &y, error, mediumIndex, Meridian::YZ) || !paraxialFacts(lens, &x, error, mediumIndex, Meridian::XZ)) {
            return false;
        }
        const double f = std::fabs(y.effectiveFocalLength);
        const double lo = minSpacing, hi = maxSpacing;
        if (!(lo <= lens.surfaces[gap].spacing && lens.surfaces[gap].spacing <= hi)) {
            *error = "the focus gap's spacing is outside its travel";

            return false;
        }

        Prescription trial = lens;
        const auto splitAt = [&](double d) {
            trial.surfaces[gap].spacing = d;
            const double distanceMm = distanceOf(trial);

            return std::isnan(distanceMm) ? distanceMm : meridianSplit(trial, distanceMm, mediumIndex);
        };
        const double design = lens.surfaces[gap].spacing;
        const double tolerance = 1e-6 * f;
        const double g0 = splitAt(design);
        if (std::isnan(g0)) {
            *error = "the lens has no paraxial image of that object";

            return false;
        }
        *limited = false;
        if (std::fabs(g0) < tolerance) {
            *spacing = design;

            return true;
        }

        const double h = 1e-4 * f;
        const double dPlus = std::min(design + h, hi), dMinus = std::max(design - h, lo);
        const double slope = (splitAt(dPlus) - splitAt(dMinus)) / (dPlus - dMinus);
        const bool newton = std::isfinite(slope) && slope != 0.;
        const double preferred = newton && g0 * slope > 0. ? -1. : 1.;
        const double firstStep = newton ? std::max(1.25 * std::fabs(g0 / slope), h) : h;

        // Walks out from the design spacing, doubling the step, to the first sign change of the
        // split: the nearest focus, not some other root further along the travel. end is the last
        // spacing before the sign change, or before the travel or the paraxial image runs out.
        struct Walk {
            bool bracketed = false;
            double a = 0., ga = 0., b = 0., gb = 0.;
            double end = 0., gEnd = 0.;
        };
        const auto walk = [&](double direction) {
            Walk w;
            const double bound = direction > 0. ? hi : lo;
            double prev = design, gPrev = g0;
            double distance = firstStep;
            for (int it = 0; it < 64; ++it) {
                double d = design + direction * distance;
                if ((direction > 0.) ? (d >= bound) : (d <= bound)) {
                    d = bound;
                }
                if (d == prev) {
                    break;
                }
                const double gd = splitAt(d);
                if (std::isnan(gd)) {
                    break;
                }
                if (gd == 0. || std::signbit(gd) != std::signbit(gPrev)) {
                    w.bracketed = true;
                    w.end = prev;
                    w.gEnd = gPrev;
                    w.a = prev;
                    w.ga = gPrev;
                    w.b = d;
                    w.gb = gd;

                    return w;
                }
                prev = d;
                gPrev = gd;
                if (d == bound) {
                    break;
                }
                distance *= 2.;
            }
            w.end = prev;
            w.gEnd = gPrev;

            return w;
        };

        // Illinois false position; NaN when the bracket holds a pole rather than a root, where the
        // image passes through infinity.
        const auto root = [&](Walk w) {
            double a = w.a, ga = w.ga, b = w.b, gb = w.gb;
            if (gb == 0.) {
                return b;
            }
            for (int it = 0; it < 200; ++it) {
                double c = b - gb * (b - a) / (gb - ga);
                if (!(c > std::min(a, b) && c < std::max(a, b))) {
                    c = 0.5 * (a + b);
                }
                const double gc = splitAt(c);
                if (std::isnan(gc)) {
                    return std::numeric_limits<double>::quiet_NaN();
                }
                if (std::fabs(gc) < 1e-3 * tolerance || std::fabs(b - a) < 1e-12 * f) {
                    return std::fabs(gc) < tolerance ? c : std::numeric_limits<double>::quiet_NaN();
                }
                if (std::signbit(gc) != std::signbit(gb)) {
                    a = b;
                    ga = gb;
                } else {
                    ga *= 0.5;
                }
                b = c;
                gb = gc;
            }

            return std::fabs(gb) < tolerance ? b : std::numeric_limits<double>::quiet_NaN();
        };

        const Walk first = walk(preferred);
        if (first.bracketed) {
            const double d = root(first);
            if (!std::isnan(d)) {
                *spacing = d;

                return true;
            }
        }
        const Walk second = walk(-preferred);
        if (second.bracketed) {
            const double d = root(second);
            if (!std::isnan(d)) {
                *spacing = d;

                return true;
            }
        }
        *spacing = std::fabs(first.gEnd) <= std::fabs(second.gEnd) ? first.end : second.end;
        *limited = true;

        return true;
    }

    int
    frontFocusGap(const Prescription& lens,
                  const std::vector<double>& mediumIndex)
    {
        const int stop = lens.stopIndex();
        const int n = (int)lens.surfaces.size();
        ParaxialFacts y;
        std::string error;
        if (stop < 0 || !paraxialFacts(lens, &y, &error, mediumIndex, Meridian::YZ)) {
            return -1;
        }
        int first = -1, last = -1, lastAhead = -1;
        for (int i = 0; i < n; ++i) {
            if (lens.surfaces[i].isAnamorphic()) {
                first = first < 0 ? i : first;
                last = i;
                lastAhead = i < stop ? i : lastAhead;
            }
        }
        if (first < 0) {
            return -1;
        }
        int end = lastAhead;
        if (first > stop) {
            // A group behind the stop focuses the front one only when nothing ahead of it has power:
            // otherwise it is a rear anamorphic, focused by the sensor.
            const ParaxialSystem ySystem(lens, mediumIndex, Meridian::YZ);
            const ParaxialSystem xSystem(lens, mediumIndex, Meridian::XZ);
            for (int i = 0; i < first; ++i) {
                if (ySystem.power((size_t)i) != 0. || xSystem.power((size_t)i) != 0.) {
                    return -1;
                }
            }
            end = last;
        }
        const ParaxialSystem system(lens, mediumIndex, Meridian::YZ);
        std::vector<int> candidates;
        for (int i = first; i < end; ++i) {
            if (system.indexAfter((size_t)i) <= 1.) {
                candidates.push_back(i);
            }
        }
        if (candidates.size() < 2) {
            return candidates.empty() ? -1 : candidates.front();
        }

        const double f = std::fabs(y.effectiveFocalLength);
        const double inf = std::numeric_limits<double>::infinity();
        const auto converges = [&](int gap, double distanceMm) {
            double spacing = 0.;
            bool limited = true;
            std::string ignored;

            return focusFrontGroup(lens, distanceMm, gap, mediumIndex, &spacing, &limited, &ignored) && !limited;
        };
        // The nearest object distance down to which every distance focuses within the gap's travel,
        // from a thousand focal lengths in down to one; infinity when even the farthest does not.
        const auto reach = [&](int gap) {
            const double farthest = 1000. * f;
            if (!converges(gap, farthest)) {
                return inf;
            }
            double good = farthest;
            const double step = std::sqrt(0.5);
            while (good * step >= f) {
                const double next = good * step;
                if (!converges(gap, next)) {
                    double bad = next;
                    for (int it = 0; it < 16; ++it) {
                        const double mid = std::sqrt(good * bad);
                        (converges(gap, mid) ? good : bad) = mid;
                    }

                    return good;
                }
                good = next;
            }

            return good;
        };
        const auto sensitivity = [&](int gap) {
            Prescription trial = lens;
            const double design = lens.surfaces[gap].spacing;
            const double h = 1e-4 * f;
            trial.surfaces[gap].spacing = design + h;
            const double plus = meridianSplit(trial, inf, mediumIndex);
            trial.surfaces[gap].spacing = design - h;
            const double minus = meridianSplit(trial, inf, mediumIndex);
            const double slope = std::fabs((plus - minus) / (2. * h));

            return std::isfinite(slope) ? slope : 0.;
        };

        int best = -1;
        double bestReach = inf, bestSensitivity = -1.;
        for (const int gap : candidates) {
            const double r = reach(gap);
            const double s = sensitivity(gap);
            // Distances within a percent reach the same close focus for any practical purpose.
            const bool nearer = best < 0 || r < 0.99 * bestReach;
            const bool tied = !nearer && r <= bestReach / 0.99;
            if (nearer || (tied && s > bestSensitivity)) {
                best = gap;
                bestReach = r;
                bestSensitivity = s;
            }
        }

        return best;
    }

} // namespace Optics
} // namespace Natron
