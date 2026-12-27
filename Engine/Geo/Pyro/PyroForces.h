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

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/** @brief Samples the Density Ramp is tabulated at, evenly over [0, 1]. */
inline constexpr int kPyroDensityRampSamples = 256;

struct PyroBuoyancySettings {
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
    PyroStencilSettings stencil;
};

struct PyroWindSettings {
    double windSpeed = 0.;
    std::array<double, 3> windDirection = { 1., 0., 0. };
    // Per second: the rate at which the velocity across the wind dies away.
    double turnSpeed = 1.;
    // Per second: the rate at which the velocity along the wind closes on Wind Speed.
    double joinSpeed = 1.;
    PyroControlSettings control;
    PyroBoundSettings bound;
    PyroStencilSettings stencil;
};

/**
 * @brief Throws std::invalid_argument for a negative or non-finite Turn Speed or Join Speed, or an
 * invalid control or bound.
 **/
void pyroValidateWind(const PyroWindSettings& settings);

/** @brief Wind Direction times Wind Speed. */
SparseTileVec3f pyroWindVelocity(const PyroWindSettings& settings);

/**
 * @brief The velocity background the wind gives @p field: the wind times the control weight of
 * the control field's background value, the wind itself without a control field. The bound
 * leaves it alone. A stencil field whose background is closed keeps @p field's background.
 **/
SparseTileVec3f pyroWindBackground(const SparseTileField& field,
                                   const PyroWindSettings& settings);

/**
 * @brief Applies buoyancy and density-weighted gravity to @p field's velocity over a substep of
 * @p dt seconds, face by face. Buoyancy pushes along -gravity by buoyancyScale * g * T *
 * (reference - ambient) / ambient, T read from the temperature field at the face; density gravity
 * pushes along gravity by gravityScale * g * ramp(density remapped from densityRange), held at
 * terminalVelocity. The velocity background is left as it is.
 **/
void pyroApplyBuoyancy(SparseTileField& field,
                       double dt,
                       const PyroBuoyancySettings& settings);

/**
 * @brief Eases the velocity toward the wind over a substep of @p dt seconds and makes
 * pyroWindBackground() the velocity's background. With d the unit Wind Direction and W the Wind
 * Speed, each face along axis a becomes v e^-T + d_a ((v.d)(e^-J - e^-T) + W (1 - e^-J)), with
 * T = w turnSpeed dt and J = w joinSpeed dt, w being the control weight times the bound weight at
 * the face. v.d is read from the velocity before the step, sampled at the face. Throws
 * std::invalid_argument as pyroValidateWind() does.
 **/
void pyroApplyWind(SparseTileField& field,
                   double dt,
                   const PyroWindSettings& settings);

enum class PyroFieldForceMode {
    // In proportion to the density.
    eScaled,
    eAbsolute,
};

struct PyroFieldForceSettings {
    PyroFieldForceMode mode = PyroFieldForceMode::eAbsolute;
    double scale = 1.;
    std::string densityField = "density";
    // Fields of the side input holding accelerations in world units per second squared: each a
    // vector field, a scalar field whose gradient is the acceleration, or else the scalar fields
    // <name>.x, <name>.y and <name>.z. Empty takes every vector field.
    std::vector<std::string> volumes;
    // The volumes times scale become a target velocity the velocity eases toward.
    bool treatAsWind = false;
    // Per second, times the density clamped at 0 in the Scaled mode: the rate Treat As Wind eases at.
    double joinSpeed = 1.;
    PyroStencilSettings stencil;
};

/** @brief Throws std::invalid_argument for a negative or non-finite joinSpeed with treatAsWind. */
void pyroValidateFieldForce(const PyroFieldForceSettings& settings);

/**
 * @brief Adds scale * a * dt to every face of @p field's velocity, a being the sum of the force
 * volumes of @p volumes at the face, times the density read from densityField at the face in the
 * Scaled mode. With treatAsWind, scale * a is a target instead: v + (target - v)(1 - e^(-r dt)),
 * r being joinSpeed, times the density clamped at 0 in the Scaled mode. A scalar volume
 * contributes its gradient, by central differences in world units. The volumes are sampled at
 * world positions, so @p volumes may hold other tiles than @p field. Names missing from
 * @p volumes are left out, and the Scaled mode without the density field does nothing. Throws
 * std::invalid_argument for a negative or non-finite joinSpeed with treatAsWind.
 **/
void pyroApplyFieldForce(SparseTileField& field,
                         double dt,
                         const PyroFieldForceSettings& settings,
                         const SparseTileField& volumes);

/**
 * @brief Why @p volumes, the converted Force Volumes input or null when nothing is connected,
 * leaves the field force nothing to push with, and how to give it some: empty when every named
 * volume is found and at least one is used.
 **/
std::string pyroFieldForceVolumesNote(const PyroFieldForceSettings& settings,
                                      const PyroSideInputTiles* volumes);

class PyroBuoyancyStep : public PyroMicrosolverStep {
public:
    explicit PyroBuoyancyStep(PyroBuoyancySettings settings);

    const PyroBuoyancySettings& settings() const { return _settings; }

    /**
     * @brief What the step leaves undone on @p field as it is before the stepper adds the resident
     * fields: empty, or a sentence naming each missing field.
     **/
    std::string note(const SparseTileField& field) const override;

    /** @brief The temperature, at 0, when there is buoyancy. */
    std::vector<PyroResidentField> residentFields() const override;

    bool writesVelocity() const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

private:
    PyroBuoyancySettings _settings;
};

class PyroWindStep : public PyroMicrosolverStep {
public:
    explicit PyroWindStep(PyroWindSettings settings);

    const PyroWindSettings& settings() const { return _settings; }

    /** @brief pyroWindBackground() of @p field, which is its velocity background once the step has run. */
    SparseTileVec3f velocityBackground(const SparseTileField& field) const;

    /** @brief What the step leaves undone on @p field: empty, or a sentence naming a missing control field. */
    std::string note(const SparseTileField& field) const override;

    bool writesVelocity() const override;

    bool setsVelocityBackground() const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

    /** @brief Sets the wind as @p field's velocity background, which has no device copy. */
    void prepareGpu(SparseTileField& field,
                    const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    /** @brief Fails unless prepareGpu() ran on @p field. */
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

private:
    PyroWindSettings _settings;
};

class PyroFieldForceStep : public PyroMicrosolverStep {
public:
    /** @brief @p volumes null makes the step do nothing. */
    PyroFieldForceStep(PyroFieldForceSettings settings,
                       PyroSideInputTilesConstPtr volumes);

    const PyroFieldForceSettings& settings() const { return _settings; }

    /** @brief What the step leaves undone on @p field: empty, or a sentence per cause. */
    std::string note(const SparseTileField& field) const override;

    bool writesVelocity() const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus uploadSideInputs(gpu::GpuRuntime& runtime,
                                    const SparseTileField& field) const override;

    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

private:
    PyroFieldForceSettings _settings;
    PyroSideInputTilesConstPtr _volumes;
};

#ifdef NATRON_HAVE_GPU
/** @brief Records pyroApplyBuoyancy() on @p device. Ends with a compute barrier. */
gpu::GpuStatus pyroApplyBuoyancyGpu(gpu::GpuRecordContext& ctx,
                                    const SparseTileField& field,
                                    SparseTileFieldGpu& device,
                                    double dt,
                                    const PyroBuoyancySettings& settings);

/**
 * @brief Records pyroApplyWind() on @p device but for the background, which the caller sets on
 * the host field. Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyWindGpu(gpu::GpuRecordContext& ctx,
                                const SparseTileField& field,
                                SparseTileFieldGpu& device,
                                double dt,
                                const PyroWindSettings& settings);

/**
 * @brief Records pyroApplyFieldForce() on @p device, @p volumes being uploaded to @p runtime, the
 * runtime of @p ctx, on first use. Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyFieldForceGpu(gpu::GpuRuntime& runtime,
                                      gpu::GpuRecordContext& ctx,
                                      const SparseTileField& field,
                                      SparseTileFieldGpu& device,
                                      double dt,
                                      const PyroFieldForceSettings& settings,
                                      const PyroSideInputTiles& volumes);
#endif

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroForces_h
