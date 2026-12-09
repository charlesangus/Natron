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

#include <gtest/gtest.h>

#include <QSemaphore>
#include <QThread>
#include <QThreadPool>

#include "Engine/PoolQueueWait.h"

NATRON_NAMESPACE_USING

namespace {

class Blocker : public QRunnable {
public:
    Blocker(QSemaphore* started,
            QSemaphore* release)
        : _started(started)
        , _release(release)
    {
        setAutoDelete(true);
    }

    virtual void run() OVERRIDE FINAL
    {
        PoolQueueWait::noteStarted(PoolQueueWait::eClassRenderTask, _stamp);
        _started->release();
        _release->acquire();
    }

    void setStamp(quint64 stamp)
    {
        _stamp = stamp;
    }

private:
    QSemaphore* _started;
    QSemaphore* _release;
    quint64 _stamp = 0;
};

class PoolQueueWaitEnabled {
public:
    PoolQueueWaitEnabled()
    {
        PoolQueueWait::enable(true);
        for (int c = 0; c < PoolQueueWait::eClassCount; ++c) {
            PoolQueueWait::take((PoolQueueWait::Class)c);
        }
    }

    ~PoolQueueWaitEnabled()
    {
        PoolQueueWait::enable(false);
    }
};
}

TEST(PoolQueueWait, OverlayJobWaitsBehindHigherPriorityRenderTasks)
{
    QThreadPool* pool = QThreadPool::globalInstance();
    const int threads = pool->maxThreadCount();
    PoolQueueWaitEnabled enabled;

    QSemaphore started;
    QSemaphore release;
    // Priority 2 is the interactive render task priority. The pool starts the highest queued priority first, and
    // these fill every thread (a pool already busy with other work only lengthens the overlay job's wait).
    for (int i = 0; i < threads; ++i) {
        Blocker* b = new Blocker(&started, &release);
        b->setStamp(PoolQueueWait::stamp());
        pool->start(b, 2);
    }
    ASSERT_TRUE(started.tryAcquire(threads, 10000));

    std::atomic<bool> ran(false);
    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [&ran]() { ran.store(true); });
    QThread::msleep(200);
    EXPECT_FALSE(ran.load());
    release.release(threads);
    for (int i = 0; i < 1000 && !ran.load(); ++i) {
        QThread::msleep(5);
    }
    ASSERT_TRUE(ran.load());

    const PoolQueueWait::Stats overlay = PoolQueueWait::take(PoolQueueWait::eClassOverlay);
    const PoolQueueWait::Stats render = PoolQueueWait::take(PoolQueueWait::eClassRenderTask);
    EXPECT_EQ(1u, overlay.count);
    EXPECT_GE(overlay.maxUs, 150000u);
    EXPECT_EQ((quint64)threads, render.count);
    EXPECT_GT(overlay.sumUs, 0u);
    pool->waitForDone(10000);
}

TEST(PoolQueueWait, OffRecordsNothing)
{
    PoolQueueWait::enable(false);
    for (int c = 0; c < PoolQueueWait::eClassCount; ++c) {
        PoolQueueWait::take((PoolQueueWait::Class)c);
    }
    QSemaphore done;
    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, [&done]() { done.release(); });
    ASSERT_TRUE(done.tryAcquire(1, 10000));
    EXPECT_EQ(0u, PoolQueueWait::take(PoolQueueWait::eClassOverlay).count);
}
