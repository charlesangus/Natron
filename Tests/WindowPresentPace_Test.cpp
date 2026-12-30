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

#include <atomic>
#include <chrono>
#include <thread>

#include <gtest/gtest.h>

#include "Gui/WindowPresentPace.h"

NATRON_NAMESPACE_USING

namespace {
typedef WindowPresentBarrier::Clock Clock;

// Long enough that a wait ending for any other reason never meets it on a loaded runner.
const std::chrono::seconds kNeverReached(30);
const std::chrono::milliseconds kPoll(1);
} // anonymous namespace

TEST(WindowPresentPace, JudgeWaitsWithinCap)
{
    const Clock::time_point start;
    EXPECT_EQ(WindowPresentBarrier::eVerdictWait, WindowPresentBarrier::judge(false, false, start, start + std::chrono::milliseconds(29), std::chrono::milliseconds(30)));
}

TEST(WindowPresentPace, JudgeStartsAtCap)
{
    const Clock::time_point start;
    EXPECT_EQ(WindowPresentBarrier::eVerdictCapped, WindowPresentBarrier::judge(false, false, start, start + std::chrono::milliseconds(30), std::chrono::milliseconds(30)));
    EXPECT_EQ(WindowPresentBarrier::eVerdictCapped, WindowPresentBarrier::judge(false, false, start, start + std::chrono::seconds(5), std::chrono::milliseconds(30)));
}

TEST(WindowPresentPace, JudgeCalledOffBeforeCap)
{
    const Clock::time_point start;
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, WindowPresentBarrier::judge(false, true, start, start, std::chrono::milliseconds(30)));
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, WindowPresentBarrier::judge(false, true, start, start + std::chrono::seconds(5), std::chrono::milliseconds(30)));
}

TEST(WindowPresentPace, JudgeReachedWinsOverAll)
{
    const Clock::time_point start;
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, WindowPresentBarrier::judge(true, false, start, start, std::chrono::milliseconds(30)));
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, WindowPresentBarrier::judge(true, true, start, start + std::chrono::seconds(5), std::chrono::milliseconds(30)));
}

TEST(WindowPresentPace, MarksAreReachedInOrder)
{
    WindowPresentBarrier barrier;
    const std::uint64_t first = barrier.mark();
    const std::uint64_t second = barrier.mark();

    EXPECT_LT(first, second);
    EXPECT_FALSE(barrier.isReached(first));
    barrier.reached(first);
    EXPECT_TRUE(barrier.isReached(first));
    EXPECT_FALSE(barrier.isReached(second));
    barrier.reached(second);
    EXPECT_TRUE(barrier.isReached(first));
    EXPECT_TRUE(barrier.isReached(second));
}

TEST(WindowPresentPace, LaterMarkReachesEarlierOnes)
{
    WindowPresentBarrier barrier;
    const std::uint64_t first = barrier.mark();
    const std::uint64_t second = barrier.mark();

    barrier.reached(second);
    EXPECT_TRUE(barrier.isReached(first));
    barrier.reached(first);
    EXPECT_TRUE(barrier.isReached(second));
}

TEST(WindowPresentPace, WaitForReachedMarkReturnsAtOnce)
{
    WindowPresentBarrier barrier;
    const std::uint64_t mark = barrier.mark();

    barrier.reached(mark);
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, barrier.wait(mark, kNeverReached, std::function<bool()>(), kNeverReached));
}

TEST(WindowPresentPace, WaitWakesWhenMarkIsReached)
{
    WindowPresentBarrier barrier;
    const std::uint64_t mark = barrier.mark();

    std::thread main([&barrier, mark]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        barrier.reached(mark);
    });
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, barrier.wait(mark, kNeverReached, std::function<bool()>(), kNeverReached));
    main.join();
}

TEST(WindowPresentPace, WaitEndsOnceCalledOff)
{
    WindowPresentBarrier barrier;
    const std::uint64_t mark = barrier.mark();
    std::atomic<bool> off { false };

    std::thread canceller([&barrier, &off]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        off = true;
        barrier.wake();
    });
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, barrier.wait(mark, kNeverReached, [&off]() { return off.load(); }, kNeverReached));
    canceller.join();
}

TEST(WindowPresentPace, PollingSeesCalledOffWithoutWake)
{
    WindowPresentBarrier barrier;
    const std::uint64_t mark = barrier.mark();
    std::atomic<bool> off { false };

    std::thread canceller([&off]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        off = true;
    });
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, barrier.wait(mark, kNeverReached, [&off]() { return off.load(); }, kPoll));
    canceller.join();
}

TEST(WindowPresentPace, WaitStartsAnywayAtCap)
{
    WindowPresentBarrier barrier;
    const std::uint64_t mark = barrier.mark();
    const Clock::time_point start = Clock::now();

    EXPECT_EQ(WindowPresentBarrier::eVerdictCapped, barrier.wait(mark, std::chrono::milliseconds(3), [] { return false; }, kPoll));
    EXPECT_GE(Clock::now() - start, std::chrono::milliseconds(3));
}

TEST(WindowPresentPace, MainThreadNeverWaits)
{
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, WindowPresentPace::awaitWindows(std::chrono::milliseconds(30000), std::function<bool()>()));
}

TEST(WindowPresentPace, InteractiveFramesPace)
{
    EXPECT_TRUE(WindowPresentPace::framePaces(false, false));
}

TEST(WindowPresentPace, PlaybackFramesDoNotPace)
{
    EXPECT_FALSE(WindowPresentPace::framePaces(false, true));
}

TEST(WindowPresentPace, TintFramesDoNotPace)
{
    EXPECT_FALSE(WindowPresentPace::framePaces(true, false));
    EXPECT_FALSE(WindowPresentPace::framePaces(true, true));
}
