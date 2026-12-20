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
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroFields.h"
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
 * Shredding stretches or squashes the velocity across the threshold field T (temperature by
 * default), along its gradient. At each face, with g the central-difference gradient of T (T sampled
 * at the face index position plus and minus one scalar voxel along each axis), n = g / |g| and u the
 * velocity sampled at the face, the face value v becomes
 *
 *     v + k * (u . n) * n_axis,  k = clamp(amount * f * (1 + m) * c * dt, -1, 1),
 *
 * n_axis the face's component of n. f = 1 - 2 * clamp((T - a) / (b - a), 0, 1) for the threshold
 * range [a, b] and T sampled at the face: 1 (stretch) at or below a, -1 (squash) at or above b,
 * linear through 0 between them; a == b is a step, -1 at or above a. m is a scalar noise in [-1, 1]
 * (the first component of the block layers in block-based mode, fractal noise of base cell
 * noise.scale otherwise), so 1 + m modulates the strength between 0 and twice the amount without
 * turning a stretch into a squash. c is the control weight, 1 without a control field. The clamp
 * keeps the velocity along n from reversing or more than doubling in one substep. The strength does
 * not grow with |g|: a sharper field gives finer shredding because the stretch and squash zones
 * narrow. Faces where |g| is at most 1e-6 field units per voxel are left alone, and so is the whole
 * velocity when the threshold field is missing: with no gradient there is nothing to shred along,
 * unlike the other forces, which a missing threshold field leaves ungated.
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
    // Rate, per second: the fraction of the velocity along the threshold gradient added (stretch)
    // or removed (squash) per second, before the noise and the control weight.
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

enum class PyroShapeForceKind {
    eDisturbance = 0,
    eTurbulence,
    eShredding,
};

/**
 * @brief Each shaping force's strength at world positions of a field, at @p time seconds, from the
 * same per-point terms pyroApplyShape() evaluates at a face: disturbance |amount * weight| * |n|
 * and turbulence |amount * weight| * |curl|, in world units per second squared, and shredding
 * |amount * f * (1 + m) * c|, per second, 0 where the threshold field has no gradient to act along.
 * A threshold or control field the field lacks leaves its weight at 1, except that shredding is 0
 * everywhere without its threshold field, as pyroApplyShape() does not shred then.
 **/
class PyroShapeProbe {
public:
    PyroShapeProbe(const SparseTileField& field,
                   double time,
                   const PyroShapeSettings& settings);
    ~PyroShapeProbe();

    PyroShapeProbe(const PyroShapeProbe&) = delete;
    PyroShapeProbe& operator=(const PyroShapeProbe&) = delete;

    float strength(PyroShapeForceKind force,
                   const SparseTileVec3d& world) const;

private:
    struct Terms;

    const SparseTileField& _field;
    std::unique_ptr<const Terms> _terms;
};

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

/*
 * Each shaping force as a pass of its own: pyroApplyShape() with only that force's settings, the
 * others at a zero amount, gives the same velocity bit for bit. A pass given a guide field name also
 * writes the force's mask to that scalar field at every voxel centre of the active tiles, adding the
 * field at 0 when it is missing: the threshold weight times the control weight for disturbance and
 * turbulence, and f * c for shredding (f and c as above), 0 where the threshold field has no gradient
 * to shred along. A force at a zero amount, or shredding without its threshold field, writes 0.
 * Disturbance and turbulence weigh a face by the same function evaluated at the face, so on a face
 * whose index position is a voxel centre along the axes the fields vary on, the acceleration is the
 * guide times the unmasked one. Engine/Gpu/Kernels/pyro_shape.slang has an entry per pass and one
 * for the guide.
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
 * @brief The noise time of @p sub, in seconds: (frame - 1 + fraction) * @p secondsPerFrame, so a
 * frame's substeps and a resumed solve see the same noise.
 **/
double pyroShapeNoiseTime(const PyroSubstep& sub,
                          double secondsPerFrame);

/**
 * @brief One shaping force as a microsolver step, run at the substep's dt and noise time. The
 * guide field, when named, is resident and listed by guideFields(). Threshold and control fields
 * are only read, so the step does not add them: a missing one leaves its weight at 1, and a missing
 * shredding threshold field makes the step leave the velocity alone, which note() reports.
 **/
class PyroShapeStep : public PyroMicrosolverStep {
public:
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

    std::vector<std::string> guideFields() const override;

    PyroShapeForceKind force() const { return _force; }

    /** @brief Settings with only force()'s amount non-zero. */
    const PyroShapeSettings& settings() const { return _settings; }

    /**
     * @brief What the step does differently on @p field than its settings say: a threshold or
     * control field it lacks, or a Base Block Size below the voxel size. Empty when nothing is.
     **/
    std::string note(const SparseTileField& field) const;

protected:
    /** @brief Throws std::invalid_argument as the passes do for @p guideField. */
    PyroShapeStep(PyroShapeForceKind force,
                  const PyroShapeSettings& settings,
                  double secondsPerFrame,
                  std::string guideField);

private:
    PyroShapeForceKind _force;
    PyroShapeSettings _settings;
    double _secondsPerFrame;
    std::string _guideField;
};

class PyroDisturbanceStep : public PyroShapeStep {
public:
    PyroDisturbanceStep(const PyroDisturbanceSettings& settings,
                        double secondsPerFrame,
                        std::string guideField = std::string());
};

class PyroTurbulenceStep : public PyroShapeStep {
public:
    PyroTurbulenceStep(const PyroTurbulenceSettings& settings,
                       double secondsPerFrame,
                       std::string guideField = std::string());
};

class PyroShreddingStep : public PyroShapeStep {
public:
    PyroShreddingStep(const PyroShreddingSettings& settings,
                      double secondsPerFrame,
                      std::string guideField = std::string());
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroShape_h
