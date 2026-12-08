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

#ifndef Engine_Nodes_Particles_ParticleNoiseField_h
#define Engine_Nodes_Particles_ParticleNoiseField_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/Nodes/Generator/NoiseCore.h"

NATRON_NAMESPACE_ENTER

/** @brief How ParticleNoise reads the noise as a vector field. */
enum ParticleNoiseFieldEnum {
    // The curl of a three-channel noise potential: no sources or sinks.
    eParticleNoiseFieldCurl = 0,
    // Three decorrelated noise channels, one per axis.
    eParticleNoiseFieldVector,
    // The gradient of channel 0.
    eParticleNoiseFieldGradient,
};

/** @brief Everything particleNoiseField() reads but the sample position. */
struct ParticleNoiseFieldParams {
    // The noise of channel 0; channel k uses seed + k * kGeoAttribNoiseStreamStride.
    NoiseCore::NoiseParams noise = NoiseCore::defaultNoiseParams();
    NoiseCore::NoiseRanks ranks = NoiseCore::defaultNoiseRanks();
    ParticleNoiseFieldEnum field = eParticleNoiseFieldCurl;
    // Whether the enclosing solver's Space is 2D.
    bool planar = false;
    std::array<double, 3> frequency = { 1., 1., 1. };
    std::array<double, 3> offset = { 0., 0., 0. };
    // The fourth noise coordinate: time * animationSpeed.
    float w = 0.f;
};

/**
 * @brief The noise field at world position @p p, each component O(1).
 *
 * The GPU kernel mirrors these operations in this order, so every step is spelled out:
 * - q[i] = p[i] * frequency[i] + offset[i], in double.
 * - sample(k, x) is NoiseCore::noise4(noise with seed + k * kGeoAttribNoiseStreamStride, ranks,
 *   coordFromFloats((float)x[0], (float)x[1], (float)x[2], w)).
 * - The field is 0 when any p[i], q[i] or (float)q[i] is not finite.
 * - Vector: (sample(0, q), sample(1, q), sample(2, q)), the last 0 when planar.
 * - The derivatives use h = kGeoAttribNoiseCurlStep and m = particleNoiseFieldNormaliser(); the
 *   field is 0 when m is not greater than 0. For channel c and axis a, with
 *   hi = q, lo = q, hi[a] += h, lo[a] -= h:
 *   d[c][a] = ((double)sample(c, hi) - (double)sample(c, lo)) / (2 * h) * frequency[a].
 *   The samples are taken channel by channel, axis by axis, hi before lo.
 * - Curl, 3D (channels 0-2, axes 0-2): (d[2][1] - d[1][2], d[0][2] - d[2][0], d[1][0] - d[0][1]),
 *   each component then divided by m.
 * - Curl, planar (channel 0, axes 0-1): (d[0][1] / m, -d[0][0] / m, 0), the curl of a stream
 *   function, divergence-free in the plane.
 * - Gradient (channel 0, axes 0-2, or 0-1 when planar): d[0][a] / m, the last 0 when planar.
 * - Each component is rounded to float, and the field is 0 when any of them is not finite.
 **/
std::array<float, 3> particleNoiseField(const ParticleNoiseFieldParams& params,
                                        const std::array<double, 3>& p);

/**
 * @brief What Curl and Gradient divide by: max(|frequency[0]|, |frequency[1]|), and
 * |frequency[2]| too unless planar, where the z frequency moves nothing in the plane.
 **/
double particleNoiseFieldNormaliser(const ParticleNoiseFieldParams& params) WARN_UNUSED_RETURN;

/**
 * @brief Whether the GPU noise core offers every option @p noise uses. False with @p reason
 * naming the option for the CPU-only ones: Type Cubic, and for Cellular the Natural metric and
 * the ranked outputs.
 **/
bool particleNoiseGpuSupported(const NoiseCore::NoiseParams& noise,
                               std::string* reason);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleNoiseField_h
