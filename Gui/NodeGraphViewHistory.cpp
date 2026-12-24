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

#include "NodeGraphViewHistory.h"

NATRON_NAMESPACE_ENTER

NodeGraphViewHistory::NodeGraphViewHistory()
    : _entries()
    , _pos(0)
{
}

void
NodeGraphViewHistory::trim()
{
    while (_entries.size() > kMaxEntries) {
        _entries.erase(_entries.begin());
        if (_pos > 0) {
            --_pos;
        }
    }
}

void
NodeGraphViewHistory::push(const NodeGraphViewState& leaving)
{
    _entries.resize(_pos < _entries.size() ? _pos : _entries.size());
    _entries.push_back(leaving);
    trim();
    _pos = _entries.size();
}

bool
NodeGraphViewHistory::back(const NodeGraphViewState& current,
                           NodeGraphViewState* out)
{
    if (_pos == 0) {
        return false;
    }
    if (_pos == _entries.size()) {
        // The live view goes on the stack so forward() can return to it.
        _entries.push_back(current);
        trim();
        if (_pos > _entries.size() - 1) {
            _pos = _entries.size() - 1;
        }
        if (_pos == 0) {
            return false;
        }
    }
    --_pos;
    *out = _entries[_pos];

    return true;
}

bool
NodeGraphViewHistory::forward(NodeGraphViewState* out)
{
    if (_pos + 1 >= _entries.size()) {
        return false;
    }
    ++_pos;
    *out = _entries[_pos];

    return true;
}

std::size_t
NodeGraphViewHistory::size() const
{
    return _entries.size();
}

NATRON_NAMESPACE_EXIT
