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
 * Each listed field moves toward its target, in one of two modes. Rate keeps
 * (1 - clamp(amount * weight, 0, 1))^dt of its distance to the target, the power making the result
 * independent of the substeps. Subtract moves it amount * weight * dt toward the target, from either
 * side, never past it. The weight is the remapped control field times the bound weight. Then, per
 * voxel and component, a value within the tolerance of the target snaps to it, a value above the
 * maximum is lowered to it, and Clamp Below runs last; these apply whatever the amount.
 * Missing fields are all added first, then the fields are dissipated in list order, so a control
 * listed earlier is read after its own dissipation and one listed later before it.
 */

struct PyroDissipateField {
    enum class Mode {
        eRate,
        eSubtract,
    };

    std::string name;
    PyroResidentField::Type type = PyroResidentField::Type::eScalar;
    Mode mode = Mode::eRate;
    // Rate: the share of the distance lost per second, in [0, 1] once weighted; above 1 empties the
    // field at once. Subtract: the distance covered per second.
    double amount = 0.;
    // A scalar field uses the first component. It is also the background of a field the pass adds.
    SparseTileVec3f target = { 0.f, 0.f, 0.f };
    // A scalar field scaling the amount, none when empty; a missing one leaves the amount at full strength.
    std::string control;
    PyroRemapSettings controlRemap;
    // Scales the amount by the voxel's position along an axis, on top of the control.
    PyroBoundSettings bound;
    bool useTolerance = false;
    double tolerance = 0.001;
    bool useMax = false;
    double max = 1.;
    // Whether clampBelow applies; off for a signed field, whose values below the threshold are real.
    bool clamp = true;
};

/** @brief How a row sets the speed of its dissipation; Lifespan and Half-Life resolve to the two modes. */
enum class PyroDissipateMode {
    eDissipationRate,
    eSubtractionRate,
    eLifespan,
    eHalfLife,
};

/**
 * @brief Sets the mode and amount of @p f from @p mode and its @p value. A Lifespan L subtracts 1/L
 * per second; a Half-Life H is the rate 1 - 2^(-1/H). Either at 0 empties the field at once
 * wherever its weight is above 0. A negative Lifespan or Half-Life gives a negative amount, which
 * pyroValidateDissipate() refuses.
 **/
void pyroResolveDissipateMode(PyroDissipateField& f,
                              PyroDissipateMode mode,
                              double value);

struct PyroDissipateSettings {
    std::vector<PyroDissipateField> fields;
    // After its dissipation, each listed scalar field whose clamp is on is zeroed where it is below the threshold.
    bool clampBelow = false;
    double clampThreshold = 0.001;
};

/**
 * @brief Throws std::invalid_argument for an empty or velocity name, a negative or non-finite amount
 * or tolerance, a non-finite target, maximum, threshold, remap or bound.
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

    std::string note(const SparseTileField& field) const override;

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
