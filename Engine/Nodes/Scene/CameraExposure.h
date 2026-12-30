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

#ifndef Engine_Nodes_Scene_CameraExposure_h
#define Engine_Nodes_Scene_CameraExposure_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <pxr/pxr.h>

// Forward declared so that the viewer's header stays free of the USD headers.
PXR_NAMESPACE_OPEN_SCOPE
class UsdGeomCamera;
class UsdTimeCode;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

/**
 * @brief A USD camera's exposure: what the viewer and the renderers multiply light by.
 **/
struct CameraExposure {
    // The camera authors an exposure attribute: exposure, or one of the exposure:* terms.
    bool authored = false;
    // log2 of scale.
    double stops = 0.;
    // The camera's linear exposure scale as USD computes it, 1 when nothing is authored.
    double scale = 1.;

    bool operator==(const CameraExposure& other) const
    {
        return (authored == other.authored) && (stops == other.stops) && (scale == other.scale);
    }
};

namespace CameraExposureOps {
/**
 * @brief The exposure of @p camera at @p time. The scale is
 * responsivity * time * (iso / 100) * 2^exposure / fStop^2 from the exposure:* attributes, as
 * UsdGeomCamera::ComputeLinearExposureScale() computes it; the depth-of-field fStop and the
 * shutter are not part of it. Scale 1 and authored false when the camera is invalid or authors
 * none of them, scale 1 when the result is not finite and positive.
 **/
CameraExposure read(const PXR_NS::UsdGeomCamera& camera,
                    PXR_NS::UsdTimeCode time);
} // namespace CameraExposureOps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_CameraExposure_h
