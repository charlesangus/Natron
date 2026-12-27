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

#ifndef NATRON_ENGINE_LARGEBUFFER_H
#define NATRON_ENGINE_LARGEBUFFER_H

#include "Global/Macros.h"

#include <sys/mman.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Buffers of kMinBytes and more get pages of their own, given back to the system as they
 * are freed. glibc serves anything under its 32 MiB mmap ceiling from its arenas, where a freed
 * buffer stays as heap that the next one of another size, or another thread's, may not reuse.
 * Smaller buffers come from operator new.
 **/
namespace LargeBuffer {
const std::size_t kMinBytes = std::size_t(1) << 20;

struct Stats {
    std::uint64_t mappedBytes = 0;
    std::uint64_t maps = 0;
};

inline std::atomic<std::uint64_t>&
mappedBytesCounter()
{
    static std::atomic<std::uint64_t> bytes { 0 };

    return bytes;
}

inline std::atomic<std::uint64_t>&
mapsCounter()
{
    static std::atomic<std::uint64_t> maps { 0 };

    return maps;
}

// What is mapped now, and the maps made since the process started.
inline Stats
getStats()
{
    Stats stats;
    stats.mappedBytes = mappedBytesCounter().load(std::memory_order_relaxed);
    stats.maps = mapsCounter().load(std::memory_order_relaxed);

    return stats;
}

// Zero-filled when mapped; nullptr when out of memory.
inline void*
allocate(std::size_t bytes) noexcept
{
    if (bytes < kMinBytes) {
        return ::operator new(bytes ? bytes : 1, std::nothrow);
    }
    void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        return nullptr;
    }
    mappedBytesCounter().fetch_add(bytes, std::memory_order_relaxed);
    mapsCounter().fetch_add(1, std::memory_order_relaxed);

    return p;
}

// bytes must be what allocate() was given.
inline void
release(void* p,
        std::size_t bytes) noexcept
{
    if (!p) {
        return;
    }
    if (bytes < kMinBytes) {
        ::operator delete(p);

        return;
    }
    ::munmap(p, bytes);
    mappedBytesCounter().fetch_sub(bytes, std::memory_order_relaxed);
}

template <class T>
class Allocator {
public:
    typedef T value_type;

    Allocator() noexcept = default;

    template <class U>
    Allocator(const Allocator<U>&) noexcept
    {
    }

    T* allocate(std::size_t n)
    {
        if (n > std::size_t(-1) / sizeof(T)) {
            throw std::bad_array_new_length();
        }
        void* p = LargeBuffer::allocate(n * sizeof(T));
        if (!p) {
            throw std::bad_alloc();
        }

        return static_cast<T*>(p);
    }

    void deallocate(T* p,
                    std::size_t n) noexcept
    {
        LargeBuffer::release(p, n * sizeof(T));
    }

    template <class U>
    bool operator==(const Allocator<U>&) const noexcept
    {
        return true;
    }

    template <class U>
    bool operator!=(const Allocator<U>&) const noexcept
    {
        return false;
    }
};

template <class T>
using Vector = std::vector<T, Allocator<T>>;
} // namespace LargeBuffer

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_LARGEBUFFER_H
