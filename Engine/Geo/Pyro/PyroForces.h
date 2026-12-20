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

#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Pyro/PyroSource.h"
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
};

struct PyroWindSettings {
    double windSpeed = 0.;
    std::array<double, 3> windDirection = { 1., 0., 0. };
};

/** @brief Buoyancy, gravity and wind together, as pyroApplyForces() applies them in one pass. */
struct PyroForceSettings
    : PyroBuoyancySettings,
      PyroWindSettings {
};

/** @brief Wind Direction times Wind Speed. */
SparseTileVec3f pyroWindVelocity(const PyroWindSettings& settings);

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

/**
 * @brief The buoyancy and density-weighted gravity of pyroApplyForces() alone. The velocity
 * background is left as it is.
 **/
void pyroApplyBuoyancy(SparseTileField& field,
                       double dt,
                       const PyroBuoyancySettings& settings);

/** @brief The wind of pyroApplyForces() alone, which also makes the wind the velocity's background. */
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
    // vector field, or else the scalar fields <name>.x, <name>.y and <name>.z. Empty takes every
    // vector field.
    std::vector<std::string> volumes;
};

/**
 * @brief Adds scale * a * dt to every face of @p field's velocity, a being the sum of the force
 * volumes of @p volumes at the face, times the density read from densityField at the face in the
 * Scaled mode. The volumes are sampled at world positions, so @p volumes may hold other tiles than
 * @p field. Names missing from @p volumes are left out, and the Scaled mode without the density
 * field does nothing.
 **/
void pyroApplyFieldForce(SparseTileField& field,
                         double dt,
                         const PyroFieldForceSettings& settings,
                         const SparseTileField& volumes);

/** @brief pyroApplyBuoyancy() as a microsolver step. */
class PyroBuoyancyStep : public PyroMicrosolverStep {
public:
    explicit PyroBuoyancyStep(PyroBuoyancySettings settings);

    const PyroBuoyancySettings& settings() const { return _settings; }

    /**
     * @brief What the step leaves undone on @p field as it is before the stepper adds the resident
     * fields: empty, or a sentence naming each missing field.
     **/
    std::string note(const SparseTileField& field) const;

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

/**
 * @brief pyroApplyWind() as a microsolver step. On the GPU the step cannot change the host
 * field, so whoever runs it sets velocityBackground() on the host field before recording it.
 **/
class PyroWindStep : public PyroMicrosolverStep {
public:
    explicit PyroWindStep(PyroWindSettings settings);

    const PyroWindSettings& settings() const { return _settings; }

    /** @brief The wind velocity, which is the velocity background once the step has run. */
    SparseTileVec3f velocityBackground() const;

    bool writesVelocity() const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    /** @brief Fails unless @p field's velocity background is velocityBackground(). */
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

private:
    PyroWindSettings _settings;
};

/** @brief pyroApplyFieldForce() as a microsolver step, on a side input's tiles. */
class PyroFieldForceStep : public PyroMicrosolverStep {
public:
    /** @brief @p volumes null makes the step do nothing. */
    PyroFieldForceStep(PyroFieldForceSettings settings,
                       PyroSideInputTilesConstPtr volumes);

    const PyroFieldForceSettings& settings() const { return _settings; }

    /** @brief What the step leaves undone on @p field: empty, or a sentence per cause. */
    std::string note(const SparseTileField& field) const;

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
    PyroFieldForceSettings _settings;
    PyroSideInputTilesConstPtr _volumes;
};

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
