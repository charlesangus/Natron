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

#include <chrono>
#include <cstdint>

#include <gtest/gtest.h>

#include "Gui/StormFrameCheck.h"

NATRON_NAMESPACE_USING

using namespace StormFrameCheck;

namespace {
TimerPair
pairOf(std::uint64_t begin,
       std::uint64_t end,
       double wallMs = -1.)
{
    TimerPair pair;
    pair.begin = begin;
    pair.end = end;
    pair.wallMs = wallMs;

    return pair;
}

const std::uint64_t kStart = 5000000000ULL;

DrawStateKey
keyOf(std::uint64_t drawChanges)
{
    DrawStateKey key;
    key.stageEdits = 3;
    key.loadEdits = 2;
    key.drawChanges = drawChanges;
    key.drawMode = 0;
    key.renderer = "HdStormRendererPlugin";

    return key;
}
} // anon namespace

TEST(StormFrameCheckPair, AcceptsAnOrdinarySpan)
{
    const TimerPair pair = pairOf(kStart, kStart + 16000000ULL, 20.);

    EXPECT_EQ(ePairValid, checkPair(pair));
    EXPECT_DOUBLE_EQ(16., pairMs(pair));
}

TEST(StormFrameCheckPair, AcceptsAZeroLengthSpan)
{
    EXPECT_EQ(ePairValid, checkPair(pairOf(kStart, kStart)));
}

TEST(StormFrameCheckPair, RefusesAZeroStamp)
{
    EXPECT_EQ(ePairZeroStamp, checkPair(pairOf(0, kStart)));
    EXPECT_EQ(ePairZeroStamp, checkPair(pairOf(kStart, 0)));
}

TEST(StormFrameCheckPair, RefusesAnEndBeforeItsBegin)
{
    // The unsigned difference of these is about 1.8e13 ms, as a wrapped timer read it.
    EXPECT_EQ(ePairEndBeforeBegin, checkPair(pairOf(kStart, kStart - 1)));
}

TEST(StormFrameCheckPair, RefusesASpanLongerThanAnyFrame)
{
    const std::uint64_t overLimit = std::uint64_t(kMaxSpanMs * 1e6) + 1000000ULL;

    EXPECT_EQ(ePairTooLong, checkPair(pairOf(kStart, kStart + overLimit)));
    EXPECT_EQ(ePairValid, checkPair(pairOf(kStart, kStart + std::uint64_t(kMaxSpanMs * 1e6))));
}

TEST(StormFrameCheckPair, RefusesASpanLongerThanTheWallClockAllowed)
{
    // 68 ms of GPU time for a frame that took 7.8 ms from submission to read back.
    EXPECT_EQ(ePairOverWall, checkPair(pairOf(kStart, kStart + 68000000ULL, 7.8)));
    // Within the clocks' drift.
    EXPECT_EQ(ePairValid, checkPair(pairOf(kStart, kStart + 10000000ULL, 9.6)));
    EXPECT_EQ(ePairValid, checkPair(pairOf(kStart, kStart + 68000000ULL)));
}

TEST(StormFrameCheck, AcceptsAQuietFrame)
{
    Frame frame;
    frame.fenceResult = kGlAlreadySignaled;
    frame.gpuSpans.push_back(pairOf(kStart, kStart + 500000000ULL, 600.));
    frame.itemsDrawn = 3000001.;
    frame.itemsSubmitted = 3000001.;
    frame.trianglesSubmitted = 1e9;
    const Verdict verdict = check(frame);

    EXPECT_TRUE(verdict.valid);
    EXPECT_EQ(eReasonNone, verdict.reason);
    EXPECT_TRUE(verdict.message.empty());
}

TEST(StormFrameCheck, IgnoresErrorsOtherThanLossAndMemory)
{
    Frame frame;
    frame.glErrors = { 0x0500u, 0x0502u };

    EXPECT_TRUE(check(frame).valid);
}

TEST(StormFrameCheck, ContextResetsLoseTheContext)
{
    Frame frame;
    frame.resetStatus = kGlGuiltyContextReset;
    Verdict verdict = check(frame);
    EXPECT_FALSE(verdict.valid);
    EXPECT_EQ(eReasonContextReset, verdict.reason);
    EXPECT_TRUE(verdict.contextLost);
    EXPECT_FALSE(verdict.innocent);
    EXPECT_FALSE(verdict.message.empty());

    frame.resetStatus = kGlUnknownContextReset;
    verdict = check(frame);
    EXPECT_FALSE(verdict.valid);
    EXPECT_TRUE(verdict.contextLost);
    EXPECT_FALSE(verdict.innocent);

    frame.resetStatus = kGlInnocentContextReset;
    verdict = check(frame);
    EXPECT_FALSE(verdict.valid);
    EXPECT_TRUE(verdict.contextLost);
    EXPECT_TRUE(verdict.innocent);
}

TEST(StormFrameCheck, AResetOutranksEverythingElse)
{
    Frame frame;
    frame.resetStatus = kGlGuiltyContextReset;
    frame.glErrors = { kGlOutOfMemory };
    frame.fenceResult = kGlWaitFailed;
    frame.gpuSpans.push_back(pairOf(kStart, 0));

    EXPECT_EQ(eReasonContextReset, check(frame).reason);
}

TEST(StormFrameCheck, ContextLostErrorLosesTheContext)
{
    Frame frame;
    frame.glErrors = { kGlOutOfMemory, kGlContextLost };
    const Verdict verdict = check(frame);

    EXPECT_FALSE(verdict.valid);
    EXPECT_EQ(eReasonContextLost, verdict.reason);
    EXPECT_TRUE(verdict.contextLost);
}

TEST(StormFrameCheck, OutOfMemoryKeepsTheContext)
{
    Frame frame;
    frame.glErrors = { 0x0500u, kGlOutOfMemory };
    const Verdict verdict = check(frame);

    EXPECT_FALSE(verdict.valid);
    EXPECT_EQ(eReasonOutOfMemory, verdict.reason);
    EXPECT_FALSE(verdict.contextLost);
}

TEST(StormFrameCheck, FailedAndOverdueFences)
{
    Frame frame;
    frame.fenceResult = kGlWaitFailed;
    EXPECT_EQ(eReasonFenceFailed, check(frame).reason);

    frame.fenceResult = kGlTimeoutExpired;
    frame.fenceOverdue = true;
    frame.fenceLimitMs = 30000.;
    const Verdict verdict = check(frame);
    EXPECT_EQ(eReasonFenceOverdue, verdict.reason);
    EXPECT_NE(std::string::npos, verdict.message.find("30 s"));

    frame.fenceOverdue = false;
    EXPECT_TRUE(check(frame).valid);
    frame.fenceResult = kGlConditionSatisfied;
    EXPECT_TRUE(check(frame).valid);
}

TEST(StormFrameCheck, AnyInvalidTimerPairFailsTheFrame)
{
    Frame frame;
    frame.gpuSpans.push_back(pairOf(kStart, kStart + 1000000ULL));
    frame.gpuSpans.push_back(pairOf(kStart, kStart - 1));
    Verdict verdict = check(frame);
    EXPECT_EQ(eReasonTimerInvalid, verdict.reason);
    EXPECT_FALSE(verdict.contextLost);

    frame.gpuSpans.back() = pairOf(kStart, kStart + 68000000ULL, 7.8);
    verdict = check(frame);
    EXPECT_EQ(eReasonTimerInvalid, verdict.reason);
}

TEST(StormFrameCheck, ThroughputOverTheCeilingFailsTheFrame)
{
    Frame frame;
    // 1e10 triangles in 68 ms is some 147 Gtri/s.
    frame.gpuSpans.push_back(pairOf(kStart, kStart + 68000000ULL));
    frame.trianglesSubmitted = 1e10;
    EXPECT_EQ(eReasonThroughputImplausible, check(frame).reason);

    frame.trianglesSubmitted = 1e9;
    EXPECT_TRUE(check(frame).valid);

    frame.gpuSpans.clear();
    frame.trianglesSubmitted = 1e12;
    EXPECT_TRUE(check(frame).valid);
}

TEST(StormFrameCheck, CounterChecks)
{
    Frame frame;
    frame.itemsDrawn = kMaxCount;
    EXPECT_EQ(eReasonCounterInvalid, check(frame).reason);

    frame.itemsDrawn = 11.;
    frame.itemsSubmitted = 10.;
    EXPECT_EQ(eReasonCounterInvalid, check(frame).reason);

    frame.itemsSubmitted = -1.;
    EXPECT_TRUE(check(frame).valid);
    frame.itemsDrawn = kMaxCount - 1.;
    EXPECT_TRUE(check(frame).valid);
}

TEST(StormFailureHold, HoldsNothingBeforeAFailure)
{
    const FailureHold hold;

    EXPECT_FALSE(hold.active());
    EXPECT_FALSE(hold.holds(keyOf(1), FailureHold::Clock::now()));
}

TEST(StormFailureHold, HoldsTheFailedStateUntilItChanges)
{
    FailureHold hold;
    const FailureHold::Clock::time_point at = FailureHold::Clock::now();
    hold.failed(keyOf(1), at, false);

    EXPECT_TRUE(hold.active());
    EXPECT_EQ(1, hold.consecutiveFailures());
    EXPECT_TRUE(hold.holds(keyOf(1), at));
    EXPECT_TRUE(hold.holds(keyOf(1), at + std::chrono::hours(1)));
    EXPECT_FALSE(hold.holds(keyOf(2), at));
    DrawStateKey other = keyOf(1);
    other.renderer = "HdEmbreeRendererPlugin";
    EXPECT_FALSE(hold.holds(other, at));
    other = keyOf(1);
    other.drawMode = 2;
    EXPECT_FALSE(hold.holds(other, at));
    other = keyOf(1);
    ++other.loadEdits;
    EXPECT_FALSE(hold.holds(other, at));
    other = keyOf(1);
    ++other.stageEdits;
    EXPECT_FALSE(hold.holds(other, at));
}

TEST(StormFailureHold, ADrawnFrameLetsGo)
{
    FailureHold hold;
    const FailureHold::Clock::time_point at = FailureHold::Clock::now();
    hold.failed(keyOf(1), at, false);
    hold.drawn();

    EXPECT_FALSE(hold.active());
    EXPECT_EQ(0, hold.consecutiveFailures());
    EXPECT_FALSE(hold.holds(keyOf(1), at));
}

TEST(StormFailureHold, RepeatedFailuresWaitBeforeAChangedStateDraws)
{
    FailureHold hold;
    const FailureHold::Clock::time_point at = FailureHold::Clock::now();
    hold.failed(keyOf(1), at, false);
    hold.failed(keyOf(2), at, false);

    EXPECT_EQ(2, hold.consecutiveFailures());
    EXPECT_TRUE(hold.holds(keyOf(2), at + std::chrono::hours(1)));
    EXPECT_TRUE(hold.holds(keyOf(3), at));
    EXPECT_TRUE(hold.holds(keyOf(3), at + std::chrono::milliseconds(999)));
    EXPECT_FALSE(hold.holds(keyOf(3), at + std::chrono::seconds(1)));
    EXPECT_TRUE(hold.retryAt() == at + std::chrono::seconds(1));

    hold.failed(keyOf(3), at, false);
    EXPECT_TRUE(hold.holds(keyOf(4), at + std::chrono::milliseconds(1999)));
    EXPECT_FALSE(hold.holds(keyOf(4), at + std::chrono::seconds(2)));
}

TEST(StormFailureHold, RetryDelayDoublesUpToACap)
{
    EXPECT_EQ(FailureHold::Clock::duration::zero(), FailureHold::retryDelay(0));
    EXPECT_EQ(FailureHold::Clock::duration::zero(), FailureHold::retryDelay(1));
    EXPECT_EQ(FailureHold::Clock::duration(std::chrono::seconds(1)), FailureHold::retryDelay(2));
    EXPECT_EQ(FailureHold::Clock::duration(std::chrono::seconds(2)), FailureHold::retryDelay(3));
    EXPECT_EQ(FailureHold::Clock::duration(std::chrono::seconds(16)), FailureHold::retryDelay(6));
    EXPECT_EQ(FailureHold::Clock::duration(std::chrono::seconds(30)), FailureHold::retryDelay(7));
    EXPECT_EQ(FailureHold::Clock::duration(std::chrono::seconds(30)), FailureHold::retryDelay(100));
}

TEST(StormFailureHold, AnInnocentFailureHoldsNothing)
{
    FailureHold hold;
    const FailureHold::Clock::time_point at = FailureHold::Clock::now();
    hold.failed(keyOf(1), at, true);

    EXPECT_FALSE(hold.active());
    EXPECT_EQ(0, hold.consecutiveFailures());
    EXPECT_FALSE(hold.holds(keyOf(1), at));
}
