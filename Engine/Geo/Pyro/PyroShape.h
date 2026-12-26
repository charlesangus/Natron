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
#include <vector>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroNoise.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * The shaping forces: disturbance, turbulence and shredding, applied face by face to the staggered
 * velocity over a substep. Disturbance and turbulence are weighted per face by their threshold
 * field and, when used, their control field, both sampled trilinearly at the face; a field missing
 * from the simulation leaves that weight at 1. A threshold range [a, b] maps the field linearly from a to 0 and b to 1,
 * clamped, so a reversed range (a > b) weights low values; a == b is a step, 1 at or above a.
 *
 * The noise is a function of world position, time and settings (PyroNoise.h), and rotational
 * disturbance and shredding read the velocity as it was before the call, so the result does not
 * depend on tile layout, thread count or the order faces are updated in. Every noise's voxelSize is
 * ignored: the field's voxel size is used. Engine/Gpu/Kernels/pyro_shape.slang mirrors the per-face
 * evaluation operation for operation.
 *
 * Disturbance adds amount * weight * n, n the face's component of a vector noise: fractal noise of
 * base cell noise.scale (the Reference Scale) in continuous mode; in block-based mode, up to
 * noise.octaves layers of block noise, the first noise.blockSize wide, each next one lacunarity
 * times smaller and roughness times weaker, normalised by the sum of the layer amplitudes. Layers
 * whose blocks would be smaller than a voxel are left out. A rotational disturbance turns the
 * velocity instead of pushing it: with u the velocity sampled at the face, the face value becomes
 * the face's component of |u| * normalize(u + amount * weight * dt * n), so the speed at the sample
 * point is kept. Faces where |u| or that sum is at most 1e-6 are left alone. Each face samples u
 * at its own position, so the speed is kept at each face's sample point, not exactly over a voxel.
 *
 * Turbulence adds amount * weight * curl, the face's component of curl noise of base cell
 * noise.scale (the Swirl Size). With useAsRange off, the weight from the threshold field is 1 where
 * the field exceeds influenceRange[0] and 0 elsewhere.
 *
 * Shredding stretches or squashes the velocity across the temperature field T, along its gradient.
 * At each face, with g the central-difference gradient of T in field units per world unit (T sampled
 * at the face index position plus and minus one scalar voxel along each axis, the difference halved
 * and divided by the voxel size), n = g / |g| and u the velocity sampled at the face, the face
 * value v becomes
 *
 *     v + k * (u . n) * n_axis,  k = clamp(amount * f * c * min(|g|, clipGradient) * dt, -1, 1),
 *
 * n_axis the face's component of n. With s = clamp((T - temperatureThreshold) / (thresholdWidth / 2),
 * -1, 1) for T sampled at the face (the sign of the difference when thresholdWidth is 0), f is
 * -s * stretch where s < 0 and -s * squash elsewhere: a stretch below the threshold, a squash above
 * it, neutral at it. c is the control weight, 1 without a control field. The clamp keeps the
 * velocity along n from reversing or more than doubling in one substep. Faces where |g| is at most
 * 1e-6 are left alone, and so is the whole velocity when the temperature field is missing.
 *
 * modifyTemperature other than Off takes the gradient from a shifted copy of T instead, each voxel
 * centre x reading T at x - u(x) * tempInfluenceRate * dt, u the velocity before the pass; f still
 * reads T itself. Shift Temperature then writes the shifted copy to T, after the velocity and the
 * guide are written; Shift Gradient Only leaves T as it is.
 */

struct PyroDisturbanceSettings {
    // Acceleration, in world units per second squared.
    double amount = 0.;
    // mode, octaves (Max Octaves), roughness, lacunarity, pulseLength; scale is the Reference Scale
    // and blockSize the Base Block Size.
    PyroNoiseSettings noise;
    std::string thresholdField = "density";
    std::array<double, 2> thresholdRange = { 0.05, 0. };
    // Turn the velocity toward the noise, keeping its speed, rather than add to it.
    bool rotational = false;
    PyroControlSettings control;
};

struct PyroTurbulenceSettings {
    // Acceleration, in world units per second squared.
    double amount = 0.;
    // seed, octaves (Max Octaves), roughness (the Grain), pulseLength, attenuation; scale is the
    // Swirl Size. The mode is not read.
    PyroNoiseSettings noise = { .seed = 1 };
    std::string thresholdField = "density";
    std::array<double, 2> influenceRange = { 0.1, 1. };
    bool useAsRange = false;
    PyroControlSettings control;
};

enum class PyroShredTemperatureShift {
    eOff = 0,
    eShiftGradientOnly,
    eShiftTemperature,
};

struct PyroShreddingSettings {
    // Rate, per second per unit of the temperature gradient: the fraction of the velocity along the
    // gradient added (stretch) or removed (squash) per second, before the control weight.
    double amount = 0.;
    std::string temperatureField = "temperature";
    double temperatureThreshold = 0.2;
    // The temperature span over which the stretch turns into the squash; 0 is a step.
    double thresholdWidth = 0.1;
    double squash = 1.;
    double stretch = 1.;
    // The largest |gradient| the strength grows with, in field units per world unit.
    double clipGradient = 1.;
    PyroShredTemperatureShift modifyTemperature = PyroShredTemperatureShift::eOff;
    // The fraction of the velocity the temperature is shifted back along per second.
    double tempInfluenceRate = 0.1;
    PyroControlSettings control;
};

struct PyroShapeSettings {
    PyroDisturbanceSettings disturbance;
    PyroTurbulenceSettings turbulence;
    PyroShreddingSettings shredding;
};

/**
 * @brief Whether an active block-based force of @p settings has a Base Block Size below @p voxelSize, which is then
 * used instead.
 **/
bool pyroShapeBlockSizeClamped(const PyroShapeSettings& settings,
                               double voxelSize);

enum class PyroShapeForceKind {
    eDisturbance = 0,
    eTurbulence,
    eShredding,
};

/*
 * Each pass applies its force to the field's velocity over a substep of dt seconds, at time seconds
 * as pyroShapeNoiseTime() gives it, and leaves the velocity alone at a zero amount. The guide field,
 * (created as zeros when missing) receives the force's mask at the voxel centres: the threshold weight
 * times the control weight, or f * c (as above) for shredding, 0 where there is no gradient to shred
 * along. An inactive force writes 0.
 *
 * Throws std::invalid_argument when the guide field names the threshold or control field the pass
 * reads, since the pass would then overwrite its own input.
 */

void pyroApplyDisturbance(SparseTileField& field,
                          double dt,
                          double time,
                          const PyroDisturbanceSettings& settings,
                          const std::string& guideField = std::string());

void pyroApplyTurbulence(SparseTileField& field,
                         double dt,
                         double time,
                         const PyroTurbulenceSettings& settings,
                         const std::string& guideField = std::string());

void pyroApplyShredding(SparseTileField& field,
                        double dt,
                        double time,
                        const PyroShreddingSettings& settings,
                        const std::string& guideField = std::string());

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records the pass of @p force in @p settings, whose other forces are not read, on
 * @p device, @p field being the host field it was uploaded from. A guide field, when named, must
 * already be a scalar field of both. Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyShapePassGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     PyroShapeForceKind force,
                                     double dt,
                                     double time,
                                     const PyroShapeSettings& settings,
                                     const std::string& guideField = std::string());
#endif

/**
 * @brief The noise time of @p sub, in seconds: pyroFrameClockSeconds() of @p clock, the clock of
 * the substep's frame, at frame - 1 + fraction, so a frame's substeps and a resumed solve see the
 * same noise.
 **/
double pyroShapeNoiseTime(const PyroSubstep& sub,
                          const PyroFrameClock& clock);

/**
 * @brief Threshold and control fields are only read, so the step does not add them: a missing one
 * leaves its weight at 1, and a missing shredding temperature field makes the step leave the
 * velocity alone, which note() reports. Shredding with Shift Temperature writes the temperature
 * field, so it adds it.
 **/
class PyroShapeStep : public PyroMicrosolverStep {
public:
    std::vector<PyroResidentField> residentFields() const override;

    bool writesVelocity() const override;

    /**
     * @brief False for shredding and rotational disturbance, which only stretch, squash or turn the
     * motion already there.
     **/
    bool startsMotion() const override;

    bool gpuRuns(std::string* why) const override;

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& sub) const override;

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const override;
#endif

    std::vector<std::string> guideFields() const override;

    PyroShapeForceKind force() const { return _force; }

    /** @brief As given, but with the amounts of the forces other than force() at 0. */
    const PyroShapeSettings& settings() const { return _settings; }

    /**
     * @brief What the step does differently on @p field than its settings say: a threshold or
     * control field it lacks, or a Base Block Size below the voxel size. Empty when nothing is.
     **/
    std::string note(const SparseTileField& field) const override;

protected:
    /** @brief Throws std::invalid_argument as the passes do for @p guideField. */
    PyroShapeStep(PyroShapeForceKind force,
                  const PyroShapeSettings& settings,
                  const PyroFrameClock& clock,
                  std::string guideField);

private:
    PyroShapeForceKind _force;
    PyroShapeSettings _settings;
    // Of the frame the step is made for.
    PyroFrameClock _clock;
    std::string _guideField;
};

class PyroDisturbanceStep : public PyroShapeStep {
public:
    PyroDisturbanceStep(const PyroDisturbanceSettings& settings,
                        const PyroFrameClock& clock,
                        std::string guideField = std::string());
};

class PyroTurbulenceStep : public PyroShapeStep {
public:
    PyroTurbulenceStep(const PyroTurbulenceSettings& settings,
                       const PyroFrameClock& clock,
                       std::string guideField = std::string());
};

class PyroShreddingStep : public PyroShapeStep {
public:
    PyroShreddingStep(const PyroShreddingSettings& settings,
                      const PyroFrameClock& clock,
                      std::string guideField = std::string());
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroShape_h
