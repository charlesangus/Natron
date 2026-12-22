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

#include "CurveNetCache.h"

#include <iterator>

#include "Engine/AppManager.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

CurveNetCache::CurveNetCache(std::size_t budget)
    : _mutex()
    , _budget(budget)
    , _bytes(0)
    , _entries()
    , _index()
    , _charges()
{
}

std::size_t
CurveNetCache::defaultBudget()
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    if (!settings) {
        return 0;
    }

    return (std::size_t)(settings->getRamMaximumPercent() * (double)getSystemTotalRAM_conditionnally() / 8.);
}

void
CurveNetCache::refreshBudget()
{
    setBudget(defaultBudget());
}

void
CurveNetCache::setBudget(std::size_t budget)
{
    EntryList dropped;
    {
        std::lock_guard<std::mutex> l(_mutex);
        _budget = budget;
        evictLocked(&dropped);
    }
}

std::size_t
CurveNetCache::getBudget() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _budget;
}

void
CurveNetCache::insert(U64 key,
                      const CurveNetSampleSetConstPtr& set)
{
    if (!set) {
        return;
    }

    const std::size_t bytes = set->byteSize();
    EntryList dropped;
    {
        std::lock_guard<std::mutex> l(_mutex);

        std::unordered_map<U64, EntryList::iterator>::iterator found = _index.find(key);
        if (found != _index.end()) {
            releaseLocked(*found->second);
            dropped.splice(dropped.end(), _entries, found->second);
            _index.erase(found);
        }

        Entry entry;
        entry.key = key;
        entry.set = set;
        _entries.push_front(entry);
        _index[key] = _entries.begin();
        Charge& charge = _charges[set.get()];
        if (charge.entries == 0) {
            charge.bytes = bytes;
            _bytes += bytes;
        }
        ++charge.entries;

        evictLocked(&dropped);
    }
}

CurveNetSampleSetConstPtr
CurveNetCache::lookup(U64 key)
{
    std::lock_guard<std::mutex> l(_mutex);

    std::unordered_map<U64, EntryList::iterator>::iterator found = _index.find(key);
    if (found == _index.end()) {
        return CurveNetSampleSetConstPtr();
    }
    _entries.splice(_entries.begin(), _entries, found->second);

    return found->second->set;
}

void
CurveNetCache::clear()
{
    EntryList dropped;
    {
        std::lock_guard<std::mutex> l(_mutex);
        dropped.swap(_entries);
        _index.clear();
        _charges.clear();
        _bytes = 0;
    }
}

std::size_t
CurveNetCache::bytes() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _bytes;
}

std::size_t
CurveNetCache::entryCount() const
{
    std::lock_guard<std::mutex> l(_mutex);

    return _entries.size();
}

void
CurveNetCache::releaseLocked(const Entry& entry)
{
    const std::unordered_map<const CurveNetSampleSet*, Charge>::iterator charge = _charges.find(entry.set.get());

    if (--charge->second.entries == 0) {
        _bytes -= charge->second.bytes;
        _charges.erase(charge);
    }
}

void
CurveNetCache::evictLocked(EntryList* dropped)
{
    while (_bytes > _budget && _entries.size() > 1) {
        EntryList::iterator last = std::prev(_entries.end());
        releaseLocked(*last);
        _index.erase(last->key);
        dropped->splice(dropped->end(), _entries, last);
    }
}

NATRON_NAMESPACE_EXIT
