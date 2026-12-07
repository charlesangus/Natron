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

#include <Python.h>

#include "Global/Macros.h"

#include <malloc.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/MallocDefaults.h"

NATRON_NAMESPACE_USING

namespace {
void
churn()
{
    const std::size_t big = std::size_t(256) << 20;
    const std::size_t small = std::size_t(8) << 20;

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([=]() {
            const int bigCount = t < 2 ? 5 : 0;
            const int smallCount = t < 2 ? 12 : 13;
            for (int i = 0; i < bigCount; ++i) {
                char* p = static_cast<char*>(std::malloc(big));
                if (p) {
                    std::memset(p, 1, big);
                }
                std::free(p);
            }
            for (int i = 0; i < smallCount; ++i) {
                char* p = static_cast<char*>(std::malloc(small));
                if (p) {
                    std::memset(p, 1, small);
                }
                std::free(p);
            }
        });
    }
    for (std::size_t i = 0; i < threads.size(); ++i) {
        threads[i].join();
    }
}
} // namespace

TEST(MallocDefaultsTest, LargeFreedBuffersDoNotPileUp)
{
    const char* keep = std::getenv("NATRON_MALLOC_DEFAULTS");
    if (keep && *keep && std::strcmp(keep, "0") != 0) {
        return;
    }
    ASSERT_TRUE(applyMallocDefaults());

    const std::size_t before = mallinfo2().fordblks;
    churn();
    const std::size_t after = mallinfo2().fordblks;

    const std::size_t limit = std::size_t(64) << 20;
    EXPECT_LT(after > before ? after - before : 0, limit);
}

TEST(MallocDefaultsTest, TrimsOnlyPastItsThresholdAndUnlessOptedOut)
{
    const char* keep = std::getenv("NATRON_MALLOC_DEFAULTS");
    if (keep && *keep && std::strcmp(keep, "0") != 0) {
        EXPECT_FALSE(trimFreedMemory(0));

        return;
    }
    // Every other 1 MiB block freed: holes below the heap's top, which free() never returns.
    const std::size_t block = std::size_t(1) << 20;
    std::vector<char*> blocks;
    for (int i = 0; i < 256; ++i) {
        char* p = static_cast<char*>(std::malloc(block));
        if (p) {
            std::memset(p, 1, block);
        }
        blocks.push_back(p);
    }
    for (std::size_t i = 0; i < blocks.size(); i += 2) {
        std::free(blocks[i]);
        blocks[i] = nullptr;
    }
    const std::size_t holes = mallinfo2().fordblks;
    EXPECT_FALSE(trimFreedMemory(holes + (std::size_t(1) << 30)));
    EXPECT_TRUE(trimFreedMemory(std::min<std::size_t>(holes, std::size_t(64) << 20)));

    ASSERT_EQ(0, setenv("NATRON_MALLOC_DEFAULTS", "1", 1));
    EXPECT_FALSE(trimFreedMemory(0));
    ASSERT_EQ(0, unsetenv("NATRON_MALLOC_DEFAULTS"));

    for (char* p : blocks) {
        std::free(p);
    }
}
