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

#include "EngineReaper.h"

#include <algorithm>
#include <chrono>
#include <system_error>

NATRON_NAMESPACE_ENTER

namespace {
// Each engine taken was alive already, and renders make no engine while the reaper holds one, so the
// reaper never raises what the engines hold together; the capacity only keeps a burst, such as a
// thread-count change dropping every owner's Cycles engine or a project closing, off the render
// thread, which destroys inline whatever does not fit.
const std::size_t kProcessCapacity = 8;
} // anon namespace

EngineReaper::EngineReaper(std::size_t capacity)
    : _capacity(std::max<std::size_t>(1, capacity))
{
}

EngineReaper::~EngineReaper()
{
    std::thread finished;
    {
        std::unique_lock<std::mutex> l(_mutex);
        _idle.wait(l, [this]() { return _queue.empty() && !_destroying; });
        finished.swap(_thread);
    }
    if (finished.joinable()) {
        finished.join();
    }
}

EngineReaper&
EngineReaper::instance()
{
    static EngineReaper* reaper = new EngineReaper(kProcessCapacity);

    return *reaper;
}

bool
EngineReaper::reap(std::unique_ptr<Item>* item,
                   const void* owner)
{
    if (!item || !*item) {
        return true;
    }
    std::thread finished;
    bool taken = false;
    {
        std::lock_guard<std::mutex> l(_mutex);
        const std::size_t held = _queue.size() + (_destroying ? 1 : 0);
        if (held < _capacity) {
            bool running = _running;
            if (!running) {
                finished.swap(_thread);
                try {
                    _thread = std::thread(&EngineReaper::run, this);
                    _running = true;
                    running = true;
                } catch (const std::system_error&) {
                }
            }
            if (running) {
                _queue.emplace_back(owner, std::move(*item));
                _maxHeld = std::max(_maxHeld, held + 1);
                ++_reaped;
                taken = true;
            }
        }
    }
    // Outside the lock: a thread that stopped has released it, and only returns.
    if (finished.joinable()) {
        finished.join();
    }

    return taken;
}

bool
EngineReaper::isIdle() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _queue.empty() && !_destroying;
}

bool
EngineReaper::holds(const void* owner) const
{
    std::lock_guard<std::mutex> l(_mutex);
    if (_destroying && (_destroyingOwner == owner)) {
        return true;
    }
    for (const std::pair<const void*, std::unique_ptr<Item>>& queued : _queue) {
        if (queued.first == owner) {
            return true;
        }
    }

    return false;
}

std::size_t
EngineReaper::getHeldCount() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _queue.size() + (_destroying ? 1 : 0);
}

std::size_t
EngineReaper::getMaxHeldCount() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _maxHeld;
}

std::size_t
EngineReaper::getReapedCount() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _reaped;
}

bool
EngineReaper::waitIdle(int timeoutMs)
{
    std::thread finished;
    {
        std::unique_lock<std::mutex> l(_mutex);
        if (!_idle.wait_for(l, std::chrono::milliseconds(std::max(0, timeoutMs)), [this]() { return _queue.empty() && !_destroying; })) {
            return false;
        }
        // Idle under the lock means the thread has stopped: run() clears both in one hold of it.
        finished.swap(_thread);
    }
    if (finished.joinable()) {
        finished.join();
    }

    return true;
}

void
EngineReaper::run()
{
    std::unique_lock<std::mutex> l(_mutex);
    for (;;) {
        if (_queue.empty()) {
            _running = false;
            _idle.notify_all();

            return;
        }
        std::unique_ptr<Item> item = std::move(_queue.front().second);
        _destroyingOwner = _queue.front().first;
        _destroying = true;
        _queue.pop_front();
        l.unlock();
        item.reset();
        l.lock();
        _destroying = false;
        _destroyingOwner = nullptr;
    }
}

NATRON_NAMESPACE_EXIT
