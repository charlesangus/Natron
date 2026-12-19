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

#ifndef Engine_Geo_Pyro_PyroForces_h
#define Engine_Geo_Pyro_PyroForces_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/** @brief Samples the Density Ramp is tabulated at, evenly over [0, 1]. */
inline constexpr int kPyroDensityRampSamples = 256;

struct PyroForceSettings {
    double buoyancyScale = 1.;
    // Kelvin: a temperature field value T stands for ambient + T * (reference - ambient).
    double ambientTemperature = 295.;
    double referenceTemperature = 590.;
    double gravityAcceleration = 9.81;
    std::array<double, 3> gravityDirection = { 0., -1., 0. };
    bool densityInfluencesGravity = false;
    double gravityScale = 1.;
    std::string densityField = "density";
    std::array<double, 2> densityRange = { 0., 1. };
    // The ramp at kPyroDensityRampSamples even points of [0, 1]; empty reads as 1 everywhere.
    std::vector<float> densityRamp;
    // Gravity stops pushing a face whose velocity along gravity has reached it; 0 never stops.
    double terminalVelocity = 0.;
    double windSpeed = 0.;
    std::array<double, 3> windDirection = { 1., 0., 0. };
};

/** @brief Wind Direction times Wind Speed. */
SparseTileVec3f pyroWindVelocity(const PyroForceSettings& settings);

/** @brief Whether the forces change a velocity at all. */
bool pyroForcesActive(const PyroForceSettings& settings);

/**
 * @brief Applies buoyancy, density-weighted gravity and wind to @p field's velocity over a substep
 * of @p dt seconds, face by face, and makes the wind, zero without one, the velocity's background.
 * Buoyancy pushes along -gravity by buoyancyScale * g * T * (reference - ambient) / ambient, T
 * read from the temperature field at the face; density gravity pushes along gravity by gravityScale * g *
 * ramp(density remapped from densityRange), held at terminalVelocity; the wind pulls the velocity
 * toward the wind velocity with a rate of one per second.
 **/
void pyroApplyForces(SparseTileField& field,
                     double dt,
                     const PyroForceSettings& settings);

/**
 * @brief Force volumes on a simulation's lattice: the sum of the scaled forces, which act in
 * proportion to the density, and of the absolute ones, which do not. Accelerations, in world
 * units per second squared.
 **/
struct PyroForceVolumes {
    std::vector<PyroPreparedSource> scaled;
    std::vector<PyroPreparedSource> absolute;
};

/**
 * @brief Gathers the vector volumes named in @p scaled and @p absolute (separated by spaces) onto
 * @p like's lattice. A name missing from @p volumes is appended to @p missing and left out.
 * Returns false with @p error set for a volume that is not a vector volume.
 **/
bool pyroPrepareForceVolumes(const SparseTileField& like,
                             const std::string& scaled,
                             const std::string& absolute,
                             const std::vector<PyroSourceVolume>& volumes,
                             PyroForceVolumes* prepared,
                             std::vector<std::string>* missing,
                             std::string* error);

/**
 * @brief Adds a * dt to every face of @p field's velocity for the absolute forces, and a * density
 * * dt for the scaled ones, density read from @p densityField at the face.
 **/
void pyroApplyForceVolumes(SparseTileField& field,
                           double dt,
                           const PyroForceVolumes& forces,
                           const std::string& densityField);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records pyroApplyForces() on @p device, @p field being the host field it was uploaded
 * from, except for the background: the caller sets the wind as the host field's velocity
 * background before uploading. Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyForcesGpu(gpu::GpuRecordContext& ctx,
                                  const SparseTileField& field,
                                  SparseTileFieldGpu& device,
                                  double dt,
                                  const PyroForceSettings& settings);
#endif

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroForces_h
