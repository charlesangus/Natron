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

#ifndef Engine_Geo_Pyro_PyroSharpen_h
#define Engine_Geo_Pyro_PyroSharpen_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileFilter.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * Unsharp sharpening of the solve's fields over each substep: every voxel of a listed field gains
 * amount * dt * weight * (v - blur(v)) where the deviation v - blur(v) is larger than its threshold,
 * the weight being the remapped control field. The blur is SparseTileFilter's gaussian with a
 * standard deviation of Radius world units, which is the spread an explicit diffusion of variance
 * Radius^2 gives. Scalar fields compare the deviation with Threshold, vector fields compare its
 * length with Color Threshold, and "vel" sharpens each face component on the staggered velocity
 * lattice against Threshold. Fields are sharpened in list order, so a control field listed earlier
 * is read after its own sharpening.
 */

/** @brief The name that stands for the staggered velocity in a field list. */
inline constexpr const char* kPyroSharpenVelocityField = "vel";

struct PyroSharpenSettings {
    std::vector<std::string> fields = { "density", kPyroSharpenVelocityField };
    // Per second.
    double amount = 1.;
    // The blur's standard deviation, in world units.
    double radius = 0.1;
    double threshold = 0.;
    double colorThreshold = 0.;
    PyroControlSettings control;
};

/** @brief Throws std::invalid_argument for a negative or non-finite amount, radius or threshold, or a bad remap. */
void pyroValidateSharpen(const PyroSharpenSettings& settings);

/** @brief The blur pyroApplySharpen() runs on the scalar lattice (@p velocity false) or the velocity lattice of @p field. */
SparseTileBlurSettings pyroSharpenBlur(const SparseTileField& field,
                                       bool velocity,
                                       double radius);

/** @brief What the pass cannot do on @p field, empty when it runs as set. */
std::string pyroSharpenNote(const SparseTileField& field,
                            const PyroSharpenSettings& settings);

/**
 * @brief Sharpens the listed fields of @p field over @p dt seconds; a missing one is left out. An
 * amount * dt that is 0 in float, or a radius of 0, leaves the field bit for bit as it was.
 **/
void pyroApplySharpen(SparseTileField& field,
                      double dt,
                      const PyroSharpenSettings& settings);

#ifdef NATRON_HAVE_GPU
/** @brief Records pyroApplySharpen() on @p device, the upload of @p field. Ends with a compute barrier. */
gpu::GpuStatus pyroApplySharpenGpu(gpu::GpuRecordContext& ctx,
                                   const SparseTileField& field,
                                   SparseTileFieldGpu& device,
                                   double dt,
                                   const PyroSharpenSettings& settings);
#endif

/**
 * @brief Adds no field: sharpening a field the solve does not hold would sharpen a constant, so a
 * missing one is skipped and note() reports it.
 **/
class PyroSharpenStep : public PyroMicrosolverStep {
public:
    /** @brief Throws std::invalid_argument as pyroValidateSharpen(). */
    explicit PyroSharpenStep(PyroSharpenSettings settings);

    /** @brief True when "vel" is listed. */
    bool writesVelocity() const override;

    /** @brief False: v - blur(v) is 0 in still air. */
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

    std::string note(const SparseTileField& field) const override;

    const PyroSharpenSettings& settings() const { return _settings; }

private:
    PyroSharpenSettings _settings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroSharpen_h
