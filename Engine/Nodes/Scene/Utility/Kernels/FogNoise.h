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

#ifndef Engine_Nodes_Scene_Utility_Kernels_FogNoise_h
#define Engine_Nodes_Scene_Utility_Kernels_FogNoise_h

// The fog box's procedural noise, one source for the CPU march and the Slang kernels: a Slang file
// defines UTILITY_FOG_NOISE_SLANG before including it, as Engine/Gpu/Kernels/nanovdbgrid.slang does
// for PNanoVDB.h. Only 32-bit float and integer arithmetic, written out step by step, so both sides
// evaluate the same operations in the same order.

#ifdef UTILITY_FOG_NOISE_SLANG

#define FOG_NOISE_FN
#define FOG_NOISE_CONST static const
#define FOG_NOISE_UINT uint
#define FOG_NOISE_FLOOR(x) floor(x)

#else

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <cmath>
#include <cstdint>

#include "Global/Macros.h"

#define FOG_NOISE_FN inline
#define FOG_NOISE_CONST constexpr
#define FOG_NOISE_UINT std::uint32_t
#define FOG_NOISE_FLOOR(x) std::floor(x)

NATRON_NAMESPACE_ENTER

#endif

FOG_NOISE_CONST int kUtilityFogNoiseMaxOctaves = 4;

// A well-mixed 32-bit hash of a lattice point.
FOG_NOISE_FN FOG_NOISE_UINT
utilityFogNoiseHash(int x,
                    int y,
                    int z)
{
    FOG_NOISE_UINT h = FOG_NOISE_UINT(x) * 0x8da6b343u + FOG_NOISE_UINT(y) * 0xd8163841u + FOG_NOISE_UINT(z) * 0xcb1ab31fu;

    h = h ^ (h >> 16u);
    h = h * 0x7feb352du;
    h = h ^ (h >> 15u);
    h = h * 0x846ca68bu;
    h = h ^ (h >> 16u);

    return h;
}

// The dot product of (x, y, z) with one of the twelve cube-edge gradients the hash picks.
FOG_NOISE_FN float
utilityFogNoiseGradient(FOG_NOISE_UINT hash,
                        float x,
                        float y,
                        float z)
{
    const FOG_NOISE_UINT h = hash & 15u;
    const float u = h < 8u ? x : y;
    const float v = h < 4u ? y : ((h == 12u || h == 14u) ? x : z);

    return ((h & 1u) == 0u ? u : -u) + ((h & 2u) == 0u ? v : -v);
}

FOG_NOISE_FN float
utilityFogNoiseFade(float t)
{
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

FOG_NOISE_FN float
utilityFogNoiseLerp(float a,
                    float b,
                    float t)
{
    return a + t * (b - a);
}

// Gradient noise at a point: 0 on the integer lattice, smooth between, about -1 to 1.
FOG_NOISE_FN float
utilityFogNoise(float x,
                float y,
                float z)
{
    const float fx = FOG_NOISE_FLOOR(x);
    const float fy = FOG_NOISE_FLOOR(y);
    const float fz = FOG_NOISE_FLOOR(z);
    const int ix = int(fx);
    const int iy = int(fy);
    const int iz = int(fz);
    const float dx = x - fx;
    const float dy = y - fy;
    const float dz = z - fz;
    const float u = utilityFogNoiseFade(dx);
    const float v = utilityFogNoiseFade(dy);
    const float w = utilityFogNoiseFade(dz);
    const float n000 = utilityFogNoiseGradient(utilityFogNoiseHash(ix, iy, iz), dx, dy, dz);
    const float n100 = utilityFogNoiseGradient(utilityFogNoiseHash(ix + 1, iy, iz), dx - 1.0f, dy, dz);
    const float n010 = utilityFogNoiseGradient(utilityFogNoiseHash(ix, iy + 1, iz), dx, dy - 1.0f, dz);
    const float n110 = utilityFogNoiseGradient(utilityFogNoiseHash(ix + 1, iy + 1, iz), dx - 1.0f, dy - 1.0f, dz);
    const float n001 = utilityFogNoiseGradient(utilityFogNoiseHash(ix, iy, iz + 1), dx, dy, dz - 1.0f);
    const float n101 = utilityFogNoiseGradient(utilityFogNoiseHash(ix + 1, iy, iz + 1), dx - 1.0f, dy, dz - 1.0f);
    const float n011 = utilityFogNoiseGradient(utilityFogNoiseHash(ix, iy + 1, iz + 1), dx, dy - 1.0f, dz - 1.0f);
    const float n111 = utilityFogNoiseGradient(utilityFogNoiseHash(ix + 1, iy + 1, iz + 1), dx - 1.0f, dy - 1.0f, dz - 1.0f);
    const float x00 = utilityFogNoiseLerp(n000, n100, u);
    const float x10 = utilityFogNoiseLerp(n010, n110, u);
    const float x01 = utilityFogNoiseLerp(n001, n101, u);
    const float x11 = utilityFogNoiseLerp(n011, n111, u);
    const float y0 = utilityFogNoiseLerp(x00, x10, v);
    const float y1 = utilityFogNoiseLerp(x01, x11, v);

    return utilityFogNoiseLerp(y0, y1, w);
}

/**
 * @brief Fractal noise of octaves layers, 1 to kUtilityFogNoiseMaxOctaves, each of twice the frequency and half the
 * amplitude of the last, divided by the sum of the amplitudes so that it stays about -1 to 1 whatever the count.
 **/
FOG_NOISE_FN float
utilityFogNoiseFbm(float x,
                   float y,
                   float z,
                   int octaves)
{
    float sum = 0.0f;
    float weight = 0.0f;
    float amplitude = 1.0f;
    float scale = 1.0f;

    for (int i = 0; i < kUtilityFogNoiseMaxOctaves; ++i) {
        if (i >= octaves) {
            break;
        }

        // Each layer is shifted off the others, or every layer would be 0 at the integer points and the lattice
        // would show.
        const float shift = float(i) * 19.19f;

        sum = sum + amplitude * utilityFogNoise(x * scale + shift, y * scale + shift, z * scale + shift);
        weight = weight + amplitude;
        amplitude = amplitude * 0.5f;
        scale = scale * 2.0f;
    }

    return weight > 0.0f ? sum / weight : 0.0f;
}

/**
 * @brief A fog box's density at the point p of its own space: density x max(0, 1 + amplitude x fBm(frequency x p +
 * offset)).
 **/
FOG_NOISE_FN float
utilityFogNoiseDensity(float density,
                       float amplitude,
                       float frequency,
                       int octaves,
                       float offsetX,
                       float offsetY,
                       float offsetZ,
                       float px,
                       float py,
                       float pz)
{
    const float n = utilityFogNoiseFbm(frequency * px + offsetX, frequency * py + offsetY, frequency * pz + offsetZ, octaves);
    const float f = 1.0f + amplitude * n;

    return f > 0.0f ? density * f : 0.0f;
}

#ifndef UTILITY_FOG_NOISE_SLANG
NATRON_NAMESPACE_EXIT
#endif

#undef FOG_NOISE_FN
#undef FOG_NOISE_CONST
#undef FOG_NOISE_UINT
#undef FOG_NOISE_FLOOR

#endif // Engine_Nodes_Scene_Utility_Kernels_FogNoise_h
