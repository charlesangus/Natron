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

#ifndef Gui_NodeGraphViewHistory_h
#define Gui_NodeGraphViewHistory_h

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

NATRON_NAMESPACE_ENTER

// A node graph view: the scene point at the middle of the viewport and the zoom factor.
struct NodeGraphViewState {
    double centerX;
    double centerY;
    double zoom;

    NodeGraphViewState()
        : centerX(0.)
        , centerY(0.)
        , zoom(1.)
    {
    }

    NodeGraphViewState(double centerX_,
                       double centerY_,
                       double zoom_)
        : centerX(centerX_)
        , centerY(centerY_)
        , zoom(zoom_)
    {
    }
};

// Back/forward stack of graph views, like a browser's. A view is only recorded when a
// programmatic move is about to leave it.
class NodeGraphViewHistory {
public:
    static constexpr std::size_t kMaxEntries = 50;

    NodeGraphViewHistory();

    // Records the view being left. Entries ahead of the current position are dropped, and the
    // oldest entry goes once there are more than kMaxEntries.
    void push(const NodeGraphViewState& leaving);

    // Steps to the previous view; current is the view being left, kept for forward(). Returns
    // false, leaving out untouched, when there is nothing to go back to.
    bool back(const NodeGraphViewState& current,
              NodeGraphViewState* out);

    // Steps to the view that back() left. Returns false when there is none.
    bool forward(NodeGraphViewState* out);

    std::size_t size() const;

private:
    void trim();

    std::vector<NodeGraphViewState> _entries;
    // Index of the entry the user is on after stepping back; _entries.size() when on the live view.
    std::size_t _pos;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphViewHistory_h
