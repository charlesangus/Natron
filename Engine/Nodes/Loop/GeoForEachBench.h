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

#ifndef Engine_Nodes_Loop_GeoForEachBench_h
#define Engine_Nodes_Loop_GeoForEachBench_h

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

NATRON_NAMESPACE_ENTER

/**
 * @brief Stage timings of a For-Each cook, collected only when NATRON_GEOFOREACH_BENCH is set and
 * printed by GeoForEachEnd after each cook as "[ foreach  ] stage <name> threads <T>: <X> ms".
 * Counters are process-wide and reset at the start of every cook, so only a bench cooking one
 * loop at a time reads them meaningfully. Counters under "sum." and "wait." add up the time of
 * every thread, so they can exceed the wall time of the stage they run in.
 **/
namespace GeoForEachBench {
enum CounterEnum {
    eCounterMergeUnion = 0,
    eCounterMergeAppend,
    eCounterMergeFinish,
    eCounterHelperScope,
    eCounterContext,
    eCounterEvaluate,
    eCounterRender,
    eCounterCache,
    eCounterPieceLookup,
    eCounterExtract,
    eCounterWaitPartition,
    eCounterWaitPairing,
    eCounterWaitMessage,
    eCounterCount
};

inline const char* const kCounterNames[eCounterCount] = {
    "merge.union",
    "merge.append",
    "merge.finish",
    "sum.helperscope",
    "sum.context",
    "sum.evaluate",
    "sum.render",
    "sum.cache",
    "sum.piecelookup",
    "sum.extract",
    "wait.partition",
    "wait.pairing",
    "wait.message",
};

inline std::atomic<std::int64_t> counters[eCounterCount] = {};

inline bool
enabled()
{
    static const bool on = []() {
        const char* value = std::getenv("NATRON_GEOFOREACH_BENCH");

        return value && (value[0] != '\0') && (std::strcmp(value, "0") != 0);
    }();

    return on;
}

inline void
reset()
{
    for (std::atomic<std::int64_t>& counter : counters) {
        counter.store(0, std::memory_order_relaxed);
    }
}

inline void
print(const char* stage,
      int threads,
      std::int64_t nanoseconds)
{
    std::printf("[ foreach  ] stage %s threads %d: %.1f ms\n", stage, threads, (double)nanoseconds * 1e-6);
}

inline void
printCounters(int threads)
{
    for (int c = 0; c < eCounterCount; ++c) {
        print(kCounterNames[c], threads, counters[c].load(std::memory_order_relaxed));
    }
    std::fflush(stdout);
}

/** @brief Adds the time from construction to stop() or destruction to a counter; inert when the bench is off. */
class ScopedTimer {
public:
    explicit ScopedTimer(CounterEnum counter)
        : _counter(counter)
        , _running(enabled())
    {
        if (_running) {
            _start = std::chrono::steady_clock::now();
        }
    }

    ~ScopedTimer()
    {
        stop();
    }

    ScopedTimer(const ScopedTimer&) = delete;
    ScopedTimer& operator=(const ScopedTimer&) = delete;

    void stop()
    {
        if (_running) {
            _running = false;
            const std::int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - _start).count();
            counters[_counter].fetch_add(ns, std::memory_order_relaxed);
        }
    }

private:
    CounterEnum _counter;
    bool _running;
    std::chrono::steady_clock::time_point _start;
};

/** @brief Wall-clock time since construction or the last lap(); for one thread's serial stages. */
class Stopwatch {
public:
    Stopwatch()
        : _last(enabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point())
    {
    }

    std::int64_t lap()
    {
        if (!enabled()) {
            return 0;
        }
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const std::int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - _last).count();
        _last = now;

        return ns;
    }

private:
    std::chrono::steady_clock::time_point _last;
};
} // namespace GeoForEachBench

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_GeoForEachBench_h
