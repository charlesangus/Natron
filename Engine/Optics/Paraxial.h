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

#ifndef NATRON_ENGINE_OPTICS_PARAXIAL_H
#define NATRON_ENGINE_OPTICS_PARAXIAL_H

/*
 * First-order (paraxial) lens facts from a y-nu trace. Positions are z in the prescription's frame
 * (first vertex at 0, light along +z); the entrance pupil and focus distance follow Niik-l's
 * LensTrace (niikl/RB-2.6 Engine/Dev/PostFX/LensTrace.cpp, GPL-2.0-or-later), which measures the
 * focus distance from the entrance pupil.
 */

#include <functional>
#include <string>
#include <vector>

#include "Engine/Optics/Prescription.h"

namespace Natron {
namespace Optics {

    // Cylinders have power in one plane only: CylinderX in y-z, CylinderY in x-z. Biconic and toroidal
    // surfaces have their own power in each.
    enum class Meridian {
        YZ,
        XZ,
    };

    struct ParaxialFacts {
        double effectiveFocalLength = 0.;
        // From the last vertex to the back focal point.
        double backFocalDistance = 0.;
        // z of the back focal point: the image plane for an object at infinity.
        double backFocusZ = 0.;
        // z of the front focal point, in object space.
        double frontFocusZ = 0.;
        double entrancePupilZ = 0.;
        double entrancePupilSemiDiameter = 0.;
        // From the stop's semi-diameter and the entrance pupil.
        double paraxialFNumber = 0.;
        // The file's FNUM when it has one, otherwise paraxialFNumber.
        double fNumber = 0.;
    };

    // mediumIndex[i] is the index after surface i; empty uses each surface's nd. False with *error
    // set for a lens with no stop or no focusing power.
    bool paraxialFacts(const Prescription& lens,
                       ParaxialFacts* out,
                       std::string* error,
                       const std::vector<double>& mediumIndex = {},
                       Meridian meridian = Meridian::YZ);

    // z of the paraxial image of an axial point distanceMm in front of the entrance pupil. A negative
    // distance is a virtual object past infinity, which images in front of the back focal point; a
    // point inside the front focal point gives its virtual image, in front of the last vertex, and
    // the front focal point itself +infinity. False with *error set only for a lens with no stop or
    // no focusing power.
    bool focusTo(const Prescription& lens,
                 double distanceMm,
                 double* imagePlaneZ,
                 std::string* error,
                 const std::vector<double>& mediumIndex = {},
                 Meridian meridian = Meridian::YZ);

    // The anamorphic squeeze: the y-z focal length over the x-z one, so a lens that fits twice the
    // width into the frame gives 2, and a rotationally symmetric one 1. False with *error set when
    // either meridian has no focal length.
    bool squeeze(const Prescription& lens,
                 double* out,
                 std::string* error,
                 const std::vector<double>& mediumIndex = {});

    // The spacings the air gap after surface gap can take: closed until the two surfaces bounding it
    // come within 0.05 mm, a mechanical clearance in the lens's own millimetres that does not scale
    // with it, comparing their sags height by height in each meridian out to the paraxial
    // beam's footprint there (capped by the semi-diameters), and opened to its design spacing plus
    // focalLengthMm. The design spacing is always inside. False for a gap index with no surface
    // behind it.
    bool frontGroupTravel(const Prescription& lens,
                          int gap,
                          double focalLengthMm,
                          const std::vector<double>& mediumIndex,
                          double* minSpacing,
                          double* maxSpacing);

    // The spacing of the air gap after surface gap that brings the paraxial x-z and y-z images of
    // one axial object together. The object sits distanceMm in front of the y-z entrance pupil, as
    // focusTo places it, and may be negative. The lens's own spacing is kept when its split is
    // already under 1e-6 of the y-z focal length. With no meeting within frontGroupTravel, with the
    // y-z focal length, *limited is set and the spacing is whichever end of the search leaves the
    // smaller split: an end of travel, or the last spacing before the paraxial image runs out. False
    // with *error set for a gap index out of range or a lens with no paraxial focus in either
    // meridian.
    bool focusFrontGroup(const Prescription& lens,
                         double distanceMm,
                         int gap,
                         const std::vector<double>& mediumIndex,
                         double* spacing,
                         bool* limited,
                         std::string* error);

    // focusFrontGroup within the travel minSpacing to maxSpacing, with the object at
    // distanceOf(trial) for each spacing tried, so that the object may move with the gap. A NaN
    // distance counts as no paraxial image. False with *error set when the lens's own spacing is
    // outside the travel, since the search walks out from it.
    bool focusFrontGroup(const Prescription& lens,
                         const std::function<double(const Prescription&)>& distanceOf,
                         int gap,
                         const std::vector<double>& mediumIndex,
                         double minSpacing,
                         double maxSpacing,
                         double* spacing,
                         bool* limited,
                         std::string* error);

    // The surface index of the air gap a front anamorphic group focuses by, or -1 for a lens that
    // focuses by the sensor alone. The candidates are the air gaps between anamorphic surfaces ahead
    // of the stop; with every anamorphic surface behind the stop, the gaps between all of them, but
    // only when no surface ahead of the first has power. Of several, the one whose travel focuses
    // nearest wins, then the one that moves the x-z image against the y-z one fastest.
    int frontFocusGap(const Prescription& lens,
                      const std::vector<double>& mediumIndex = {});

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_PARAXIAL_H
