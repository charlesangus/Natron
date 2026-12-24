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

#ifndef NATRON_ENGINE_OPTICS_LENSDIAGRAMBUILDER_H
#define NATRON_ENGINE_OPTICS_LENSDIAGRAMBUILDER_H

/*
 * Turns a lens as a node traces it, scaled, stopped down and focused, into the data a lens diagram
 * knob draws.
 */

#include <string>

#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/PupilTerms.h"

namespace Natron {
namespace Optics {

    struct LensDiagramRequest {
        std::string glassVendor = "Schott";
        double abbeOffset = 0.;
        double wavelengthNm = 550.;
        // The film back's half-diagonal in mm, and the lens coverage that scales the field the
        // corner ray fan is drawn at.
        double fieldRadiusMm = 0.;
        double coverage = 1.;
        PupilTerms terms;
        bool anamorphic = false;
    };

    // lens is scaled to its focal length with the stop at its working semi-diameter, and
    // imagePlaneZ is its focused sensor plane, z from the first vertex in mm. Invalid data when
    // there is no lens to draw.
    LensDiagramData buildLensDiagramData(const Prescription& lens,
                                         double imagePlaneZ,
                                         const GlassCatalogue& catalogue,
                                         const LensDiagramRequest& request);

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_LENSDIAGRAMBUILDER_H
