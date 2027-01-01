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

#include "KernelDict.h"

#include <algorithm>

NATRON_NAMESPACE_ENTER

namespace {

bool
keyLess(const KernelDict::Entry& e, std::string_view key)
{
    return std::string_view(e.first) < key;
}

} // anon namespace

KernelDict::KernelDict(std::vector<Entry> entries)
{
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.first < b.first; });
    for (Entry& e : entries) {
        if (!_entries.empty() && _entries.back().first == e.first) {
            _entries.back().second = std::move(e.second);
        } else {
            _entries.push_back(std::move(e));
        }
    }
}

const KernelDictValue*
KernelDict::find(std::string_view key) const
{
    const auto it = std::lower_bound(_entries.begin(), _entries.end(), key, keyLess);
    return it != _entries.end() && it->first == key ? &it->second : nullptr;
}

KernelDictPtr
KernelDict::with(const KernelDictPtr& dict, std::string key, KernelDictValue value)
{
    std::vector<Entry> entries = dict ? dict->_entries : std::vector<Entry>();
    const auto it = std::lower_bound(entries.begin(), entries.end(), std::string_view(key), keyLess);
    if (it != entries.end() && it->first == key) {
        it->second = std::move(value);
    } else {
        entries.insert(it, Entry(std::move(key), std::move(value)));
    }
    return std::make_shared<const KernelDict>(std::move(entries));
}

NATRON_NAMESPACE_EXIT
