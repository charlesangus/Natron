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

#ifndef Engine_AbortPollHook_h
#define Engine_AbortPollHook_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

NATRON_NAMESPACE_ENTER

/**
 * @brief A test hook into the render loops that poll for abort. Each such loop calls
 * reached(loop) once per unit of work, before that unit's poll, so a test can abort the render
 * from inside a given loop and count the units that still run after the abort. Unset, a call
 * costs one relaxed atomic load.
 **/
class AbortPollHook {
public:
    typedef std::function<void(const char* loop)> Callback;

    /**
     * @brief An empty callback unsets the hook. Not to be called while a render runs.
     **/
    static void setForTesting(const Callback& callback)
    {
        std::lock_guard<std::mutex> l(_mutex);

        _callback = callback ? std::make_shared<const Callback>(callback) : std::shared_ptr<const Callback>();
        _set.store((bool)callback, std::memory_order_release);
    }

    static void reached(const char* loop)
    {
        if (_set.load(std::memory_order_relaxed)) {
            call(loop);
        }
    }

private:
    static void call(const char* loop)
    {
        std::shared_ptr<const Callback> callback;
        {
            std::lock_guard<std::mutex> l(_mutex);
            callback = _callback;
        }
        if (callback) {
            (*callback)(loop);
        }
    }

    static inline std::atomic<bool> _set { false };
    static inline std::mutex _mutex;
    static inline std::shared_ptr<const Callback> _callback;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_AbortPollHook_h
