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

#include "ParticleNoiseField.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "Engine/Nodes/Geometry/GeoAttribNoise.h"

NATRON_NAMESPACE_ENTER

namespace {
using Vec3d = std::array<double, 3>;

float
sampleChannel(const ParticleNoiseFieldParams& params,
              int channel,
              const Vec3d& x)
{
    NoiseCore::NoiseParams n = params.noise;
    n.seed += (std::uint32_t)channel * kGeoAttribNoiseStreamStride;

    return NoiseCore::noise4(n, params.ranks, noise4d::coordFromFloats((float)x[0], (float)x[1], (float)x[2], params.w));
}

double
derivative(const ParticleNoiseFieldParams& params,
           int channel,
           int axis,
           const Vec3d& q)
{
    Vec3d hi = q;
    Vec3d lo = q;
    hi[(std::size_t)axis] += kGeoAttribNoiseCurlStep;
    lo[(std::size_t)axis] -= kGeoAttribNoiseCurlStep;

    return ((double)sampleChannel(params, channel, hi) - (double)sampleChannel(params, channel, lo)) / (2. * kGeoAttribNoiseCurlStep)
        * params.frequency[(std::size_t)axis];
}

bool
allFinite(const std::array<float, 3>& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

std::array<float, 3>
unchecked(const ParticleNoiseFieldParams& params,
          const Vec3d& q)
{
    if (params.field == eParticleNoiseFieldVector) {
        const float x = sampleChannel(params, 0, q);
        const float y = sampleChannel(params, 1, q);
        const float z = params.planar ? 0.f : sampleChannel(params, 2, q);

        return { x, y, z };
    }

    const double m = particleNoiseFieldNormaliser(params);
    if (!(m > 0.)) {
        return { 0.f, 0.f, 0.f };
    }

    if (params.planar) {
        const double dx = derivative(params, 0, 0, q);
        const double dy = derivative(params, 0, 1, q);
        if (params.field == eParticleNoiseFieldCurl) {
            return { (float)(dy / m), (float)(-dx / m), 0.f };
        }

        return { (float)(dx / m), (float)(dy / m), 0.f };
    }

    if (params.field == eParticleNoiseFieldGradient) {
        const double dx = derivative(params, 0, 0, q);
        const double dy = derivative(params, 0, 1, q);
        const double dz = derivative(params, 0, 2, q);

        return { (float)(dx / m), (float)(dy / m), (float)(dz / m) };
    }

    double d[3][3];
    for (int channel = 0; channel < 3; ++channel) {
        for (int axis = 0; axis < 3; ++axis) {
            d[channel][axis] = derivative(params, channel, axis, q);
        }
    }

    return { (float)((d[2][1] - d[1][2]) / m), (float)((d[0][2] - d[2][0]) / m), (float)((d[1][0] - d[0][1]) / m) };
}

const char*
rankedOutputLabel(int output)
{
    switch (output) {
    case NoiseCore::kNoiseCellularRanked:
        return "F[Rank 1]";
    case NoiseCore::kNoiseCellularRankedAdd:
        return "F[Rank 0] + F[Rank 1]";
    case NoiseCore::kNoiseCellularRankedSub:
        return "F[Rank 1] - F[Rank 0]";
    case NoiseCore::kNoiseCellularRankedMul:
        return "F[Rank 0] * F[Rank 1]";
    default:
        return "F[Rank 0] / F[Rank 1]";
    }
}
} // anonymous namespace

double
particleNoiseFieldNormaliser(const ParticleNoiseFieldParams& params)
{
    const double inPlane = std::max(std::fabs(params.frequency[0]), std::fabs(params.frequency[1]));

    return params.planar ? inPlane : std::max(inPlane, std::fabs(params.frequency[2]));
}

std::array<float, 3>
particleNoiseField(const ParticleNoiseFieldParams& params,
                   const std::array<double, 3>& p)
{
    const std::array<float, 3> zero = { 0.f, 0.f, 0.f };
    Vec3d q;
    for (std::size_t i = 0; i < 3; ++i) {
        q[i] = p[i] * params.frequency[i] + params.offset[i];
        if (!std::isfinite(p[i]) || !std::isfinite(q[i]) || !std::isfinite((float)q[i])) {
            return zero;
        }
    }
    const std::array<float, 3> v = unchecked(params, q);

    return allFinite(v) ? v : zero;
}

bool
particleNoiseGpuSupported(const NoiseCore::NoiseParams& noise,
                          std::string* reason)
{
    std::string why;
    if (noise.type == NoiseCore::kNoiseTypeCubic) {
        why = "Type Cubic runs on the CPU only.";
    } else if (noise.type == NoiseCore::kNoiseTypeCellular) {
        if (noise.cellularMetric == NoiseCore::kNoiseMetricNatural) {
            why = "Metric Natural runs on the CPU only.";
        } else if (noise.cellularOutput >= NoiseCore::kNoiseCellularRanked) {
            why = std::string("Output ") + rankedOutputLabel(noise.cellularOutput) + " runs on the CPU only.";
        }
    }
    if (why.empty()) {
        return true;
    }
    if (reason) {
        *reason = why;
    }

    return false;
}

NATRON_NAMESPACE_EXIT
