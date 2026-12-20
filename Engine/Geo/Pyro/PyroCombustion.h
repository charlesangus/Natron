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

#ifndef Engine_Geo_Pyro_PyroCombustion_h
#define Engine_Geo_Pyro_PyroCombustion_h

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
 * The flame field holds the remaining lifetime of the reactants: sourcing replenishes it and each
 * substep burns dt / lifespan of it, down to 0. On the way it emits density and temperature (see
 * PyroFields.h) and, with expansion, a goal divergence the pressure projection makes the velocity
 * follow, pushing the gas outward where the flame burns.
 */

inline constexpr const char* kPyroFlameField = "flame";
inline constexpr const char* kPyroDivergenceField = "divergence";

enum class PyroDensityEmission {
    // density = max(density, emission)
    eMax,
    // density += emission * dt
    eAdd,
};

enum class PyroTemperatureEmission {
    // Where the emission exceeds the temperature, the temperature moves toward it at the strength's rate.
    ePull,
    // temperature += emission * dt
    eAdd,
};

struct PyroCombustionSettings {
    // Adds the flame field and burns it down each substep.
    bool createFlame = false;
    // Seconds to burn a flame value of 1.
    double flameLifespan = 0.5;
    bool addExpansion = false;
    // Goal divergence, per second, where the remapped flame is 1; negative draws the gas inward.
    double expansionRate = 1.;
    PyroRemapSettings expansionFlame;
};

/** @brief Throws std::invalid_argument for a non-positive lifespan or a non-finite rate or range. */
void pyroValidateCombustionSettings(const PyroCombustionSettings& settings);

/** @brief The flame burnt over @p dt: dt / lifespan, or 0 when the flame field is not created. */
double pyroFlameBurn(double dt,
                     const PyroCombustionSettings& settings);

/**
 * @brief Writes expansionRate times the remapped flame into the divergence field, adding it when
 * missing, and returns its index; -1 when expansion is off. Without a flame field the divergence
 * is 0.
 **/
int pyroApplyExpansion(SparseTileField& field,
                       const PyroCombustionSettings& settings);

/*
 * The combustion pass: per voxel, the expansion from the flame as it was, then the density and
 * temperature emission from the flame and the flame burn, the same float expressions as the flame
 * part of pyroApplyFieldsPointwise() and pyroApplyExpansion(). The fields it writes are added at 0
 * when missing; without a flame field the emission does nothing and the divergence is 0.
 */

struct PyroCombustionPassSettings {
    // Burns the flame when createFlame, and writes the divergence when addExpansion.
    PyroCombustionSettings flame;
    bool emitDensity = false;
    PyroDensityEmission densityOperation = PyroDensityEmission::eMax;
    double densityScale = 1.;
    PyroRemapSettings densityFlame;
    bool emitTemperature = false;
    PyroTemperatureEmission temperatureOperation = PyroTemperatureEmission::ePull;
    // The rate, per second, of the pull.
    double temperatureStrength = 1.;
    double temperatureScale = 1.;
    PyroRemapSettings temperatureFlame;
};

/** @brief Throws std::invalid_argument for a setting pyroValidateCombustionSettings() or a non-finite scale refuses. */
void pyroValidateCombustionPass(const PyroCombustionPassSettings& settings);

/** @brief The scalar fields the pass writes, each at background 0. */
std::vector<PyroResidentField> pyroCombustionWrites(const PyroCombustionPassSettings& settings);

/** @brief What the pass cannot do or adds on @p field, empty when it runs as set. */
std::string pyroCombustionNote(const SparseTileField& field,
                               const PyroCombustionPassSettings& settings);

/**
 * @brief Runs the pass over @p dt, the expansion even when @p dt is 0, after adding the fields it
 * writes; returns pyroCombustionNote() of @p field as it was.
 **/
std::string pyroApplyCombustion(SparseTileField& field,
                                double dt,
                                const PyroCombustionPassSettings& settings);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records pyroApplyCombustion() on @p device, the upload of @p field, which must already
 * hold the fields the pass writes; a missing one is left alone.
 **/
gpu::GpuStatus pyroApplyCombustionGpu(gpu::GpuRecordContext& ctx,
                                      const SparseTileField& field,
                                      SparseTileFieldGpu& device,
                                      double dt,
                                      const PyroCombustionPassSettings& settings);
#endif

class PyroCombustionStep : public PyroMicrosolverStep {
public:
    /** @brief Throws std::invalid_argument as pyroValidateCombustionPass(). */
    explicit PyroCombustionStep(PyroCombustionPassSettings settings);

    const PyroCombustionPassSettings& settings() const { return _settings; }

    /** @brief pyroCombustionNote() of @p field. */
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
    PyroCombustionPassSettings _settings;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroCombustion_h
