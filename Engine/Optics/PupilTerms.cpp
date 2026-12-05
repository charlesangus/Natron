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

#include "Engine/Optics/PupilTerms.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace Natron {
namespace Optics {

    double
    PupilTerms::deltaZ(double r,
                       double phi,
                       double hx,
                       double hy,
                       int channel) const
    {
        const double h2 = hx * hx + hy * hy;
        const double h = std::sqrt(h2);
        double dz = 0.;
        if (impression != 0.) {
            dz += impression * std::pow(r, 2. * impressionPower);
        }
        if (coma != 0.) {
            dz += coma * h * r * std::cos(phi);
        }
        if (astigmatism != 0.) {
            const double c = std::cos(phi);
            dz += astigmatism * h2 * c * c;
        }
        if (fieldCurvature != 0.) {
            dz += fieldCurvature * h2;
        }
        if (zonalRipple != 0.) {
            dz += zonalRipple * std::sin(2. * 3.14159265358979323846 * rippleRings * r * r);
        }
        if (lobes != 0.) {
            assert(lobeCount == std::floor(lobeCount));
            // The wavefront's high lobes are the pupil's far side; the half turn puts the visible
            // corners of a defocused highlight behind focus at lobeAngle. For odd counts it is a
            // sign flip, for even counts it changes nothing.
            dz += lobes * std::pow(r, lobePower) * std::cos(lobeCount * (phi - lobeAngle - 3.14159265358979323846));
        }
        if (channel == 1) {
            dz += caGreenMagenta;
        } else if (channel == 0) {
            dz += 0.5 * caRedBlue;
        } else {
            dz -= 0.5 * caRedBlue;
        }

        return dz;
    }

    void
    PupilPhase::setImage(std::shared_ptr<const std::vector<float>> values,
                         int w,
                         int h,
                         uint64_t imageHash)
    {
        image = std::move(values);
        width = w;
        height = h;
        hash = imageHash;
        deviation = 0.;
        mean = 0.;
        if (!image || w <= 0 || h <= 0 || image->size() < (std::size_t)w * (std::size_t)h) {
            image.reset();
            width = height = 0;

            return;
        }
        // Taken as sample() reads the stop's disc, the size and the held edge included: the image's
        // own pixels are not what the rays cross once it is scaled or not square.
        const int grid = 256;
        double sum = 0.;
        std::size_t count = 0;
        for (int j = 0; j < grid; ++j) {
            const double y = -1. + (j + 0.5) * 2. / grid;
            for (int i = 0; i < grid; ++i) {
                const double x = -1. + (i + 0.5) * 2. / grid;
                if (x * x + y * y > 1.) {
                    continue;
                }
                const double v = sample(x, y);
                if (std::isfinite(v)) {
                    sum += v;
                    ++count;
                }
            }
        }
        mean = count ? sum / (double)count : 0.;
        const std::vector<float>& m = *image;
        const std::size_t n = (std::size_t)w * (std::size_t)h;
        for (std::size_t i = 0; i < n; ++i) {
            const double d = std::fabs((double)m[i] - mean);
            deviation = std::max(deviation, std::isfinite(d) ? d : 0.);
        }
        // A flat map is the sum's rounding away from its own mean.
        if (deviation < 1e-6) {
            deviation = 0.;
        }
    }

    double
    PupilPhase::sample(double x,
                       double y) const
    {
        if (!image || width <= 0 || height <= 0) {
            return mean;
        }
        // Fitted by the longer side as a front filter's image is, and held at its edge past it.
        const double scale = 1. / std::max(size, 1e-6);
        const int longer = std::max(width, height);
        const double u = std::min((double)(width - 1), std::max(0., 0.5 * (x * scale + 1.) * (longer - 1) - 0.5 * (longer - width)));
        const double v = std::min((double)(height - 1), std::max(0., 0.5 * (y * scale + 1.) * (longer - 1) - 0.5 * (longer - height)));
        const int i = std::min((int)u, std::max(0, width - 2));
        const int j = std::min((int)v, std::max(0, height - 2));
        const double fu = width > 1 ? u - i : 0.;
        const double fv = height > 1 ? v - j : 0.;
        const int i1 = std::min(i + 1, width - 1);
        const int j1 = std::min(j + 1, height - 1);
        const std::vector<float>& m = *image;
        const auto px = [&](int ix, int iy) { return (double)m[(std::size_t)iy * width + ix]; };

        return (1. - fv) * ((1. - fu) * px(i, j) + fu * px(i1, j)) + fv * ((1. - fu) * px(i, j1) + fu * px(i1, j1));
    }

    void
    PupilTerms::lobeWeights(double fieldAngle,
                            double h,
                            double frameAngle,
                            double* wc,
                            double* ws) const
    {
        assert(lobeCount == std::floor(lobeCount));
        const double m = lobeCount;
        double ax = std::cos(m * lobeAngle);
        double ay = std::sin(m * lobeAngle);
        if (lobesFaceCenter) {
            const double t = std::clamp(h, 0., 1.);
            const double facing = m * (fieldAngle + 3.14159265358979323846);
            ax = (1. - t) * ax + t * std::cos(facing);
            ay = (1. - t) * ay + t * std::sin(facing);
        }
        const double c = std::cos(m * frameAngle), s = std::sin(m * frameAngle);
        *wc = ax * c + ay * s;
        *ws = ay * c - ax * s;
    }

    double
    PupilTerms::lobeAngleAt(double fieldAngle,
                            double h) const
    {
        if (!lobesFaceCenter || !(lobeCount > 0.)) {
            return lobeAngle;
        }
        double wc = 0., ws = 0.;
        lobeWeights(fieldAngle, h, 0., &wc, &ws);
        if (std::hypot(wc, ws) < 1e-12) {
            return lobeAngle;
        }

        return std::atan2(ws, wc) / lobeCount;
    }

    double
    PupilTerms::deltaZAt(double stopX,
                         double stopY,
                         double hx,
                         double hy,
                         int channel) const
    {
        const double r = std::hypot(stopX, stopY);
        double phi = r > 1e-6 ? std::atan2(stopY, stopX) : 0.;
        if (hx != 0. || hy != 0.) {
            phi -= std::atan2(hy, hx);
        }

        double dz = deltaZ(r, phi, hx, hy, channel);
        if (phase.active()) {
            dz += phase.deltaZ(stopX, stopY);
        }

        return dz;
    }

} // namespace Optics
} // namespace Natron
