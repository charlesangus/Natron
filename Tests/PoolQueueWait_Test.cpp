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
#include <memory>

#include <gtest/gtest.h>

#include <QSemaphore>
#include <QThread>
#include <QThreadPool>

#include "Engine/PoolParallelFor.h"
#include "Engine/PoolQueueWait.h"

NATRON_NAMESPACE_USING

namespace {

struct Gate {
    QSemaphore started;
    QSemaphore release;
    std::atomic<bool> ran { false };
};

class Blocker : public QRunnable {
public:
    Blocker(const std::shared_ptr<Gate>& gate,
            quint64 stamp)
        : _gate(gate)
        , _stamp(stamp)
    {
        setAutoDelete(true);
    }

    virtual void run() OVERRIDE FINAL
    {
        PoolQueueWait::noteStarted(PoolQueueWait::eClassRenderTask, _stamp);
        _gate->started.release();
        _gate->release.acquire();
    }

private:
    std::shared_ptr<Gate> _gate;
    quint64 _stamp;
};

// Turns the recorder off and drains the pool on every exit, so a failed assertion cannot leave blockers
// running or a recorded job outliving the test.
class PoolQueueWaitEnabled {
public:
    PoolQueueWaitEnabled(const std::shared_ptr<Gate>& gate = std::shared_ptr<Gate>(),
                         int blockers = 0)
        : _gate(gate)
        , _blockers(blockers)
    {
        PoolQueueWait::enable(true);
        for (int c = 0; c < PoolQueueWait::eClassCount; ++c) {
            PoolQueueWait::take((PoolQueueWait::Class)c);
        }
    }

    ~PoolQueueWaitEnabled()
    {
        if (_gate) {
            _gate->release.release(_blockers);
        }
        QThreadPool::globalInstance()->waitForDone(10000);
        PoolQueueWait::enable(false);
    }

private:
    std::shared_ptr<Gate> _gate;
    int _blockers;
};
}

TEST(PoolQueueWait, OverlayJobWaitIsRecordedWhilePoolIsFull)
{
    QThreadPool* pool = QThreadPool::globalInstance();
    const int threads = pool->maxThreadCount();
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    PoolQueueWaitEnabled enabled(gate, threads);

    // These fill every pool thread, so the overlay job can only start once they are released.
    for (int i = 0; i < threads; ++i) {
        pool->start(new Blocker(gate, PoolQueueWait::stamp()));
    }
    ASSERT_TRUE(gate->started.tryAcquire(threads, 10000));

    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [gate]() { gate->ran.store(true); });
    QThread::msleep(200);
    EXPECT_FALSE(gate->ran.load());
    gate->release.release(threads);
    for (int i = 0; i < 1000 && !gate->ran.load(); ++i) {
        QThread::msleep(5);
    }
    ASSERT_TRUE(gate->ran.load());

    const PoolQueueWait::Stats overlay = PoolQueueWait::take(PoolQueueWait::eClassOverlay);
    const PoolQueueWait::Stats render = PoolQueueWait::take(PoolQueueWait::eClassRenderTask);
    EXPECT_EQ(1u, overlay.count);
    EXPECT_GE(overlay.maxUs, 150000u);
    EXPECT_EQ((quint64)threads, render.count);
    EXPECT_GT(overlay.sumUs, 0u);
}

TEST(PoolQueueWait, ParallelForRecordsOneWaitPerHelper)
{
    PoolQueueWaitEnabled enabled;

    // Four items over at most three threads queue min(4, 3) - 1 = 2 helpers.
    std::atomic<int> calls(0);
    parallelForOnGlobalPool(4, 3, [&calls](int) { calls.fetch_add(1); });
    QThreadPool::globalInstance()->waitForDone(10000);

    EXPECT_EQ(4, calls.load());
    EXPECT_EQ(2u, PoolQueueWait::take(PoolQueueWait::eClassParallelFor).count);
}

TEST(PoolQueueWait, OffRecordsNothing)
{
    PoolQueueWait::enable(false);
    for (int c = 0; c < PoolQueueWait::eClassCount; ++c) {
        PoolQueueWait::take((PoolQueueWait::Class)c);
    }
    std::shared_ptr<QSemaphore> done = std::make_shared<QSemaphore>();
    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [done]() { done->release(); });
    ASSERT_TRUE(done->tryAcquire(1, 10000));
    QThreadPool::globalInstance()->waitForDone(10000);
    EXPECT_EQ(0u, PoolQueueWait::take(PoolQueueWait::eClassOverlay).count);
}
