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

#include "Engine/Geo/GeoUniformNoise.h"
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"

NATRON_NAMESPACE_USING

namespace {

double
unit(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

std::array<double, 3>
randomPosition(int i,
               double extent)
{
    return { extent * unit(geoRandomBits(91, i, 0)), extent * unit(geoRandomBits(91, i, 1)), extent * unit(geoRandomBits(91, i, 2)) };
}

void
expectEvenTenths(const std::vector<double>& values)
{
    std::array<int, 10> counts {};
    for (double v : values) {
        ASSERT_GE(v, 0.);
        ASSERT_LE(v, 1.);
        ++counts[std::size_t(std::min(9, (int)(v * 10.)))];
    }
    for (int bin = 0; bin < 10; ++bin) {
        const double share = (double)counts[std::size_t(bin)] / (double)values.size();
        EXPECT_NEAR(share, 0.1, 0.02) << "tenth " << bin;
    }
}
} // anonymous namespace

TEST(GeoUniformNoiseTest, EvenSpreadInSpace)
{
    for (double roughness : { 0., 0.5 }) {
        const GeoUniformNoise noise(roughness, 4);
        std::vector<double> values;
        for (int i = 0; i < 100000; ++i) {
            values.push_back(noise.sample(randomPosition(i, 300.)));
        }
        SCOPED_TRACE(roughness);
        expectEvenTenths(values);
    }
}

TEST(GeoUniformNoiseTest, EvenSpreadOnAnAxisPlane)
{
    for (double roughness : { 0., 0.5 }) {
        const GeoUniformNoise noise(roughness, 4);
        std::vector<double> values;
        for (int i = 0; i < 100000; ++i) {
            const std::array<double, 3> p = randomPosition(i, 300.);
            values.push_back(noise.sample({ p[0], 0., p[2] }));
        }
        SCOPED_TRACE(roughness);
        expectEvenTenths(values);
    }
}

TEST(GeoUniformNoiseTest, Continuous)
{
    const GeoUniformNoise noise(0.5, 4);
    double worst = 0.;
    for (int i = 0; i < 2000; ++i) {
        const std::array<double, 3> p = randomPosition(i, 50.);
        const std::array<double, 3> q = { p[0] + 1e-4, p[1] - 1e-4, p[2] + 1e-4 };
        worst = std::max(worst, std::fabs(noise.sample(p) - noise.sample(q)));
    }
    EXPECT_LT(worst, 0.01);
}

TEST(GeoUniformNoiseTest, FieldsDiffer)
{
    const GeoUniformNoise noise(0., 4);
    int same = 0;
    for (int i = 0; i < 1000; ++i) {
        const std::array<double, 3> p = randomPosition(i, 50.);
        if (std::fabs(noise.sample(p, 0) - noise.sample(p, 1)) < 1e-9) {
            ++same;
        }
    }
    EXPECT_LT(same, 10);

    // Nodes keep their fields apart with high bits.
    same = 0;
    for (int i = 0; i < 1000; ++i) {
        const std::array<double, 3> p = randomPosition(i, 50.);
        if (std::fabs(noise.sample(p, 0x10000000) - noise.sample(p, 0x20000000)) < 1e-9) {
            ++same;
        }
    }
    EXPECT_LT(same, 10);
}

TEST(GeoUniformNoiseTest, RandomFromEqualValuesIsEqual)
{
    const std::vector<double> a = { 1.5, -2.25, 3. };
    const std::vector<double> b = { 1.5, -2.25, 3. };
    const std::vector<double> c = { 1.5, -2.25, 3.0000001 };
    EXPECT_EQ(geoUniformRandom3(a, 4), geoUniformRandom3(b, 4));
    EXPECT_NE(geoUniformRandom3(a, 4), geoUniformRandom3(c, 4));
    EXPECT_NE(geoUniformRandom3(a, 4), geoUniformRandom3(a, 5));
    const std::vector<double> zero = { 0., 1. };
    const std::vector<double> negativeZero = { -0., 1. };
    EXPECT_EQ(geoUniformRandom3(zero), geoUniformRandom3(negativeZero));
    const std::array<double, 3> r = geoUniformRandom3(a);
    EXPECT_NE(r[0], r[1]);
    EXPECT_NE(r[1], r[2]);
}

TEST(GeoUniformNoiseTest, RandomIsEvenlySpread)
{
    std::vector<double> values;
    for (int i = 0; i < 100000; ++i) {
        const std::array<double, 3> p = randomPosition(i, 10.);
        values.push_back(geoUniformRandom3(p)[1]);
    }
    expectEvenTenths(values);
}
