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

#include "PoolQueueWait.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <utility>

#include <QThreadPool>

NATRON_NAMESPACE_ENTER

std::atomic<bool> PoolQueueWait::s_enabled { false };

namespace {

// The three fields are updated and read together under the mutex so a pass's mean is not skewed by a job
// that lands between take()'s reads. The mutex is only taken while the recorder is on.
struct Accumulator {
    std::mutex mutex;
    quint64 count = 0;
    quint64 sumUs = 0;
    quint64 maxUs = 0;
};

Accumulator s_accumulators[PoolQueueWait::eClassCount];
}

quint64
PoolQueueWait::nowUs()
{
    // Offset by one so that a valid stamp is never 0, which means "not recording".
    return (quint64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() + 1;
}

void
PoolQueueWait::enable(bool on)
{
    s_enabled.store(on);
}

void
PoolQueueWait::noteStarted(Class cls,
                           quint64 enqueueStamp)
{
    if (enqueueStamp == 0) {
        return;
    }
    const quint64 now = nowUs();
    const quint64 waitUs = now > enqueueStamp ? now - enqueueStamp : 0;
    Accumulator& a = s_accumulators[cls];
    std::lock_guard<std::mutex> lock(a.mutex);
    ++a.count;
    a.sumUs += waitUs;
    a.maxUs = std::max(a.maxUs, waitUs);
}

void
PoolQueueWait::startOnGlobalPool(Class cls,
                                 std::function<void()> fn,
                                 int priority)
{
    const quint64 enqueued = stamp();
    if (enqueued == 0) {
        QThreadPool::globalInstance()->start(std::move(fn), priority);

        return;
    }
    std::function<void()> timed = [cls, enqueued, fn = std::move(fn)]() {
        noteStarted(cls, enqueued);
        fn();
    };
    QThreadPool::globalInstance()->start(std::move(timed), priority);
}

PoolQueueWait::Stats
PoolQueueWait::take(Class cls)
{
    Accumulator& a = s_accumulators[cls];
    std::lock_guard<std::mutex> lock(a.mutex);
    Stats s;
    s.count = a.count;
    s.sumUs = a.sumUs;
    s.maxUs = a.maxUs;
    a.count = 0;
    a.sumUs = 0;
    a.maxUs = 0;

    return s;
}

const char*
PoolQueueWait::className(Class cls)
{
    switch (cls) {
    case eClassOverlay:
        return "overlay";
    case eClassRenderTask:
        return "render_task";
    case eClassParallelFor:
        return "parallel_for";
    case eClassHandoff:
        return "handoff";
    case eClassCurveNetCook:
        return "curve_net_cook";
    case eClassCount:
        break;
    }

    return "";
}

NATRON_NAMESPACE_EXIT
