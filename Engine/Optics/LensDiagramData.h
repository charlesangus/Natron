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

#ifndef NATRON_ENGINE_OPTICS_LENSDIAGRAMDATA_H
#define NATRON_ENGINE_OPTICS_LENSDIAGRAMDATA_H

/*
 * What a node hands its lens diagram knob: the traced lens as the node uses it at one time. Pure
 * C++, no Qt types; the GUI turns it into the diagram's inputs.
 */

#include <memory>
#include <optional>

#include "Engine/Optics/PupilTerms.h"
#include "Engine/Optics/Trace.h"

namespace Natron {
namespace Optics {

    struct LensDiagramData {
        // False when there is no lens to draw: a procedural lens, or one that failed to load or to
        // focus. The diagram hides then.
        bool valid = false;
        std::shared_ptr<const TraceSystem> system;
        // The stop's semi-diameter at the node's f-stop, in mm; the stop's own when 0.
        double stopSemiDiameter = 0.;
        // z of the image plane focused at the node's distance, in mm; the system's own when unset.
        std::optional<double> imagePlaneZ;
        // Image-plane height of the frame's corner in mm, from the film format and the coverage. A
        // ray fan is drawn on axis and one at this height.
        double cornerHeight = 0.;
        // The node's creative aberrations, or null for none.
        std::shared_ptr<const PupilTerms> pupilTerms;
        // An anamorphic lens draws in the y-z plane, or in the x-z plane on request.
        bool anamorphic = false;
    };

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_LENSDIAGRAMDATA_H
