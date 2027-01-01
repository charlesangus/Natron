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

#include "GeoUniformNoise.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <utility>

#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::uint64_t kTableSeed = 0x6E6F697365ull;
constexpr double kTableExtent = 512.;
constexpr std::size_t kMaxCachedTables = 64;

struct Rotation {
    double m[3][3];

    Rotation()
    {
        // A unit axis, (9, 12, 20) / 25, and an angle that is no simple fraction of a turn.
        const double axis[3] = { 0.36, 0.48, 0.8 };
        const double angle = 1.1;
        const double c = std::cos(angle);
        const double s = std::sin(angle);
        const double t = 1. - c;
        const double x = axis[0], y = axis[1], z = axis[2];
        const double r[3][3] = {
            { t * x * x + c, t * x * y - s * z, t * x * z + s * y },
            { t * x * y + s * z, t * y * y + c, t * y * z - s * x },
            { t * x * z - s * y, t * y * z + s * x, t * z * z + c },
        };
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                m[i][j] = r[i][j];
            }
        }
    }
};

const Rotation&
rotation()
{
    static const Rotation r;

    return r;
}

double
unitFromBits(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

// The lattice hash lets only a seed's low bits pick the gradients, and each octave adds 1 to the
// seed, so a field number is mixed until every bit of it reaches the low bits; fields that differ
// only in high bits, or by one, would otherwise give the same or overlapping noise.
NoiseCore::uint
fieldSeed(int field)
{
    std::uint32_t h = (std::uint32_t)field;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;

    return (NoiseCore::uint)h;
}

NoiseCore::NoiseParams
noiseParams(double gain,
            int octaves,
            int field)
{
    NoiseCore::NoiseParams p = NoiseCore::defaultNoiseParams();
    p.type = NoiseCore::kNoiseTypePerlin;
    p.seed = fieldSeed(field);
    if (octaves > 1 && gain > 0.) {
        p.fractal = NoiseCore::kNoiseFractalFBm;
        p.octaves = octaves;
        p.gain = (float)gain;
        p.lacunarity = 2.0f;
    } else {
        p.fractal = NoiseCore::kNoiseFractalNone;
    }

    return p;
}

double
rawNoise(const NoiseCore::NoiseParams& params,
         const std::array<double, 3>& position)
{
    const Rotation& r = rotation();
    double q[3];
    for (int i = 0; i < 3; ++i) {
        q[i] = r.m[i][0] * position[0] + r.m[i][1] * position[1] + r.m[i][2] * position[2];
    }

    return NoiseCore::noise4(params, noise4d::coordFromFloats((float)(q[0] + 0.3183), (float)(q[1] + 0.2718), (float)(q[2] + 0.4142), 0.f));
}

std::shared_ptr<const std::vector<float>>
buildTable(double gain,
           int octaves)
{
    auto table = std::make_shared<std::vector<float>>(GeoUniformNoise::kTableSize);
    const NoiseCore::NoiseParams params = noiseParams(gain, octaves, 0);
    for (int i = 0; i < GeoUniformNoise::kTableSize; ++i) {
        const std::array<double, 3> p = { kTableExtent * unitFromBits(geoRandomBits(kTableSeed, i, 0)),
                                          kTableExtent * unitFromBits(geoRandomBits(kTableSeed, i, 1)),
                                          kTableExtent * unitFromBits(geoRandomBits(kTableSeed, i, 2)) };
        (*table)[std::size_t(i)] = (float)rawNoise(params, p);
    }
    std::sort(table->begin(), table->end());

    return table;
}

std::shared_ptr<const std::vector<float>>
cachedTable(double gain,
            int octaves)
{
    static std::mutex lock;
    static std::map<std::pair<float, int>, std::shared_ptr<const std::vector<float>>> tables;
    const std::pair<float, int> key((float)gain, octaves);
    {
        std::lock_guard<std::mutex> guard(lock);
        const auto found = tables.find(key);
        if (found != tables.end()) {
            return found->second;
        }
    }
    std::shared_ptr<const std::vector<float>> table = buildTable(gain, octaves);
    std::lock_guard<std::mutex> guard(lock);
    if (tables.size() >= kMaxCachedTables) {
        tables.clear();
    }
    tables.emplace(key, table);

    return table;
}
} // anonymous namespace

GeoUniformNoise::GeoUniformNoise(double roughness,
                                 int octaves)
    : _gain(std::isfinite(roughness) ? std::clamp(roughness, 0., 1.) : 0.)
    , _octaves(std::clamp(octaves, 1, NoiseCore::kNoiseMaxOctaves))
{
    if (_gain <= 0.) {
        _octaves = 1;
    }
    _table = cachedTable(_gain, _octaves);
}

double
GeoUniformNoise::raw(const std::array<double, 3>& position,
                     int field) const
{
    return rawNoise(noiseParams(_gain, _octaves, field), position);
}

double
GeoUniformNoise::cumulative(double rawValue) const
{
    const std::vector<float>& t = *_table;
    if (t.empty() || !(rawValue == rawValue)) {
        return 0.5;
    }
    const std::size_t n = t.size();
    const std::size_t k = std::size_t(std::upper_bound(t.begin(), t.end(), (float)rawValue) - t.begin());
    if (k == 0) {
        return 0.;
    }
    if (k == n) {
        return 1.;
    }
    const double lo = t[k - 1];
    const double hi = t[k];
    const double frac = hi > lo ? std::clamp((rawValue - lo) / (hi - lo), 0., 1.) : 0.;

    return ((double)(k - 1) + frac) / (double)(n - 1);
}

double
GeoUniformNoise::sample(const std::array<double, 3>& position,
                        int field) const
{
    return cumulative(raw(position, field));
}

std::array<double, 3>
geoUniformRandom3(std::span<const double> value,
                  std::uint64_t seed)
{
    std::uint64_t h = geoRandomBits(seed, (std::int64_t)value.size(), 0x7F4A7C15u);
    for (std::size_t c = 0; c < value.size(); ++c) {
        const double d = value[c] == 0. ? 0. : value[c];
        h = geoRandomBits(h, (std::int64_t)std::bit_cast<std::uint64_t>(d), (std::uint32_t)c);
    }

    return { unitFromBits(geoRandomBits(h, 0, 0)), unitFromBits(geoRandomBits(h, 0, 1)), unitFromBits(geoRandomBits(h, 0, 2)) };
}

NATRON_NAMESPACE_EXIT
