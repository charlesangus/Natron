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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PyroCombustion.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

NATRON_NAMESPACE_ENTER

void
pyroValidateCombustionSettings(const PyroCombustionSettings& settings)
{
    if (settings.createFlame && !(std::isfinite(settings.flameLifespan) && (settings.flameLifespan > 0.))) {
        throw std::invalid_argument("pyro combustion: the flame lifespan must be positive");
    }
    if (!std::isfinite(settings.expansionRate)) {
        throw std::invalid_argument("pyro combustion: the expansion rate must be finite");
    }
    pyroValidateRemap(settings.expansionFlame, "expansion flame");
}

double
pyroFlameBurn(double dt,
              const PyroCombustionSettings& settings)
{
    if (!settings.createFlame) {
        return 0.;
    }

    return dt / settings.flameLifespan;
}

int
pyroApplyExpansion(SparseTileField& field,
                   const PyroCombustionSettings& settings)
{
    if (!settings.addExpansion) {
        return -1;
    }
    int divergence = field.scalarFieldIndex(kPyroDivergenceField);
    if (divergence < 0) {
        divergence = field.addScalarField(kPyroDivergenceField, 0.f);
    }
    const int flame = field.scalarFieldIndex(kPyroFlameField);
    float* out = field.scalarData(divergence);
    const float* in = (flame >= 0) ? field.scalarData(flame) : nullptr;
    const PyroRemap remap(settings.expansionFlame);
    const float rate = static_cast<float>(settings.expansionRate);
    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kSparseTileVoxels;
        for (std::size_t i = begin; i < begin + kSparseTileVoxels; ++i) {
            out[i] = in ? rate * remap(in[i]) : 0.f;
        }
    });

    return divergence;
}

NATRON_NAMESPACE_EXIT
