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

#include "ComponentThumbnailCamera.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
bool
fitFrustum(const PXR_NS::GfRange3d& bounds,
           UpAxis upAxis,
           double yawDeg,
           double pitchDeg,
           double aspect,
           double fovYDeg,
           double padding,
           PXR_NS::GfFrustum* out)
{
    using PXR_NS::GfFrustum;
    using PXR_NS::GfMatrix4d;
    using PXR_NS::GfVec3d;

    if (!out || bounds.IsEmpty() || !(aspect > 0.) || !std::isfinite(aspect) || !(fovYDeg > 0.) || !(fovYDeg < 180.) || !(padding >= 0.) || !(padding < 1.) || !std::isfinite(yawDeg) || !std::isfinite(pitchDeg)) {
        return false;
    }
    const GfVec3d size = bounds.GetSize();
    const double radius = 0.5 * size.GetLength();
    if (!std::isfinite(radius) || !(radius > 0.)) {
        return false;
    }

    const double toRad = M_PI / 180.;
    const double yaw = yawDeg * toRad;
    const double pitch = std::clamp(pitchDeg, -89.9, 89.9) * toRad;
    const GfVec3d up = upAxis == eUpAxisY ? GfVec3d(0., 1., 0.) : GfVec3d(0., 0., 1.);
    // The camera sits on this side of the centre, looking back at it.
    const GfVec3d back = upAxis == eUpAxisY
        ? GfVec3d(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw))
        : GfVec3d(std::cos(pitch) * std::sin(yaw), -std::cos(pitch) * std::cos(yaw), std::sin(pitch));
    GfVec3d right = GfVec3d(up) ^ back;
    right.Normalize();
    const GfVec3d camUp = back ^ right;

    const double tanY = std::tan(0.5 * fovYDeg * toRad);
    const double tanX = tanY * aspect;
    const double fill = 1. - padding;
    const GfVec3d centre = bounds.GetMidpoint();

    // A corner at offset q from the centre is at depth d - q.back for a camera d from the centre;
    // |q.right| <= fill * tanX * depth and |q.camUp| <= fill * tanY * depth are each linear in d.
    double distance = 0.;
    for (size_t i = 0; i < 8; ++i) {
        const GfVec3d q = bounds.GetCorner(i) - centre;
        const double along = q * back;
        const double x = std::abs(q * right) / (fill * tanX);
        const double y = std::abs(q * camUp) / (fill * tanY);
        distance = std::max(distance, std::max(x, y) + along);
    }
    if (!std::isfinite(distance) || !(distance > 0.)) {
        return false;
    }
    for (size_t i = 0; i < 8; ++i) {
        if (!(distance - (bounds.GetCorner(i) - centre) * back > 0.)) {
            return false;
        }
    }

    const double nearDistance = std::max(distance - radius * 1.01, distance * 1e-5);
    const double farDistance = distance + radius * 1.01;

    GfFrustum frustum;
    frustum.SetPerspective(fovYDeg, aspect, nearDistance, farDistance);
    GfMatrix4d camToWorld(1.);
    camToWorld.Set(right[0], right[1], right[2], 0.,
                   camUp[0], camUp[1], camUp[2], 0.,
                   back[0], back[1], back[2], 0.,
                   centre[0] + back[0] * distance, centre[1] + back[1] * distance, centre[2] + back[2] * distance, 1.);
    frustum.SetPositionAndRotationFromMatrix(camToWorld);
    *out = frustum;
    return true;
}
} // namespace ComponentThumbnail

NATRON_NAMESPACE_EXIT
