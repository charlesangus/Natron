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

#ifndef Engine_Nodes_Scene_Shaders_NetworkLayout_h
#define Engine_Nodes_Scene_Shaders_NetworkLayout_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief A layered left-to-right layout of a node network, on plain numbers so that it does not
 * depend on nodes. Each node sits in a column by the longest path from it to a sink, sinks in
 * the rightmost column; long edges pass through dummy positions in the columns between; the
 * order within each column is chosen by barycentric sweeps and adjacent swaps to keep the
 * fewest crossings. Deterministic: the same input always gives the same layout. y grows
 * downwards. Any thread.
 **/
namespace NetworkLayout {

// An edge from the output of source to the input port of target; source draws left of target.
struct Edge {
    int source = 0;
    int target = 0;
    int port = 0;
};

struct Input {
    std::vector<double> widths;
    std::vector<double> heights;
    std::vector<Edge> edges;
    // Nodes held in the leftmost column, and in the rightmost, in the order given.
    std::vector<int> pinnedLeft;
    std::vector<int> pinnedRight;
    double columnGap = 100.;
    double rowGap = 30.;
    // Between the main block and the block of the nodes that reach no pinned-right node.
    double blockGap = 60.;
    // The right edge of the rightmost column and the top of the main block.
    double anchorX = 0.;
    double anchorY = 0.;
};

struct Result {
    // The top-left corner of each node.
    std::vector<double> x;
    std::vector<double> y;
    // The column of each node, 0 the rightmost; both blocks share the columns.
    std::vector<int> layer;
    // 0 for the main block, 1 for the nodes that reach no pinned-right node when there are any.
    std::vector<int> block;
    // Of the final order, over both blocks.
    int crossings = 0;
};

/**
 * @brief Lays out input. With pinned-right nodes, the main block holds them, the nodes that
 * reach them and the pinned-left nodes; the rest form a second block under it. Without, every
 * node is in the main block. A main-block node that feeds the second block sits in a column
 * left of every node it feeds there. Edges between the blocks are left out of crossing
 * reduction; self edges, edges into a pinned-left node and edges out of a pinned-right node are
 * left out of the layout; an edge that closes a cycle is laid out reversed.
 **/
Result layout(const Input& input);

/**
 * @brief How many pairs of edges cross between adjacent columns. layers lists the vertices of
 * each column top to bottom, 0 the rightmost; an edge counts when its source is one column left
 * of its target. Two edges into the same target cross by the order of their ports.
 **/
int crossings(const std::vector<std::vector<int>>& layers,
              const std::vector<Edge>& edges);

} // namespace NetworkLayout

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_NetworkLayout_h
