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

#ifndef Gui_MainThreadEventProbe_h
#define Gui_MainThreadEventProbe_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QMetaObject>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QThread>

NATRON_NAMESPACE_ENTER

/**
 * @brief Times the events the main thread dispatches over a window a view opens, so that a stall
 * between two moments (a pen-up and the frame showing it) is attributed to what ran in it.
 * QApplication::notify holds a Scope per event; only the outermost dispatch on the main thread is
 * timed, so an event a handler sends is counted inside the one that sent it. An event still running
 * when a window opens is credited to that window from its opening only when an earlier window was
 * still open as it began, as a pen-up's is during its stroke's; otherwise it goes uncredited and the
 * events it sends are timed on their own. A window with a span closes at the first event after it.
 * While no window is open, each event costs one relaxed load.
 **/
class MainThreadEventProbe {
public:
    using Clock = std::chrono::steady_clock;

    struct Event {
        // Since the window opened; negative for the event running when it opened.
        double startMs = 0.;
        double ms = 0.;
        QString what;
    };

    struct Report {
        bool valid = false;
        quint64 events = 0;
        // Only the part of each event after the window opened.
        double busyMs = 0.;
        // Longest first.
        std::vector<Event> longest;
    };

    static constexpr size_t kLongest = 3;

    /**
     * @brief Opens a fresh window at now, dropping the last one, that takes the events starting
     * within spanMs of it, or every one until the next arm() with a negative spanMs. Main thread only.
     **/
    static void arm(double spanMs = -1.)
    {
        State& s = state();
        s.report = Report();
        s.report.valid = true;
        s.openedAt = Clock::now();
        s.spanMs = spanMs;
        s.armed.store(true, std::memory_order_relaxed);
    }

    /**
     * @brief What the window holds so far; invalid when none was opened. Main thread only.
     **/
    static Report report()
    {
        return state().report;
    }

    class Scope {
    public:
        Scope(QObject* receiver,
              QEvent* e)
        {
            State& s = state();
            if (!s.armed.load(std::memory_order_relaxed) || !isMainThread()) {
                return;
            }
            if (s.depth > 0) {
                _counted = true;
                ++s.depth;

                return;
            }
            const Clock::time_point now = Clock::now();
            if ((s.spanMs >= 0.) && (std::chrono::duration<double, std::milli>(now - s.openedAt).count() > s.spanMs)) {
                s.armed.store(false, std::memory_order_relaxed);

                return;
            }
            _counted = true;
            ++s.depth;
            _timed = true;
            // Taken now, as the event may delete its receiver.
            _type = e ? (int)e->type() : 0;
            if (receiver) {
                _className = receiver->metaObject()->className();
                _objectName = receiver->objectName();
                if (const QObject* parent = receiver->parent()) {
                    _parentClassName = parent->metaObject()->className();
                }
            }
            _start = now;
        }

        ~Scope()
        {
            if (!_counted) {
                return;
            }
            State& s = state();
            --s.depth;
            if (!_timed) {
                return;
            }
            const Clock::time_point end = Clock::now();
            Report& r = s.report;
            if (end <= s.openedAt) {
                return;
            }
            Event event;
            event.startMs = std::chrono::duration<double, std::milli>(_start - s.openedAt).count();
            if ((s.spanMs >= 0.) && (event.startMs > s.spanMs)) {
                return;
            }
            event.ms = std::chrono::duration<double, std::milli>(end - _start).count();
            ++r.events;
            r.busyMs += std::chrono::duration<double, std::milli>(end - std::max(_start, s.openedAt)).count();
            if ((r.longest.size() == kLongest) && (r.longest.back().ms >= event.ms)) {
                return;
            }
            event.what = describe();
            r.longest.push_back(event);
            std::sort(r.longest.begin(), r.longest.end(), [](const Event& a, const Event& b) { return a.ms > b.ms; });
            if (r.longest.size() > kLongest) {
                r.longest.pop_back();
            }
        }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        // The class, object name and parent class tell a script's timer from the view's own.
        QString describe() const
        {
            QString what = QString::fromUtf8("event %1").arg(_type);
            if (_className) {
                what += QString::fromUtf8(" to ") + QString::fromUtf8(_className);
            }
            if (!_objectName.isEmpty()) {
                what += QString::fromUtf8(" '") + _objectName + QString::fromUtf8("'");
            }
            if (_parentClassName) {
                what += QString::fromUtf8(" in ") + QString::fromUtf8(_parentClassName);
            }

            return what;
        }

        bool _counted = false;
        bool _timed = false;
        int _type = 0;
        const char* _className = nullptr;
        const char* _parentClassName = nullptr;
        QString _objectName;
        Clock::time_point _start;
    };

private:
    struct State {
        std::atomic<bool> armed { false };
        // Main thread only, as are the rest.
        int depth = 0;
        Clock::time_point openedAt;
        double spanMs = -1.;
        Report report;
    };

    static State& state()
    {
        static State s;

        return s;
    }

    static bool isMainThread()
    {
        const QCoreApplication* app = QCoreApplication::instance();

        return app && (QThread::currentThread() == app->thread());
    }
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MainThreadEventProbe_h
