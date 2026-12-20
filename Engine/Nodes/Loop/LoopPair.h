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

#ifndef Engine_Nodes_Loop_LoopPair_h
#define Engine_Nodes_Loop_LoopPair_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <span>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

struct LoopPairKind;

struct LoopPairNodes {
    NodePtr begin;
    NodePtr end;
    // Made by the kind's build hook, in the order it made them.
    std::vector<NodePtr> built;
};

/**
 * @brief Fills a newly created pair: nodes holds the begin and the end, the end fed by the begin,
 * and the hook appends the nodes it creates to nodes.built. source is the node the pair is built
 * from, or null. makeArgs fills creation arguments as for the pair's own nodes. It runs inside the
 * pair's undo step and records its own edits.
 **/
typedef void (*LoopPairBuildHook)(const AppInstancePtr& app,
                                  LoopPairNodes& nodes,
                                  const NodePtr& source,
                                  const std::function<void(CreateNodeArgs& args)>& makeArgs);

/**
 * @brief A kind of loop whose begin and end nodes can be created together, as a working empty
 * loop. name is how the nodes menu and the Python API name the pair. The nodes menu lists the
 * pair in the submenu at the grouping path group (for example "Particles"), or in the Loop
 * submenu when group is null. With blockBase set, each pair is named blockBase<N> after the first
 * N free in its node collection: the begin blockBase<N>Begin, the end blockBase<N>End, with Loop
 * Name blockBase<N>. With build set, the pair is created unconnected to the selection and build
 * fills it from the source node. With endPort set, the pair is of network nodes, listed with the
 * network node types rather than in the nodes menu: the begin's first output feeds the end's port
 * of that name, and the pair is created unconnected to the selection. With flowsRight set, the
 * end is placed to the right of the begin, on its row, for a graph read left to right.
 **/
struct LoopPairKind {
    const char* name;
    const char* beginPluginID;
    const char* endPluginID;
    const char* group = nullptr;
    const char* blockBase = nullptr;
    LoopPairBuildHook build = nullptr;
    const char* endPort = nullptr;
    bool flowsRight = false;
};

/**
 * @brief Every kind of loop pair, in the order the nodes menu lists them.
 **/
std::span<const LoopPairKind> loopPairKinds();

/**
 * @brief The kind named name, null for none.
 **/
const LoopPairKind* findLoopPairKind(const std::string& name);

/**
 * @brief Creates kind's begin node, then its end node fed by the begin, then runs kind's build hook
 * with source, all as one undo step named after the kind. makeArgs fills the creation arguments of
 * each node, as for a single node; the plug-in ID is then set to the node's own. Created with
 * auto-connection, no build hook and no end port, the begin connects to the selection as any
 * created node does and the end goes between the begin and the begin's outputs. Otherwise the end
 * is placed below the begin, or to its right for a kind that flows right. Every created node ends up selected in its node graph. When the end cannot be created
 * the begin is removed and both are returned null.
 **/
LoopPairNodes createLoopPair(const AppInstancePtr& app,
                             const LoopPairKind& kind,
                             const std::function<void(CreateNodeArgs& args)>& makeArgs,
                             const NodePtr& source = NodePtr());

/**
 * @brief The first N >= 1 for which no node of collection is named base<N>Begin or base<N>End and
 * no end's Loop Name is base<N>.
 **/
int firstFreeLoopBlockNumber(const NodeCollectionPtr& collection,
                             const std::string& base);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_LoopPair_h
