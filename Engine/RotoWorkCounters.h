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

#ifndef Engine_RotoWorkCounters_h
#define Engine_RotoWorkCounters_h

#include "Global/Macros.h"

#include <atomic>

NATRON_NAMESPACE_ENTER

/**
 * @brief Process-wide counts of the work the Roto item tree does when items are added, removed or
 * selected, for tests. Relaxed atomics: the counts are only ever compared before and after a step.
 **/
class RotoWorkCounters {
public:
    enum CounterEnum {
        eCounterTreeRefreshes,
        eCounterNodesConnectionRefreshes,
        eCounterLayerItemListCopies,
        eCounterLayerItemsCopied,
        eCounterPreviousItemLookups,
        eCounterPreviousItemsVisited,
        eCounterItemByNameCalls,
        eCounterItemByNameCompared,
        eCounterProxyKnobStateRefreshes,
        eCounterTransformKnobTieRefreshes,
        eCounterItemMirrors,
        eCounterProxyShows,
        eCounterPaintTreeFullFanOuts,
        eCounterPaintTreeItemFanOuts,
        eCounterPaintTreeNodesMarked,
        eCounterPaintTreeNodeRehashes,
        eCounterCount
    };

    static void add(CounterEnum counter, unsigned long long n = 1)
    {
        counters()[counter].fetch_add(n, std::memory_order_relaxed);
    }

    static unsigned long long get(CounterEnum counter)
    {
        return counters()[counter].load(std::memory_order_relaxed);
    }

    /// Calls of RotoContext::refreshRotoPaintTree() that were not skipped while loading.
    static unsigned long long treeRefreshes() { return get(eCounterTreeRefreshes); }

    /// Calls of RotoDrawableItem::refreshNodesConnections().
    static unsigned long long nodesConnectionRefreshes() { return get(eCounterNodesConnectionRefreshes); }

    /// Calls of RotoLayer::getItems_mt_safe().
    static unsigned long long layerItemListCopies() { return get(eCounterLayerItemListCopies); }

    /// List nodes copied by RotoLayer::getItems_mt_safe().
    static unsigned long long layerItemsCopied() { return get(eCounterLayerItemsCopied); }

    /// Calls of the previous-item lookup in a layer, recursive ones included.
    static unsigned long long previousItemLookups() { return get(eCounterPreviousItemLookups); }

    /// List nodes the previous-item lookup steps over.
    static unsigned long long previousItemsVisited() { return get(eCounterPreviousItemsVisited); }

    /// Calls of RotoCurveContext::getItemByName().
    static unsigned long long itemByNameCalls() { return get(eCounterItemByNameCalls); }

    /// Item names compared by RotoCurveContext::getItemByName().
    static unsigned long long itemByNameCompared() { return get(eCounterItemByNameCompared); }

    /// Calls of RotoCurveContext::refreshProxyKnobStates().
    static unsigned long long proxyKnobStateRefreshes() { return get(eCounterProxyKnobStateRefreshes); }

    /// Calls of RotoCurveContext::refreshTransformKnobTies().
    static unsigned long long transformKnobTieRefreshes() { return get(eCounterTransformKnobTieRefreshes); }

    /// Calls of RotoCurveContext::mirrorItem().
    static unsigned long long itemMirrors() { return get(eCounterItemMirrors); }

    /// Item knobs shown on the node's item knobs.
    static unsigned long long proxyShows() { return get(eCounterProxyShows); }
    /// Hash mark walks through a paint tree host that reached every node of its paint tree.
    static unsigned long long paintTreeFullFanOuts() { return get(eCounterPaintTreeFullFanOuts); }
    /// Hash mark walks through a paint tree host that reached only the nodes of changed items.
    static unsigned long long paintTreeItemFanOuts() { return get(eCounterPaintTreeItemFanOuts); }
    /// Paint tree nodes those walks reached.
    static unsigned long long paintTreeNodesMarked() { return get(eCounterPaintTreeNodesMarked); }
    /// Content hash recomputes of nodes made for a paint tree item.
    static unsigned long long paintTreeNodeRehashes() { return get(eCounterPaintTreeNodeRehashes); }

private:
    static std::atomic<unsigned long long>* counters()
    {
        static std::atomic<unsigned long long> values[eCounterCount];

        return values;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RotoWorkCounters_h
