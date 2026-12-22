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

#ifndef Engine_Geo_Pyro_PyroVortex_h
#define Engine_Geo_Pyro_PyroVortex_h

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
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * Vortex confinement puts back the small swirls that advection and the pressure solve smear out.
 * At each velocity voxel centre the vorticity w is the curl of the centred velocity, by central
 * differences; N is the normalised gradient of |w|, pointing towards the vortex cores; and the
 * acceleration amount * h * weight * (N x w), h being the velocity voxel size, is averaged from the
 * two centres on either side of each face onto it. Where |w| is flat, N is undefined and the force
 * is 0.
 */

struct PyroVortexSettings {
    // Dimensionless: the acceleration is amount * h * (N x w).
    double amount = 0.;
    PyroControlSettings control;
};

/**
 * @brief Applies vortex confinement over @p dt seconds. A guide field, when named, is added if
 * missing and gets |w| of the velocity voxel holding each scalar voxel centre (unweighted), even at
 * amount 0. An amount that is 0 in float leaves the velocity bit for bit as it was. Throws
 * std::invalid_argument when @p guideField is the control field.
 **/
void pyroApplyVortexConfinement(SparseTileField& field,
                                double dt,
                                const PyroVortexSettings& settings,
                                const std::string& guideField = std::string());

#ifdef NATRON_HAVE_GPU
/**
 * @brief The GPU twin of pyroApplyVortexConfinement() on @p device, the upload of @p field. A guide
 * field, when named, must already be a scalar field of both. Ends with a compute barrier.
 **/
gpu::GpuStatus pyroApplyVortexConfinementGpu(gpu::GpuRecordContext& ctx,
                                             const SparseTileField& field,
                                             SparseTileFieldGpu& device,
                                             double dt,
                                             const PyroVortexSettings& settings,
                                             const std::string& guideField = std::string());
#endif

/**
 * @brief The control field is only read, so the step does not add it: a missing one leaves the
 * weight at 1, which note() reports.
 **/
class PyroVortexConfineStep : public PyroMicrosolverStep {
public:
    /** @brief Throws std::invalid_argument when @p guideField is the control field. */
    PyroVortexConfineStep(const PyroVortexSettings& settings,
                          std::string guideField = std::string());

    std::vector<PyroResidentField> residentFields() const override;

    bool writesVelocity() const override;

    /** @brief False: the push comes from the vorticity, which is 0 in still air. */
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

    std::string note(const SparseTileField& field) const override;

    const PyroVortexSettings& settings() const { return _settings; }

private:
    PyroVortexSettings _settings;
    std::string _guideField;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroVortex_h
