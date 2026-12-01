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

#ifndef Engine_Nodes_Scene_PaintThroughProjection_h
#define Engine_Nodes_Scene_PaintThroughProjection_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace PaintThrough {
/**
 * @brief A scene camera as it projects world points onto a paint-through input.
 **/
class Projector {
public:
    /**
     * @brief Reads the camera at path on stage at time, its aperture conformed to inputAspect (width
     * over height) as fit says. On failure returns false with the reason, which names path, in error.
     **/
    bool resolve(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& path,
                 PXR_NS::UsdTimeCode time,
                 double inputAspect,
                 FitModeEnum fit,
                 std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The input's normalized coordinates of a world point, (0, 0) its bottom-left corner.
     * False, leaving u and v unset, when the point is behind the camera or outside the input.
     **/
    bool toInput(const double worldPoint[3],
                 double* u,
                 double* v) const WARN_UNUSED_RETURN;

private:
    PXR_NS::GfMatrix4d _worldToProjector;
    bool _resolved = false;
};

/**
 * @brief Bilinear sample of a w by h float RGBA image, row 0 at v = 0, at normalized (u, v). Texel
 * centres sit at (i + 0.5) / w; coordinates past the
 * outermost centres clamp to the edge texel.
 **/
void sampleBilinear(const float* rgba,
                    int w,
                    int h,
                    float u,
                    float v,
                    float out[4]);
} // namespace PaintThrough

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_PaintThroughProjection_h
