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

#include "FrustumCullTest.h"

#include <cmath>
#include <cstdint>
#include <cstring>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"

NATRON_NAMESPACE_ENTER

namespace {

std::array<double, 4>
rowTimes(const std::array<double, 4>& v,
         const std::array<double, 16>& m)
{
    std::array<double, 4> out {};
    for (int j = 0; j < 4; ++j) {
        out[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + v[3] * m[12 + j];
    }

    return out;
}

std::uint32_t
floatBits(double value)
{
    // Positions round-trip through float storage, so hashing the float keeps a point's draw
    // stable when its double value only differs below float precision; +0 and -0 hash alike.
    float f = static_cast<float>(value);
    if (f == 0.f) {
        f = 0.f;
    }
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof bits);

    return bits;
}

constexpr std::uint32_t kFalloffStream = 0x46435554u;

} // anonymous namespace

std::optional<FrustumCullTest>
FrustumCullTest::create(const std::array<double, 16>& cameraToWorld,
                        const std::array<double, 16>& cameraToFrame,
                        const FrustumCullParams& params)
{
    // A general 4x4 inverse, so it is indifferent to the row-vector layout.
    const std::optional<GeoMatrix4> inverse = geoMatrixInverse(cameraToWorld);
    if (!inverse) {
        return std::nullopt;
    }
    FrustumCullTest test;
    test._worldToCamera = *inverse;
    test._cameraToFrame = cameraToFrame;
    test._cameraPosition = { cameraToWorld[12], cameraToWorld[13], cameraToWorld[14] };
    std::array<double, 3> forward = { -cameraToWorld[8], -cameraToWorld[9], -cameraToWorld[10] };
    const double length = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
    if (length > 0.) {
        for (double& c : forward) {
            c /= length;
        }
    }
    test._viewDirection = forward;
    test._params = params;

    return test;
}

double
FrustumCullTest::falloffDraw(const std::array<double, 3>& worldPosition)
{
    const std::uint64_t xy = (static_cast<std::uint64_t>(floatBits(worldPosition[0])) << 32) | floatBits(worldPosition[1]);
    const std::uint64_t bits = geoRandomBits(xy, static_cast<std::int64_t>(floatBits(worldPosition[2])), kFalloffStream);

    return static_cast<double>(bits >> 11) * 0x1p-53;
}

bool
FrustumCullTest::culled(const std::array<double, 3>& worldPosition) const
{
    if (!std::isfinite(worldPosition[0]) || !std::isfinite(worldPosition[1]) || !std::isfinite(worldPosition[2])) {
        return true;
    }

    if (_params.limit != eFrustumCullLimitNone) {
        const double dx = worldPosition[0] - _cameraPosition[0];
        const double dy = worldPosition[1] - _cameraPosition[1];
        const double dz = worldPosition[2] - _cameraPosition[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (_params.limit == eFrustumCullLimitDistance) {
            if (distance > _params.maxDistance) {
                return true;
            }
        } else if (_params.maxDistance <= _params.minDistance) {
            if (distance > _params.minDistance) {
                return true;
            }
        } else if (distance > _params.maxDistance) {
            return true;
        } else if (distance > _params.minDistance) {
            const double chance = (distance - _params.minDistance) / (_params.maxDistance - _params.minDistance);
            if (falloffDraw(worldPosition) < chance) {
                return true;
            }
        }
    }

    // Pushing the point forward by Back Offset is the same as pulling the camera back by it.
    const std::array<double, 4> shifted = {
        worldPosition[0] + _viewDirection[0] * _params.backOffset,
        worldPosition[1] + _viewDirection[1] * _params.backOffset,
        worldPosition[2] + _viewDirection[2] * _params.backOffset,
        1.,
    };
    const std::array<double, 4> camera = rowTimes(shifted, _worldToCamera);
    if (!(camera[2] < 0.)) {
        return true;
    }
    const std::array<double, 4> frame = rowTimes({ camera[0], camera[1], camera[2], 1. }, _cameraToFrame);
    if (!(frame[3] > 0.)) {
        return true;
    }
    const double x = frame[0] / frame[3];
    const double y = frame[1] / frame[3];
    const double lo = -0.5 * _params.padding;
    const double hi = 1. + 0.5 * _params.padding;

    return !(x >= lo && x <= hi && y >= lo && y <= hi);
}

NATRON_NAMESPACE_EXIT
