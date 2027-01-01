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

#ifndef Engine_MemoryGuard_h
#define Engine_MemoryGuard_h

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * Whether the machine is about to run out of memory, read from what the kernel says of the whole
 * machine and of the cgroups this process runs in; never from another process. A render that is
 * not watched by anyone is stopped before the machine starts to swap, and one shown in a viewer is
 * only warned about.
 **/
namespace MemoryGuard {

// What one read of the machine's memory found, in bytes.
struct Sample {
    // Whether the headroom could be read; an unknown read changes nothing.
    bool known = false;
    // The smaller of MemAvailable and, of every cgroup this process runs in that has a limit,
    // its limit less what it uses.
    std::uint64_t headroom = 0;
    // The RAM, or the tightest cgroup limit when smaller: what the floor is a share of.
    std::uint64_t capacity = 0;
    bool swapInsKnown = false;
    // /proc/vmstat's pswpin, the pages swapped in since boot.
    std::uint64_t swapIns = 0;
};

// One cgroup's memory.max and memory.current, as read.
struct CgroupText {
    std::string max;
    std::string current;
};

// A cgroup v2 memory file's byte count. False for "max", which sets no limit, and for anything
// that is not a count.
bool parseCgroupBytes(const std::string& text, std::uint64_t* bytes);

// pswpin from /proc/vmstat's text. False if it is absent.
bool parseSwapIns(const std::string& vmstat, std::uint64_t* pages);

// The cgroup v2 path of this process from /proc/self/cgroup's text, as "/a/b"; empty if none.
std::string cgroupPathOf(const std::string& selfCgroup);

Sample sampleOf(const std::string& meminfo,
                std::uint64_t totalRam,
                const std::vector<CgroupText>& cgroups,
                const std::string& vmstat);

Sample readMachine();

// The headroom under which renders stop: max(1 GiB, 5% of capacity), unless
// NATRON_RENDER_MEMORY_FLOOR_MB sets it, in MiB, or setFloorForTests() has.
std::uint64_t floorOf(std::uint64_t capacity);

// A floor in bytes that wins over the variable and the default, 0 for none: a test changes it while
// renders read it, which the environment cannot be without a race.
void setFloorForTests(std::uint64_t bytes);

std::string sizeText(std::uint64_t bytes);

/**
 * Low once the headroom has stayed under the floor over two reads at least kConfirm apart, or once
 * pages kept being swapped in, in every kConfirm window over kSwapHeld, while the headroom was under
 * a tenth of the capacity. A single read low is often the kernel about to reclaim its caches; a
 * machine that swaps in while that tight is already thrashing, whatever the floor. Low stays until
 * the headroom has stayed a tenth above the floor over two reads kConfirm apart, with no swapping
 * holding it, so that a machine hovering at the floor does not set and clear a warning each read.
 **/
class Rule {
public:
    typedef std::chrono::steady_clock Clock;

    static const std::chrono::milliseconds kConfirm;
    static const std::chrono::milliseconds kSwapHeld;

    // Whether the machine is low after this read.
    bool read(const Sample& sample, Clock::time_point now);

    bool low() const
    {
        return _low;
    }

    // Whether the last low read was low for swapping rather than for the floor.
    bool swapping() const
    {
        return _swapping;
    }

    // The read that made the machine low, and the floor in force then.
    const Sample& lowSample() const
    {
        return _lowSample;
    }

    std::uint64_t lowFloor() const
    {
        return _lowFloor;
    }

private:
    bool _under = false;
    Clock::time_point _underSince;
    bool _checkpointed = false;
    Clock::time_point _checkpoint;
    std::uint64_t _checkpointSwapIns = 0;
    bool _swapRising = false;
    Clock::time_point _swapSince;
    bool _recovering = false;
    Clock::time_point _recoveringSince;
    bool _low = false;
    bool _swapping = false;
    Sample _lowSample;
    std::uint64_t _lowFloor = 0;
};

// The rule fed from this machine, shared by every render: the machine is one whatever reads it.
// Reads it again only once kMinInterval has passed since the last read.
class Machine {
public:
    typedef Rule::Clock Clock;

    static const std::chrono::milliseconds kMinInterval;

    static Machine& instance();

    // Whether the machine is low; *rule, if not null, gets a copy of the rule's state.
    bool poll(Clock::time_point now, Rule* rule = nullptr);

private:
    std::mutex _mutex;
    Rule _rule;
    bool _read = false;
    Clock::time_point _lastRead;
};

// The error a render stopped for lack of memory fails with.
std::string abortError(const std::string& renderer, const Rule& rule);

// The warning a viewer's render shows on its node while the machine is low.
std::string warningText(const std::string& renderer, const Rule& rule);
} // namespace MemoryGuard

NATRON_NAMESPACE_EXIT

#endif // Engine_MemoryGuard_h
