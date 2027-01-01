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

#include <map>
#include <mutex>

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

std::string
KernelGroupConnectorNode::getPortType() const
{
    return getValueType();
}

void
KernelGroupConnectorNode::notifyGroup() const
{
    if (NetworkGroup* group = NetworkGroup::enclosingGroupOf(getNode())) {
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
    NetworkGroup* group = NetworkGroup::enclosingGroupOf(node);
    if (!group) {
        return handled;
    }
    group->onConnectorEdited(node, k == portName.get());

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
    : NetworkGroup(node, builderTargets())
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

PortTypeClass
KernelGroup::getPortTypeClass(const std::string& type) const
{
    return typeClassOf(type);
}

NATRON_NAMESPACE_EXIT
