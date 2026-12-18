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
#include <functional>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/HydraRenderImpl.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::chrono::steady_clock Clock;

const char* const kDelegate = "WatchdogTestDelegate";

// Sets the no-progress limit for a test and puts back the one before.
class ScopedLimit {
public:
    explicit ScopedLimit(std::chrono::milliseconds limit)
        : _before(HydraRender::getNoProgressLimit())
    {
        HydraRender::setNoProgressLimit(limit);
    }

    ~ScopedLimit()
    {
        HydraRender::setNoProgressLimit(_before);
    }

    ScopedLimit(const ScopedLimit&) = delete;
    ScopedLimit& operator=(const ScopedLimit&) = delete;

private:
    std::chrono::milliseconds _before;
};

// Waits until stopped, or for bound so that a watchdog that never fires fails the test instead of hanging it.
bool
waitUntilStopped(const std::function<bool()>& stopped,
                 std::chrono::milliseconds bound)
{
    const Clock::time_point start = Clock::now();
    while (!stopped()) {
        if (Clock::now() - start > bound) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return true;
}

double
secondsBetween(Clock::time_point from,
               Clock::time_point to)
{
    return std::chrono::duration<double>(to - from).count();
}
} // anon namespace

// A render that never completes and reports nothing new is stopped once the limit passes, and
// fails with an error that names the delegate and how long it went without progress.
TEST(HydraRenderWatchdog, ARenderWithoutProgressFailsWithinTheLimit)
{
    const std::chrono::milliseconds kLimit(1000);
    const ScopedLimit limit(kLimit);
    bool sawStop = false;
    std::string error;
    const Clock::time_point start = Clock::now();
    const bool ok = HydraRender::runWatchedForTests(kDelegate, [&](const std::function<void()>& /*progressed*/, const std::function<bool()>& stopped) {
        sawStop = waitUntilStopped(stopped, std::chrono::seconds(30));

        return false; }, std::function<bool()>(), &error);
    const double seconds = secondsBetween(start, Clock::now());

    EXPECT_FALSE(ok);
    EXPECT_TRUE(sawStop) << "the watchdog never stopped the render";
    EXPECT_NE(std::string::npos, error.find(kDelegate)) << error;
    EXPECT_NE(std::string::npos, error.find("made no progress for")) << error;
    EXPECT_GE(seconds, std::chrono::duration<double>(kLimit).count() - 0.05);
    EXPECT_LT(seconds, std::chrono::duration<double>(kLimit).count() + 2.);
}

// A render that keeps reporting progress for longer than the limit runs to its end.
TEST(HydraRenderWatchdog, ARenderThatKeepsProgressingOutlivesTheLimit)
{
    const std::chrono::milliseconds kLimit(500);
    const std::chrono::milliseconds kRun(4 * kLimit);
    const ScopedLimit limit(kLimit);
    bool stoppedEarly = false;
    std::string error;
    const Clock::time_point start = Clock::now();
    const bool ok = HydraRender::runWatchedForTests(kDelegate, [&](const std::function<void()>& progressed, const std::function<bool()>& stopped) {
        const Clock::time_point began = Clock::now();
        while (Clock::now() - began < kRun) {
            if (stopped()) {
                stoppedEarly = true;

                return false;
            }
            progressed();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        return true; }, std::function<bool()>(), &error);
    const double seconds = secondsBetween(start, Clock::now());

    EXPECT_TRUE(ok) << error;
    EXPECT_FALSE(stoppedEarly);
    EXPECT_GE(seconds, std::chrono::duration<double>(kRun).count());
}

// An abort during the wait ends a render without progress promptly, long before the limit.
TEST(HydraRenderWatchdog, AnAbortDuringTheWaitReturnsPromptly)
{
    const ScopedLimit limit(std::chrono::seconds(600));
    const Clock::time_point start = Clock::now();
    Clock::time_point abortedAt;
    bool abortSeen = false;
    const std::function<bool()> aborted = [&]() {
        if (!abortSeen && (Clock::now() - start > std::chrono::milliseconds(300))) {
            abortSeen = true;
            abortedAt = Clock::now();
        }

        return abortSeen;
    };
    bool sawStop = false;
    std::string error;
    const bool ok = HydraRender::runWatchedForTests(kDelegate, [&](const std::function<void()>& /*progressed*/, const std::function<bool()>& stopped) {
        sawStop = waitUntilStopped(stopped, std::chrono::seconds(30));

        return false; }, aborted, &error);
    const Clock::time_point returned = Clock::now();

    EXPECT_FALSE(ok);
    ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
    EXPECT_TRUE(sawStop);
    EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    EXPECT_EQ(std::string::npos, error.find("made no progress")) << error;
    EXPECT_LT(secondsBetween(abortedAt, returned), 1.);
}

// A limit of zero turns the watch off: a render without progress runs until it ends on its own.
TEST(HydraRenderWatchdog, AZeroLimitNeverStopsARender)
{
    const ScopedLimit limit(std::chrono::milliseconds(0));
    bool stopped = false;
    std::string error;
    const bool ok = HydraRender::runWatchedForTests(kDelegate, [&](const std::function<void()>& /*progressed*/, const std::function<bool()>& isStopped) {
        stopped = waitUntilStopped(isStopped, std::chrono::milliseconds(1500));

        return true; }, std::function<bool()>(), &error);

    EXPECT_TRUE(ok) << error;
    EXPECT_FALSE(stopped);
}
