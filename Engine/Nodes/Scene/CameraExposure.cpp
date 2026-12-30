/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "CameraExposure.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cmath>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

CameraExposure
CameraExposureOps::read(const UsdGeomCamera& camera,
                        UsdTimeCode time)
{
    CameraExposure exposure;
    if (!camera) {
        return exposure;
    }
    for (const UsdAttribute& attribute : { camera.GetExposureAttr(), camera.GetExposureTimeAttr(), camera.GetExposureIsoAttr(),
                                           camera.GetExposureFStopAttr(), camera.GetExposureResponsivityAttr() }) {
        exposure.authored = exposure.authored || (attribute && attribute.HasAuthoredValue());
    }
    if (exposure.authored) {
        const double scale = camera.ComputeLinearExposureScale(time);
        if (std::isfinite(scale) && (scale > 0.)) {
            exposure.scale = scale;
            exposure.stops = std::log2(scale);
        }
    }

    return exposure;
}

NATRON_NAMESPACE_EXIT
