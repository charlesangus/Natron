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

#ifndef Engine_Geo_Pyro_PyroAdvect_h
#define Engine_Geo_Pyro_PyroAdvect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

enum class PyroAdvectionScheme {
    // One back-trace per voxel.
    eSemiLagrangian,
    // A forward trace of the semi-Lagrangian result estimates its error, half of which is added back.
    eModifiedMacCormack,
    // Back and forth error compensation: the source is corrected by the estimated error, then advected.
    eBFECC,
};

/** @brief What a corrected value outside the range semi-Lagrangian advection could produce becomes. */
enum class PyroAdvectClamp {
    eNone,
    // Limited to the range of the source values the back-traced point interpolates.
    eClamp,
    // The semi-Lagrangian value.
    eRevert,
};

/** @brief The integrator of one trace step, in increasing order of accuracy and cost. */
enum class PyroTraceMethod {
    // First order: a straight step with the current velocity.
    eTraceForwardEuler,
    // Second order: the mean of the velocities at both ends of an Euler step (Heun).
    eTraceAverageOfTwo,
    // Second order: the velocity at the half-step point.
    eTraceExplicitMidpoint,
    // Third order (Ralston's weights).
    eTraceRungeKutta3,
    // The classic fourth-order method.
    eTraceRungeKutta4,
};

/** @brief The settings of one advection: those of the fields, or those of velocity. */
struct PyroAdvectSchemeSettings {
    PyroAdvectionScheme scheme = PyroAdvectionScheme::eModifiedMacCormack;
    PyroAdvectClamp clampValues = PyroAdvectClamp::eRevert;
    // The width of the band below each clamping limit across which the corrected value blends
    // into the limited one, as a fraction of the source range at the voxel; 0 limits sharply.
    double blend = 0.;
    PyroTraceMethod traceMethod = PyroTraceMethod::eTraceExplicitMidpoint;
    // Whether a trace is split into steps of at most cflCondition voxels of the advected lattice,
    // the step count taken from the speed at the trace's start.
    bool useCfl = true;
    double cflCondition = 1.;
};

struct PyroAdvectSettings {
    PyroAdvectSchemeSettings fields;
    bool velocityUsesFieldSettings = true;
    // Used for velocity when velocityUsesFieldSettings is off.
    PyroAdvectSchemeSettings velocity;
    // The step limit and batch size apply to velocity whichever settings it uses.
    bool limitSteps = true;
    int maxSteps = 16;
    // At most this many fields, a vector field counting as one, share each trace. Each velocity
    // component lies on its own face lattice, so velocity is always advected one component at a time.
    bool limitBatchSize = false;
    int maxBatchSize = 4;
    // Fields advected besides density, temperature and flame.
    std::vector<std::string> extraFields;

    const PyroAdvectSchemeSettings& velocitySettings() const { return velocityUsesFieldSettings ? fields : velocity; }
};

/** @brief Throws std::invalid_argument for a non-finite or negative blend or CFL condition, a CFL
 * condition of 0 while useCfl is on, or a step limit or batch size below 1 while it is enabled. */
void pyroValidateAdvectSettings(const PyroAdvectSettings& settings);

/** @brief density, temperature, flame and the extra fields, without duplicates or "vel". */
std::vector<std::string> pyroAdvectFieldNames(const PyroAdvectSettings& settings);

/**
 * @brief Advects the scalar and vector fields of @p field named in @p names by its velocity over
 * @p dt. Names the field does not hold are skipped; a name held as both a scalar and a vector field
 * advects both. The velocity is left alone. Runs on the global thread pool, within the calling
 * task's thread budget. Throws std::invalid_argument for invalid settings or a non-finite dt.
 **/
void pyroAdvectFields(SparseTileField& field,
                      double dt,
                      const PyroAdvectSettings& settings,
                      const std::vector<std::string>& names);

/**
 * @brief A staggered velocity on a field's velocity lattice: one array per component, each holding
 * kSparseTileVoxels floats per slot of the field's velocity topology. Past the velocity tiles it
 * reads as the field's velocity background.
 **/
typedef std::array<const float*, 3> PyroVelocityArrays;

/**
 * @brief As pyroAdvectFields(), with every trace following @p carrier instead of the field's
 * velocity.
 **/
void pyroAdvectFields(SparseTileField& field,
                      double dt,
                      const PyroAdvectSettings& settings,
                      const std::vector<std::string>& names,
                      const PyroVelocityArrays& carrier);

/**
 * @brief Advects each staggered velocity component of @p field by the velocity itself over @p dt,
 * with settings.velocitySettings(). Every trace samples the velocity from before the call.
 **/
void pyroAdvectVelocity(SparseTileField& field,
                        double dt,
                        const PyroAdvectSettings& settings);

/**
 * @brief As pyroAdvectVelocity(), with every trace following @p carrier instead of the velocity
 * itself. @p carrier must not alias the field's velocity arrays.
 **/
void pyroAdvectVelocity(SparseTileField& field,
                        double dt,
                        const PyroAdvectSettings& settings,
                        const PyroVelocityArrays& carrier);

#ifdef NATRON_HAVE_GPU

/**
 * @brief Records pyroAdvectFields() on @p device, the upload of @p field: the same algorithm in
 * float. @p field supplies the field names, backgrounds and lattice sizes and must hold the
 * topology and the fields of the upload; its arrays are not read. Takes scratch buffers from @p ctx
 * of about three times the floats of the largest batch. Results are visible to later dispatches
 * and copies.
 **/
gpu::GpuStatus pyroAdvectFieldsGpu(gpu::GpuRecordContext& ctx,
                                   const SparseTileField& field,
                                   SparseTileFieldGpu& device,
                                   double dt,
                                   const PyroAdvectSettings& settings,
                                   const std::vector<std::string>& names);

/**
 * @brief Records pyroAdvectFields() with a carrier on @p device, as pyroAdvectFieldsGpu().
 * @p carrier holds the three velocity components one after the other, each kSparseTileVoxels
 * floats per slot of the field's velocity topology.
 **/
gpu::GpuStatus pyroAdvectFieldsGpu(gpu::GpuRecordContext& ctx,
                                   const SparseTileField& field,
                                   SparseTileFieldGpu& device,
                                   double dt,
                                   const PyroAdvectSettings& settings,
                                   const std::vector<std::string>& names,
                                   const gpu::GpuBuffer& carrier);

/** @brief Records pyroAdvectVelocity() on @p device, as pyroAdvectFieldsGpu(). */
gpu::GpuStatus pyroAdvectVelocityGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     double dt,
                                     const PyroAdvectSettings& settings);

/**
 * @brief Records pyroAdvectVelocity() with a carrier on @p device, as pyroAdvectFieldsGpu() with a
 * carrier. @p carrier must not be one of the device field's velocity buffers.
 **/
gpu::GpuStatus pyroAdvectVelocityGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     double dt,
                                     const PyroAdvectSettings& settings,
                                     const gpu::GpuBuffer& carrier);

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroAdvect_h
