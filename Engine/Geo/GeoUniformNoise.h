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

#ifndef Engine_Geo_GeoUniformNoise_h
#define Engine_Geo_GeoUniformNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Perlin fBm whose values are spread evenly over [0, 1]: each raw value is passed through
 * the cumulative distribution of the same noise, measured once per roughness and octave count
 * over 65536 fixed positions. A share s of all positions then falls below s, whatever the
 * roughness, so thresholds on it select predictable fractions of points.
 *
 * Positions are turned by a fixed oblique rotation before sampling, so points on an axis-aligned
 * plane cross the noise lattice at every phase and keep the measured distribution.
 *
 * Roughness, clamped to [0, 1], is the amplitude ratio between octaves; 0 is a single octave.
 * Each field number is an independent noise of the same distribution. Safe to share between
 * threads once built.
 **/
class GeoUniformNoise {
public:
    static constexpr int kTableSize = 65536;

    explicit GeoUniformNoise(double roughness = 0.,
                             int octaves = 4);

    /** @brief The raw fBm at @p position, in [-1, 1]. */
    double raw(const std::array<double, 3>& position,
               int field = 0) const;

    /** @brief The evenly spread value at @p position, in [0, 1]; continuous in the position. */
    double sample(const std::array<double, 3>& position,
                  int field = 0) const;

    /** @brief The share of the measured raw values below @p rawValue, in [0, 1]. */
    double cumulative(double rawValue) const;

private:
    double _gain;
    int _octaves;
    std::shared_ptr<const std::vector<float>> _table;
};

/**
 * @brief Three independent numbers in [0, 1) from the bits of an attribute value's components
 * and @p seed. Equal values give equal numbers; -0 counts as 0.
 **/
std::array<double, 3> geoUniformRandom3(std::span<const double> value,
                                        std::uint64_t seed = 0);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoUniformNoise_h
