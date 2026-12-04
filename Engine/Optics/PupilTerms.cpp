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
            double angle = lobeAngle;
            if (lobesFaceCenter) {
                const double pi = 3.14159265358979323846;
                double turn = pi - angle;
                turn -= 2. * pi * std::floor((turn + pi) / (2. * pi));
                angle += std::min(h, 1.) * turn;
            }
            dz += lobes * std::pow(r, lobePower) * std::cos(lobeCount * (phi - angle));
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

        return deltaZ(r, phi, hx, hy, channel);
    }

} // namespace Optics
} // namespace Natron
