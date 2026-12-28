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

#ifndef NATRON_GUI_SCENEUPSTREAMWALK_H
#define NATRON_GUI_SCENEUPSTREAMWALK_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <set>
#include <string>

#include "Engine/EffectInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"

NATRON_NAMESPACE_ENTER

namespace SceneUpstreamWalk {
enum VerdictEnum {
    // Not this node: the walk goes on into its inputs.
    eVerdictWalkOn = 0,
    // This node is the one sought.
    eVerdictFound,
    // Not this node, nor any node only reached through it.
    eVerdictStop
};

/**
 * @brief The first node, depth first through the inputs in order from node, that visit picks.
 * visit(node, path, branch) is asked about each enabled node, path being where primPath's prim
 * is in that node's scene: a node that moves its inputs' prims (ScenePathMapping) maps it to each
 * input (mapToInputPath()), and the inputs it maps to no path are not walked. While primPath is
 * empty, the walk goes into the inputs such a node takes prims from (contributesFromInput()).
 * A disabled node passes its inputs through unmapped. into(node, input, branch) gives the
 * branch the walk takes into that input. Each node is visited once, by the first branch that
 * reaches it.
 **/
template <typename Branch, typename Visit, typename Into>
NodePtr
findNode(const NodePtr& node,
         const std::string& primPath,
         const Branch& branch,
         const Visit& visit,
         const Into& into,
         std::set<Node*>* visited)
{
    if (!node || !visited->insert(node.get()).second) {
        return NodePtr();
    }
    const ScenePathMapping* mapping = nullptr;
    if (!node->isNodeDisabled()) {
        switch (visit(node, primPath, branch)) {
        case eVerdictFound:
            return node;
        case eVerdictStop:
            return NodePtr();
        case eVerdictWalkOn:
            break;
        }
        mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
    }
    const int inputs = node->getNInputs();
    for (int i = 0; i < inputs; ++i) {
        std::string inputPath = primPath;
        if (mapping && primPath.empty()) {
            if (!mapping->contributesFromInput(i)) {
                continue;
            }
        } else if (mapping) {
            inputPath = mapping->mapToInputPath(i, primPath);
            if (inputPath.empty()) {
                continue;
            }
        }
        const NodePtr found = findNode(node->getInput(i), inputPath, into(node, i, branch), visit, into, visited);
        if (found) {
            return found;
        }
    }

    return NodePtr();
}

// findNode() for a visit that needs no branch state.
template <typename Visit>
NodePtr
findNode(const NodePtr& node,
         const std::string& primPath,
         const Visit& visit)
{
    std::set<Node*> visited;

    return findNode(
        node, primPath, 0, [&visit](const NodePtr& n, const std::string& path, int) { return visit(n, path); }, [](const NodePtr&, int, int) { return 0; }, &visited);
}
} // namespace SceneUpstreamWalk

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEUPSTREAMWALK_H
