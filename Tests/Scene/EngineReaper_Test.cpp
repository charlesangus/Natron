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

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/EngineReaper.h"

NATRON_NAMESPACE_USING

namespace {
// What the items of one test saw.
struct Record {
    std::mutex mutex;
    std::vector<std::thread::id> destroyedOn;
    std::atomic<int> alive { 0 };
};

// An item whose destruction waits for release, as a Cycles session's end waits for its thread.
class SlowItem : public EngineReaper::Item {
public:
    SlowItem(Record* record,
             std::shared_future<void> release)
        : _record(record)
        , _release(release)
    {
        ++_record->alive;
    }

    ~SlowItem() override
    {
        _release.wait();
        {
            std::lock_guard<std::mutex> lock(_record->mutex);
            _record->destroyedOn.push_back(std::this_thread::get_id());
        }
        --_record->alive;
    }

private:
    Record* _record;
    std::shared_future<void> _release;
};

std::unique_ptr<EngineReaper::Item>
slowItem(Record* record,
         const std::shared_future<void>& release)
{
    return std::unique_ptr<EngineReaper::Item>(new SlowItem(record, release));
}
} // namespace

// reap() returns before the item is destroyed, which happens on another thread; at its capacity
// the reaper refuses an item, which the caller still has.
TEST(EngineReaper, DestroysOffTheCallingThreadUpToItsCapacity)
{
    Record record;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    static const int ownerA = 0;
    static const int ownerB = 0;
    {
        EngineReaper reaper(2);
        EXPECT_EQ(2u, reaper.getCapacity());
        EXPECT_TRUE(reaper.isIdle());

        typedef std::chrono::steady_clock Clock;
        const Clock::time_point start = Clock::now();
        std::unique_ptr<EngineReaper::Item> first = slowItem(&record, released);
        EXPECT_TRUE(reaper.reap(&first, &ownerA));
        EXPECT_FALSE(bool(first));
        std::unique_ptr<EngineReaper::Item> second = slowItem(&record, released);
        EXPECT_TRUE(reaper.reap(&second, &ownerB));
        EXPECT_FALSE(bool(second));
        EXPECT_LT(Clock::now() - start, std::chrono::seconds(1));

        EXPECT_FALSE(reaper.isIdle());
        EXPECT_EQ(2u, reaper.getHeldCount());
        EXPECT_TRUE(reaper.holds(&ownerA));
        EXPECT_TRUE(reaper.holds(&ownerB));

        std::unique_ptr<EngineReaper::Item> third = slowItem(&record, released);
        EXPECT_FALSE(reaper.reap(&third, &ownerA));
        EXPECT_TRUE(bool(third));
        EXPECT_EQ(3, record.alive.load());
        EXPECT_FALSE(reaper.waitIdle(50));

        release.set_value();
        third.reset();
        EXPECT_TRUE(reaper.waitIdle(10000));
        EXPECT_TRUE(reaper.isIdle());
        EXPECT_FALSE(reaper.holds(&ownerA));
        EXPECT_FALSE(reaper.holds(&ownerB));
        EXPECT_EQ(0u, reaper.getHeldCount());
        EXPECT_EQ(2u, reaper.getMaxHeldCount());
        EXPECT_EQ(2u, reaper.getReapedCount());
    }
    EXPECT_EQ(0, record.alive.load());
    ASSERT_EQ(3u, record.destroyedOn.size());
    int onThisThread = 0;
    for (const std::thread::id& id : record.destroyedOn) {
        if (id == std::this_thread::get_id()) {
            ++onThisThread;
        }
    }
    EXPECT_EQ(1, onThisThread);
}

// A reaper that went idle starts again with the next item, and its destructor waits for what it
// still holds.
TEST(EngineReaper, StartsAgainAfterIdleAndDrainsOnDestruction)
{
    Record record;
    std::promise<void> ready;
    ready.set_value();
    const std::shared_future<void> released = ready.get_future().share();
    static const int owner = 0;
    {
        EngineReaper reaper(1);
        for (int i = 0; i < 3; ++i) {
            std::unique_ptr<EngineReaper::Item> item = slowItem(&record, released);
            EXPECT_TRUE(reaper.reap(&item, &owner)) << "item " << i;
            EXPECT_TRUE(reaper.waitIdle(10000)) << "item " << i;
            EXPECT_TRUE(reaper.isIdle()) << "item " << i;
        }
        EXPECT_EQ(1u, reaper.getMaxHeldCount());

        std::unique_ptr<EngineReaper::Item> left = slowItem(&record, released);
        EXPECT_TRUE(reaper.reap(&left, &owner));
        EXPECT_EQ(4u, reaper.getReapedCount());
    }
    EXPECT_EQ(0, record.alive.load());
    EXPECT_EQ(4u, record.destroyedOn.size());
}
