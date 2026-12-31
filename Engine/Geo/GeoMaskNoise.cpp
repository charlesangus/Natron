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

#include "GeoMaskNoise.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "Engine/Nodes/Generator/NoiseCore.h"

NATRON_NAMESPACE_ENTER

namespace {
double
clamp01(double v)
{
    if (!(v >= 0.)) {
        return 0.;
    }

    return v > 1. ? 1. : v;
}

std::uint32_t
hashCell(std::int64_t x,
         std::int64_t y,
         std::int64_t z,
         std::uint32_t salt)
{
    std::uint64_t h = 0x9E3779B97F4A7C15ull ^ salt;
    for (const std::int64_t c : { x, y, z }) {
        h ^= (std::uint64_t)c + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    }

    return (std::uint32_t)(h ^ (h >> 32));
}

double
unitFromHash(std::uint32_t& state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;

    return (double)(state >> 8) * (1. / 16777216.);
}

// The largest minus the second largest feature contribution at p. A feature point lies inside its
// own cell and its falloff reaches zero at distance 1, so only the 27 cells around p contribute and
// the value stays continuous across cell borders.
double
alligatorOctave(const std::array<double, 3>& p,
                std::uint32_t salt)
{
    const double fx = std::floor(p[0]);
    const double fy = std::floor(p[1]);
    const double fz = std::floor(p[2]);
    double first = 0.;
    double second = 0.;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                const double cx = fx + dx;
                const double cy = fy + dy;
                const double cz = fz + dz;
                std::uint32_t state = hashCell((std::int64_t)cx, (std::int64_t)cy, (std::int64_t)cz, salt) | 1u;
                const double px = cx + unitFromHash(state);
                const double py = cy + unitFromHash(state);
                const double pz = cz + unitFromHash(state);
                const double height = unitFromHash(state);
                const double ddx = p[0] - px;
                const double ddy = p[1] - py;
                const double ddz = p[2] - pz;
                const double d = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
                if (d >= 1.) {
                    continue;
                }
                const double t = 1. - d;
                const double contribution = height * t * t * (3. - 2. * t);
                if (contribution > first) {
                    second = first;
                    first = contribution;
                } else if (contribution > second) {
                    second = contribution;
                }
            }
        }
    }

    return first - second;
}
} // anonymous namespace

double
geoMaskPerlinNoise(const std::array<double, 3>& p,
                   double roughness)
{
    NoiseCore::NoiseParams params = NoiseCore::defaultNoiseParams();
    params.type = NoiseCore::kNoiseTypePerlin;
    params.fractal = NoiseCore::kNoiseFractalFBm;
    params.octaves = kGeoMaskNoiseOctaves;
    params.lacunarity = 2.f;
    params.gain = (float)roughness;
    const float v = NoiseCore::noise4(params, noise4d::coordFromFloats((float)p[0], (float)p[1], (float)p[2], 0.f));
    // NoiseCore divides the octave sum by its bound; the [-0.75, 0.75] range is the plain sum's.
    double bound = 0.;
    double amplitude = 1.;
    for (int octave = 0; octave < kGeoMaskNoiseOctaves; ++octave) {
        bound += amplitude;
        amplitude *= std::abs((double)params.gain);
    }

    return clamp01(((double)v * bound + 0.75) / 1.5);
}

double
geoMaskAlligatorNoise(const std::array<double, 3>& p,
                      double roughness)
{
    const double gain = std::isfinite(roughness) ? std::abs(roughness) : 0.5;
    double sum = 0.;
    double amplitude = 1.;
    double frequency = 1.;
    for (int octave = 0; octave < kGeoMaskNoiseOctaves; ++octave) {
        const std::array<double, 3> q = { p[0] * frequency, p[1] * frequency, p[2] * frequency };
        sum += amplitude * alligatorOctave(q, (std::uint32_t)octave * 0x632BE5ABu);
        amplitude *= gain;
        frequency *= 2.;
    }
    return clamp01(sum / 0.7);
}

double
geoMaskWorleyNoise(const std::array<double, 3>& p)
{
    NoiseCore::NoiseParams params = NoiseCore::defaultNoiseParams();
    params.type = NoiseCore::kNoiseTypeCellular;
    params.fractal = NoiseCore::kNoiseFractalNone;
    params.cellularMetric = NoiseCore::kNoiseMetricEuclidean;
    params.cellularOutput = NoiseCore::kNoiseCellularF1;
    const float v = NoiseCore::noise4(params, noise4d::coordFromFloats((float)p[0], (float)p[1], (float)p[2], 0.f));

    return clamp01(((double)v + 1.) * 0.5);
}

double
geoMaskNoise(GeoMaskNoiseTypeEnum type,
             const std::array<double, 3>& p,
             double roughness)
{
    switch (type) {
    case eGeoMaskNoiseAlligator:
        return geoMaskAlligatorNoise(p, roughness);
    case eGeoMaskNoiseWorley:
        return geoMaskWorleyNoise(p);
    case eGeoMaskNoisePerlin:
    default:
        return geoMaskPerlinNoise(p, roughness);
    }
}

NATRON_NAMESPACE_EXIT
