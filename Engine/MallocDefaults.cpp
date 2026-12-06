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

#include "MallocDefaults.h"

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <thread>

NATRON_NAMESPACE_ENTER

namespace {
bool
keepsGlibcDefaults()
{
    const char* keep = std::getenv("NATRON_MALLOC_DEFAULTS");

    return keep && *keep && (std::strcmp(keep, "0") != 0);
}
} // anon namespace

bool
applyMallocDefaults()
{
    if (keepsGlibcDefaults()) {
        return false;
    }

    // Setting any threshold disables glibc's dynamic mmap-threshold raise, which otherwise grows
    // to the largest freed mmapped chunk and then serves later large buffers from the heap, where
    // freed memory is not returned. 32 MiB is the maximum glibc accepts; our 256 MB image buffers
    // stay above it and are munmapped on free.
    bool accepted = (mallopt(M_MMAP_THRESHOLD, 32 << 20) == 1);

    // Freed memory at the top of a heap is only given back above this size; the default 128 KiB
    // (raised dynamically with the mmap threshold) churns, a large value keeps one working set.
    accepted = (mallopt(M_TRIM_THRESHOLD, 128 << 20) == 1) && accepted;

    // Every render thread that contends on malloc gets its own arena and arenas are never merged
    // or trimmed below their heap tops, so fragmentation scales with thread count. Half the cores
    // (at least 2) keeps contention low while bounding that growth.
    if (!std::getenv("MALLOC_ARENA_MAX")) {
        const unsigned cores = std::thread::hardware_concurrency();
        const int arenas = static_cast<int>(std::max(2u, cores / 2));
        accepted = (mallopt(M_ARENA_MAX, arenas) == 1) && accepted;
    }

    return accepted;
}

bool
trimFreedMemory(std::size_t minFreeBytes)
{
    if (keepsGlibcDefaults()) {
        return false;
    }
    static std::atomic<bool> trimming { false };
    if (trimming.exchange(true)) {
        return false;
    }
    // Frees below a heap's top leave holes glibc keeps mapped; trimming madvises their pages away.
    const bool trim = mallinfo2().fordblks >= minFreeBytes;
    if (trim) {
        (void)malloc_trim(0);
    }
    trimming = false;

    return trim;
}

namespace {
__attribute__((constructor)) void
applyMallocDefaultsAtLoad()
{
    (void)applyMallocDefaults();
}
} // anon namespace

NATRON_NAMESPACE_EXIT
