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

#include "Engine/Optics/LensDiagramBuilder.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"

namespace Natron {
namespace Optics {

    namespace {
        Prescription scaledTo(const Prescription& lens,
                              double scale)
        {
            Prescription out = lens;
            for (Surface& s : out.surfaces) {
                s.curvature /= scale;
                s.spacing *= scale;
                s.semiDiameter *= scale;
                const bool odd = s.type == SurfaceType::ExtendedOddAsphere;
                for (size_t i = 0; i < s.coefficients.size(); ++i) {
                    s.coefficients[i] *= std::pow(scale, odd ? -(double)i : -(2. * i + 1.));
                }
            }
            if (out.imageDistance) {
                *out.imageDistance *= scale;
            }

            return out;
        }
    } // namespace

    LensDiagramData buildLensDiagramData(const Prescription& lens,
                                         const GlassCatalogue& catalogue,
                                         const LensDiagramRequest& request)
    {
        LensDiagramData data;
        const int stop = lens.stopIndex();

        if (lens.surfaces.size() < 2 || stop < 0 || !(request.focalLengthMm > 0.) || catalogue.glasses().empty()) {
            return data;
        }
        Prescription design = lens;
        if (!request.useAspheric) {
            for (Surface& s : design.surfaces) {
                if (s.isAspheric()) {
                    s.type = SurfaceType::Standard;
                    s.conic = 0.;
                    s.coefficients.clear();
                }
            }
        }
        std::vector<double> greenIor;
        {
            const TraceSystem media(design, catalogue, request.glassVendor, request.abbeOffset, { request.wavelengthNm });
            for (size_t i = 0; i < design.surfaces.size(); ++i) {
                greenIor.push_back(media.ior((int)i, 0));
            }
        }
        std::string why;
        ParaxialFacts unitFacts;
        if (!paraxialFacts(design, &unitFacts, &why, greenIor) || !(unitFacts.effectiveFocalLength > 0.)) {
            return data;
        }
        Prescription work = scaledTo(design, request.focalLengthMm / unitFacts.effectiveFocalLength);
        ParaxialFacts facts;
        if (!paraxialFacts(work, &facts, &why, greenIor)) {
            return data;
        }
        const double maxStop = work.surfaces[stop].semiDiameter;
        if (!(maxStop > 0.) || !(facts.entrancePupilSemiDiameter > 0.)) {
            return data;
        }
        // The entrance pupil radius f / 2N, mapped to the stop by the paraxial pupil ratio.
        const double ratio = maxStop / facts.entrancePupilSemiDiameter;
        const double stopRadius = std::min(request.focalLengthMm / (2. * std::max(0.1, request.fNumber)) * ratio, maxStop);
        work.surfaces[stop].semiDiameter = stopRadius;

        double imageZ = 0.;
        const double distance = std::max(request.focusDistanceMm, 1.01 * request.focalLengthMm);
        if (!focusTo(work, distance, &imageZ, &why, greenIor) || !std::isfinite(imageZ)) {
            return data;
        }
        auto system = std::make_shared<TraceSystem>(work, catalogue, request.glassVendor, request.abbeOffset, std::vector<double> { request.wavelengthNm });
        {
            const double lastZ = work.layout().back().vertexZ;
            double maxSemi = 0.;
            for (const Surface& s : work.surfaces) {
                maxSemi = std::max(maxSemi, s.semiDiameter);
            }
            if (!(imageZ > lastZ)) {
                return data;
            }
            // The plane the render's best-focus search projects to.
            TraceSystem search(*system);
            search.setImagePlaneZ(lastZ + maxSemi + 1.);
            imageZ = bestFocusPlane(search, 0, facts.entrancePupilZ, distance, imageZ, lastZ, request.focalLengthMm,
                                    request.focalLengthMm / (2. * stopRadius / ratio));
        }
        data.system = system;
        data.stopSemiDiameter = stopRadius;
        data.imagePlaneZ = imageZ;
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
