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

#ifndef Engine_Geo_FrustumCullTest_h
#define Engine_Geo_FrustumCullTest_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <optional>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

enum FrustumCullLimitEnum {
    eFrustumCullLimitNone = 0,
    eFrustumCullLimitDistance,
    eFrustumCullLimitFalloff,
};

struct FrustumCullParams {
    // Grows the frame on every side by half this fraction of its size.
    double padding = 0.;
    // Moves the frustum's apex this far back along the view direction.
    double backOffset = 0.;
    FrustumCullLimitEnum limit = eFrustumCullLimitNone;
    double minDistance = 0.;
    double maxDistance = 0.;
};

/**
 * @brief Whether a world-space point lies outside a camera's frustum.
 *
 * The matrices use the row-vector layout: a point is the row [x y z 1] multiplied on the left.
 * cameraToFrame takes camera space, looking down -Z, to the frame, which after the divide by w
 * runs from 0 to 1 in x and y. Distances are measured from the camera itself, not the
 * backed-off apex.
 *
 * Under Falloff a point between Min and Max Distance is culled with a probability that rises
 * linearly from 0 at Min to 1 at Max; the draw hashes the point's position, so a point keeps
 * its fate from run to run as long as it does not move. A Max at or below Min is a hard cut at
 * Min.
 **/
class FrustumCullTest {
public:
    /** @brief nullopt when cameraToWorld is singular. */
    static std::optional<FrustumCullTest> create(const std::array<double, 16>& cameraToWorld,
                                                 const std::array<double, 16>& cameraToFrame,
                                                 const FrustumCullParams& params);

    bool culled(const std::array<double, 3>& worldPosition) const;

    /** @brief The uniform draw in [0, 1) Falloff compares against for @p worldPosition. */
    static double falloffDraw(const std::array<double, 3>& worldPosition);

private:
    FrustumCullTest() = default;

    std::array<double, 16> _worldToCamera {};
    std::array<double, 16> _cameraToFrame {};
    std::array<double, 3> _cameraPosition {};
    std::array<double, 3> _viewDirection {};
    FrustumCullParams _params;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_FrustumCullTest_h
