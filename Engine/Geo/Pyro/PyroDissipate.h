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

#ifndef Engine_Geo_Pyro_PyroDissipate_h
#define Engine_Geo_Pyro_PyroDissipate_h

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
 * The dissipation pass: each listed field moves toward its target, keeping
 * (1 - clamp(rate * weight, 0, 1))^dt of the distance over dt, so a rate of 0.1 keeps 0.9 after one
 * second whatever the substeps: exp(-lambda t) with lambda = -ln(1 - rate). The weight is the
 * remapped control field, 1 without one. The fields are dissipated in list order, each voxel
 * reading its control just before it changes. Cooling is the dissipation of temperature toward 0;
 * the colour dissipation is Cd and alpha toward their defaults.
 */

struct PyroDissipateField {
    std::string name;
    PyroResidentField::Type type = PyroResidentField::Type::eScalar;
    // Per second, in [0, 1] once weighted; above 1 empties the field at once.
    double rate = 0.;
    // A scalar field uses the first component. It is also the background of a field the pass adds.
    SparseTileVec3f target = { 0.f, 0.f, 0.f };
    // A scalar field scaling the rate, none when empty; a missing one leaves the rate at full strength.
    std::string control;
    PyroRemapSettings controlRemap;
};

struct PyroDissipateSettings {
    std::vector<PyroDissipateField> fields;
    // After its dissipation, each listed scalar field is zeroed where it is below the threshold.
    bool clampBelow = false;
    double clampThreshold = 0.001;
};

/**
 * @brief Throws std::invalid_argument for an empty or velocity name, a negative or non-finite rate,
 * a non-finite target, threshold or remap.
 **/
void pyroValidateDissipate(const PyroDissipateSettings& settings);

/** @brief The fields the pass writes, each at its target. */
std::vector<PyroResidentField> pyroDissipateWrites(const PyroDissipateSettings& settings);

/** @brief What the pass cannot do or adds on @p field, empty when it runs as set. */
std::string pyroDissipateNote(const SparseTileField& field,
                              const PyroDissipateSettings& settings);

/**
 * @brief Runs the pass over @p dt after adding the fields it writes; returns pyroDissipateNote() of
 * @p field as it was. Throws std::invalid_argument when a listed field exists as the other kind.
 **/
std::string pyroApplyDissipate(SparseTileField& field,
                               double dt,
                               const PyroDissipateSettings& settings);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records pyroApplyDissipate() on @p device, the upload of @p field, which must already hold
 * the fields the pass writes; a missing one is left alone.
 **/
gpu::GpuStatus pyroApplyDissipateGpu(gpu::GpuRecordContext& ctx,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     double dt,
                                     const PyroDissipateSettings& settings);
#endif

class PyroDissipateStep : public PyroMicrosolverStep {
public:
    /** @brief Throws std::invalid_argument as pyroValidateDissipate(). */
    explicit PyroDissipateStep(PyroDissipateSettings settings);

    const PyroDissipateSettings& settings() const { return _settings; }

    /** @brief pyroDissipateNote() of @p field. */
    std::string note(const SparseTileField& field) const;

    std::vector<PyroResidentField> residentFields() const override;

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
    PyroDissipateSettings _settings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroDissipate_h
