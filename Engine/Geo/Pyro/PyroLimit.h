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

#ifndef Engine_Geo_Pyro_PyroLimit_h
#define Engine_Geo_Pyro_PyroLimit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * The speed limit scales the staggered velocity so that no velocity voxel centre moves faster than
 * Max Speed. A centre's speed bound is S = |c| with c_a = (|u_a,lo| + |u_a,hi|) / 2 from its two
 * faces on each axis, never below the speed of the centred velocity, and it gets a factor f with
 * f * S at most the limit L. Each face is scaled by the smaller factor of the two centres it lies
 * between, so the centred velocity of every centre, faces of either sign mixed, is at most f * S
 * after the step. Faces outside the active tiles read the velocity background and are not scaled.
 *
 * Clamp: f = L / S above L, 1 below. Soft: 1 up to L / 2, then the speed eases towards L as
 * L / 2 + r * x / (r + x), r = L / 2 and x = S - L / 2, which is continuous with its slope there.
 * A control field weight w blends the factor as 1 - w * (1 - f). A limit at or above every S
 * leaves the velocity bit for bit as it was, and so does the soft limit when every S is at most L / 2.
 */

enum class PyroSpeedLimitMode {
    eClamp,
    eSoft,
};

struct PyroSpeedLimitSettings {
    // World units per second.
    double maxSpeed = 5.;
    PyroSpeedLimitMode mode = PyroSpeedLimitMode::eClamp;
    PyroControlSettings control;
};

/** @brief Throws std::invalid_argument for a negative or non-finite Max Speed, or a bad remap. */
void pyroValidateSpeedLimit(const PyroSpeedLimitSettings& settings);

/** @brief Limits the velocity of @p field as described above. */
void pyroApplySpeedLimit(SparseTileField& field,
                         const PyroSpeedLimitSettings& settings);

#ifdef NATRON_HAVE_GPU
/** @brief The GPU twin of pyroApplySpeedLimit() on @p device, the upload of @p field. Ends with a compute barrier. */
gpu::GpuStatus pyroApplySpeedLimitGpu(gpu::GpuRecordContext& ctx,
                                      const SparseTileField& field,
                                      SparseTileFieldGpu& device,
                                      const PyroSpeedLimitSettings& settings);
#endif

/**
 * @brief The control field is only read, so the step does not add it: a missing one leaves the
 * weight at 1, which note() reports.
 **/
class PyroSpeedLimitStep : public PyroMicrosolverStep {
public:
    /** @brief Throws std::invalid_argument as pyroValidateSpeedLimit(). */
    explicit PyroSpeedLimitStep(const PyroSpeedLimitSettings& settings);

    bool writesVelocity() const override;

    /** @brief False: it only ever slows the velocity down. */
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

    const PyroSpeedLimitSettings& settings() const { return _settings; }

private:
    PyroSpeedLimitSettings _settings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroLimit_h
