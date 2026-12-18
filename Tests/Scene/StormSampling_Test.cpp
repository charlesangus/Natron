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
#include <cmath>
#include <cstddef>
#include <set>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/StormSampling.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<double>
sortedTimes(const std::vector<StormSampling::SubSample>& samples)
{
    std::vector<double> times;

    for (const StormSampling::SubSample& s : samples) {
        times.push_back(s.timeOffset);
    }
    std::sort(times.begin(), times.end());

    return times;
}

class StormSamplingCountTest
    : public ::testing::TestWithParam<int> {
};

} // namespace

TEST(StormSamplingTest, OneSampleIsTheFrameItself)
{
    const bool motionBlurs[] = { false, true };

    for (bool motionBlur : motionBlurs) {
        const std::vector<StormSampling::SubSample> samples = StormSampling::schedule(1, motionBlur, -0.25, 0.25);
        ASSERT_EQ(1u, samples.size());
        EXPECT_EQ(0., samples[0].timeOffset);
        EXPECT_EQ(0., samples[0].jitterX);
        EXPECT_EQ(0., samples[0].jitterY);
    }
}

TEST(StormSamplingTest, CountsBelowOneGiveOneSample)
{
    EXPECT_EQ(1u, StormSampling::schedule(0, false, 0., 0.).size());
    EXPECT_EQ(1u, StormSampling::schedule(-3, true, -0.25, 0.25).size());
}

TEST(StormSamplingTest, ClosedShutter)
{
    EXPECT_TRUE(StormSampling::closedShutter(0., 0.));
    EXPECT_TRUE(StormSampling::closedShutter(0.25, -0.25));
    EXPECT_FALSE(StormSampling::closedShutter(-0.25, 0.25));
    EXPECT_FALSE(StormSampling::closedShutter(0., 1.));
}

TEST(StormSamplingTest, IsDeterministic)
{
    EXPECT_EQ(StormSampling::schedule(16, true, -0.25, 0.25), StormSampling::schedule(16, true, -0.25, 0.25));
    EXPECT_EQ(StormSampling::schedule(7, false, 0., 1.), StormSampling::schedule(7, false, 0., 1.));
}

TEST(StormSamplingTest, RepresentativeOfAShutterAwayFromTheFrameIsItsNearestStratum)
{
    const std::vector<StormSampling::SubSample> samples = StormSampling::schedule(4, true, 0.5, 1.5);

    ASSERT_EQ(4u, samples.size());
    EXPECT_DOUBLE_EQ(0.625, samples.back().timeOffset);
    EXPECT_EQ(0., samples.back().jitterX);
    EXPECT_EQ(0., samples.back().jitterY);
}

TEST_P(StormSamplingCountTest, LastSampleHasNoJitterAndTheTimeNearestTheFrame)
{
    const int count = GetParam();
    const std::vector<StormSampling::SubSample> samples = StormSampling::schedule(count, true, -0.25, 0.25);

    ASSERT_EQ((std::size_t)count, samples.size());
    const StormSampling::SubSample& last = samples.back();
    EXPECT_EQ(0., last.jitterX);
    EXPECT_EQ(0., last.jitterY);
    for (const StormSampling::SubSample& s : samples) {
        EXPECT_LE(std::fabs(last.timeOffset), std::fabs(s.timeOffset));
    }
}

TEST_P(StormSamplingCountTest, JittersAreWithinHalfAPixelAndDistinct)
{
    const int count = GetParam();
    const std::vector<StormSampling::SubSample> samples = StormSampling::schedule(count, false, 0., 0.);
    std::set<std::pair<double, double>> seen;

    for (const StormSampling::SubSample& s : samples) {
        EXPECT_GE(s.jitterX, -0.5);
        EXPECT_LE(s.jitterX, 0.5);
        EXPECT_GE(s.jitterY, -0.5);
        EXPECT_LE(s.jitterY, 0.5);
        seen.insert(std::make_pair(s.jitterX, s.jitterY));
    }
    EXPECT_EQ((std::size_t)count, seen.size());
}

TEST_P(StormSamplingCountTest, TimesStratifyTheShutter)
{
    const int count = GetParam();
    const double open = -0.25;
    const double close = 0.5;
    const std::vector<double> times = sortedTimes(StormSampling::schedule(count, true, open, close));
    const double stratum = (close - open) / count;

    ASSERT_EQ((std::size_t)count, times.size());
    for (int i = 0; i < count; ++i) {
        EXPECT_NEAR(open + (i + 0.5) * stratum, times[i], 1e-12) << "stratum " << i;
    }
}

TEST_P(StormSamplingCountTest, TimesDoNotFollowTheJitterOrder)
{
    const int count = GetParam();
    const std::vector<StormSampling::SubSample> samples = StormSampling::schedule(count, true, -0.25, 0.25);

    if (count < 4) {
        return;
    }
    bool increasing = true;
    for (int i = 1; i + 1 < count; ++i) {
        increasing = increasing && (samples[i].timeOffset > samples[i - 1].timeOffset);
    }
    EXPECT_FALSE(increasing);
}

TEST_P(StormSamplingCountTest, NoSpreadWithoutMotionBlurOrWithAClosedShutter)
{
    const int count = GetParam();
    const std::vector<StormSampling::SubSample> lists[] = {
        StormSampling::schedule(count, false, -0.25, 0.25),
        StormSampling::schedule(count, true, 0., 0.),
        StormSampling::schedule(count, true, 0.25, -0.25),
    };

    for (const std::vector<StormSampling::SubSample>& samples : lists) {
        ASSERT_EQ((std::size_t)count, samples.size());
        for (const StormSampling::SubSample& s : samples) {
            EXPECT_EQ(0., s.timeOffset);
        }
    }
}

TEST_P(StormSamplingCountTest, MotionBlurKeepsTheJitters)
{
    const int count = GetParam();
    const std::vector<StormSampling::SubSample> still = StormSampling::schedule(count, false, -0.25, 0.25);
    const std::vector<StormSampling::SubSample> blurred = StormSampling::schedule(count, true, -0.25, 0.25);

    ASSERT_EQ(still.size(), blurred.size());
    for (std::size_t i = 0; i < still.size(); ++i) {
        EXPECT_EQ(still[i].jitterX, blurred[i].jitterX);
        EXPECT_EQ(still[i].jitterY, blurred[i].jitterY);
    }
}

INSTANTIATE_TEST_CASE_P(Counts, StormSamplingCountTest, ::testing::Values(2, 3, 4, 8, 9, 16, 64));
