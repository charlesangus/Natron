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

#ifndef Engine_Geo_Pyro_PyroFields_h
#define Engine_Geo_Pyro_PyroFields_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Pyro/PyroPressureGpu.h"
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * The per-substep updates of the simulated fields, run after the forces and before the advection.
 * Each voxel, in this order and reading every control field first:
 *
 *   density emission from the flame -> temperature emission from the flame -> flame burn ->
 *   density dissipation -> Clamp Below -> cooling -> colour dissipation
 *
 * then the colour blur and sharpening, which read neighbours, then the temperature diffusion, an
 * implicit solve. The speed field is written after the projection. Rates are per second: a
 * dissipation of 0.1 keeps 0.9 of the density after one second, whatever the substeps.
 */

inline constexpr const char* kPyroColorField = "Cd";
inline constexpr const char* kPyroAlphaField = "alpha";
inline constexpr const char* kPyroSpeedField = "speed";

struct PyroControlSettings {
    bool use = false;
    // A scalar field; a missing one leaves the effect at full strength.
    std::string field = "density";
    PyroRemapSettings remap;
};

enum class PyroDensityEmission {
    // density = max(density, emission)
    eMax,
    // density += emission * dt
    eAdd,
};

enum class PyroTemperatureEmission {
    // Where the emission exceeds the temperature, the temperature moves toward it at the strength's rate.
    ePull,
    // temperature += emission * dt
    eAdd,
};

struct PyroDensitySettings {
    bool dissipate = false;
    double dissipation = 0.1;
    bool clampBelow = false;
    double clampThreshold = 0.001;
    // Scales the dissipation.
    PyroControlSettings control;
    bool emitFromFlame = false;
    PyroDensityEmission operation = PyroDensityEmission::eMax;
    double emissionScale = 1.;
    PyroRemapSettings flame;
};

struct PyroTemperatureSettings {
    // World units squared per second.
    double diffusion = 0.;
    double coolingRate = 0.;
    bool emitFromFlame = false;
    PyroTemperatureEmission operation = PyroTemperatureEmission::ePull;
    double strength = 1.;
    double emissionScale = 1.;
    PyroRemapSettings flame;
    double tolerance = 1e-5;
    int maxIterations = 50;
};

struct PyroColorSettings {
    // Adds Cd and alpha and advects them with the other fields.
    bool create = false;
    SparseTileVec3f defaultColor = { 1.f, 1.f, 1.f };
    float defaultAlpha = 0.f;
    // Moves alpha, and Cd unless onlyDissipateAlpha, toward its default.
    double dissipation = 0.;
    bool onlyDissipateAlpha = true;
    // Scales the dissipation.
    PyroControlSettings control;
    bool blur = false;
    // The standard deviation, in world units, a second of blurring spreads Cd by.
    double blurRadius = 0.1;
    // The rate, per second, at which Cd's deviation from its blur over sharpenRadius is amplified.
    double sharpening = 0.;
    double sharpenRadius = 0.1;
    // Voxels whose colour deviates from the blur by no more than this are not sharpened.
    double sharpenThreshold = 0.;
};

struct PyroFieldSettings {
    PyroDensitySettings density;
    PyroTemperatureSettings temperature;
    PyroColorSettings color;
    bool calculateSpeed = false;
};

/** @brief Throws std::invalid_argument for a negative or non-finite rate, radius or threshold. */
void pyroValidateFieldSettings(const PyroFieldSettings& settings);

/** @brief Whether @p field lacks a field that @p settings or @p combustion adds. */
bool pyroFieldsMissing(const SparseTileField& field,
                       const PyroFieldSettings& settings,
                       const PyroCombustionSettings& combustion);

/**
 * @brief Adds the flame, Cd, alpha, speed and divergence fields the settings call for, each at
 * its default, and returns whether it added any.
 **/
bool pyroAddFields(SparseTileField& field,
                   const PyroFieldSettings& settings,
                   const PyroCombustionSettings& combustion);

/** @brief The fields the settings add that are advected: Cd and alpha with colour on. */
std::vector<std::string> pyroFieldAdvectNames(const PyroFieldSettings& settings);

/** @brief The voxel-wise updates, in the order above, over @p dt. */
void pyroApplyFieldsPointwise(SparseTileField& field,
                              double dt,
                              const PyroFieldSettings& settings,
                              const PyroCombustionSettings& combustion);

/** @brief The Cd blur and sharpening over @p dt; inactive neighbours mirror the voxel. */
void pyroFilterColor(SparseTileField& field,
                     double dt,
                     const PyroColorSettings& settings);

/**
 * @brief Solves (1 - dt k laplacian) T' = T on the voxels whose +x, +y and +z neighbours are
 * active, with no flux through the edge of the active tiles; other voxels keep their values.
 * @p multigrid holds the hierarchy from one call to the next.
 **/
PyroSolveStats pyroDiffuseTemperature(SparseTileField& field,
                                      double dt,
                                      const PyroTemperatureSettings& settings,
                                      PyroMultigrid& multigrid);

/** @brief speed = |vel| at each voxel centre, the staggered velocity interpolated there. */
void pyroCalculateSpeed(SparseTileField& field);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records pyroApplyFieldsPointwise() and pyroFilterColor() on @p device, the upload of
 * @p field, in float. @p field supplies names, backgrounds and the lattice; its arrays are not read.
 **/
gpu::GpuStatus pyroApplyFieldsGpu(gpu::GpuRecordContext& ctx,
                                  const SparseTileField& field,
                                  SparseTileFieldGpu& device,
                                  double dt,
                                  const PyroFieldSettings& settings,
                                  const PyroCombustionSettings& combustion);

/** @brief Records pyroCalculateSpeed() on @p device. */
gpu::GpuStatus pyroCalculateSpeedGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device);
#endif

/**
 * @brief Runs the field updates of a substep on the CPU or the GPU and keeps the temperature
 * diffusion's hierarchy between substeps.
 **/
class PyroFieldStepper {
public:
    PyroFieldStepper() = default;

    PyroFieldStepper(const PyroFieldStepper&) = delete;

    PyroFieldStepper& operator=(const PyroFieldStepper&) = delete;

    /** @brief Every update on the CPU; returns the diffusion's statistics, converged when it is off. */
    PyroSolveStats apply(SparseTileField& field,
                         double dt,
                         const PyroFieldSettings& settings,
                         const PyroCombustionSettings& combustion);

#ifdef NATRON_HAVE_GPU
    /**
     * @brief The temperature diffusion of the device copy, submitted on its own: call it outside a
     * record context, after the pointwise updates were submitted.
     **/
    gpu::GpuStatus diffuseGpu(gpu::GpuRuntime& runtime,
                              const SparseTileField& field,
                              SparseTileFieldGpu& device,
                              double dt,
                              const PyroTemperatureSettings& settings,
                              PyroSolveStats& stats);

    void releaseGpu();
#endif

private:
    PyroMultigrid _multigrid;
#ifdef NATRON_HAVE_GPU
    PyroPressureSolverGpu _solver;
    std::uint64_t _preparedTopology = 0;
    bool _prepared = false;
#endif
};

/** @brief Whether the temperature diffusion runs for @p settings over @p dt. */
bool pyroDiffusesTemperature(const PyroTemperatureSettings& settings,
                             double dt);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroFields_h
