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

#ifndef Gui_SceneDragWritePacer_h
#define Gui_SceneDragWritePacer_h

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>

NATRON_NAMESPACE_ENTER

// Paces the knob writes of a handle drag whose result the 3D view shows only once the graph has
// cooked and the scene has synced: a write is let through once a sync requested after the last
// one has landed, at least minIntervalMs after it. A write that never brings a sync, or a stuck
// sync, holds the next for no longer than timeoutMs. Serials are the view's sync request serials;
// times are in milliseconds on any monotonic clock.
class SceneDragWritePacer {
public:
    SceneDragWritePacer(std::int64_t minIntervalMs,
                        std::int64_t timeoutMs)
        : _minIntervalMs(std::max<std::int64_t>(0, minIntervalMs))
        , _timeoutMs(std::max(_minIntervalMs, timeoutMs))
    {
    }

    void reset()
    {
        _written = false;
    }

    // requestedSerial is the view's newest request serial just before the write.
    void noteWrite(std::uint64_t requestedSerial,
                   std::int64_t nowMs)
    {
        _written = true;
        _writeSerial = requestedSerial;
        _writtenAtMs = nowMs;
    }

    bool awaitsSync(std::uint64_t syncedSerial) const
    {
        return _written && (syncedSerial <= _writeSerial);
    }

    bool mayWrite(std::uint64_t syncedSerial,
                  std::int64_t nowMs) const
    {
        return !_written || (nowMs >= nextWriteMs(syncedSerial));
    }

    // When mayWrite() turns true if no sync lands before then.
    std::int64_t nextWriteMs(std::uint64_t syncedSerial) const
    {
        if (!_written) {
            return 0;
        }

        return _writtenAtMs + (awaitsSync(syncedSerial) ? _timeoutMs : _minIntervalMs);
    }

private:
    std::int64_t _minIntervalMs;
    std::int64_t _timeoutMs;
    bool _written = false;
    std::uint64_t _writeSerial = 0;
    std::int64_t _writtenAtMs = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneDragWritePacer_h
