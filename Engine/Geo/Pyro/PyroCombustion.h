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

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/*
 * The flame field holds the remaining lifetime of the reactants: sourcing replenishes it and each
 * substep burns dt / lifespan of it, down to 0. On the way it emits density and temperature (see
 * PyroFields.h) and, with expansion, a goal divergence the pressure projection makes the velocity
 * follow, pushing the gas outward where the flame burns.
 */

inline constexpr const char* kPyroFlameField = "flame";
inline constexpr const char* kPyroDivergenceField = "divergence";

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

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroCombustion_h
