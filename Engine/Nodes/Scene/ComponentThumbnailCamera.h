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

#ifndef Engine_Nodes_Scene_ComponentThumbnailCamera_h
#define Engine_Nodes_Scene_ComponentThumbnailCamera_h

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
enum UpAxis {
    eUpAxisY,
    eUpAxisZ
};

/**
 * @brief Sets out to a perspective camera that looks at the centre of bounds from the direction
 * given by yawDeg (about the up axis, 0 looking along the stage's default camera direction) and
 * pitchDeg (above the horizon, clamped to +-89.9), as close as keeps all 8 corners of bounds
 * inside the NDC frame shrunk by padding on each side (0 <= padding < 1), the tightest corner
 * touching it. aspect is width / height, fovYDeg the vertical field of view in (0, 180). Flat
 * bounds are allowed. Returns false, leaving out alone, for empty or zero-extent bounds or invalid
 * arguments.
 **/
bool fitFrustum(const PXR_NS::GfRange3d& bounds,
                UpAxis upAxis,
                double yawDeg,
                double pitchDeg,
                double aspect,
                double fovYDeg,
                double padding,
                PXR_NS::GfFrustum* out);
} // namespace ComponentThumbnail

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_ComponentThumbnailCamera_h
