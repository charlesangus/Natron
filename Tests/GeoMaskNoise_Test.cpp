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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoMaskNoise.h"

NATRON_NAMESPACE_USING

namespace {
const GeoMaskNoiseTypeEnum kTypes[] = { eGeoMaskNoisePerlin, eGeoMaskNoiseAlligator, eGeoMaskNoiseWorley };

// Positions spread over [-50, 50]^3 from a fixed integer sequence, so every run sees the same ones.
std::vector<std::array<double, 3>>
samplePositions(std::size_t count)
{
    std::vector<std::array<double, 3>> out;
    out.reserve(count);
    std::uint64_t state = 0x2545F4914F6CDD1Dull;
    auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        return (double)(state >> 11) * (1. / 9007199254740992.) * 100. - 50.;
    };
    for (std::size_t i = 0; i < count; ++i) {
        const double x = next();
        const double y = next();
        const double z = next();
        out.push_back({ x, y, z });
    }

    return out;
}
} // anonymous namespace

TEST(GeoMaskNoise, FiniteAndInRange)
{
    const std::vector<std::array<double, 3>> positions = samplePositions(100000);
    for (const GeoMaskNoiseTypeEnum type : kTypes) {
        std::size_t bad = 0;
        for (const std::array<double, 3>& p : positions) {
            const double v = geoMaskNoise(type, p, 0.5);
            if (!std::isfinite(v) || (v < 0.) || (v > 1.)) {
                ++bad;
            }
        }
        EXPECT_EQ(0u, bad) << "noise type " << (int)type;
    }
}

TEST(GeoMaskNoise, Deterministic)
{
    const std::vector<std::array<double, 3>> positions = samplePositions(1000);
    for (const GeoMaskNoiseTypeEnum type : kTypes) {
        for (const std::array<double, 3>& p : positions) {
            ASSERT_EQ(geoMaskNoise(type, p, 0.5), geoMaskNoise(type, p, 0.5)) << "noise type " << (int)type;
        }
    }
}

TEST(GeoMaskNoise, Continuous)
{
    const std::vector<std::array<double, 3>> positions = samplePositions(10000);
    for (const GeoMaskNoiseTypeEnum type : kTypes) {
        double worst = 0.;
        for (const std::array<double, 3>& p : positions) {
            const double v = geoMaskNoise(type, p, 0.5);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                std::array<double, 3> q = p;
                q[axis] += 1e-4;
                worst = std::max(worst, std::abs(geoMaskNoise(type, q, 0.5) - v));
            }
        }
        EXPECT_LT(worst, 1e-2) << "noise type " << (int)type;
    }
}

TEST(GeoMaskNoise, MedianIsMidRange)
{
    const std::vector<std::array<double, 3>> positions = samplePositions(20000);
    for (const GeoMaskNoiseTypeEnum type : kTypes) {
        std::vector<double> values;
        values.reserve(positions.size());
        for (const std::array<double, 3>& p : positions) {
            values.push_back(geoMaskNoise(type, p, 0.5));
        }
        std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
        const double median = values[values.size() / 2];
        EXPECT_GT(median, 0.2) << "noise type " << (int)type;
        EXPECT_LT(median, 0.8) << "noise type " << (int)type;
    }
}

TEST(GeoMaskNoise, PerlinMatchesItsSeparateEntryPoint)
{
    const std::array<double, 3> p = { 0.3, -1.7, 4.2 };
    EXPECT_EQ(geoMaskPerlinNoise(p, 0.5), geoMaskNoise(eGeoMaskNoisePerlin, p, 0.5));
    EXPECT_EQ(geoMaskAlligatorNoise(p, 0.5), geoMaskNoise(eGeoMaskNoiseAlligator, p, 0.5));
    EXPECT_EQ(geoMaskWorleyNoise(p), geoMaskNoise(eGeoMaskNoiseWorley, p, 0.5));
}

TEST(GeoMaskNoise, FarCoordinatesKeepTheirFraction)
{
    // About where layer 31 of GeoMaskBuilder samples: a float would round these together.
    const double far = 31. * 1234.;
    for (const GeoMaskNoiseTypeEnum type : { eGeoMaskNoisePerlin, eGeoMaskNoiseWorley }) {
        int differ = 0;
        for (int i = 0; i < 16; ++i) {
            const std::array<double, 3> p = { far + 0.37 + 0.11 * i, 0.21, -0.43 };
            const std::array<double, 3> q = { p[0] + 1e-4, p[1], p[2] };
            const double a = geoMaskNoise(type, p, 0.5);
            const double b = geoMaskNoise(type, q, 0.5);
            EXPECT_LT(std::abs(a - b), 0.05) << "noise type " << (int)type;
            differ += (a != b) ? 1 : 0;
        }
        EXPECT_GT(differ, 12) << "noise type " << (int)type;
    }
}

TEST(GeoMaskNoise, HugeCoordinatesStayInRange)
{
    const double huge[] = { 1e12, -3e15, 1e18, -1e19, 1e300, -1e300 };
    for (const GeoMaskNoiseTypeEnum type : kTypes) {
        for (const double h : huge) {
            const std::array<double, 3> p = { h, 0.5 * h, -h };
            const double v = geoMaskNoise(type, p, 0.5);
            EXPECT_TRUE((v >= 0.) && (v <= 1.)) << "noise type " << (int)type << " at " << h;
        }
    }
}
