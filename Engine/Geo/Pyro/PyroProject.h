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

#ifndef Engine_Geo_Pyro_PyroProject_h
#define Engine_Geo_Pyro_PyroProject_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <vector>

#include "Engine/Geo/Pyro/PyroAdvect.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Pyro/PyroPressureGpu.h"
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * One velocity step: self-advection, viscosity, pressure projection and hourglass filtering,
 * composed in the order the advection-reflection mode asks for.
 *
 * - Disabled: advect over dt, viscosity, project, filter.
 * - Single-Project: u + r, with u the step's velocity and r the field's kPyroReflectionField, is
 *   advected by u over dt; then viscosity, project, filter. r becomes amount (u_p - u_v), with u_v
 *   the velocity the projection received and u_p its result before the filter, so the energy one
 *   projection removes is put back at the next step while the velocity stays projected between
 *   steps. An amount of 0 is Disabled, and zeroes r.
 * - Double-Project: advect over dt / 2, viscosity, project, filter, giving u_p; then the reflected
 *   velocity u_p + amount (u_p - u_v) is advected by u_p over the second dt / 2, and a second
 *   projection and filter end the step.
 *
 * The domain of viscosity and filtering is the projection's: a staggered face takes part when the
 * projection solves for it (positive face weight, next to a fluid cell). Every other face keeps its
 * value and acts as a zero-gradient boundary.
 */

enum class PyroAdvectionReflection {
    eDisabled,
    eSingleProject,
    eDoubleProject,
};

/** @brief The staggered field Single-Project carries the reflection in from one step to the next. */
inline constexpr const char* kPyroReflectionField = "advectionReflection";

/** @brief Returns the index of @p field's kPyroReflectionField, adding it, all zero, when missing. */
int pyroAddReflectionField(SparseTileField& field);

/**
 * @brief Explicit fourth-order diffusion of each staggered velocity component,
 * u -= amount / 144 * s * L(L(u)) with L the 7-point Laplacian over the domain's faces: amount 1
 * removes the checkerboard mode exactly. The strength s is 1, or with scaleByDivergence
 * min(1, divergenceScale * q) per cell, q being |div u| per unit time, or with relativeDivergence
 * |div u| voxel size / |u|; a face takes the larger strength of its two cells.
 **/
struct PyroHourglassSettings {
    double amount = 0.;
    bool scaleByDivergence = false;
    bool relativeDivergence = false;
    double divergenceScale = 1.;
    /**
     * @brief A scalar field each filter pass overwrites with amount * s, every scalar voxel taking
     * the s of the velocity cell holding its centre, 0 outside the velocity tiles and the fluid; all
     * 0 when the amount skips the filter. -1, the default, writes none.
     **/
    int strengthField = -1;
};

/** @brief The guide field PyroSolver writes the hourglass filter's strength into. */
inline constexpr const char* kPyroFilterStrengthField = "filterStrength";

/**
 * @brief The hourglass filter's strength s of a velocity cell: @p divergence is the sum over the
 * axes of its high face's velocity minus its low face's, @p speed2 the squared length of the mean
 * of its opposite faces.
 **/
float pyroHourglassStrength(const PyroHourglassSettings& settings,
                            float divergence,
                            float speed2,
                            float invVelocityVoxelSize);

/** @brief Implicit diffusion (I - dt viscosity Laplacian) u' = u of each velocity component. */
struct PyroViscositySettings {
    /** @brief Kinematic viscosity, in world units squared per unit time; 0 skips the solve. */
    double viscosity = 0.;
    /** @brief Convergence when max |u - A u'| is at most this times the component's peak magnitude. */
    double tolerance = 1e-5;
    int maxIterations = 50;
};

struct PyroProjectSettings {
    PyroAdvectionReflection reflection = PyroAdvectionReflection::eDisabled;
    double reflectionAmount = 1.;
    PyroViscositySettings viscosity;
    PyroHourglassSettings hourglass;
    /** @brief The projection; its time step is replaced by each step's dt. */
    PyroPressureSettings pressure;
};

struct PyroProjectStats {
    int projections = 0;
    /** @brief The last projection's. */
    PyroPressureStats pressure;
    /** @brief Per axis, the last viscosity solve's; zero iterations when viscosity is off. */
    std::array<PyroSolveStats, 3> viscosity;
    /** @brief Every pressure and viscosity solve of the step converged. */
    bool converged = true;
};

/**
 * @brief Throws std::invalid_argument for a negative or non-finite reflection amount, viscosity
 * or divergence scale, an hourglass amount outside [0, 1], or a negative viscosity tolerance.
 **/
void pyroValidateProjectSettings(const PyroProjectSettings& settings);

/**
 * @brief Solves the viscosity's implicit diffusion over @p dt on each velocity component of
 * @p field, on the domain @p domain describes, and returns the solves' statistics. Throws
 * std::invalid_argument for invalid settings, a negative or non-finite dt, or a field index of
 * @p domain that names no field.
 **/
std::array<PyroSolveStats, 3> pyroApplyViscosity(SparseTileField& field,
                                                 double dt,
                                                 const PyroViscositySettings& settings,
                                                 const PyroPressureSettings& domain);

/**
 * @brief Filters the hourglass modes of @p field's velocity on the domain @p domain describes.
 * Throws std::invalid_argument for invalid settings or a strength field that names no scalar field.
 **/
void pyroFilterHourglass(SparseTileField& field,
                         const PyroHourglassSettings& settings,
                         const PyroPressureSettings& domain);

class PyroProjectStepper {
public:
    /**
     * @brief Runs one velocity step of @p dt on @p field, adding kPyroReflectionField for
     * Single-Project when missing. Throws std::invalid_argument for invalid advection or projection
     * settings or a negative or non-finite dt.
     **/
    PyroProjectStats step(SparseTileField& field,
                          double dt,
                          const PyroAdvectSettings& advect,
                          const PyroProjectSettings& settings);

    const PyroPressureSolver& pressureSolver() const { return _pressure; }

private:
    PyroPressureSolver _pressure;
};

#ifdef NATRON_HAVE_GPU

/**
 * @brief PyroProjectStepper on the device copy of a field: the same order of passes in float, with
 * the velocity staying on the device. The projection is PyroPressureSolverGpu::project(); each
 * viscosity component is solved in place by PyroPressureSolverGpu::solveDevice() on a hierarchy
 * built on the host and uploaded once, reused until the domain's faces change.
 **/
class PyroProjectStepperGpu {
public:
    PyroProjectStepperGpu() = default;

    PyroProjectStepperGpu(const PyroProjectStepperGpu&) = delete;

    PyroProjectStepperGpu& operator=(const PyroProjectStepperGpu&) = delete;

    /**
     * @brief As PyroProjectStepper::step() on @p device, the upload of @p field, which supplies the
     * topology, the solid fraction, the goal divergence and the solid velocity and must match the
     * upload; its velocity is not read. Invalid settings fail the returned status, as does
     * Single-Project when @p field or @p device lacks kPyroReflectionField.
     **/
    gpu::GpuStatus step(gpu::GpuRuntime& runtime,
                        const SparseTileField& field,
                        SparseTileFieldGpu& device,
                        double dt,
                        const PyroAdvectSettings& advect,
                        const PyroProjectSettings& settings,
                        PyroProjectStats& stats);

    /** @brief Returns every buffer to the pool. */
    void release();

private:
    gpu::GpuStatus updateDomain(gpu::GpuRuntime& runtime,
                                const SparseTileField& field,
                                std::vector<std::uint32_t>&& masks,
                                const PyroPressureSettings& domain);

    gpu::GpuStatus prepareViscosity(gpu::GpuRuntime& runtime,
                                    const SparseTileField& field,
                                    double coupling,
                                    const PyroPressureSettings& domain);

    PyroPressureSolverGpu _pressure;
    // One hierarchy per velocity axis; unprepared when the axis has no domain faces.
    std::array<PyroPressureSolverGpu, 3> _viscosity;
    bool _viscosityPrepared = false;
    // The domain the face masks and viscosity hierarchies were built for.
    std::vector<SparseTileCoord> _domainCoords;
    std::vector<std::uint32_t> _domainMasks;
    std::array<int, 3> _domainGrid = { 0, 0, 0 };
    gpu::GpuBufferHandle _masks;
};

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroProject_h
