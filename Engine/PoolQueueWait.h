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

#ifndef Engine_PoolQueueWait_h
#define Engine_PoolQueueWait_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>

#include <QtGlobal>

NATRON_NAMESPACE_ENTER

/**
 * @brief Measures how long work waits in the global thread pool between start() and the moment a
 * thread picks it up, per class of work. Off unless enable() was called (the GUI bench probe does
 * it). While off, an enqueue costs one inlined relaxed atomic load and no allocation.
 **/
class PoolQueueWait {
public:
    enum Class {
        eClassOverlay,
        eClassRenderTask,
        eClassParallelFor,
        eClassHandoff,
        eClassCurveNetCook,
        eClassCount
    };

    // Waits since the last take(), in microseconds.
    struct Stats {
        quint64 count = 0;
        quint64 sumUs = 0;
        quint64 maxUs = 0;
    };

    static bool enabled()
    {
        return s_enabled.load(std::memory_order_relaxed);
    }

    static void enable(bool on);

    // Microseconds on a steady clock, offset so that it is never 0.
    static quint64 nowUs();

    /**
     * @brief The enqueue timestamp to hand to noteStarted(), 0 while the recorder is off.
     **/
    static quint64 stamp()
    {
        return enabled() ? nowUs() : 0;
    }

    /**
     * @brief Records the wait of one job that has just started; does nothing for a 0 stamp.
     **/
    static void noteStarted(Class cls,
                            quint64 enqueueStamp);

    /**
     * @brief Starts fn on the global pool at priority, recording its queue wait as class cls while enabled.
     * Scheduling is the same with the recorder on or off.
     **/
    static void startOnGlobalPool(Class cls,
                                  std::function<void()> fn,
                                  int priority = 0);

    /**
     * @brief Returns the stats of one class and clears them.
     **/
    static Stats take(Class cls);

    static const char* className(Class cls);

private:
    static std::atomic<bool> s_enabled;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_PoolQueueWait_h
