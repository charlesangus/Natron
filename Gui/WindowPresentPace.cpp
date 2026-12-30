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

#include "WindowPresentPace.h"

#include <atomic>
#include <string>

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QObject>
#include <QtCore/QThread>

#include "Engine/OSGLContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// How often a waiting frame looks at its calledOff between wakes.
const std::chrono::milliseconds kCalledOffPoll(1);

std::atomic<bool> g_enabled { false };
std::atomic<int> g_mainThreadBlocks { 0 };

WindowPresentBarrier&
barrier()
{
    static WindowPresentBarrier b;

    return b;
}

QEvent::Type
markEventType()
{
    static const QEvent::Type type = QEvent::Type(QEvent::registerEventType());

    return type;
}

class MarkEvent
    : public QEvent {
public:
    explicit MarkEvent(std::uint64_t mark)
        : QEvent(markEventType())
        , _mark(mark)
    {
    }

    std::uint64_t mark() const { return _mark; }

private:
    std::uint64_t _mark;
};

class MarkReceiver
    : public QObject {
public:
    bool event(QEvent* e) override
    {
        if (e->type() == markEventType()) {
            barrier().reached(static_cast<MarkEvent*>(e)->mark());

            return true;
        }

        return QObject::event(e);
    }
};

// Never deleted: a render thread may post to it while the application goes.
MarkReceiver* g_receiver = nullptr;

bool
onMainThread()
{
    QCoreApplication* app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}
} // anonymous namespace

void
WindowPresentPace::enableFor(const char* renderer)
{
    if (!renderer || !OSGLContext::isSoftwareRendererName(std::string(renderer))) {
        return;
    }
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        return;
    }
    if (!g_receiver) {
        markEventType();
        g_receiver = new MarkReceiver();
        QObject::connect(app, &QCoreApplication::aboutToQuit, []() { WindowPresentPace::disable(); });
    }
    g_enabled.store(true, std::memory_order_release);
}

void
WindowPresentPace::disable()
{
    g_enabled.store(false, std::memory_order_relaxed);
    barrier().wake();
}

bool
WindowPresentPace::isEnabled()
{
    return g_enabled.load(std::memory_order_relaxed);
}

WindowPresentBarrier::VerdictEnum
WindowPresentPace::awaitWindows(std::chrono::milliseconds cap,
                                const std::function<bool()>& calledOff)
{
    if (!g_enabled.load(std::memory_order_acquire)) {
        return WindowPresentBarrier::eVerdictReached;
    }
    if (!QCoreApplication::instance() || onMainThread()) {
        return WindowPresentBarrier::eVerdictReached;
    }
    const std::function<bool()> off = [&calledOff]() {
        return !g_enabled.load(std::memory_order_relaxed) || (g_mainThreadBlocks.load(std::memory_order_relaxed) > 0) || (calledOff && calledOff());
    };
    if (off()) {
        return WindowPresentBarrier::eVerdictCalledOff;
    }
    WindowPresentBarrier& b = barrier();
    const std::uint64_t mark = b.mark();
    // Behind a widget's queued UpdateRequest, which Qt posts at this priority too.
    QCoreApplication::postEvent(g_receiver, new MarkEvent(mark), Qt::LowEventPriority);

    return b.wait(mark, cap, off, kCalledOffPoll);
}

void
WindowPresentPace::wake()
{
    if (g_enabled.load(std::memory_order_relaxed)) {
        barrier().wake();
    }
}

WindowPresentPace::MainThreadBlocked::MainThreadBlocked()
    : _counted(onMainThread())
{
    if (_counted) {
        g_mainThreadBlocks.fetch_add(1, std::memory_order_relaxed);
        WindowPresentPace::wake();
    }
}

WindowPresentPace::MainThreadBlocked::~MainThreadBlocked()
{
    if (_counted) {
        g_mainThreadBlocks.fetch_sub(1, std::memory_order_relaxed);
    }
}

NATRON_NAMESPACE_EXIT
