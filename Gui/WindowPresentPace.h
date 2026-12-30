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

#ifndef NATRON_GUI_WINDOWPRESENTPACE_H
#define NATRON_GUI_WINDOWPRESENTPACE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>

NATRON_NAMESPACE_ENTER

/**
 * @brief Marks a thread posts to the main thread's queue and the main thread reaches in order. A
 * mark is reached once the main thread has run everything queued before it, so a window repaint
 * already queued, or under way, when the mark was posted has been painted and swapped by then.
 *
 * Thread-safe. wait() runs calledOff without the barrier's mutex held.
 **/
class WindowPresentBarrier {
public:
    using Clock = std::chrono::steady_clock;

    enum VerdictEnum {
        eVerdictWait,
        eVerdictReached,
        eVerdictCalledOff,
        eVerdictCapped,
    };

    std::uint64_t mark()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return ++_marked;
    }

    void reached(std::uint64_t mark)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _reached = std::max(_reached, mark);
        }
        _changed.notify_all();
    }

    bool isReached(std::uint64_t mark) const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _reached >= mark;
    }

    // For a waiter that polls calledOff, so that it looks again now.
    void wake()
    {
        _changed.notify_all();
    }

    static VerdictEnum judge(bool reached,
                             bool calledOff,
                             Clock::time_point start,
                             Clock::time_point now,
                             Clock::duration cap)
    {
        if (reached) {
            return eVerdictReached;
        }
        if (calledOff) {
            return eVerdictCalledOff;
        }
        if ((now - start) >= cap) {
            return eVerdictCapped;
        }

        return eVerdictWait;
    }

    // Until mark is reached, calledOff() turns true or cap has passed, looking at calledOff at least every poll.
    VerdictEnum wait(std::uint64_t mark,
                     Clock::duration cap,
                     const std::function<bool()>& calledOff,
                     Clock::duration poll)
    {
        const Clock::time_point start = Clock::now();
        for (;;) {
            const bool off = calledOff && calledOff();
            std::unique_lock<std::mutex> lock(_mutex);
            const Clock::time_point now = Clock::now();
            const VerdictEnum verdict = judge(_reached >= mark, off, start, now, cap);
            if (verdict != eVerdictWait) {
                return verdict;
            }
            _changed.wait_for(lock, std::min<Clock::duration>(poll, (start + cap) - now));
        }
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::uint64_t _marked = 0;
    std::uint64_t _reached = 0;
};

/**
 * @brief Keeps a Storm frame on a software rasterizer from starting while a window repaint is
 * queued on the main thread or under way. The rasterizer shares the CPU between every context, so a
 * window's swap, which waits for its own rasterization, takes about as long as a Storm frame started
 * just before it. A frame waits for a mark it posts behind whatever the main thread has queued, up
 * to a cap so that frames never starve. Off with hardware GL, where nothing waits and nothing is posted.
 **/
class WindowPresentPace {
public:
    /**
     * @brief Turns the pace on for the rest of the process when renderer, the GL_RENDERER string
     * of the GUI's contexts, is a software rasterizer. Main thread, once a QCoreApplication exists.
     **/
    static void enableFor(const char* renderer);

    static bool isEnabled();

    // Main thread. Also what aboutToQuit does: marks posted once the event loop has stopped would never be reached.
    static void disable();

    /**
     * @brief Whether a frame waits for the windows while the pace is on. A tint draws too little to slow a swap. While
     * the viewer plays, the timeline repaints the main window at every step, so a repaint is nearly
     * always queued or under way and a wait would cost each frame most of its cap; frames then come
     * at the project rate and the next step replaces any frame presented late.
     **/
    static bool framePaces(bool tintOnly,
                           bool playing)
    {
        return !tintOnly && !playing;
    }

    /**
     * @brief Off the main thread, before a frame's GL work: waits for the main thread to reach a mark
     * posted now, at most cap, ending early once calledOff() is true or wake() is called and it is.
     * calledOff must only read atomics. Returns at once when the pace is off or on the main thread.
     **/
    static WindowPresentBarrier::VerdictEnum awaitWindows(std::chrono::milliseconds cap,
                                                          const std::function<bool()>& calledOff);

    // Any thread: a waiter looks at its calledOff now. Free when the pace is off.
    static void wake();

    /**
     * @brief While one lives on the main thread, every frame's wait is called off: the main thread
     * reaches no mark while it blocks, whichever view it blocks on. Does nothing on another thread.
     **/
    class MainThreadBlocked {
    public:
        MainThreadBlocked();
        ~MainThreadBlocked();

        MainThreadBlocked(const MainThreadBlocked&) = delete;
        MainThreadBlocked& operator=(const MainThreadBlocked&) = delete;

    private:
        bool _counted;
    };
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_WINDOWPRESENTPACE_H
