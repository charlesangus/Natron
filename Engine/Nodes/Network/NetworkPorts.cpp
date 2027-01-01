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

#include "NetworkPorts.h"

#include <algorithm>
#include <set>
#include <utility>

#include <QCoreApplication>
#include <QString>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The inputs of the network nodes reading node, as (reader, input label), through Dots. With a
// source, the inputs that read source, which node is or passes on.
void
collectReaders(const NodePtr& node,
               std::set<const Node*>& visited,
               std::vector<std::pair<NodePtr, std::string>>& readers,
               const NodePtr& source = NodePtr())
{
    if (!visited.insert(node.get()).second) {
        return;
    }
    for (const NodeWPtr& weak : node->getOutputs()) {
        const NodePtr reader = weak.lock();
        if (!reader) {
            continue;
        }
        if (reader->getPluginID() == PLUGINID_NATRON_DOT) {
            collectReaders(reader, visited, readers, source);
            continue;
        }
        const NetworkPorts* ports = networkPortsOf(reader);
        if (!ports) {
            continue;
        }
        const std::vector<std::string> labels = ports->getPorts();
        for (int i = 0; i < (int)labels.size(); ++i) {
            if (networkInputOf(*reader, i) == (source ? source : node)) {
                readers.emplace_back(reader, labels[i]);
            }
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

NetworkPorts::~NetworkPorts()
{
}

NodePtr
networkThroughDots(NodePtr node)
{
    // Not getInput(): it would follow an Input of the builder out to what feeds the builder.
    while (node && (node->getPluginID() == PLUGINID_NATRON_DOT)) {
        node = node->getRealInput(0);
    }

    return node;
}

NodePtr
networkInputOf(const Node& node,
               int inputNb)
{
    return networkThroughDots(node.getRealInput(inputNb));
}

NetworkPorts*
networkPortsOf(EffectInstance* effect)
{
    return dynamic_cast<NetworkPorts*>(effect);
}

const NetworkPorts*
networkPortsOf(const EffectInstance* effect)
{
    return dynamic_cast<const NetworkPorts*>(effect);
}

NetworkPorts*
networkPortsOf(const NodePtr& node)
{
    return node ? networkPortsOf(node->getEffectInstance().get()) : nullptr;
}

bool
NetworkPorts::isWholeNodeInput(const std::string& inputLabel) const
{
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), inputLabel);
    const std::optional<PortDescriptor> descriptor = (port != ports.end()) ? getInputPortDescriptor((int)(port - ports.begin())) : std::optional<PortDescriptor>();

    return descriptor && descriptor->wholeNode;
}

const OutputPortDescriptor*
NetworkPorts::findOutput(const std::string& name) const
{
    const std::vector<OutputPortDescriptor>& outputs = getOutputPorts();

    if (name.empty()) {
        return outputs.empty() ? nullptr : &outputs.front();
    }
    for (const OutputPortDescriptor& output : outputs) {
        if (output.name == name) {
            return &output;
        }
    }

    return nullptr;
}

const std::vector<OutputPortDescriptor>&
NetworkPorts::getRetypedOutputs(const std::string& /*outputName*/) const
{
    static const std::vector<OutputPortDescriptor> none;

    return none;
}

std::vector<std::pair<NodePtr, std::string>>
NetworkPorts::getReaders() const
{
    std::vector<std::pair<NodePtr, std::string>> readers;
    std::set<const Node*> visited;

    if (const NodePtr node = getPortsNode()) {
        collectReaders(node, visited, readers, node);
    }

    return readers;
}

std::map<std::string, std::string>
NetworkPorts::getInputOutputs() const
{
    std::map<std::string, std::string> ret;
    KnobStringPtr knob = getInputOutputsKnob();

    if (!knob) {
        return ret;
    }
    for (const std::string& entry : networkSplitPorts(knob->getValue())) {
        const std::size_t eq = entry.find('=');
        if ((eq != std::string::npos) && (eq > 0)) {
            ret[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
    }

    return ret;
}

std::string
NetworkPorts::getOutputForInput(const std::string& inputLabel) const
{
    const std::map<std::string, std::string> outputs = getInputOutputs();
    const std::map<std::string, std::string>::const_iterator it = outputs.find(inputLabel);

    return (it == outputs.end()) ? std::string() : it->second;
}

void
NetworkPorts::setInputOutputs(const std::map<std::string, std::string>& outputs)
{
    std::vector<std::string> entries;

    for (const auto& entry : outputs) {
        entries.push_back(entry.first + "=" + entry.second);
    }
    KnobStringPtr knob = getInputOutputsKnob();
    const std::string text = networkJoinPorts(entries);
    if (knob && (knob->getValue() != text)) {
        knob->setValue(text);
    }
}

void
NetworkPorts::setOutputForInput(const std::string& inputLabel,
                                const std::string& outputName)
{
    std::map<std::string, std::string> outputs = getInputOutputs();

    if (outputName.empty()) {
        outputs.erase(inputLabel);
    } else {
        outputs[inputLabel] = outputName;
    }
    setInputOutputs(outputs);
}

bool
NetworkPorts::acceptsOutputForInput(const std::string& inputLabel,
                                    const std::string& outputName) const
{
    const NodePtr node = getPortsNode();
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), inputLabel);

    if (!node || (port == ports.end())) {
        return false;
    }
    if (outputName.empty()) {
        return true;
    }
    if (isWholeNodeInput(inputLabel)) {
        return false;
    }
    const NetworkPorts* upstream = networkPortsOf(networkInputOf(*node, (int)(port - ports.begin())));

    return !upstream || (checkConnection(*upstream, outputName, *this, inputLabel) == eConnectionOk);
}

void
NetworkPorts::pruneInputOutputs()
{
    const std::vector<std::string> ports = getPorts();
    const std::map<std::string, std::string> outputs = getInputOutputs();
    std::map<std::string, std::string> kept;

    for (const auto& entry : outputs) {
        if (std::find(ports.begin(), ports.end(), entry.first) != ports.end()) {
            kept.insert(entry);
        }
    }
    for (std::map<std::string, NodeWPtr>::iterator it = _portUpstreams.begin(); it != _portUpstreams.end();) {
        if (std::find(ports.begin(), ports.end(), it->first) == ports.end()) {
            it = _portUpstreams.erase(it);
        } else {
            ++it;
        }
    }
    if (kept.size() != outputs.size()) {
        setInputOutputs(kept);
    }
}

bool
NetworkPorts::detectPortRename(const std::vector<std::string>& before,
                               const std::vector<std::string>& after,
                               std::string* from,
                               std::string* to)
{
    if (before.size() != after.size()) {
        return false;
    }
    int changed = -1;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (before[i] == after[i]) {
            continue;
        }
        if (changed >= 0) {
            return false;
        }
        changed = (int)i;
    }
    if ((changed < 0) || (std::find(before.begin(), before.end(), after[changed]) != before.end())
        || (std::find(after.begin(), after.end(), before[changed]) != after.end())) {
        return false;
    }
    *from = before[changed];
    *to = after[changed];

    return true;
}

void
NetworkPorts::renamePortEntry(const std::string& from,
                              const std::string& to)
{
    if (from == to) {
        return;
    }
    std::map<std::string, std::string> outputs = getInputOutputs();
    const std::map<std::string, std::string>::iterator entry = outputs.find(from);
    if ((entry != outputs.end()) && !outputs.count(to)) {
        const std::string output = entry->second;
        outputs.erase(entry);
        outputs[to] = output;
        setInputOutputs(outputs);
    }
    const std::map<std::string, NodeWPtr>::iterator upstream = _portUpstreams.find(from);
    if (upstream != _portUpstreams.end()) {
        const NodeWPtr node = upstream->second;
        _portUpstreams.erase(upstream);
        _portUpstreams[to] = node;
    }
}

void
NetworkPorts::noteOutputsChanged(const std::vector<std::string>& before,
                                 const std::vector<std::string>& after)
{
    const NodePtr node = getPortsNode();
    std::string from;
    std::string to;
    const bool renamed = detectPortRename(before, after, &from, &to);

    if (!node || (before == after)) {
        return;
    }
    std::set<const Node*> visited;
    std::vector<std::pair<NodePtr, std::string>> readers;
    collectReaders(node, visited, readers);
    for (const std::pair<NodePtr, std::string>& reader : readers) {
        NetworkPorts* ports = networkPortsOf(reader.first);
        const std::string output = ports ? ports->getOutputForInput(reader.second) : std::string();
        if (output.empty()) {
            continue;
        }
        if (renamed) {
            if (output == from) {
                ports->setOutputForInput(reader.second, to);
            }
        } else if ((std::find(before.begin(), before.end(), output) != before.end())
                   && (std::find(after.begin(), after.end(), output) == after.end())) {
            ports->setOutputForInput(reader.second, std::string());
        }
    }
}

void
NetworkPorts::noteInputConnected(int inputNb)
{
    // A load or a paste connects inputs without calling onInputChanged(), so the upstream node is
    // recorded here too: a later connection to another node must then drop the output name.
    const std::vector<std::string> ports = getPorts();
    const NodePtr node = getPortsNode();
    const NodePtr input = (node && (inputNb >= 0) && (inputNb < (int)ports.size())) ? networkInputOf(*node, inputNb) : NodePtr();

    if (input && !_portUpstreams.count(ports[inputNb])) {
        _portUpstreams[ports[inputNb]] = input;
    }
}

void
NetworkPorts::noteInputChanged(int inputNb)
{
    const std::vector<std::string> ports = getPorts();

    if ((inputNb < 0) || (inputNb >= (int)ports.size())) {
        return;
    }
    const NodePtr node = getPortsNode();
    const NodePtr input = node ? networkInputOf(*node, inputNb) : NodePtr();
    // A disconnect keeps the name: deleting the upstream node disconnects the input, and undoing
    // the delete reconnects the same node, which must read the same output again.
    if (!input) {
        return;
    }
    const std::string& label = ports[inputNb];
    const std::map<std::string, NodeWPtr>::const_iterator previous = _portUpstreams.find(label);
    const bool otherUpstream = (previous != _portUpstreams.end()) && (previous->second.lock() != input);
    _portUpstreams[label] = input;
    const std::string output = getOutputForInput(label);
    if (output.empty()) {
        return;
    }
    const NetworkPorts* upstream = networkPortsOf(input->getEffectInstance().get());
    // A missing node's outputs are unknown, so the name its reader saved is kept for the day
    // the node is back.
    const bool missingUpstream = dynamic_cast<const MissingPluginNode*>(input->getEffectInstance().get()) != NULL;
    // A loader or a paste connects inputs one at a time after all their names are set, with no
    // previous upstream, so only the changed input's entry is checked.
    if (otherUpstream || (!upstream && !missingUpstream) || (upstream && !upstream->findOutput(output))) {
        setOutputForInput(label, std::string());
    }
}

NetworkPorts::ConnectionCheckEnum
NetworkPorts::checkConnection(const NetworkPorts& upstream,
                              const std::string& outputName,
                              const NetworkPorts& downstream,
                              const std::string& inputLabel,
                              std::string* reason)
{
    if (portTargetsShared(upstream.getPortTargets(), downstream.getPortTargets()) && downstream.isWholeNodeInput(inputLabel)) {
        const ConnectionCheckEnum check = outputName.empty() ? eConnectionOk : eConnectionNoSuchOutput;
        if (reason) {
            *reason = connectionCheckReason(check);
        }

        return check;
    }
    const OutputPortDescriptor* output = upstream.findOutput(outputName);

    if (!output) {
        const ConnectionCheckEnum check = portTargetsShared(upstream.getPortTargets(), downstream.getPortTargets()) ? eConnectionNoSuchOutput : eConnectionNoCommonTarget;
        if (reason) {
            *reason = connectionCheckReason(check);
        }

        return check;
    }
    const ConnectionCheckEnum check = checkOutputConnection(upstream, *output, downstream, inputLabel, reason);
    if ((check != eConnectionTypeMismatch) && (check != eConnectionImageOnly)) {
        return check;
    }
    for (const OutputPortDescriptor& retyped : upstream.getRetypedOutputs(output->name)) {
        if (checkOutputConnection(upstream, retyped, downstream, inputLabel) == eConnectionOk) {
            if (reason) {
                reason->clear();
            }

            return eConnectionOk;
        }
    }

    return check;
}

NetworkPorts::ConnectionCheckEnum
NetworkPorts::checkOutputConnection(const NetworkPorts& upstream,
                                    const OutputPortDescriptor& output,
                                    const NetworkPorts& downstream,
                                    const std::string& inputLabel,
                                    std::string* reason)
{
    ConnectionCheckEnum check = eConnectionOk;
    std::string why;

    const std::vector<std::string> ports = downstream.getPorts();
    if (!portTargetsShared(upstream.getPortTargets(), downstream.getPortTargets())) {
        check = eConnectionNoCommonTarget;
    } else if (std::find(ports.begin(), ports.end(), inputLabel) == ports.end()) {
        check = eConnectionNoSuchInput;
    } else {
        check = downstream.checkPortInput(inputLabel, upstream.getPortTargets(), output, &why);
        if ((check == eConnectionImageOnly) && upstream.outputCarriesImagePath(output)) {
            check = downstream.checkImagePortInput(inputLabel, upstream.getPortTargets(), output, &why);
        }
    }
    if (reason) {
        *reason = (check == eConnectionTypeMismatch) ? why : connectionCheckReason(check);
    }

    return check;
}

NetworkPorts::ConnectionCheckEnum
NetworkPorts::checkInputConnection(const NodePtr& upstream,
                                   const Node& downstream,
                                   int inputNb,
                                   std::string* reason)
{
    const NodePtr source = networkThroughDots(upstream);
    const NetworkPorts* from = source ? networkPortsOf(source->getEffectInstance().get()) : nullptr;
    const NetworkPorts* to = networkPortsOf(downstream.getEffectInstance().get());

    if (!to) {
        return eConnectionOk;
    }
    if (!from) {
        const ConnectionCheckEnum check = source ? to->checkGroupInputConnection(*source, inputNb) : eConnectionOk;
        if (reason) {
            *reason = connectionCheckReason(check);
        }

        return check;
    }
    const std::vector<std::string> ports = to->getPorts();
    if ((inputNb < 0) || (inputNb >= (int)ports.size())) {
        if (reason) {
            *reason = connectionCheckReason(eConnectionNoSuchInput);
        }

        return eConnectionNoSuchInput;
    }
    // The output noteInputChanged() leaves in place once the connection is made.
    const std::string& label = ports[inputNb];
    std::string output = to->getOutputForInput(label);
    const std::map<std::string, NodeWPtr>::const_iterator previous = to->_portUpstreams.find(label);
    const bool otherUpstream = (previous != to->_portUpstreams.end()) && (previous->second.lock() != source);
    if (!output.empty() && (otherUpstream || !from->findOutput(output) || to->isWholeNodeInput(label))) {
        output.clear();
    }

    return checkConnection(*from, output, *to, label, reason);
}

bool
NetworkPorts::canConnectPort(int inputNb,
                             const NodePtr& upstream,
                             const std::string& outputName,
                             std::string* reason) const
{
    NodePtr node = getPortsNode();
    const std::vector<std::string> ports = getPorts();

    if (!node || (inputNb < 0) || (inputNb >= (int)ports.size())) {
        if (reason) {
            *reason = connectionCheckReason(eConnectionNoSuchInput);
        }

        return false;
    }
    if (!upstream) {
        return true;
    }
    const NodePtr source = networkThroughDots(upstream);
    const NetworkPorts* from = source ? networkPortsOf(source->getEffectInstance().get()) : nullptr;
    if (from && (checkConnection(*from, outputName, *this, ports[inputNb], reason) != eConnectionOk)) {
        return false;
    }
    if (!from && source) {
        const ConnectionCheckEnum check = checkGroupInputConnection(*source, inputNb);
        if (check != eConnectionOk) {
            if (reason) {
                *reason = connectionCheckReason(check);
            }

            return false;
        }
    }
    if (!node->checkIfConnectingInputIsOk(upstream.get())) {
        if (reason) {
            *reason = QCoreApplication::translate("NetworkNode", "it would make a cycle").toStdString();
        }

        return false;
    }

    return true;
}

bool
NetworkPorts::connectPort(int inputNb,
                          const NodePtr& upstream,
                          const std::string& outputName,
                          std::string* reason)
{
    if (!canConnectPort(inputNb, upstream, outputName, reason)) {
        return false;
    }
    NodePtr node = getPortsNode();
    const std::string label = getPorts()[inputNb];
    const NodePtr current = node->getRealInput(inputNb);

    if (!upstream) {
        if (current) {
            node->disconnectInput(inputNb);
        }
        setOutputForInput(label, outputName);

        return true;
    }
    // Recorded first so that neither the check connecting makes nor noteInputChanged() takes
    // upstream for a new node and drops the name.
    const std::map<std::string, NodeWPtr>::const_iterator previous = _portUpstreams.find(label);
    const bool hadPrevious = (previous != _portUpstreams.end());
    const NodeWPtr previousUpstream = hadPrevious ? previous->second : NodeWPtr();
    const std::string previousOutput = getOutputForInput(label);
    _portUpstreams[label] = networkThroughDots(upstream);
    setOutputForInput(label, outputName);
    const bool connected = current ? node->replaceInput(upstream, inputNb) : node->connectInput(upstream, inputNb);
    if (!connected) {
        if (hadPrevious) {
            _portUpstreams[label] = previousUpstream;
        } else {
            _portUpstreams.erase(label);
        }
        setOutputForInput(label, previousOutput);
        if (reason) {
            *reason = QCoreApplication::translate("NetworkNode", "the input refused the connection").toStdString();
        }

        return false;
    }

    return true;
}

std::string
NetworkPorts::connectionCheckReason(ConnectionCheckEnum check)
{
    switch (check) {
    case eConnectionOk:
        break;
    case eConnectionNoCommonTarget:
        return portNoSharedTargetReason();
    case eConnectionNoSuchOutput:
        return QCoreApplication::translate("NetworkNode", "the upstream node has no such output").toStdString();
    case eConnectionNoSuchInput:
        return QCoreApplication::translate("NetworkNode", "the input is not a port").toStdString();
    case eConnectionTypeMismatch:
        return QCoreApplication::translate("NetworkNode", "the output's type does not convert to the port's").toStdString();
    case eConnectionImageOnly:
        return QCoreApplication::translate("NetworkNode", "the port takes an image, through an Input of the builder").toStdString();
    case eConnectionNotAnImage:
        return QCoreApplication::translate("NetworkNode", "an Input of the builder carries an image, which only an image file port takes").toStdString();
    }

    return std::string();
}

void
NetworkOutputList::set(std::vector<OutputPortDescriptor> outputs)
{
    const std::vector<OutputPortDescriptor>* current = get();
    if (current && (*current == outputs)) {
        return;
    }
    _history.push_back(std::make_unique<const std::vector<OutputPortDescriptor>>(std::move(outputs)));
    _current.store(_history.back().get(), std::memory_order_release);
}

NATRON_NAMESPACE_EXIT
