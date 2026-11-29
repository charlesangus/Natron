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
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Utility/Wavefront.h"

NATRON_NAMESPACE_USING

namespace {
const std::uint64_t kMs = 1'000'000ull;

// How a frame's passes go into submissions, each taking as many as wavefrontBatchesPerSubmission() allows.
std::vector<std::size_t>
split(int passes,
      std::uint64_t passNs,
      std::uint64_t targetNs,
      std::size_t maxBatches)
{
    std::vector<std::size_t> submissions;
    const std::size_t each = wavefrontBatchesPerSubmission(passNs, targetNs, maxBatches);

    for (int left = passes; left > 0;) {
        const std::size_t taken = std::min<std::size_t>(each, static_cast<std::size_t>(left));

        submissions.push_back(taken);
        left -= static_cast<int>(taken);
    }

    return submissions;
}
} // anon namespace

TEST(WavefrontPassBatch, AsManyPassesAsFitTheTargetGoInOneSubmission)
{
    EXPECT_EQ(3u, wavefrontBatchesPerSubmission(15 * kMs, 50 * kMs, 8));
    EXPECT_EQ(5u, wavefrontBatchesPerSubmission(10 * kMs, 50 * kMs, 8));
    EXPECT_EQ(8u, wavefrontBatchesPerSubmission(2 * kMs, 16 * kMs, 8));
}

TEST(WavefrontPassBatch, SixteenPassesSplitIntoSubmissionsWithinTheTarget)
{
    const std::uint64_t passNs = 2 * kMs;

    for (const std::uint64_t target : { 16 * kMs, 50 * kMs }) {
        const std::vector<std::size_t> submissions = split(16, passNs, target, 3);
        std::size_t passes = 0;

        ASSERT_EQ(6u, submissions.size());
        for (const std::size_t taken : submissions) {
            EXPECT_GE(taken, 1u);
            EXPECT_LE(taken * passNs, target);
            passes += taken;
        }
        EXPECT_EQ(16u, passes);
    }

    const std::vector<std::size_t> wide = split(16, passNs, 16 * kMs, 8);

    ASSERT_EQ(2u, wide.size());
    EXPECT_EQ(8u, wide[0]);
    EXPECT_EQ(8u, wide[1]);
}

TEST(WavefrontPassBatch, APassOverTheTargetGoesAlone)
{
    EXPECT_EQ(1u, wavefrontBatchesPerSubmission(80 * kMs, 50 * kMs, 3));
    EXPECT_EQ(1u, wavefrontBatchesPerSubmission(50 * kMs + 1, 50 * kMs, 3));
    EXPECT_EQ(16u, split(16, 20 * kMs, 16 * kMs, 3).size());
}

// Until the device has timed a pass, each goes alone, so that a stop never waits for more than one.
TEST(WavefrontPassBatch, AnUntimedPassGoesAlone)
{
    EXPECT_EQ(1u, wavefrontBatchesPerSubmission(0, 50 * kMs, 3));
    EXPECT_EQ(16u, split(16, 0, 16 * kMs, 3).size());
}

TEST(WavefrontPassBatch, NoSubmissionTakesMoreThanTheCap)
{
    EXPECT_EQ(3u, wavefrontBatchesPerSubmission(1, 50 * kMs, 3));
    EXPECT_EQ(1u, wavefrontBatchesPerSubmission(1, 50 * kMs, 1));
    EXPECT_EQ(1u, wavefrontBatchesPerSubmission(1, 50 * kMs, 0));
}
