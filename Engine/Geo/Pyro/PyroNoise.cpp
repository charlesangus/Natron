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

#include "PyroNoise.h"

#include <cmath>
#include <cstdint>

#include "Engine/Nodes/Generator/NoiseCore.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kStreamStride = 1013;
constexpr float kTiny = 1e-6f;
constexpr float kCellLimit = 1e9f;
constexpr float kHashScale = 1.f / 16777216.f;

float
positive(float v)
{
    return v > kTiny ? v : kTiny;
}

NoiseCore::NoiseParams
fractal(const PyroNoiseSettings& s,
        int stream)
{
    NoiseCore::NoiseParams n = NoiseCore::defaultNoiseParams();
    n.type = NoiseCore::kNoiseTypePerlin;
    n.seed = s.seed + (std::uint32_t)(stream * kStreamStride);
    n.fractal = NoiseCore::kNoiseFractalFBm;
    n.octaves = s.octaves;
    n.lacunarity = s.lacunarity;
    n.gain = s.roughness;
    n.weightedStrength = 0.f;

    return n;
}

float
noiseAt(const NoiseCore::NoiseParams& n,
        float qx,
        float qy,
        float qz,
        float w)
{
    return NoiseCore::noise4(n, noise4d::coordFromFloats(qx, qy, qz, w));
}

// pyroNoiseCurl's potential: an attenuation of 1 is skipped so the curl stays exactly the plain one.
float
attenuate(float p,
          float attenuation)
{
    if (attenuation == 1.f) {
        return p;
    }
    const float m = std::pow(std::fabs(p), positive(attenuation));

    return (p < 0.f) ? -m : m;
}

std::uint32_t
mix(std::uint32_t h)
{
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;

    return h;
}

int
cellOf(float v)
{
    float f = std::floor(v);
    if (!(f > -kCellLimit)) {
        f = -kCellLimit;
    }
    if (!(f < kCellLimit)) {
        f = kCellLimit;
    }

    return (int)f;
}

float
cellValue(std::uint32_t seed,
          int stream,
          int ix,
          int iy,
          int iz,
          int it)
{
    std::uint32_t h = mix(seed + (std::uint32_t)stream * 0x9E3779B9u);
    h = mix(h ^ (std::uint32_t)ix);
    h = mix(h ^ (std::uint32_t)iy);
    h = mix(h ^ (std::uint32_t)iz);
    h = mix(h ^ (std::uint32_t)it);

    return (float)(h >> 8u) * kHashScale * 2.f - 1.f;
}

} // namespace

float
pyroNoiseBlockSize(const PyroNoiseSettings& settings)
{
    const float voxel = positive(settings.voxelSize);

    return settings.blockSize > voxel ? settings.blockSize : voxel;
}

bool
pyroNoiseBlockSizeClamped(const PyroNoiseSettings& settings)
{
    return !(settings.blockSize >= positive(settings.voxelSize));
}

float
pyroNoiseScalar(const PyroNoiseSettings& settings,
                float x,
                float y,
                float z,
                float time)
{
    const float scale = positive(settings.scale);
    const float w = time / positive(settings.pulseLength);

    return noiseAt(fractal(settings, 0), x / scale, y / scale, z / scale, w);
}

PyroNoiseVec3
pyroNoiseVector(const PyroNoiseSettings& settings,
                float x,
                float y,
                float z,
                float time)
{
    const float scale = positive(settings.scale);
    const float w = time / positive(settings.pulseLength);
    const float qx = x / scale;
    const float qy = y / scale;
    const float qz = z / scale;
    PyroNoiseVec3 v;
    v.x = noiseAt(fractal(settings, 0), qx, qy, qz, w);
    v.y = noiseAt(fractal(settings, 1), qx, qy, qz, w);
    v.z = noiseAt(fractal(settings, 2), qx, qy, qz, w);

    return v;
}

PyroNoiseVec3
pyroNoiseCurl(const PyroNoiseSettings& settings,
              float x,
              float y,
              float z,
              float time)
{
    const float scale = positive(settings.scale);
    const float w = time / positive(settings.pulseLength);
    const float q[3] = { x / scale, y / scale, z / scale };
    float d[3][3];
    for (int field = 0; field < 3; ++field) {
        const NoiseCore::NoiseParams n = fractal(settings, field);
        for (int axis = 0; axis < 3; ++axis) {
            float hi[3] = { q[0], q[1], q[2] };
            float lo[3] = { q[0], q[1], q[2] };
            hi[axis] = hi[axis] + kPyroNoiseCurlStep;
            lo[axis] = lo[axis] - kPyroNoiseCurlStep;
            const float a = attenuate(noiseAt(n, hi[0], hi[1], hi[2], w), settings.attenuation);
            const float b = attenuate(noiseAt(n, lo[0], lo[1], lo[2], w), settings.attenuation);
            d[field][axis] = (a - b) / (2.f * kPyroNoiseCurlStep);
        }
    }
    PyroNoiseVec3 c;
    c.x = d[2][1] - d[1][2];
    c.y = d[0][2] - d[2][0];
    c.z = d[1][0] - d[0][1];

    return c;
}

PyroNoiseVec3
pyroNoiseBlock(const PyroNoiseSettings& settings,
               float x,
               float y,
               float z,
               float time)
{
    const float size = pyroNoiseBlockSize(settings);
    const int ix = cellOf(x / size);
    const int iy = cellOf(y / size);
    const int iz = cellOf(z / size);
    const int it = cellOf(time / positive(settings.pulseLength));
    PyroNoiseVec3 v;
    v.x = cellValue(settings.seed, 0, ix, iy, iz, it);
    v.y = cellValue(settings.seed, 1, ix, iy, iz, it);
    v.z = cellValue(settings.seed, 2, ix, iy, iz, it);

    return v;
}

NATRON_NAMESPACE_EXIT
