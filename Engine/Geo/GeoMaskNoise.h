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

#ifndef Engine_Geo_GeoMaskNoise_h
#define Engine_Geo_GeoMaskNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>

NATRON_NAMESPACE_ENTER

enum GeoMaskNoiseTypeEnum {
    eGeoMaskNoisePerlin = 0,
    eGeoMaskNoiseAlligator,
    eGeoMaskNoiseWorley,
};

constexpr int kGeoMaskNoiseOctaves = 5;

/** @brief Fractal Perlin noise over 5 octaves, gain = roughness, mapped from [-0.75, 0.75] to [0, 1]. */
double geoMaskPerlinNoise(const std::array<double, 3>& p, double roughness);

/** @brief Cellular bumps: per cell a jittered feature point of random height with a smooth
 * distance falloff; each octave takes the largest contribution minus the second largest. Five
 * octaves with gain = roughness are summed without normalising, so a rougher noise is brighter,
 * and mapped from [0, 0.7] to [0, 1]. */
double geoMaskAlligatorNoise(const std::array<double, 3>& p, double roughness);

/** @brief Single-octave distance to the nearest feature point, in [0, 1]. */
double geoMaskWorleyNoise(const std::array<double, 3>& p);

/** @brief The noise of @p type at @p p, in [0, 1]. */
double geoMaskNoise(GeoMaskNoiseTypeEnum type, const std::array<double, 3>& p, double roughness);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoMaskNoise_h
