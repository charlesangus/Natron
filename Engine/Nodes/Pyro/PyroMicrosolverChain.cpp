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

#include "PyroMicrosolverChain.h"

#include <set>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Pyro/PyroMerge.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

NATRON_NAMESPACE_ENTER

namespace {

struct ChainWalk {
    double time;
    std::set<const Node*> reached;
    std::vector<PyroChainedMicrosolver>* out;
    std::string* reason;

    bool fail(const std::string& why)
    {
        *reason = why;

        return false;
    }

    // A node that is entered, as opposed to passed through, must be reached once: the chain is a tree.
    bool enter(const NodePtr& node)
    {
        if (!reached.insert(node.get()).second) {
            return fail(node->getFullyQualifiedName() + " is reached twice");
        }

        return true;
    }

    bool walk(const NodePtr& node)
    {
        if (!node) {
            return true;
        }
        const std::string id = node->getPluginID();
        const std::string name = node->getFullyQualifiedName();

        if (id == PLUGINID_NATRON_DOT) {
            return walk(node->getInput(0));
        }
        if (id == PLUGINID_NATRON_OUTPUT) {
            return walk(node->getInput(0));
        }
        if (id == PLUGINID_NATRON_INPUT) {
            NodeGroup* const group = dynamic_cast<NodeGroup*>(node->getGroup().get());
            if (!group) {
                return true;
            }

            return walk(group->getRealInputForInput(false, node));
        }
        if (node->isNodeDisabled(time)) {
            return walk(node->getInput(0));
        }
        if (!enter(node)) {
            return false;
        }
        if (id == PLUGINID_NATRON_PYROMERGE) {
            for (int i = 0; i < node->getNInputs(); ++i) {
                if (!walk(node->getInput(i))) {
                    return false;
                }
            }

            return true;
        }
        if (NodeGroup* const group = dynamic_cast<NodeGroup*>(node->getEffectInstance().get())) {
            const NodePtr output = group->getOutputNode(false);
            if (!output) {
                return fail(name + " has no Output");
            }

            return walk(output);
        }
        const std::shared_ptr<const PyroMicrosolverNode> microsolver = std::dynamic_pointer_cast<const PyroMicrosolverNode>(node->getEffectInstance());
        if (!microsolver) {
            return fail(name + " is not a pyro microsolver");
        }
        if (!walk(node->getInput(0))) {
            return false;
        }
        out->push_back({ microsolver, node->getScriptName_mt_safe() });

        return true;
    }
};

} // namespace

bool
pyroCollectMicrosolvers(const NodePtr& head,
                        double time,
                        std::vector<PyroChainedMicrosolver>* out,
                        std::string* reason)
{
    out->clear();
    ChainWalk walk { time, {}, out, reason };
    if (!walk.walk(head)) {
        out->clear();

        return false;
    }

    return true;
}

NATRON_NAMESPACE_EXIT
