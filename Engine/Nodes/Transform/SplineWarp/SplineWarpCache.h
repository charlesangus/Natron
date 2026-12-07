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

#ifndef Engine_Nodes_Transform_SplineWarp_SplineWarpCache_h
#define Engine_Nodes_Transform_SplineWarp_SplineWarpCache_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <utility>

NATRON_NAMESPACE_ENTER

/**
 * @brief Polled while a field or mask is built, or waited for; returning true abandons the build
 * or the wait.
 **/
typedef std::function<bool()> SplineWarpAbortProbe;

/**
 * @brief Thrown by a field or mask build, or a wait for one, whose abort probe returned true. It
 * does not derive from std::exception so that no catch-all for real failures swallows it.
 **/
struct SplineWarpBuildAborted { };

/**
 * @brief A small MT-safe most-recently-used cache. A value is computed once: threads asking for a
 * key being computed wait for it rather than computing it again, and other keys are not held up.
 * A waiter given an abort probe asks it between short waits and throws SplineWarpBuildAborted when
 * it returns true, leaving the build to its owner.
 **/
template <typename Key, typename Value>
class SplineWarpLruCache {
public:
    typedef std::shared_ptr<const Value> ValuePtr;

    explicit SplineWarpLruCache(std::size_t capacity = 4)
        : _capacity(capacity)
    {
    }

    ValuePtr get(const Key& key,
                 const std::function<Value()>& compute,
                 const SplineWarpAbortProbe& aborted = SplineWarpAbortProbe())
    {
        return get(key, std::function<bool(const Key&)>(), [&compute](const ValuePtr&) {
            return compute();
        }, aborted);
    }

    /**
     * @brief On a miss, the most recently used entry that covers() accepts is waited for and passed
     * to compute(), or null when there is none or it failed.
     **/
    ValuePtr get(const Key& key,
                 const std::function<bool(const Key&)>& covers,
                 const std::function<Value(const ValuePtr& cover)>& compute,
                 const SplineWarpAbortProbe& aborted = SplineWarpAbortProbe())
    {
        std::shared_future<ValuePtr> future;
        std::shared_future<ValuePtr> coverFuture;
        std::shared_ptr<std::promise<ValuePtr>> promise;
        {
            std::lock_guard<std::mutex> l(_mutex);
            for (typename std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
                if (it->first == key) {
                    _entries.splice(_entries.begin(), _entries, it);
                    future = it->second;
                    break;
                }
            }
            if (!future.valid()) {
                if (covers) {
                    for (typename std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
                        if (covers(it->first)) {
                            _entries.splice(_entries.begin(), _entries, it);
                            coverFuture = it->second;
                            break;
                        }
                    }
                }
                promise = std::make_shared<std::promise<ValuePtr>>();
                future = promise->get_future().share();
                _entries.push_front(Entry(key, future));
                while (_entries.size() > _capacity) {
                    _entries.pop_back();
                }
            }
        }
        if (promise) {
            try {
                ValuePtr cover;
                if (coverFuture.valid()) {
                    waitFor(coverFuture, aborted);
                    try {
                        cover = coverFuture.get();
                    } catch (...) {
                        cover.reset();
                    }
                }
                promise->set_value(std::make_shared<const Value>(compute(cover)));
            } catch (...) {
                // Out of the list before the waiters wake, so a retry computes afresh rather than
                // finding this failure again.
                remove(key);
                promise->set_exception(std::current_exception());
            }
        } else {
            waitFor(future, aborted);
        }

        return future.get();
    }

    void clear()
    {
        std::lock_guard<std::mutex> l(_mutex);

        _entries.clear();
    }

    // The cached keys, most recently used first.
    std::list<Key> getKeys() const
    {
        std::lock_guard<std::mutex> l(_mutex);
        std::list<Key> keys;

        for (typename std::list<Entry>::const_iterator it = _entries.begin(); it != _entries.end(); ++it) {
            keys.push_back(it->first);
        }

        return keys;
    }

private:
    typedef std::pair<Key, std::shared_future<ValuePtr>> Entry;

    static constexpr std::chrono::milliseconds kAbortPollInterval { 10 };

    // Returns once future is ready; throws SplineWarpBuildAborted when aborted returns true first.
    static void waitFor(const std::shared_future<ValuePtr>& future,
                        const SplineWarpAbortProbe& aborted)
    {
        if (!aborted) {
            return;
        }
        while (future.wait_for(kAbortPollInterval) != std::future_status::ready) {
            if (aborted()) {
                throw SplineWarpBuildAborted();
            }
        }
    }

    void remove(const Key& key)
    {
        std::lock_guard<std::mutex> l(_mutex);

        for (typename std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->first == key) {
                _entries.erase(it);

                return;
            }
        }
    }

    std::size_t _capacity;
    mutable std::mutex _mutex;
    std::list<Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_SplineWarp_SplineWarpCache_h
