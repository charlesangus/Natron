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

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace Natron {
namespace Optics {

    // A sampled term: an image over the stop whose value, less its mean over the stop's disc, times
    // strength is the sensor travel in mm of a ray crossing the stop there; a flat image moves nothing. The stop point is read in the lens's frame, so the
    // image is fixed to the sensor like the lobes are; the image spans the stop's diameter at size 1
    // (its square [-1, 1]), read bilinearly and clamped at its edge, width x height values in 0..1,
    // row-major, y up.
    struct PupilPhase {
        double strength = 0.;
        double size = 1.;
        // Identifies the image in a cache key.
        uint64_t hash = 0;
        int width = 0;
        int height = 0;
        std::shared_ptr<const std::vector<float>> image;
        // The mean of the image over the stop's disc as sample() reads it, taken at setImage():
        // size must be set before it.
        double mean = 0.;
        // The largest |value - mean| over the image: bounds the travel at strength times it.
        double deviation = 0.;

        // Gives the term its image; width x height values at least.
        void setImage(std::shared_ptr<const std::vector<float>> values, int w, int h, uint64_t imageHash);

        // Whether the term moves any ray: a strength, an image, and a value other than the mean in it.
        bool active() const { return strength != 0. && image && width > 0 && height > 0 && deviation > 0.; }

        // The image at stop point (x, y) in stop radii, 0..1: fitted by its longer side to
        // [-size, size], its first and last texels' centres at the ends, and its edge held past it.
        double sample(double x, double y) const;

        // Sensor travel in mm for a ray crossing the stop at (x, y) in stop radii: strength is the
        // travel at the iris edge of a black-to-white ramp across the stop, whose mean is half.
        double deltaZ(double x, double y) const { return 2. * strength * (sample(x, y) - mean); }

        // The most deltaZ() travels anywhere.
        double maxTravel() const { return 2. * std::fabs(strength) * deviation; }

        bool operator==(const PupilPhase& o) const
        {
            return strength == o.strength && size == o.size && hash == o.hash && mean == o.mean && width == o.width && height == o.height && deviation == o.deviation;
        }
    };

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
        // lobeWeights() gives the pattern the lobes are meant to have in the sensor's frame. The
        // count m must be a whole number.
        double lobes = 0.;
        double lobeCount = 3.;
        double lobePower = 3.;
        double lobeAngle = 0.;
        // Blends the lobes at lobeAngle into lobes pointing at the frame centre by the field
        // radius: lobeAngle holds at the centre, a lobe points at the centre at the corner. It acts
        // in lobeWeights(), not in deltaZ().
        bool lobesFaceCenter = false;
        // Green's offset from the red and blue pair, and red's from blue's, split evenly.
        double caGreenMagenta = 0.;
        double caRedBlue = 0.;
        // The image term. deltaZAt() includes it; deltaZ() does not, as it has no stop position.
        PupilPhase phase;

        bool operator==(const PupilTerms& o) const
        {
            return impression == o.impression && impressionPower == o.impressionPower && coma == o.coma && astigmatism == o.astigmatism
                && fieldCurvature == o.fieldCurvature && zonalRipple == o.zonalRipple && rippleRings == o.rippleRings && lobes == o.lobes
                && lobeCount == o.lobeCount && lobePower == o.lobePower && lobeAngle == o.lobeAngle && lobesFaceCenter == o.lobesFaceCenter && caGreenMagenta == o.caGreenMagenta
                && caRedBlue == o.caRedBlue && phase == o.phase;
        }
        bool operator!=(const PupilTerms& o) const { return !(*this == o); }

        // Whether every amount is 0: the shape knobs (powers, counts, angle) do nothing then.
        bool neutral() const
        {
            return impression == 0. && coma == 0. && astigmatism == 0. && fieldCurvature == 0. && zonalRipple == 0. && lobes == 0.
                && caGreenMagenta == 0. && caRedBlue == 0. && !phase.active();
        }

        // Whether a channel's focus offset differs from the others'.
        bool chromatic() const { return caGreenMagenta != 0. || caRedBlue != 0.; }

        // The lobes at the field position of direction fieldAngle (radians, from +x) and radius h (1
        // at the frame corner), as the weights of the pattern at theta 0 and at a quarter period
        // (theta pi / (2 m)) in a frame turned frameAngle from the sensor's: lobes at theta in the
        // sensor's frame are (cos m psi, sin m psi), psi = theta - frameAngle. lobesFaceCenter blends
        // lobeAngle's pattern with the one pointing at the centre (theta = fieldAngle + pi) by h, in
        // the pattern's m-fold phase, so the blend has no seam at any angle; where the two disagree
        // the lobes fade, the weights' length falling below 1.
        void lobeWeights(double fieldAngle, double h, double frameAngle, double* wc, double* ws) const;

        // The angle in the sensor's frame of lobeWeights()' lobes: lobeAngle without
        // lobesFaceCenter, else within (-pi / m, pi / m], and lobeAngle where they fade out
        // altogether.
        double lobeAngleAt(double fieldAngle, double h) const;

        // Sensor travel in mm for a ray through pupil (r, phi) from field position (hx, hy); channel is
        // 0 red, 1 green, 2 blue.
        double deltaZ(double r, double phi, double hx, double hy, int channel) const;

        // The same from the stop crossing (stopX, stopY) in stop radii, in the lens's frame: phi is
        // measured from the direction of (hx, hy), from +x at the centre, and a crossing at the stop's
        // centre has phi 0. The phase term reads the image at (stopX, stopY) as given.
        double deltaZAt(double stopX, double stopY, double hx, double hy, int channel) const;
    };

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_PUPILTERMS_H
