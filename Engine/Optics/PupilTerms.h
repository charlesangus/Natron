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

#ifndef NATRON_ENGINE_OPTICS_PUPILTERMS_H
#define NATRON_ENGINE_OPTICS_PUPILTERMS_H

/*
 * Creative aberrations as physical terms of the pupil: each ray lands on a sensor plane shifted by
 * deltaZ(), in mm of sensor travel, so every term is tied to focus, changes sign across it and
 * scales with the bokeh. The pupil radius r is in stop radii and phi is the pupil angle from the
 * field direction; h is the field radius, 1 at the frame corner.
 */

namespace Natron {
namespace Optics {

    struct PupilTerms {
        // a r^(2p).
        double impression = 0.;
        double impressionPower = 1.;
        // c h r cos(phi).
        double coma = 0.;
        // s h^2 cos(phi)^2.
        double astigmatism = 0.;
        // k h^2.
        double fieldCurvature = 0.;
        // z sin(2 pi n r^2).
        double zonalRipple = 0.;
        double rippleRings = 3.;
        // l r^q cos(m (phi - theta - pi)), theta in radians: theta is the direction of a visible
        // corner behind focus. deltaZ() takes phi, and so theta, from the field direction;
        // lobeAngleAt() gives the sensor-frame theta the lobes are meant to have.
        double lobes = 0.;
        double lobeCount = 3.;
        double lobePower = 3.;
        double lobeAngle = 0.;
        // Turns the sensor-frame lobeAngle by the shortest turn that points a lobe at the frame
        // centre, by the field radius: lobeAngle holds at the centre, a lobe points at the centre at
        // the corner. It acts in lobeAngleAt(), not in deltaZ().
        bool lobesFaceCenter = false;
        // Green's offset from the red and blue pair, and red's from blue's, split evenly.
        double caGreenMagenta = 0.;
        double caRedBlue = 0.;

        bool operator==(const PupilTerms& o) const
        {
            return impression == o.impression && impressionPower == o.impressionPower && coma == o.coma && astigmatism == o.astigmatism
                && fieldCurvature == o.fieldCurvature && zonalRipple == o.zonalRipple && rippleRings == o.rippleRings && lobes == o.lobes
                && lobeCount == o.lobeCount && lobePower == o.lobePower && lobeAngle == o.lobeAngle && lobesFaceCenter == o.lobesFaceCenter && caGreenMagenta == o.caGreenMagenta
                && caRedBlue == o.caRedBlue;
        }
        bool operator!=(const PupilTerms& o) const { return !(*this == o); }

        // Whether every amount is 0: the shape knobs (powers, counts, angle) do nothing then.
        bool neutral() const
        {
            return impression == 0. && coma == 0. && astigmatism == 0. && fieldCurvature == 0. && zonalRipple == 0. && lobes == 0.
                && caGreenMagenta == 0. && caRedBlue == 0.;
        }

        // Whether a channel's focus offset differs from the others'.
        bool chromatic() const { return caGreenMagenta != 0. || caRedBlue != 0.; }

        // The lobes' angle in the sensor's frame (radians, from +x) at the field position of direction
        // fieldAngle and radius h (1 at the frame corner): lobeAngle, turned towards the direction of
        // the frame centre when lobesFaceCenter is set.
        double lobeAngleAt(double fieldAngle, double h) const;

        // Sensor travel in mm for a ray through pupil (r, phi) from field position (hx, hy); channel is
        // 0 red, 1 green, 2 blue.
        double deltaZ(double r, double phi, double hx, double hy, int channel) const;

        // The same from the stop crossing (stopX, stopY) in stop radii: phi is measured from the
        // direction of (hx, hy), from +x at the centre, and a crossing at the stop's centre has phi 0.
        double deltaZAt(double stopX, double stopY, double hx, double hy, int channel) const;
    };

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_PUPILTERMS_H
