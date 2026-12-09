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

#include <chrono>
#include <utility>

#include <QThreadPool>

NATRON_NAMESPACE_ENTER

std::atomic<bool> PoolQueueWait::s_enabled { false };

namespace {

struct Accumulator {
    std::atomic<quint64> count { 0 };
    std::atomic<quint64> sumUs { 0 };
    std::atomic<quint64> maxUs { 0 };
};

Accumulator s_accumulators[PoolQueueWait::eClassCount];

quint64
nowUs()
{
    // Offset by one so that a valid stamp is never 0, which means "not recording".
    return (quint64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() + 1;
}
}

void
PoolQueueWait::enable(bool on)
{
    s_enabled.store(on);
}

quint64
PoolQueueWait::stamp()
{
    return enabled() ? nowUs() : 0;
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
    a.count.fetch_add(1);
    a.sumUs.fetch_add(waitUs);
    quint64 seen = a.maxUs.load();
    while (waitUs > seen && !a.maxUs.compare_exchange_weak(seen, waitUs)) {
    }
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
    Stats s;
    s.count = a.count.exchange(0);
    s.sumUs = a.sumUs.exchange(0);
    s.maxUs = a.maxUs.exchange(0);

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
    case eClassCount:
        break;
    }

    return "";
}

NATRON_NAMESPACE_EXIT
