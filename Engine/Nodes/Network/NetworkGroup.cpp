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

#include "NetworkGroup.h"

#include <algorithm>
#include <set>
#include <utility>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

bool
orderLess(int a,
          int b)
{
    // A connector without a key comes after every keyed one.
    if (a < 0) {
        return false;
    }

    return (b < 0) || (a < b);
}

std::atomic<U64> gConnectorScanVisits(0);

NATRON_NAMESPACE_ANONYMOUS_EXIT

NetworkGroup::PortBatch::PortBatch(const NodePtr& groupNode)
    : _node(groupNode)
    , _begun(false)
{
    NetworkGroup* group = groupNode ? dynamic_cast<NetworkGroup*>(groupNode->getEffectInstance().get()) : nullptr;

    if (group) {
        group->beginPortBatch();
        _begun = true;
    }
}

NetworkGroup::PortBatch::~PortBatch()
{
    const NodePtr node = _node.lock();
    NetworkGroup* group = (_begun && node) ? dynamic_cast<NetworkGroup*>(node->getEffectInstance().get()) : nullptr;

    if (group) {
        group->endPortBatch();
    }
}

void
NetworkGroup::beginPortBatch()
{
    ++_portBatchDepth;
}

void
NetworkGroup::endPortBatch()
{
    if ((_portBatchDepth <= 0) || (--_portBatchDepth > 0)) {
        return;
    }
    runPendingPortWork();
    onPortBatchEnded();
}

void
NetworkGroup::flushPortBatch()
{
    if (isBatchingPorts()) {
        runPendingPortWork();
    }
}

void
NetworkGroup::runPendingPortWork()
{
    assignPendingOutputOrders();
    const NodePtr renamed = _pendingNameChange.lock();
    const bool pending = _portsPending || renamed;
    const bool edited = _portsEditedPending;
    _pendingNameChange.reset();
    _portsPending = false;
    _portsEditedPending = false;
    if (!pending) {
        return;
    }
    if (renamed) {
        // As notifyNodeNameChanged() does: the renames are recorded before the base rebuilds the inputs.
        if (edited) {
            rebuildGroupPorts(true);
        }
        NetworkBuilder::notifyNodeNameChanged(renamed);
        rebuildGroupPorts(false);

        return;
    }
    rebuildGroupPorts(edited);
}

U64
NetworkGroup::getConnectorScanVisitCount()
{
    return gConnectorScanVisits.load();
}

NetworkGroupConnector::~NetworkGroupConnector()
{
}

NetworkGroup::NetworkGroup(const NodePtr& node,
                           const std::vector<std::string>& targets)
    : NetworkBuilder(node, targets)
    , NetworkPorts()
    , _inputOutputs()
{
}

NetworkGroup::~NetworkGroup()
{
}

NetworkGroup*
NetworkGroup::enclosingGroupOf(const NodePtr& node)
{
    return node ? dynamic_cast<NetworkGroup*>(node->getGroup().get()) : nullptr;
}

NetworkGroupConnector*
NetworkGroup::connectorOf(const NodePtr& node)
{
    return node ? dynamic_cast<NetworkGroupConnector*>(node->getEffectInstance().get()) : nullptr;
}

void
NetworkGroup::initializeKnobs()
{
    NetworkBuilder::initializeKnobs();

    KnobStringPtr inputOutputs = AppManager::createKnob<KnobString>(this, tr("Input Outputs"));
    inputOutputs->setName(kNetworkNodeParamInputOutputs);
    inputOutputs->setAnimationEnabled(false);
    inputOutputs->setEvaluateOnChange(false);
    inputOutputs->setSecret(true);
    if (KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(NATRON_PARAMETER_PAGE_NAME_EXTRA))) {
        page->addKnob(inputOutputs);
    }
    _inputOutputs = inputOutputs;
}

void
NetworkGroup::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    if (onMainThread()) {
        refreshGroupPorts();
    }
}

KnobStringPtr
NetworkGroup::getInputOutputsKnob() const
{
    return _inputOutputs.lock();
}

void
NetworkGroup::onInputChanged(int inputNb)
{
    NetworkBuilder::onInputChanged(inputNb);
    noteInputChanged(inputNb);
}

void
NetworkGroup::onInputConnectionChanged(int inputNb)
{
    NetworkBuilder::onInputConnectionChanged(inputNb);
    noteInputConnected(inputNb);
}

bool
NetworkGroup::isResultNode(const NetworkNode& node) const
{
    const NetworkGroupConnector* connector = dynamic_cast<const NetworkGroupConnector*>(&node);

    return connector && connector->isGroupOutputPort();
}

std::vector<NodePtr>
NetworkGroup::getGroupOutputNodes() const
{
    std::vector<std::pair<int, NodePtr>> keyed;
    NodesList nodes;

    getActiveNodes(&nodes);
    gConnectorScanVisits += nodes.size();
    for (const NodePtr& node : nodes) {
        const NetworkGroupConnector* output = connectorOf(node);
        if (output && output->isGroupOutputPort()) {
            keyed.emplace_back(output->getOutputOrder(), node);
        }
    }
    std::stable_sort(keyed.begin(), keyed.end(), [](const std::pair<int, NodePtr>& a, const std::pair<int, NodePtr>& b) {
        return orderLess(a.first, b.first);
    });
    std::vector<NodePtr> ret;
    for (const std::pair<int, NodePtr>& entry : keyed) {
        ret.push_back(entry.second);
    }

    return ret;
}

NetworkGroupConnector*
NetworkGroup::getGroupInputPortConnector(int inputNb) const
{
    NetworkGroupConnector* connector = connectorOf(getGroupInputNode(inputNb));

    return (connector && !connector->isGroupOutputPort()) ? connector : nullptr;
}

int
NetworkGroup::getGroupInputIndex(const NodePtr& connector) const
{
    const NodePtr node = getNode();
    const int nInputs = node ? node->getNInputs() : 0;

    for (int i = 0; connector && (i < nInputs); ++i) {
        if (getGroupInputNode(i) == connector) {
            return i;
        }
    }

    return -1;
}

std::string
NetworkGroup::getInputLabel(int inputNb) const
{
    const NodePtr node = getGroupInputNode(inputNb);
    const NetworkGroupConnector* connector = (node && node->isActivated()) ? connectorOf(node) : nullptr;
    const std::string name = (connector && !connector->isGroupOutputPort()) ? connector->getPortName() : std::string();

    return name.empty() ? NetworkBuilder::getInputLabel(inputNb) : name;
}

OutputPortDescriptor
NetworkGroup::describeOutputPort(const std::string& name,
                                 const std::string& type) const
{
    OutputPortDescriptor output;
    output.name = name;
    output.type = type;
    output.typeClass = getPortTypeClass(type);

    return output;
}

OutputPortDescriptor
NetworkGroup::describeGroupOutput(const NetworkGroupConnector& connector) const
{
    return describeOutputPort(connector.getEffectivePortName(), connector.getPortType());
}

std::vector<std::string>
NetworkGroup::getInputPortTargets(int /*inputNb*/) const
{
    return getTargets();
}

void
NetworkGroup::setOutputPorts(std::vector<OutputPortDescriptor> outputs)
{
    _outputs.set(std::move(outputs));
}

void
NetworkGroup::refreshGroupPorts(bool portsEdited)
{
    if (isBatchingPorts()) {
        _portsPending = true;
        _portsEditedPending = _portsEditedPending || portsEdited;

        return;
    }
    rebuildGroupPorts(portsEdited);
}

void
NetworkGroup::rebuildGroupPorts(bool portsEdited)
{
    std::vector<OutputPortDescriptor> outputs;
    std::vector<std::string> outputNames;

    for (const NodePtr& node : getGroupOutputNodes()) {
        const NetworkGroupConnector* connector = connectorOf(node);
        if (connector) {
            outputs.push_back(describeGroupOutput(*connector));
            outputNames.push_back(outputs.back().name);
        }
    }
    const std::vector<std::string> inputLabels = getPorts();
    std::string from;
    std::string to;
    if (portsEdited && detectPortRename(_inputLabels, inputLabels, &from, &to)) {
        renamePortEntry(from, to);
    }
    const std::vector<std::string> outputsBefore = _outputNames;
    _inputLabels = inputLabels;
    _outputNames = outputNames;
    setOutputPorts(std::move(outputs));
    if (portsEdited) {
        noteOutputsChanged(outputsBefore, outputNames);
    }
    if (const NodePtr node = getNode()) {
        Q_EMIT node->outputsChanged();
    }
}

void
NetworkGroup::onConnectorEdited(const NodePtr& connector,
                                bool portNameEdited)
{
    if (!portNameEdited) {
        refreshGroupPorts();

        return;
    }
    refreshGroupPorts(true);
    const NetworkGroupConnector* port = connectorOf(connector);
    if (port && !port->isGroupOutputPort()) {
        // The Group's input labels are read from its connectors when its inputs are rebuilt.
        notifyNodeNameChanged(connector);
    }
}

std::string
NetworkGroup::getProblem() const
{
    std::string text;
    std::set<std::string> inputs;
    std::set<std::string> outputs;
    std::set<std::string> reported;

    for (const std::string& label : getPorts()) {
        if (!inputs.insert(label).second && reported.insert("i" + label).second) {
            text += (text.empty() ? "" : "\n") + std::string("More than one Group Input is named '") + label + "': give each a different Port Name.";
        }
    }
    for (const NodePtr& node : getGroupOutputNodes()) {
        const NetworkGroupConnector* connector = connectorOf(node);
        const std::string name = connector ? connector->getEffectivePortName() : std::string();
        if (connector && !outputs.insert(name).second && reported.insert("o" + name).second) {
            text += (text.empty() ? "" : "\n") + std::string("More than one Group Output is named '") + name + "': give each a different Port Name.";
        }
    }

    return text;
}

NodePtr
NetworkGroup::getPortsNode() const
{
    return getNode();
}

const std::vector<std::string>&
NetworkGroup::getPortTargets() const
{
    return getTargets();
}

std::vector<std::string>
NetworkGroup::getPorts() const
{
    std::vector<std::string> ports;
    const int count = getNInputs();

    for (int i = 0; i < count; ++i) {
        ports.push_back(getInputLabel(i));
    }

    return ports;
}

std::optional<PortDescriptor>
NetworkGroup::getInputPortDescriptor(int inputNb) const
{
    const NetworkGroupConnector* connector = getGroupInputPortConnector(inputNb);

    if (!connector) {
        return std::nullopt;
    }
    PortDescriptor port;
    port.attribute = getInputLabel(inputNb);
    port.type = connector->getPortType();
    port.typeClass = getPortTypeClass(port.type);
    port.shown = true;
    port.varying = true;

    return port;
}

const std::vector<OutputPortDescriptor>&
NetworkGroup::getOutputPorts() const
{
    static const std::vector<OutputPortDescriptor> none;
    const std::vector<OutputPortDescriptor>* current = _outputs.get();

    return current ? *current : none;
}

NetworkPorts::ConnectionCheckEnum
NetworkGroup::checkPortInput(const std::string& inputLabel,
                             const std::vector<std::string>& outputTargets,
                             const OutputPortDescriptor& output,
                             std::string* reason) const
{
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), inputLabel);
    const std::optional<PortDescriptor> port = (it == ports.end()) ? std::nullopt : getInputPortDescriptor((int)(it - ports.begin()));

    if (!port) {
        return eConnectionNoSuchInput;
    }
    const std::vector<std::string> inputTargets = getInputPortTargets((int)(it - ports.begin()));
    if (!portTargetsShared(outputTargets, inputTargets)) {
        return eConnectionNoCommonTarget;
    }

    return canConnectPorts(outputTargets, output, inputTargets, *port, reason) ? eConnectionOk : eConnectionTypeMismatch;
}

NetworkPorts::ConnectionCheckEnum
NetworkGroup::checkGroupInputConnection(const Node& source,
                                        int /*inputNb*/) const
{
    return (source.getPluginID() == PLUGINID_NATRON_INPUT) ? eConnectionNotAnImage : eConnectionOk;
}

void
NetworkGroup::assignOutputOrder(const NodePtr& node)
{
    NetworkGroupConnector* output = connectorOf(node);

    if (!output || !output->isGroupOutputPort()) {
        return;
    }
    const int order = output->getOutputOrder();
    int highest = -1;
    bool taken = false;
    NodesList nodes;
    getActiveNodes(&nodes);
    gConnectorScanVisits += nodes.size();
    for (const NodePtr& other : nodes) {
        const NetworkGroupConnector* otherOutput = (other && (other != node)) ? connectorOf(other) : nullptr;
        if (!otherOutput || !otherOutput->isGroupOutputPort()) {
            continue;
        }
        const int otherOrder = otherOutput->getOutputOrder();
        highest = std::max(highest, otherOrder);
        taken = taken || ((order >= 0) && (otherOrder == order));
    }
    if ((order < 0) || taken) {
        output->setOutputOrder(highest + 1);
    }
}

void
NetworkGroup::assignPendingOutputOrders()
{
    if (_pendingOrders.empty()) {
        return;
    }
    std::vector<NetworkGroupConnector*> pending;
    std::set<const NetworkGroupConnector*> held;
    for (const NodeWPtr& weak : _pendingOrders) {
        const NodePtr node = weak.lock();
        NetworkGroupConnector* output = (node && node->isActivated()) ? connectorOf(node) : nullptr;
        if (output && output->isGroupOutputPort() && held.insert(output).second) {
            pending.push_back(output);
        }
    }
    _pendingOrders.clear();
    if (pending.empty()) {
        return;
    }
    std::multiset<int> taken;
    int highest = -1;
    NodesList nodes;
    getActiveNodes(&nodes);
    gConnectorScanVisits += nodes.size();
    for (const NodePtr& node : nodes) {
        const NetworkGroupConnector* output = connectorOf(node);
        if (output && output->isGroupOutputPort() && !held.count(output)) {
            taken.insert(output->getOutputOrder());
            highest = std::max(highest, output->getOutputOrder());
        }
    }
    // In activation order, as each would have been given its key on activation.
    for (NetworkGroupConnector* output : pending) {
        int order = output->getOutputOrder();
        if ((order < 0) || taken.count(order)) {
            order = highest + 1;
            output->setOutputOrder(order);
        }
        taken.insert(order);
        highest = std::max(highest, order);
    }
}

void
NetworkGroup::notifyNodeActivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeActivated(node);
    if (isBatchingPorts()) {
        const NetworkGroupConnector* output = connectorOf(node);
        if (output && output->isGroupOutputPort()) {
            _pendingOrders.push_back(node);
        }
        _portsPending = true;

        return;
    }
    assignOutputOrder(node);
    refreshGroupPorts();
}

void
NetworkGroup::notifyNodeDeactivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeDeactivated(node);
    refreshGroupPorts();
}

void
NetworkGroup::notifyNodeNameChanged(const NodePtr& node)
{
    const NetworkGroupConnector* connector = connectorOf(node);

    if (isBatchingPorts()) {
        const NodePtr held = _pendingNameChange.lock();
        const bool heldInput = held && held->getEffectInstance() && held->getEffectInstance()->isGroupInputConnector();
        if (!heldInput && node) {
            _pendingNameChange = node;
        }
        _portsPending = true;
        _portsEditedPending = _portsEditedPending || (connector && connector->getPortName().empty());

        return;
    }
    // An unnamed connector's port takes the node's label. The rename is recorded before the
    // base rebuilds the inputs, as a Port Name edit does, so the readers keep their outputs.
    if (connector && connector->getPortName().empty()) {
        refreshGroupPorts(true);
    }
    NetworkBuilder::notifyNodeNameChanged(node);
    refreshGroupPorts();
}

NATRON_NAMESPACE_EXIT
