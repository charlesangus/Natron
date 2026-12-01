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

#include "NetworkBuilder.h"

#include <algorithm>
#include <map>
#include <mutex>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct BuilderRegistry {
    std::mutex mutex;
    std::map<std::string, std::vector<std::string>> targets;
};

BuilderRegistry&
builderRegistry()
{
    static BuilderRegistry registry;

    return registry;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

NetworkBuilder::NetworkBuilder(const NodePtr& node,
                               const std::vector<std::string>& targets)
    : NodeGroup(node)
    , _targets(targets)
{
}

NetworkBuilder::~NetworkBuilder()
{
}

bool
NetworkBuilder::supportsTarget(const std::string& target) const
{
    return std::find(_targets.begin(), _targets.end(), target) != _targets.end();
}

bool
NetworkBuilder::hostsPlugin(const std::string& pluginId) const
{
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (registered.first != pluginId) {
            continue;
        }
        for (const std::string& target : registered.second) {
            if (supportsTarget(target)) {
                return true;
            }
        }

        return false;
    }

    return false;
}

bool
NetworkBuilder::acceptsPlugin(const std::string& pluginId) const
{
    if ((pluginId == PLUGINID_NATRON_DOT) || (pluginId == PLUGINID_NATRON_BACKDROP) || (pluginId == PLUGINID_NATRON_MISSING_PLUGIN)) {
        return true;
    }
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (registered.first == pluginId) {
            return true;
        }
    }
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, std::vector<std::string>>::const_iterator builder = registry.targets.find(pluginId);
    if (builder != registry.targets.end()) {
        for (const std::string& target : builder->second) {
            if (supportsTarget(target)) {
                return true;
            }
        }
    }

    return false;
}

NodePtr
NetworkBuilder::getResultNode() const
{
    NodesList nodes;

    getActiveNodes(&nodes);
    for (const NodePtr& node : nodes) {
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get());
        if (network && network->layout().builderResult) {
            return node;
        }
    }

    return NodePtr();
}

bool
NetworkBuilder::refusesNewNode(const std::string& pluginId,
                               std::string* reason) const
{
    const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId);

    if (!layout || !layout->builderResult || !getResultNode()) {
        return false;
    }
    if (reason) {
        *reason = "A builder holds one " + layout->label + " node.";
    }

    return true;
}

void
NetworkBuilder::registerBuilderPlugin(const std::string& pluginId,
                                      const std::vector<std::string>& targets)
{
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    registry.targets[pluginId] = targets;
}

NATRON_NAMESPACE_EXIT
