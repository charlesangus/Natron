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

#ifndef Engine_Geo_Pyro_PyroShape_h
#define Engine_Geo_Pyro_PyroShape_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroNoise.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * The shaping forces: disturbance, turbulence and shredding, applied face by face to the staggered
 * velocity over a substep. Each force is weighted per face by its threshold field and, when used,
 * its control field, both sampled trilinearly at the face; a field missing from the simulation
 * leaves that weight at 1. A threshold range [a, b] maps the field linearly from a to 0 and b to 1,
 * clamped, so a reversed range (a > b) weights low values; a == b is a step, 1 at or above a.
 *
 * The noise is a function of world position, time and settings (PyroNoise.h), and shredding reads
 * the velocity as it was before the call, so the result does not depend on tile layout, thread count
 * or the order faces are updated in. Every noise's voxelSize is ignored: the field's voxel size is
 * used. Engine/Gpu/Kernels/pyro_shape.slang mirrors the per-face evaluation operation for operation.
 *
 * Disturbance adds amount * weight * n, n the face's component of a vector noise: fractal noise of
 * base cell noise.scale (the Reference Scale) in continuous mode; in block-based mode, up to
 * noise.octaves layers of block noise, the first noise.blockSize wide, each next one lacunarity
 * times smaller and roughness times weaker, normalised by the sum of the layer amplitudes. Layers
 * whose blocks would be smaller than a voxel are left out.
 *
 * Turbulence adds amount * weight * curl, the face's component of curl noise of base cell
 * noise.scale (the Swirl Size). With useAsRange off, the weight from the threshold field is 1 where
 * the field exceeds influenceRange[0] and 0 elsewhere.
 *
 * Shredding stretches or squashes each face's velocity along the flow. With u the velocity sampled
 * at the face, s = |u| and d = u / s, the stretch rate along the flow is
 *
 *     e = d . (u(x + h d) - u(x - h d)) / (2 h),  h the velocity voxel size,
 *
 * the component of the velocity gradient along the flow direction. The face value v becomes
 * v * (1 + k) with k = clamp(amount * weight * m * |e| * dt, -1, 1), m a scalar noise in [-1, 1]
 * (the first component of the block layers in block-based mode, fractal noise of base cell
 * noise.scale otherwise). Regions already stretching are torn further apart or compressed where
 * the noise says so; the clamp keeps a face from reversing or more than doubling in one substep.
 */

struct PyroDisturbanceSettings {
    // Acceleration, in world units per second squared.
    double amount = 0.;
    // mode, octaves (Max Octaves), roughness, lacunarity, pulseLength; scale is the Reference Scale
    // and blockSize the Base Block Size.
    PyroNoiseSettings noise;
    std::string thresholdField = "density";
    std::array<double, 2> thresholdRange = { 0.05, 0. };
    PyroControlSettings control;
};

struct PyroTurbulenceSettings {
    // Acceleration, in world units per second squared.
    double amount = 0.;
    // seed, octaves (Max Octaves), roughness, pulseLength; scale is the Swirl Size. The mode is not read.
    PyroNoiseSettings noise = { .seed = 1 };
    std::string thresholdField = "density";
    std::array<double, 2> influenceRange = { 0.1, 1. };
    bool useAsRange = false;
    PyroControlSettings control;
};

struct PyroShreddingSettings {
    // Dimensionless: scales the stretch rate along the flow.
    double amount = 0.;
    // mode, octaves (Max Octaves), roughness, lacunarity, pulseLength; blockSize is the Base Block
    // Size and scale the base cell of the continuous noise.
    PyroNoiseSettings noise = { .seed = 2 };
    std::string thresholdField = "temperature";
    std::array<double, 2> thresholdRange = { 0.1, 1. };
    PyroControlSettings control;
};

struct PyroShapeSettings {
    PyroDisturbanceSettings disturbance;
    PyroTurbulenceSettings turbulence;
    PyroShreddingSettings shredding;
};

/** @brief Whether any of the forces has a non-zero amount. */
bool pyroShapeActive(const PyroShapeSettings& settings);

/**
 * @brief Whether an active block-based force has a Base Block Size below @p voxelSize, which is then
 * used instead.
 **/
bool pyroShapeBlockSizeClamped(const PyroShapeSettings& settings,
                               double voxelSize);

/**
 * @brief Applies the shaping forces to @p field's velocity over a substep of @p dt seconds, at
 * @p time seconds, (frame - 1 + fraction) * timeScale / fps of the substep. Leaves the field alone
 * when no force is active.
 **/
void pyroApplyShape(SparseTileField& field,
                    double dt,
                    double time,
                    const PyroShapeSettings& settings);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records pyroApplyShape() on @p device, @p field being the host field it was uploaded from.
 * Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyShapeGpu(gpu::GpuRecordContext& ctx,
                                 const SparseTileField& field,
                                 SparseTileFieldGpu& device,
                                 double dt,
                                 double time,
                                 const PyroShapeSettings& settings);
#endif

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroShape_h
