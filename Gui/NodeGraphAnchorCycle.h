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

#ifndef Gui_NodeGraphAnchorCycle_h
#define Gui_NodeGraphAnchorCycle_h

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <vector>

NATRON_NAMESPACE_ENTER

// The scene position of a node, for ordering the links of an anchor.
struct AnchorCyclePoint {
    double x;
    double y;
};

// Indices into points, top to bottom and left to right within a row. Points equal in both keep
// their given order.
inline std::vector<std::size_t>
anchorCycleOrder(const std::vector<AnchorCyclePoint>& points)
{
    std::vector<std::size_t> order(points.size());

    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&points](std::size_t a, std::size_t b) {
        if (points[a].y != points[b].y) {
            return points[a].y < points[b].y;
        }

        return points[a].x < points[b].x;
    });

    return order;
}

// The step after current in a cycle of count stops, where stop 0 is the anchor and the rest are
// its links in order. Wraps from the last link back to the anchor.
inline std::size_t
anchorCycleNext(std::size_t current,
                std::size_t count)
{
    if (count == 0) {
        return 0;
    }

    return (current + 1) % count;
}

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphAnchorCycle_h
