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

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QObject>

#include "Gui/WindowPresentPace.h"

NATRON_NAMESPACE_USING

namespace {
typedef WindowPresentBarrier::Clock Clock;

// Long enough that a wait ending for any other reason never meets it on a loaded runner.
const std::chrono::seconds kNeverReached(30);
const std::chrono::milliseconds kPoll(1);
const char* const kSoftwareRenderer = "llvmpipe (LLVM 19.1.1, 256 bits)";

// The pace stays on for the rest of the process once enabled, so every test that turns it on turns it off.
class PaceOn {
public:
    PaceOn() { WindowPresentPace::enableFor(kSoftwareRenderer); }
    ~PaceOn()
    {
        WindowPresentPace::disable();
        QCoreApplication::processEvents();
    }
};

class Recorder
    : public QObject {
public:
    std::atomic<bool> seen { false };

    bool event(QEvent* e) override
    {
        if (e->type() == QEvent::User) {
            seen = true;

            return true;
        }

        return QObject::event(e);
    }
};

void
processEventsUntil(const std::atomic<bool>& done)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(10);
    while (!done && (Clock::now() < deadline)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
}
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

TEST(WindowPresentPace, HardwareRendererStaysOff)
{
    WindowPresentPace::enableFor("NVIDIA GeForce RTX 4090/PCIe/SSE2");
    EXPECT_FALSE(WindowPresentPace::isEnabled());
}

TEST(WindowPresentPace, SoftwareRendererTurnsItOn)
{
    PaceOn on;
    EXPECT_TRUE(WindowPresentPace::isEnabled());
}

TEST(WindowPresentPace, MainThreadNeverWaitsWhileOn)
{
    PaceOn on;
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, WindowPresentPace::awaitWindows(std::chrono::milliseconds(30000), std::function<bool()>()));
}

TEST(WindowPresentPace, MarkIsReachedAfterEventsQueuedBeforeIt)
{
    PaceOn on;
    Recorder recorder;
    // The mark is posted at this priority; Qt delivers by priority first, so only the same one tests posting order.
    QCoreApplication::postEvent(&recorder, new QEvent(QEvent::User), Qt::LowEventPriority);
    std::atomic<bool> done { false };
    std::atomic<bool> seenWhenReached { false };
    WindowPresentBarrier::VerdictEnum verdict = WindowPresentBarrier::eVerdictWait;

    std::thread render([&]() {
        verdict = WindowPresentPace::awaitWindows(std::chrono::duration_cast<std::chrono::milliseconds>(kNeverReached), std::function<bool()>());
        seenWhenReached = recorder.seen.load();
        done = true;
    });
    processEventsUntil(done);
    render.join();
    EXPECT_EQ(WindowPresentBarrier::eVerdictReached, verdict);
    EXPECT_TRUE(seenWhenReached);
}

TEST(WindowPresentPace, TurningOffEndsAWait)
{
    PaceOn on;
    std::atomic<int> polls { 0 };
    WindowPresentBarrier::VerdictEnum verdict = WindowPresentBarrier::eVerdictWait;

    std::thread render([&]() {
        verdict = WindowPresentPace::awaitWindows(std::chrono::duration_cast<std::chrono::milliseconds>(kNeverReached), [&polls]() {
            ++polls;
            return false;
        });
    });
    // The first look comes before the mark is posted, the second from inside the wait.
    const Clock::time_point giveUp = Clock::now() + std::chrono::seconds(30);
    while (polls < 2 && Clock::now() < giveUp) {
        std::this_thread::yield();
    }
    EXPECT_GE(polls.load(), 2);
    WindowPresentPace::disable();
    render.join();
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, verdict);
}

TEST(WindowPresentPace, WakeEndsAWaitOnceCalledOff)
{
    PaceOn on;
    std::atomic<bool> started { false };
    std::atomic<bool> off { false };
    WindowPresentBarrier::VerdictEnum verdict = WindowPresentBarrier::eVerdictWait;

    std::thread render([&]() {
        started = true;
        verdict = WindowPresentPace::awaitWindows(std::chrono::duration_cast<std::chrono::milliseconds>(kNeverReached), [&off]() { return off.load(); });
    });
    while (!started) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    off = true;
    WindowPresentPace::wake();
    render.join();
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, verdict);
}

TEST(WindowPresentPace, MainThreadBlockingCallsOffEveryWait)
{
    PaceOn on;
    std::atomic<bool> started { false };
    WindowPresentBarrier::VerdictEnum verdict = WindowPresentBarrier::eVerdictWait;
    {
        const WindowPresentPace::MainThreadBlocked blocked;
        std::thread render([&]() {
            started = true;
            verdict = WindowPresentPace::awaitWindows(std::chrono::duration_cast<std::chrono::milliseconds>(kNeverReached), std::function<bool()>());
        });
        render.join();
    }
    EXPECT_TRUE(started);
    EXPECT_EQ(WindowPresentBarrier::eVerdictCalledOff, verdict);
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
