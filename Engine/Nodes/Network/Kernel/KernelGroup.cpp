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

#include "KernelGroup.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";
const char* const kStructureCategory = "Structure";

// The new graph flows left to right, so the output sits right of the input, with room between
// them for a node; without a GUI the input has no size, so a typical width stands in for it.
const double kFallbackNodeWidth = 120.;
const double kInputToOutputGapX = 200.;

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

PortTypeClass
typeClassOf(const std::string& type)
{
    const std::map<std::string, PortTypeClass>::const_iterator it = kernelPortTypeTable().find(type);

    return (it == kernelPortTypeTable().end()) ? PortTypeClass::Custom : it->second;
}

OutputPortDescriptor
outputOf(const std::string& name,
         const std::string& type)
{
    OutputPortDescriptor output;
    output.name = name;
    output.type = type;
    output.typeClass = typeClassOf(type);

    return output;
}

NetworkAttribute
knobAttribute(const std::string& name,
              NetworkKnobKind kind,
              const std::string& hint)
{
    NetworkAttribute attribute;
    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = kControlsPage;
    attribute.knob = kind;
    attribute.port.attribute = name;
    attribute.port.page = kControlsPage;

    return attribute;
}

NetworkAttribute
portNameAttribute(const std::string& hint)
{
    NetworkAttribute attribute = knobAttribute(kKernelGroupParamPortName, NetworkKnobKind::String, hint);
    attribute.defaultText = "";

    return attribute;
}

NetworkAttribute
typeAttribute(const std::string& hint)
{
    NetworkAttribute attribute = knobAttribute(kKernelGroupParamType, NetworkKnobKind::Choice, hint);
    const std::vector<std::string>& types = kernelAttributeTypes();
    const std::vector<std::string>& labels = kernelAttributeTypeLabels();

    for (std::size_t i = 0; i < types.size(); ++i) {
        NetworkChoice choice;
        choice.id = types[i];
        choice.label = (i < labels.size()) ? labels[i] : types[i];
        choice.value = types[i];
        attribute.choices.push_back(choice);
    }

    return attribute;
}

NetworkNodeLayout
connectorLayout(const char* pluginId,
                const char* label,
                const char* description,
                EffectInstance* (*build)(NodePtr))
{
    NetworkNodeLayout layout;

    layout.pluginId = pluginId;
    layout.label = label;
    layout.description = description;
    layout.category = kStructureCategory;
    layout.grouping = std::string(kKernelNodeGroup) + "/" + kStructureCategory;
    layout.targets = { kKernelTarget };
    layout.pages = { kControlsPage };
    layout.buildEffect = build;
    layout.groupConnector = true;

    return layout;
}

NetworkNodeLayout
groupInputLayout()
{
    NetworkNodeLayout layout = connectorLayout(PLUGINID_KERNEL_GROUPINPUT, "Group Input",
                                               "One input of the Group this node is in. Its value output carries what the Group's "
                                               "input reads, converted to its Type.",
                                               &KernelGroupInputNode::BuildEffect);

    layout.attributes.push_back(portNameAttribute("The name of the Group's input; empty names it after this node."));
    layout.attributes.push_back(typeAttribute("The type of the Group's input and of this node's value output."));
    layout.outputs = { outputOf(kKernelValueOutput, "float") };
    for (const std::string& type : kernelAttributeTypes()) {
        layout.possibleOutputs.push_back(outputOf(kKernelValueOutput, type));
    }
    layout.searchAliases = { "input", "parameter", "port" };

    return layout;
}

NetworkNodeLayout
groupOutputLayout()
{
    NetworkNodeLayout layout = connectorLayout(PLUGINID_KERNEL_GROUPOUTPUT, "Group Output",
                                               "One output of the Group this node is in, carrying what its value input reads.",
                                               &KernelGroupOutputNode::BuildEffect);

    layout.attributes.push_back(portNameAttribute("The name of the Group's output; empty names it after this node."));
    layout.attributes.push_back(typeAttribute("The type of the Group's output and of this node's value input."));
    NetworkAttribute value = knobAttribute(kKernelValueOutput, NetworkKnobKind::None, "What the Group's output carries.");
    value.linkable = true;
    value.portOnly = true;
    value.port.type = "float";
    value.port.typeClass = typeClassOf("float");
    value.port.varying = true;
    layout.attributes.push_back(value);
    layout.defaultPorts = { kKernelValueOutput };
    layout.searchAliases = { "output", "result", "port" };

    return layout;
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

KernelGroup*
kernelGroupOf(const NodePtr& node)
{
    return node ? dynamic_cast<KernelGroup*>(node->getGroup().get()) : nullptr;
}

std::string
trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t");

    return (first == std::string::npos) ? std::string() : text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

KnobIntPtr
createOrderKnob(EffectInstance* holder,
                const std::string& label,
                const std::string& name)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);
    knob->setName(name);
    knob->setDefaultValue(-1);
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setSecret(true);
    if (KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(holder->getKnobByName(std::string(kControlsPage) + "Page"))) {
        page->addKnob(knob);
    }

    return knob;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
registerKernelGroupPlugins()
{
    static std::once_flag once;

    std::call_once(once, []() {
        for (const NetworkNodeLayout& layout : { groupInputLayout(), groupOutputLayout() }) {
            if (const NetworkNodeLayout* added = NetworkNode::addLayout(layout)) {
                (void)NetworkNode::registerPlugin(*added);
            }
        }
    });
}

KernelGroupConnectorNode::KernelGroupConnectorNode(NodePtr node,
                                                   bool groupInput)
    : KernelTypedAttributeNode(node, groupInput)
{
}

std::string
KernelGroupConnectorNode::getPortName() const
{
    const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelGroupParamPortName));

    return knob ? trimmed(knob->getValue()) : std::string();
}

std::string
KernelGroupConnectorNode::getEffectivePortName() const
{
    const std::string name = getPortName();
    const NodePtr node = getNode();

    return (name.empty() && node) ? node->getLabel_mt_safe() : name;
}

void
KernelGroupConnectorNode::notifyGroup() const
{
    if (KernelGroup* group = kernelGroupOf(getNode())) {
        group->refreshGroupPorts();
    }
}

void
KernelGroupConnectorNode::onKnobsLoaded()
{
    KernelTypedAttributeNode::onKnobsLoaded();
    if (onMainThread()) {
        notifyGroup();
    }
}

bool
KernelGroupConnectorNode::knobChanged(KnobI* k,
                                      ValueChangedReasonEnum reason,
                                      ViewSpec view,
                                      double time,
                                      bool originatedFromMainThread)
{
    const bool handled = KernelTypedAttributeNode::knobChanged(k, reason, view, time, originatedFromMainThread);
    const KnobIPtr type = getAttributeKnob(kKernelGroupParamType);
    const KnobIPtr portName = getAttributeKnob(kKernelGroupParamPortName);

    if (!onMainThread() || !k || ((k != type.get()) && (k != portName.get()))) {
        return handled;
    }
    const NodePtr node = getNode();
    KernelGroup* group = kernelGroupOf(node);
    if (!group) {
        return handled;
    }
    if (k == portName.get()) {
        group->refreshGroupPorts(true);
    }
    if ((k == portName.get()) && isGroupInputConnector()) {
        // The Group's input labels are read from its connectors when its inputs are rebuilt.
        group->notifyNodeNameChanged(node);
    } else if (k != portName.get()) {
        group->refreshGroupPorts();
    }

    return true;
}

KernelGroupInputNode::KernelGroupInputNode(NodePtr node)
    : KernelGroupConnectorNode(node, true)
    , _order()
{
}

void
KernelGroupInputNode::initializeKnobs()
{
    KernelGroupConnectorNode::initializeKnobs();
    _order = createOrderKnob(this, tr("Input Order").toStdString(), kNatronGroupInputOrderParamName);
}

int
KernelGroupInputNode::getGroupInputOrder() const
{
    const KnobIntPtr knob = _order.lock();

    return knob ? knob->getValue() : -1;
}

void
KernelGroupInputNode::setGroupInputOrder(int order)
{
    const KnobIntPtr knob = _order.lock();

    if (knob && (knob->getValue() != order)) {
        knob->setValue(order);
    }
}

bool
KernelGroupInputNode::knobChanged(KnobI* k,
                                  ValueChangedReasonEnum reason,
                                  ViewSpec view,
                                  double time,
                                  bool originatedFromMainThread)
{
    const KnobIntPtr order = _order.lock();

    if (order && (k == order.get())) {
        const NodePtr node = getNode();
        const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
        if (group) {
            group->notifyInputOrderChanged(node);
        }

        return true;
    }

    return KernelGroupConnectorNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

KernelGroupOutputNode::KernelGroupOutputNode(NodePtr node)
    : KernelGroupConnectorNode(node, false)
    , _order()
{
}

void
KernelGroupOutputNode::initializeKnobs()
{
    KernelGroupConnectorNode::initializeKnobs();
    _order = createOrderKnob(this, tr("Output Order").toStdString(), kKernelGroupOutputParamOrder);
}

int
KernelGroupOutputNode::getOutputOrder() const
{
    const KnobIntPtr knob = _order.lock();

    return knob ? knob->getValue() : -1;
}

void
KernelGroupOutputNode::setOutputOrder(int order)
{
    const KnobIntPtr knob = _order.lock();

    if (knob && (knob->getValue() != order)) {
        knob->setValue(order);
    }
}

KernelGroup::KernelGroup(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
    , NetworkPorts()
    , _inputOutputs()
    , _outputs()
{
}

KernelGroup::~KernelGroup()
{
}

std::vector<std::string>
KernelGroup::builderTargets()
{
    return { kKernelTarget };
}

std::string
KernelGroup::getPluginDescription() const
{
    return "A group of kernel nodes, which shows as one node with a port for each Group Input and "
           "Group Output node inside. Dive into the node to edit what it holds.";
}

void
KernelGroup::getPluginGrouping(std::list<std::string>* grouping) const
{
    grouping->push_back(kKernelNodeGroup);
    grouping->push_back(kStructureCategory);
}

void
KernelGroup::initializeKnobs()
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
KernelGroup::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    if (onMainThread()) {
        refreshGroupPorts();
    }
}

KnobStringPtr
KernelGroup::getInputOutputsKnob() const
{
    return _inputOutputs.lock();
}

void
KernelGroup::onInputChanged(int inputNb)
{
    NetworkBuilder::onInputChanged(inputNb);
    noteInputChanged(inputNb);
}

void
KernelGroup::onInputConnectionChanged(int inputNb)
{
    NetworkBuilder::onInputConnectionChanged(inputNb);
    noteInputConnected(inputNb);
}

bool
KernelGroup::isResultNode(const NetworkNode& node) const
{
    return dynamic_cast<const KernelGroupOutputNode*>(&node) != nullptr;
}

std::vector<NodePtr>
KernelGroup::getGroupOutputNodes() const
{
    std::vector<std::pair<int, NodePtr>> keyed;
    NodesList nodes;

    getActiveNodes(&nodes);
    for (const NodePtr& node : nodes) {
        const KernelGroupOutputNode* output = node ? dynamic_cast<const KernelGroupOutputNode*>(node->getEffectInstance().get()) : nullptr;
        if (output) {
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

KernelGroupInputNode*
KernelGroup::getGroupInputConnector(int inputNb) const
{
    const NodePtr node = getGroupInputNode(inputNb);

    return node ? dynamic_cast<KernelGroupInputNode*>(node->getEffectInstance().get()) : nullptr;
}

void
KernelGroup::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    NodesList existing;

    getActiveNodes(&existing);
    if (!graph || !existing.empty()) {
        return;
    }
    NodePtr created[2];
    const char* const pluginIds[2] = { PLUGINID_KERNEL_GROUPINPUT, PLUGINID_KERNEL_GROUPOUTPUT };
    const char* const names[2] = { "GroupInput1", "GroupOutput1" };
    const char* const portNames[2] = { "in", "out" };
    for (int i = 0; i < 2; ++i) {
        CreateNodeArgs args(pluginIds[i], graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, names[i]);
        created[i] = getApp()->createNode(args);
        if (created[i] && (i == 0)) {
            created[i]->setPosition(0., 0.);
        } else if (created[i]) {
            double width = 0., height = 0.;
            if (created[0]) {
                created[0]->getSize(&width, &height);
            }
            created[i]->setPosition(((width > 0.) ? width : kFallbackNodeWidth) + kInputToOutputGapX, 0.);
        }
        const NetworkNode* connector = created[i] ? dynamic_cast<const NetworkNode*>(created[i]->getEffectInstance().get()) : nullptr;
        const KnobStringPtr portName = connector ? std::dynamic_pointer_cast<KnobString>(connector->getAttributeKnob(kKernelGroupParamPortName)) : KnobStringPtr();
        if (portName) {
            portName->setValue(portNames[i]);
        }
    }
    NetworkPorts* output = networkPortsOf(created[1]);
    if (created[0] && output) {
        ignore_result(output->connectPort(0, created[0], kKernelValueOutput));
    }
}

std::string
KernelGroup::getInputLabel(int inputNb) const
{
    const NodePtr node = getGroupInputNode(inputNb);
    const KernelGroupInputNode* connector = (node && node->isActivated()) ? dynamic_cast<const KernelGroupInputNode*>(node->getEffectInstance().get()) : nullptr;
    const std::string name = connector ? connector->getPortName() : std::string();

    return name.empty() ? NetworkBuilder::getInputLabel(inputNb) : name;
}

void
KernelGroup::refreshGroupPorts(bool portsEdited)
{
    std::vector<OutputPortDescriptor> outputs;
    std::vector<std::string> outputNames;

    for (const NodePtr& node : getGroupOutputNodes()) {
        const KernelGroupOutputNode* connector = dynamic_cast<const KernelGroupOutputNode*>(node->getEffectInstance().get());
        if (connector) {
            outputs.push_back(outputOf(connector->getEffectivePortName(), connector->getValueType()));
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
    _outputs.set(std::move(outputs));
    if (portsEdited) {
        noteOutputsChanged(outputsBefore, outputNames);
    }
    if (const NodePtr node = getNode()) {
        Q_EMIT node->outputsChanged();
    }
}

std::string
KernelGroup::getProblem() const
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
        const KernelGroupOutputNode* connector = dynamic_cast<const KernelGroupOutputNode*>(node->getEffectInstance().get());
        const std::string name = connector ? connector->getEffectivePortName() : std::string();
        if (connector && !outputs.insert(name).second && reported.insert("o" + name).second) {
            text += (text.empty() ? "" : "\n") + std::string("More than one Group Output is named '") + name + "': give each a different Port Name.";
        }
    }

    return text;
}

NodePtr
KernelGroup::getPortsNode() const
{
    return getNode();
}

const std::vector<std::string>&
KernelGroup::getPortTargets() const
{
    return getTargets();
}

std::vector<std::string>
KernelGroup::getPorts() const
{
    std::vector<std::string> ports;
    const int count = getNInputs();

    for (int i = 0; i < count; ++i) {
        ports.push_back(getInputLabel(i));
    }

    return ports;
}

std::optional<PortDescriptor>
KernelGroup::getInputPortDescriptor(int inputNb) const
{
    const KernelGroupInputNode* connector = getGroupInputConnector(inputNb);

    if (!connector) {
        return std::nullopt;
    }
    PortDescriptor port;
    port.attribute = getInputLabel(inputNb);
    port.type = connector->getValueType();
    port.typeClass = typeClassOf(port.type);
    port.shown = true;
    port.varying = true;

    return port;
}

const std::vector<OutputPortDescriptor>&
KernelGroup::getOutputPorts() const
{
    static const std::vector<OutputPortDescriptor> none;
    const std::vector<OutputPortDescriptor>* current = _outputs.get();

    return current ? *current : none;
}

NetworkPorts::ConnectionCheckEnum
KernelGroup::checkPortInput(const std::string& inputLabel,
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
    if (!portTargetsShared(outputTargets, getTargets())) {
        return eConnectionNoCommonTarget;
    }

    return canConnectPorts(outputTargets, output, getTargets(), *port, reason) ? eConnectionOk : eConnectionTypeMismatch;
}

NetworkPorts::ConnectionCheckEnum
KernelGroup::checkGroupInputConnection(const Node& source,
                                       int /*inputNb*/) const
{
    return (source.getPluginID() == PLUGINID_NATRON_INPUT) ? eConnectionNotAnImage : eConnectionOk;
}

void
KernelGroup::assignOutputOrder(const NodePtr& node)
{
    KernelGroupOutputNode* output = node ? dynamic_cast<KernelGroupOutputNode*>(node->getEffectInstance().get()) : nullptr;

    if (!output) {
        return;
    }
    const int order = output->getOutputOrder();
    int highest = -1;
    bool taken = false;
    NodesList nodes;
    getActiveNodes(&nodes);
    for (const NodePtr& other : nodes) {
        const KernelGroupOutputNode* otherOutput = (other && (other != node)) ? dynamic_cast<const KernelGroupOutputNode*>(other->getEffectInstance().get()) : nullptr;
        if (!otherOutput) {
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
KernelGroup::notifyNodeActivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeActivated(node);
    assignOutputOrder(node);
    refreshGroupPorts();
}

void
KernelGroup::notifyNodeDeactivated(const NodePtr& node)
{
    NetworkBuilder::notifyNodeDeactivated(node);
    refreshGroupPorts();
}

void
KernelGroup::notifyNodeNameChanged(const NodePtr& node)
{
    const KernelGroupConnectorNode* connector = node ? dynamic_cast<const KernelGroupConnectorNode*>(node->getEffectInstance().get()) : nullptr;

    // An unnamed connector's port takes the node's label. The rename is recorded before the
    // base rebuilds the inputs, as a Port Name edit does, so the readers keep their outputs.
    if (connector && connector->getPortName().empty()) {
        refreshGroupPorts(true);
    }
    NetworkBuilder::notifyNodeNameChanged(node);
    refreshGroupPorts();
}

NATRON_NAMESPACE_EXIT
