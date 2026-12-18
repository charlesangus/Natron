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

#include "Engine/Optics/LensDiagramBuilder.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "Engine/Optics/Trace.h"

namespace Natron {
namespace Optics {

    LensDiagramData buildLensDiagramData(const Prescription& lens,
                                         double imagePlaneZ,
                                         const GlassCatalogue& catalogue,
                                         const LensDiagramRequest& request)
    {
        LensDiagramData data;
        const int stop = lens.stopIndex();

        if (lens.surfaces.size() < 2 || stop < 0 || !std::isfinite(imagePlaneZ) || catalogue.glasses().empty()) {
            return data;
        }
        data.system = std::make_shared<TraceSystem>(lens, catalogue, request.glassVendor, request.abbeOffset, std::vector<double> { request.wavelengthNm });
        data.stopSemiDiameter = lens.surfaces[stop].semiDiameter;
        data.imagePlaneZ = imagePlaneZ;
        data.cornerHeight = std::max(0., request.fieldRadiusMm) * std::max(0., request.coverage);
        if (!request.terms.neutral()) {
            data.pupilTerms = std::make_shared<const PupilTerms>(request.terms);
        }
        data.anamorphic = request.anamorphic;
        data.valid = true;

        return data;
    }

} // namespace Optics
} // namespace Natron
