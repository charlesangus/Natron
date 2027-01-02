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

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

struct BuilderRegistry {
    std::mutex mutex;
    std::map<std::string, std::vector<std::string>> targets;
    std::vector<std::string> inNetworkMenu;
    std::map<std::string, std::vector<std::string>> hostTargets;
};

BuilderRegistry&
builderRegistry()
{
    static BuilderRegistry registry;

    return registry;
}

// Whether pluginId is a registered builder not registered to be created inside other builders.
bool
isUnnestedBuilder(const std::string& pluginId)
{
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    return registry.targets.count(pluginId)
        && (std::find(registry.inNetworkMenu.begin(), registry.inNetworkMenu.end(), pluginId) == registry.inNetworkMenu.end());
}

// The host targets pluginId was registered with; empty for a builder hosted by its own targets.
std::vector<std::string>
hostTargetsOf(const std::string& pluginId)
{
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, std::vector<std::string>>::const_iterator found = registry.hostTargets.find(pluginId);

    return (found == registry.hostTargets.end()) ? std::vector<std::string>() : found->second;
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

void
NetworkBuilder::noteNetworkEdited()
{
    onNetworkEdited();

    const NodePtr node = getNode();
    const NodeCollectionPtr parent = node ? node->getGroup() : NodeCollectionPtr();
    if (NetworkBuilder* outer = dynamic_cast<NetworkBuilder*>(parent.get())) {
        outer->noteNetworkEdited();
    }
}

void
NetworkBuilder::notifyNodeActivated(const NodePtr& node)
{
    NodeGroup::notifyNodeActivated(node);
    noteNetworkEdited();
}

void
NetworkBuilder::notifyNodeDeactivated(const NodePtr& node)
{
    NodeGroup::notifyNodeDeactivated(node);
    noteNetworkEdited();
}

bool
NetworkBuilder::supportsTarget(const std::string& target) const
{
    return std::find(_targets.begin(), _targets.end(), target) != _targets.end();
}

bool
NetworkBuilder::hostsKernelContextOf(const std::string& pluginId) const
{
    const KernelContextProvider* provider = dynamic_cast<const KernelContextProvider*>(this);
    const NodePtr node = getNode();
    const KernelContext* context = provider ? &provider->getKernelContext() : (node ? findKernelContext(node->getGroup()) : nullptr);

    return kernelContextHostsPlugin(context, pluginId);
}

bool
NetworkBuilder::hostsPlugin(const std::string& pluginId) const
{
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (registered.first != pluginId) {
            continue;
        }
        if (!hostsKernelContextOf(pluginId)) {
            return false;
        }
        for (const std::string& target : registered.second) {
            if (supportsTarget(target)) {
                return true;
            }
        }

        return false;
    }
    if (!hostTargetsOf(pluginId).empty()) {
        return isHostedHere(pluginId);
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

bool
NetworkBuilder::isHostedHere(const std::string& pluginId) const
{
    for (const std::string& target : hostTargetsOf(pluginId)) {
        if (supportsTarget(target)) {
            return true;
        }
    }

    return false;
}

bool
NetworkBuilder::acceptsPlugin(const std::string& pluginId) const
{
    if ((pluginId == PLUGINID_NATRON_DOT) || (pluginId == PLUGINID_NATRON_BACKDROP) || (pluginId == PLUGINID_NATRON_MISSING_PLUGIN)
        || (pluginId == PLUGINID_NATRON_INPUT)) {
        return true;
    }
    // A Viewer shows a shader node through a ShaderView; a kernel graph has nothing it could show,
    // and a curve network shows its curves in its own Curve Viewer.
    if (pluginId == PLUGINID_NATRON_VIEWER) {
        return !supportsTarget(kKernelTarget) && !supportsTarget(kCurveNetTarget);
    }
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (registered.first == pluginId) {
            return true;
        }
    }
    if (!hostTargetsOf(pluginId).empty()) {
        return isHostedHere(pluginId);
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

bool
NetworkBuilder::isResultNode(const NetworkNode& node) const
{
    return node.layout().builderResult;
}

int
NetworkBuilder::countGraphInputs() const
{
    NodesList nodes;
    int count = 0;

    getActiveNodes(&nodes);
    for (const NodePtr& node : nodes) {
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get());
        if (network && network->layout().graphInput) {
            ++count;
        }
    }

    return count;
}

std::vector<NodePtr>
NetworkBuilder::getResultNodes() const
{
    std::vector<NodePtr> results;
    NodesList nodes;

    getActiveNodes(&nodes);
    for (const NodePtr& node : nodes) {
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get());
        if (network && isResultNode(*network)) {
            results.push_back(node);
        }
    }

    return results;
}

NodePtr
NetworkBuilder::getResultNode() const
{
    const std::vector<NodePtr> results = getResultNodes();

    return results.empty() ? NodePtr() : results.front();
}

std::vector<NodePtr>
NetworkBuilder::getResultUpstreamNodes() const
{
    return getUpstreamNodes(getResultNodes(), this);
}

std::vector<NodePtr>
NetworkBuilder::getUpstreamNodes(std::vector<NodePtr> nodes,
                                 const NodeCollection* group)
{
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const NodePtr node = nodes[i];
        const int nInputs = node->getNInputs();
        for (int input = 0; input < nInputs; ++input) {
            // getInput() follows a Group's typed input out to what feeds the Group; the connector
            // itself is what the Group's code reads.
            NodePtr upstream = node->getRealInput(input);
            if (!networkPortsOf(upstream)) {
                upstream = node->getInput(input);
            }
            if (!upstream || (upstream->getGroup().get() != group) || (std::find(nodes.begin(), nodes.end(), upstream) != nodes.end())) {
                continue;
            }
            nodes.push_back(upstream);
        }
    }

    return nodes;
}

std::vector<NodePtr>
NetworkBuilder::getNestedResultUpstreamNodes() const
{
    std::vector<NodePtr> nodes = getResultUpstreamNodes();

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const NetworkBuilder* nested = dynamic_cast<const NetworkBuilder*>(nodes[i]->getEffectInstance().get());
        if (!nested || (nested == this)) {
            continue;
        }
        for (const NodePtr& inner : nested->getResultUpstreamNodes()) {
            if (std::find(nodes.begin(), nodes.end(), inner) == nodes.end()) {
                nodes.push_back(inner);
            }
        }
    }

    return nodes;
}

void
NetworkBuilder::appendNodeContentHash(ContentHasher& h) const
{
    // The result's hash folds in every node it reads from but not their names, which name what
    // the builder makes from them.
    const std::vector<NodePtr> nodes = getResultUpstreamNodes();

    const std::vector<NodePtr> results = getResultNodes();

    h.appendBool(!nodes.empty());
    if (nodes.empty()) {
        return;
    }
    for (const NodePtr& result : results) {
        h.appendU64(result->getStoredContentHash());
    }
    h.appendU64(nodes.size());
    for (const NodePtr& node : nodes) {
        h.appendString(node->getScriptName_mt_safe());
    }
}

void
NetworkBuilder::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    for (const NodePtr& result : getResultNodes()) {
        sources->push_back(result);
    }
}

void
NetworkBuilder::appendHashLeafDependents(std::vector<NodePtr>* /*leaves*/) const
{
}

bool
NetworkBuilder::isIdentity(double time,
                           const RenderScale& /*scale*/,
                           const RectI& /*roi*/,
                           ViewIdx view,
                           double* inputTime,
                           ViewIdx* inputView,
                           int* inputNb)
{
    *inputTime = time;
    *inputView = view;
    *inputNb = -1;

    return false;
}

bool
NetworkBuilder::holdsActiveNodeOf(const std::string& pluginId) const
{
    for (const NodePtr& node : getNodes()) {
        if (node && node->isActivated() && !node->isBeingDestroyed() && (node->getPluginID() == pluginId)) {
            return true;
        }
    }

    return false;
}

bool
NetworkBuilder::refusesNewNode(const std::string& pluginId,
                               std::string* reason) const
{
    const bool group = acceptsGroupConnectors();
    std::string why;

    if (pluginId == PLUGINID_NATRON_INPUT) {
        // A stock Input carries no port type, so a Group's typed inputs would lose theirs.
        if (group) {
            why = "A Group takes its inputs through Group Input nodes, not Input nodes.";
        } else if ((getGraphInputCount() > 0) && !takesInputsBesideGraphInputs()) {
            why = "This graph takes its inputs through its Input nodes and has no room for another.";
        } else if (supportsTarget(kCurveNetTarget)) {
            why = "A curve network takes no image input.";
        }
    } else if (pluginId == PLUGINID_NATRON_VIEWER) {
        if (getGraphViewer()) {
            why = "This graph holds one Viewer; connect it to the node to show instead.";
        }
    } else if (const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId)) {
        if (!hostsKernelContextOf(pluginId)) {
            why = layout->label + " nodes of another kind of kernel graph cannot be created in this one.";
        } else if (supportsTarget(kCurveNetTarget) && !hostsPlugin(pluginId)) {
            why = "A curve network holds curve nodes only, not " + layout->label + " nodes.";
        } else if (!supportsTarget(kCurveNetTarget) && !hostsPlugin(pluginId)
                   && std::find(layout->targets.begin(), layout->targets.end(), std::string(kCurveNetTarget)) != layout->targets.end()) {
            why = "Curve nodes belong inside a curve network only, not " + getPluginLabel() + " graphs.";
        } else if (layout->graphInput && (countGraphInputs() >= getGraphInputCount())) {
            why = "This graph holds " + std::to_string(getGraphInputCount()) + " " + layout->label + " nodes, one for each of its inputs.";
        } else if (layout->groupConnector && !group) {
            why = layout->label + " nodes belong inside a Group only.";
        } else if (layout->builderResult && group) {
            // A Group's result is its Group Outputs; nothing would read this node.
            why = "A Group passes its result on through Group Output nodes, not " + layout->label + " nodes.";
        } else if (layout->builderResult && !acceptsResultPlugin(pluginId)) {
            why = "This " + getPluginLabel() + " takes its own kind of " + layout->label + " node, not this one.";
        } else if (layout->builderResult && getResultNode()) {
            why = "A builder holds one " + layout->label + " node.";
        } else if (layout->builderUnique && holdsActiveNodeOf(pluginId)) {
            why = "A " + getPluginLabel() + " holds one " + layout->label + " node.";
        }
    } else if (!hostTargetsOf(pluginId).empty() && !isHostedHere(pluginId)) {
        why = "That node cannot be created inside a " + getPluginLabel() + ".";
    } else if ((group || supportsTarget(kKernelTarget)) && isUnnestedBuilder(pluginId)) {
        // Kernel graphs compile whole into their owner and Groups author into their builder's
        // network, so neither can hold a separate builder.
        why = "Only Groups can be created inside this graph, not other builders.";
    } else if (supportsTarget(kCurveNetTarget) && isUnnestedBuilder(pluginId) && !isHostedHere(pluginId)) {
        why = "A curve network cannot be created inside another one.";
    }
    if (why.empty()) {
        return false;
    }
    if (reason) {
        *reason = why;
    }

    return true;
}

NodePtr
NetworkBuilder::getGraphViewer() const
{
    NodesList nodes;

    getActiveNodes(&nodes);
    for (const NodePtr& node : nodes) {
        if (node->isEffectViewer()) {
            return node;
        }
    }

    return NodePtr();
}

NodePtr
NetworkBuilder::createGraphViewer(const NodePtr& viewed)
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    const AppInstancePtr app = getApp();
    if (!graph || !app || !acceptsPlugin(PLUGINID_NATRON_VIEWER)) {
        return NodePtr();
    }
    if (const NodePtr existing = getGraphViewer()) {
        return existing;
    }
    CreateNodeArgs args(PLUGINID_NATRON_VIEWER, graph);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    const NodePtr viewer = app->createNode(args);
    if (!viewer || !viewed) {
        return viewer;
    }
    double x = 0.;
    double y = 0.;
    double width = 0.;
    double height = 0.;
    viewed->getPosition(&x, &y);
    viewed->getSize(&width, &height);
    viewer->setPosition(x, y + height + 100.);
    ignore_result(viewer->connectInput(viewed, 0));

    return viewer;
}

bool
NetworkBuilder::isUserDeletable(const NodePtr& node)
{
    if (!node) {
        return true;
    }
    if (const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get())) {
        return network->isUserDeletable();
    }
    // A builder keeps the Viewer it was made with, so that its nodes can always be looked at.
    if (node->isEffectViewer()) {
        return !dynamic_cast<const NetworkBuilder*>(node->getGroup().get());
    }

    return true;
}

std::vector<KnobIPtr>
NetworkBuilder::getConnectableParameters(const KnobIPtr& knob) const
{
    std::vector<KnobIPtr> parameters;

    if (!knob) {
        return parameters;
    }
    const KnobChoice* choice = dynamic_cast<const KnobChoice*>(knob.get());
    std::vector<std::string> entries;
    if (choice) {
        for (const ChoiceOption& option : choice->getEntries_mt_safe()) {
            entries.push_back(option.id);
        }
    }
    for (const KnobIPtr& candidate : getKnobs_mt_safe()) {
        if (!candidate->isUserKnob() || (candidate == knob) || (candidate->typeName() != knob->typeName()) || (candidate->getDimension() != knob->getDimension())) {
            continue;
        }
        if (choice) {
            const KnobChoice* candidateChoice = dynamic_cast<const KnobChoice*>(candidate.get());
            std::vector<std::string> candidateEntries;
            if (candidateChoice) {
                for (const ChoiceOption& option : candidateChoice->getEntries_mt_safe()) {
                    candidateEntries.push_back(option.id);
                }
            }
            if (candidateEntries != entries) {
                continue;
            }
        }
        parameters.push_back(candidate);
    }

    return parameters;
}

void
NetworkBuilder::registerBuilderPlugin(const std::string& pluginId,
                                      const std::vector<std::string>& targets,
                                      bool inNetworkMenu,
                                      const std::vector<std::string>& hostTargets)
{
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    registry.targets[pluginId] = targets;
    if (hostTargets.empty()) {
        registry.hostTargets.erase(pluginId);
    } else {
        registry.hostTargets[pluginId] = hostTargets;
    }
    std::vector<std::string>& listed = registry.inNetworkMenu;
    const std::vector<std::string>::iterator found = std::find(listed.begin(), listed.end(), pluginId);
    if (inNetworkMenu && (found == listed.end())) {
        listed.push_back(pluginId);
    } else if (!inNetworkMenu && (found != listed.end())) {
        listed.erase(found);
    }
}

std::vector<std::pair<std::string, std::vector<std::string>>>
NetworkBuilder::networkMenuPlugins()
{
    std::vector<std::pair<std::string, std::vector<std::string>>> plugins = NetworkNode::registeredPlugins();
    plugins.erase(std::remove_if(plugins.begin(), plugins.end(), [](const std::pair<std::string, std::vector<std::string>>& registered) {
                      const NetworkNodeLayout* layout = NetworkNode::findLayout(registered.first);

                      return layout && layout->unlisted;
                  }),
                  plugins.end());
    BuilderRegistry& registry = builderRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    for (const std::string& pluginId : registry.inNetworkMenu) {
        const std::map<std::string, std::vector<std::string>>::const_iterator found = registry.targets.find(pluginId);
        if (found != registry.targets.end()) {
            plugins.push_back(*found);
        }
    }
    for (const std::pair<const std::string, std::vector<std::string>>& hosted : registry.hostTargets) {
        plugins.push_back(hosted);
    }

    return plugins;
}

NATRON_NAMESPACE_EXIT
