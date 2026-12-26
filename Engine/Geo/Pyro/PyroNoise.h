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

#ifndef Engine_Geo_Pyro_PyroNoise_h
#define Engine_Geo_Pyro_PyroNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <type_traits>

NATRON_NAMESPACE_ENTER

// The noise the pyro shaping forces draw on. Every value is a function of the world position, the
// time and the settings alone, never of the tile or thread that asks, so any tile layout gives
// the same result. Engine/Gpu/Kernels/pyro_noise.slang mirrors this file operation for operation;
// keep the two in step.
//
// The time is absolute, in seconds: (frame - 1 + fraction) * timeScale / fps, from the frame and
// fraction of the PyroSubstep being solved. Continuous noise moves through its fourth dimension at
// one noise unit per pulseLength seconds; block noise redraws every block once per pulseLength.

constexpr std::uint32_t kPyroNoiseContinuous = 0;
constexpr std::uint32_t kPyroNoiseBlockBased = 1;

/** @brief The step, in noise cells, of pyroNoiseCurl's central differences. */
constexpr float kPyroNoiseCurlStep = 0.01f;

// Plain scalars in the order pyro_noise.slang's PyroNoiseParams declares them, so the struct can be
// pushed to the GPU unchanged.
struct PyroNoiseSettings {
    // kPyroNoiseContinuous or kPyroNoiseBlockBased. The evaluations below do not read it: the
    // caller picks pyroNoiseBlock or the continuous ones by it.
    std::uint32_t mode = kPyroNoiseContinuous;
    std::uint32_t seed = 0;
    // Fractal octaves, clamped to what the noise core supports.
    int octaves = 4;
    // The amplitude ratio between octaves.
    float roughness = 0.5f;
    // The frequency ratio between octaves.
    float lacunarity = 2.f;
    // Seconds per unit of the noise's time axis; values at or below zero act as a tiny positive one.
    float pulseLength = 1.f;
    // The world length of one lattice cell at the base frequency: the reference or swirl scale.
    float scale = 1.f;
    // The world edge of a block in block mode.
    float blockSize = 1.f;
    // The world edge of a voxel, which block sizes never go below. Set by the caller.
    float voxelSize = 1.f;
    // pyroNoiseCurl raises each potential sample p to sign(p) * |p|^attenuation before
    // differencing; 1 leaves the potential as it is, above 1 quietens the weak swirls more than the
    // strong ones. Values at or below zero act as a tiny positive one.
    float attenuation = 1.f;
};
static_assert(std::is_trivially_copyable<PyroNoiseSettings>::value, "PyroNoiseSettings is pushed to the GPU");
static_assert(sizeof(PyroNoiseSettings) == 40, "PyroNoiseSettings must match pyro_noise.slang");

struct PyroNoiseVec3 {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
};

/** @brief The block edge block-based noise uses: blockSize, but never below the voxel size. */
float pyroNoiseBlockSize(const PyroNoiseSettings& settings);

/** @brief Whether blockSize is below the voxel size, so pyroNoiseBlockSize returns the voxel size. */
bool pyroNoiseBlockSizeClamped(const PyroNoiseSettings& settings);

/** @brief Fractal noise in [-1, 1] at a world position. */
float pyroNoiseScalar(const PyroNoiseSettings& settings,
                      float x,
                      float y,
                      float z,
                      float time);

/** @brief Three independent fractal noises in [-1, 1], one per component. */
PyroNoiseVec3 pyroNoiseVector(const PyroNoiseSettings& settings,
                              float x,
                              float y,
                              float z,
                              float time);

/**
 * @brief The curl of a fractal noise potential, by central differences over a fixed step in noise
 * space. In units of noise amplitude per noise cell, so it does not depend on the scale; it is
 * divergence-free up to the step's discretisation error.
 */
PyroNoiseVec3 pyroNoiseCurl(const PyroNoiseSettings& settings,
                            float x,
                            float y,
                            float z,
                            float time);

/**
 * @brief A random vector with each component in [-1, 1], constant over the block of
 * pyroNoiseBlockSize world units that holds the position and over each pulse of time.
 */
PyroNoiseVec3 pyroNoiseBlock(const PyroNoiseSettings& settings,
                             float x,
                             float y,
                             float z,
                             float time);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroNoise_h
