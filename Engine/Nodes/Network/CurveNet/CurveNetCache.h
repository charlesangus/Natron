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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetCache_h
#define Engine_Nodes_Network_CurveNet_CurveNetCache_h

#include "Global/Macros.h"

#include <cstddef>
#include <list>
#include <mutex>
#include <unordered_map>

#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The cooked curve sets of a curve network's nodes, in RAM only, keyed by a node's
 * content hash and kept least recently used first out under a byte budget. Thread-safe: lookup()
 * is meant for render threads, so it never cooks, and neither it nor insert() calls out or frees
 * a set while holding the lock.
 *
 * A set stored under several keys is charged once, until the last of them goes: a node that passes
 * its input through shares the input's set.
 *
 * The budget only evicts. It never refuses or trims a set, and the entry inserted or looked up
 * last is always kept, so one set larger than the whole budget still stays. A reader holding an
 * evicted set keeps it alive; what it holds is no longer charged here.
 *
 * Budget and the loop frame cache: LoopFrameBudget takes a quarter of the RAM the image cache may
 * use, for the frames of cross-frame loops. This cache takes an eighth of the same amount, for
 * small, long-lived sample arrays, so the two together claim three eighths of the image cache's
 * RAM. The two budgets are independent: neither evicts from the other.
 **/
class CurveNetCache {
public:
    /**
     * @brief A cache holding about budget bytes of sets; 0 keeps only the newest entry.
     **/
    explicit CurveNetCache(std::size_t budget);

    CurveNetCache(const CurveNetCache&) = delete;
    CurveNetCache& operator=(const CurveNetCache&) = delete;

    /**
     * @brief An eighth of the RAM the image cache may use, 0 before the settings exist.
     **/
    static std::size_t defaultBudget() WARN_UNUSED_RETURN;

    /**
     * @brief Sets the budget again from defaultBudget(), after the RAM setting changed.
     **/
    void refreshBudget();

    void setBudget(std::size_t budget);

    std::size_t getBudget() const WARN_UNUSED_RETURN;

    /**
     * @brief Stores set under key, replacing any set already there, charging its byteSize()
     * unless another key holds it, then evicts down to the budget. A null set is ignored.
     **/
    void insert(U64 key,
                const CurveNetSampleSetConstPtr& set);

    /**
     * @brief The set stored under key, null when there is none. Counts as a use.
     **/
    CurveNetSampleSetConstPtr lookup(U64 key) WARN_UNUSED_RETURN;

    void clear();

    /**
     * @brief What the stored sets charge together.
     **/
    std::size_t bytes() const WARN_UNUSED_RETURN;

    std::size_t entryCount() const WARN_UNUSED_RETURN;

private:
    struct Entry {
        U64 key = 0;
        CurveNetSampleSetConstPtr set;
    };

    struct Charge {
        std::size_t bytes = 0;
        std::size_t entries = 0;
    };

    typedef std::list<Entry> EntryList;

    // Under _mutex. Moves the evicted sets to *dropped, which the caller destroys unlocked.
    void evictLocked(EntryList* dropped);

    // Under _mutex. Takes an entry's share off the charge of its set.
    void releaseLocked(const Entry& entry);

    mutable std::mutex _mutex;
    std::size_t _budget;
    std::size_t _bytes;

    // Most recently used first.
    EntryList _entries;
    std::unordered_map<U64, EntryList::iterator> _index;
    std::unordered_map<const CurveNetSampleSet*, Charge> _charges;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCache_h
