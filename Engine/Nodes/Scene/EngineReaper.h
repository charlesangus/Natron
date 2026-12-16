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

#ifndef Engine_Nodes_Scene_EngineReaper_h
#define Engine_Nodes_Scene_EngineReaper_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

NATRON_NAMESPACE_ENTER

/**
 * @brief Destroys render engines on a thread of its own, so that a render thread letting go of an
 * engine whose delegate takes long to end (a Cycles session joining its thread, an Arras session
 * ending its render process) returns at once.
 *
 * It holds at most a fixed number of items, queued or being destroyed; reap() refuses one more, and
 * the caller then destroys it itself. The thread starts with the first item and ends once it holds
 * none, so an idle reaper runs no thread; waitIdle() joins it.
 *
 * An item is destroyed with no lock of the reaper's held. Its destruction may enter the engine
 * lifecycle section (EngineLifecycle.h), so a thread inside one must never wait for the reaper.
 * MT-safe.
 **/
class EngineReaper {
public:
    // What the reaper destroys: a subclass holds the engine and whatever must go with it.
    class Item {
    public:
        virtual ~Item() { }
    };

    explicit EngineReaper(std::size_t capacity);

    // Waits for every item to be destroyed, however long that takes, and joins the thread.
    ~EngineReaper();

    // The process's reaper, never destroyed: process teardown drains it through waitIdle().
    static EngineReaper& instance();

    /**
     * @brief Takes *item, tagged with owner, to destroy on the reaper's thread, and returns without
     * waiting for it. False, *item left as it was, when the reaper holds its capacity already or its
     * thread cannot start.
     **/
    bool reap(std::unique_ptr<Item>* item,
              const void* owner) WARN_UNUSED_RETURN;

    // Whether the reaper holds no item, queued or being destroyed.
    bool isIdle() const WARN_UNUSED_RETURN;

    // Whether the reaper holds an item tagged with owner.
    bool holds(const void* owner) const WARN_UNUSED_RETURN;

    // How many items it holds now, the most it ever held at once, and how many it has taken in all.
    std::size_t getHeldCount() const WARN_UNUSED_RETURN;
    std::size_t getMaxHeldCount() const WARN_UNUSED_RETURN;
    std::size_t getReapedCount() const WARN_UNUSED_RETURN;

    std::size_t getCapacity() const WARN_UNUSED_RETURN
    {
        return _capacity;
    }

    /**
     * @brief Waits up to timeoutMs for the reaper to hold no item, then joins its thread. False if it
     * still held one by then.
     **/
    bool waitIdle(int timeoutMs) WARN_UNUSED_RETURN;

private:
    EngineReaper(const EngineReaper&) = delete;
    EngineReaper& operator=(const EngineReaper&) = delete;

    void run();

    const std::size_t _capacity;
    mutable std::mutex _mutex;
    std::condition_variable _idle;
    std::deque<std::pair<const void*, std::unique_ptr<Item>>> _queue;
    // The owner of the item being destroyed, valid while _destroying is set.
    const void* _destroyingOwner = nullptr;
    bool _destroying = false;
    std::size_t _maxHeld = 0;
    std::size_t _reaped = 0;
    // Whether the thread runs, which it stops doing, under _mutex, once it holds no item. A thread
    // that stopped is joined by the next reap() or waitIdle().
    bool _running = false;
    std::thread _thread;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_EngineReaper_h
