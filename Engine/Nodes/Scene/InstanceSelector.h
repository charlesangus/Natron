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

#ifndef Engine_Nodes_Scene_InstanceSelector_h
#define Engine_Nodes_Scene_InstanceSelector_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Selections of single instances of point instancers, as text: entries separated by spaces,
 * each a literal absolute prim path followed by <...>. The angle brackets hold instance indices
 * (/World/inst<3>), inclusive ranges (/World/inst<0 2-5>) or * for every instance. An index is the
 * instance's position in the instancer's protoIndices.
 *
 * Angle brackets because no USD path or path expression holds < or > outside a {...} predicate, so
 * an entry is never a pattern that already means something: [...] matches one character of a
 * name, as in /World/Box[0-3].
 *
 * Indices stay in sorted ranges throughout, so selecting a whole instancer costs nothing per
 * instance.
 **/
class InstanceSelector {
public:
    // The indices first to last, both included.
    struct IndexRange {
        std::int64_t first;
        std::int64_t last;

        bool operator==(const IndexRange& other) const
        {
            return (first == other.first) && (last == other.last);
        }
    };

    // The instances selected in one instancer.
    struct Entry {
        std::string path;
        // Every instance, whatever ranges holds.
        bool all = false;
        // Sorted and disjoint as split() returns them; format() and resolve() take them in any order.
        std::vector<IndexRange> ranges;
    };

    /**
     * @brief Takes the instance entries out of text. What is left goes to plainExpression, for a
     * PrimSelector: text itself when it holds no instance entry. Entries naming the same instancer
     * are merged into one, so each path is in entries once, in the order first named.
     *
     * Every <...> outside a {...} predicate is an instance entry, and [...] is left to the plain
     * expression, where it matches one character of a name.
     *
     * Returns false with *errorMessage set for a < after anything but a literal absolute prim path, a
     * < never closed, angle brackets that hold no valid index, an entry followed by more text, an
     * entry whose indices commas separate, and an entry joined to a set operator. Whether
     * plainExpression parses is left to PrimSelector.
     **/
    static bool split(const std::string& text,
                      std::string* plainExpression,
                      std::vector<Entry>* entries,
                      std::string* errorMessage);

    // The shortest text selecting what entry does, such as /World/inst<0 2-5>. Empty when entry
    // selects nothing.
    static std::string format(const Entry& entry);

    // What an entry selects on a stage at one time. It holds nothing of the stage.
    struct Selection {
        PXR_NS::SdfPath path;
        // False when no loaded, active prim is at path. That is no error: the prim can be inside a
        // payload the viewer leaves unloaded.
        bool found = false;
        std::int64_t instanceCount = 0;
        // The instancer's ids, one per instance. Empty when it authors none.
        PXR_NS::VtInt64Array authoredIds;
        // The selected instances, sorted and disjoint. An instance sharing its id with a selected one
        // is selected too, since only ids can be removed.
        std::vector<IndexRange> indices;
        // The ones of indices that only a shared id selected.
        std::vector<IndexRange> sharedIndices;
        // The indices asked for that the instancer does not have.
        std::vector<IndexRange> missingIndices;
        // What to tell the user about the above, one sentence each.
        std::vector<std::string> warnings;

        std::int64_t getSelectedCount() const;

        // The id of the instance at index, which must be below instanceCount.
        std::int64_t getId(std::int64_t index) const
        {
            return authoredIds.empty() ? index : authoredIds.cdata()[index];
        }

        // The ids of the selected instances, and of all the others: sorted, each id once. No id is
        // in both.
        std::vector<std::int64_t> getSelectedIds() const;
        std::vector<std::int64_t> getUnselectedIds() const;
    };

    /**
     * @brief Looks entry up on stage at time. Returns false with *errorMessage set when the prim is
     * not a point instancer, is inside a native instance, or lists a number of ids other than its
     * number of instances. An entry that selects nothing is not an error: the warnings say why.
     **/
    static bool resolve(const PXR_NS::UsdStageRefPtr& stage,
                        const Entry& entry,
                        PXR_NS::UsdTimeCode time,
                        Selection* selection,
                        std::string* errorMessage);

    enum InstanceSetEnum {
        // What an entry selects.
        eInstanceSetSelected = 0,
        // The other instances of its instancer.
        eInstanceSetUnselected
    };

    // The ids of some instances of one instancer at several times.
    struct TimedIds {
        // The ids of all the times together: sorted, each once.
        std::vector<std::int64_t> all;
        // The ids at each time, sorted, each once. Equal neighbours share their storage. Empty when
        // every time has the ids of all.
        std::vector<PXR_NS::VtInt64Array> perTime;
    };

    /**
     * @brief The ids of the selected or unselected instances of entry at each of times. selection is
     * what resolve() gives at times.front(), with warnings that hold for all of times.
     *
     * An index names the instance at that position at times.front(), whose id is then followed. The
     * instances of <*>, and the unselected ones, are those each time has, so instances born later
     * are among them. With keepPerTime false, ids->perTime stays empty and only ids->all is filled.
     *
     * Returns false as resolve() does, for any of times, and with *errorMessage empty when aborted
     * turned true.
     **/
    static bool resolveOverTime(const PXR_NS::UsdStageRefPtr& stage,
                                const Entry& entry,
                                InstanceSetEnum set,
                                const std::vector<PXR_NS::UsdTimeCode>& times,
                                bool keepPerTime,
                                const std::function<bool()>& aborted,
                                Selection* selection,
                                TimedIds* ids,
                                std::string* errorMessage);

    /**
     * @brief Renumbers positions, those of instances of the point instancer at path at time from,
     * as their positions at time to. Each instance is followed by its id, as resolveOverTime()
     * follows an index, and becomes -1 when from has no instance at its position or to has none
     * with its id. Of instances sharing an id, the first at to is the one found. Costs nothing per
     * instance when neither protoIndices nor ids vary over time.
     *
     * Returns false with *errorMessage set when no point instancer is at path, or as resolve()
     * does for a number of ids other than the number of instances.
     **/
    static bool mapPositions(const PXR_NS::UsdStageRefPtr& stage,
                             const PXR_NS::SdfPath& path,
                             PXR_NS::UsdTimeCode from,
                             PXR_NS::UsdTimeCode to,
                             std::vector<std::int64_t>* positions,
                             std::string* errorMessage);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_InstanceSelector_h
