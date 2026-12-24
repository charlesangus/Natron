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

#ifndef Gui_MainThreadEventLog_h
#define Gui_MainThreadEventLog_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QtGlobal>

NATRON_NAMESPACE_ENTER

/**
 * @brief The newest main-thread events, each with when it ran on the steady clock (ns), so that the
 * time between two moments another thread stamped can be split into what the main thread ran in it.
 * Not thread-safe: written and read on the main thread.
 **/
class MainThreadEventLog {
public:
    struct Entry {
        qint64 startNs = 0;
        qint64 endNs = 0;
        QString what;
    };

    struct Span {
        // Relative to the origin the query was given; negative for one that began before it.
        double atMs = 0.;
        double ms = 0.;
        QString what;
    };

    struct Overlap {
        // Only the part of each event inside the queried interval.
        double busyMs = 0.;
        // By their part inside the interval, longest first.
        std::vector<Span> longest;
    };

    explicit MainThreadEventLog(std::size_t capacity = 256)
        : _capacity(std::max<std::size_t>(capacity, 1))
    {
    }

    void add(qint64 startNs,
             qint64 endNs,
             const QString& what)
    {
        Entry e;
        e.startNs = startNs;
        e.endNs = std::max(startNs, endNs);
        e.what = what;
        if (_entries.size() < _capacity) {
            _entries.push_back(e);
        } else {
            _entries[_next] = e;
        }
        _next = (_next + 1) % _capacity;
    }

    void clear()
    {
        _entries.clear();
        _next = 0;
    }

    std::size_t size() const
    {
        return _entries.size();
    }

    Overlap within(qint64 fromNs,
                   qint64 toNs,
                   qint64 originNs,
                   std::size_t longestKept) const
    {
        Overlap o;
        if (toNs <= fromNs) {
            return o;
        }
        std::vector<std::pair<double, const Entry*>> inside;
        for (const Entry& e : _entries) {
            const qint64 a = std::max(e.startNs, fromNs);
            const qint64 b = std::min(e.endNs, toNs);
            if (b <= a) {
                continue;
            }
            const double ms = double(b - a) / 1e6;
            o.busyMs += ms;
            inside.push_back(std::make_pair(ms, &e));
        }
        std::stable_sort(inside.begin(), inside.end(), [](const std::pair<double, const Entry*>& x, const std::pair<double, const Entry*>& y) {
            return x.first > y.first;
        });
        for (std::size_t i = 0; (i < inside.size()) && (i < longestKept); ++i) {
            const Entry& e = *inside[i].second;
            Span s;
            s.atMs = double(e.startNs - originNs) / 1e6;
            s.ms = double(e.endNs - e.startNs) / 1e6;
            s.what = e.what;
            o.longest.push_back(s);
        }

        return o;
    }

private:
    std::size_t _capacity;
    std::size_t _next = 0;
    std::vector<Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MainThreadEventLog_h
