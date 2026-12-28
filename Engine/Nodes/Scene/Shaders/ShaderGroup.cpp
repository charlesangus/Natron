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

#include "ShaderGroup.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";
const char* const kShaderCategory = "Shader";
const char* const kStructureCategory = "Structure";

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

std::vector<std::string>
shaderTargets()
{
    return { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetMaterialX, kShaderTargetPreview };
}

std::optional<ShaderParameterType>
valueTypeOf(const std::string& target,
            const std::string& type,
            PortTypeClass typeClass)
{
    if (type.rfind("array_", 0) == 0) {
        return std::nullopt;
    }
    if (target == kShaderTargetMaterialX) {
        static const std::map<std::string, ShaderParameterType> mtlx = {
            { "boolean", ShaderParameterType::Boolean },
            { "color4", ShaderParameterType::Color4 },
            { "vector2", ShaderParameterType::Vector2 },
            { "vector4", ShaderParameterType::Vector4 },
            { "filename", ShaderParameterType::Filename },
        };
        const std::map<std::string, ShaderParameterType>::const_iterator it = mtlx.find(type);
        if (it != mtlx.end()) {
            return it->second;
        }
    } else if (target == kShaderTargetPreview) {
        static const std::map<std::string, ShaderParameterType> preview = {
            { "asset", ShaderParameterType::Filename },
            { "float2", ShaderParameterType::Vector2 },
            { "float4", ShaderParameterType::Vector4 },
            { "token", ShaderParameterType::String },
        };
        const std::map<std::string, ShaderParameterType>::const_iterator it = preview.find(type);
        if (it != preview.end()) {
            return it->second;
        }
    } else if ((target == kShaderTargetMoonRay) && (type == "Vec2f")) {
        return ShaderParameterType::Vector2;
    }
    switch (typeClass) {
    case PortTypeClass::Float:
        return ShaderParameterType::Float;
    case PortTypeClass::Int:
        return ((type == "boolean") || (type == "Bool")) ? ShaderParameterType::Bool : ShaderParameterType::Int;
    case PortTypeClass::Vector3:
    case PortTypeClass::Normal:
    case PortTypeClass::Point:
        return ShaderParameterType::Vector;
    case PortTypeClass::Color:
        return ShaderParameterType::Color;
    case PortTypeClass::String:
        return ShaderParameterType::String;
    default:
        return std::nullopt;
    }
}

std::string
lowered(const std::string& text)
{
    std::string ret = text;

    for (char& c : ret) {
        c = (char)std::tolower((unsigned char)c);
    }

    return ret;
}

std::vector<ShaderGroupPortType>
buildPortTypes()
{
    typedef std::tuple<std::string, PortTypeClass, int> Key;
    std::map<Key, ShaderGroupPortType> merged;
    std::vector<Key> order;

    for (const std::string& target : shaderTargets()) {
        for (const std::pair<const std::string, PortTypeClass>& entry : shaderTargetPortTypeTable(target)) {
            const std::optional<ShaderParameterType> valueType = valueTypeOf(target, entry.first, entry.second);
            const Key key(entry.first, entry.second, valueType ? (int)*valueType : -1);
            std::map<Key, ShaderGroupPortType>::iterator it = merged.find(key);
            if (it == merged.end()) {
                ShaderGroupPortType type;
                type.type = entry.first;
                type.typeClass = entry.second;
                type.valueType = valueType;
                it = merged.emplace(key, type).first;
                order.push_back(key);
            }
            it->second.targets.push_back(target);
        }
    }
    std::map<std::string, int> namesakes;
    for (const Key& key : order) {
        ++namesakes[std::get<0>(key)];
    }
    std::vector<ShaderGroupPortType> ret;
    for (const Key& key : order) {
        ShaderGroupPortType type = merged[key];
        std::string targets;
        std::string labels;
        for (const std::string& target : type.targets) {
            targets += "_" + target;
            labels += (labels.empty() ? "" : ", ") + networkTargetLabel(target);
        }
        type.id = (namesakes[type.type] > 1) ? (type.type + targets) : type.type;
        type.label = type.type + " (" + labels + ")";
        ret.push_back(type);
    }
    std::stable_sort(ret.begin(), ret.end(), [](const ShaderGroupPortType& a, const ShaderGroupPortType& b) {
        const std::string la = lowered(a.type);
        const std::string lb = lowered(b.type);

        return (la != lb) ? (la < lb) : (a.id < b.id);
    });

    return ret;
}

int
defaultPortTypeIndex()
{
    const int index = shaderGroupPortTypeIndex("float");

    return (index < 0) ? 0 : index;
}

const ShaderGroupPortType&
portTypeAt(int index)
{
    static const ShaderGroupPortType none;
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();

    if ((index >= 0) && (index < (int)types.size())) {
        return types[index];
    }

    return types.empty() ? none : types[defaultPortTypeIndex()];
}

OutputPortDescriptor
valueOutputOf(const ShaderGroupPortType& type)
{
    OutputPortDescriptor output;
    output.name = kShaderGroupValuePort;
    output.type = type.type;
    output.typeClass = type.typeClass;
    output.targets = type.targets;

    return output;
}

PortDescriptor
valueInputOf(const ShaderGroupPortType& type)
{
    PortDescriptor port;
    port.attribute = kShaderGroupValuePort;
    port.type = type.type;
    port.typeClass = type.typeClass;
    port.page = kControlsPage;
    port.varying = true;

    return port;
}

// One output vector per type, so that getOutputPorts() can hand out references.
const std::vector<std::vector<OutputPortDescriptor>>&
valueOutputs()
{
    static const std::vector<std::vector<OutputPortDescriptor>> outputs = []() {
        std::vector<std::vector<OutputPortDescriptor>> ret;
        for (const ShaderGroupPortType& type : shaderGroupPortTypes()) {
            ret.push_back({ valueOutputOf(type) });
        }

        return ret;
    }();

    return outputs;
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
    NetworkAttribute attribute = knobAttribute(kShaderGroupParamPortName, NetworkKnobKind::String, hint);
    attribute.defaultText = "";

    return attribute;
}

NetworkAttribute
typeAttribute(const std::string& hint)
{
    NetworkAttribute attribute = knobAttribute(kShaderGroupParamType, NetworkKnobKind::Choice, hint);

    for (const ShaderGroupPortType& type : shaderGroupPortTypes()) {
        NetworkChoice choice;
        choice.id = type.id;
        choice.label = type.label;
        choice.value = type.id;
        attribute.choices.push_back(choice);
    }
    attribute.defaultChoice = defaultPortTypeIndex();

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
    layout.grouping = std::string(kShaderCategory) + "/" + kStructureCategory;
    layout.targets = shaderTargets();
    layout.pages = { kControlsPage };
    layout.buildEffect = build;
    layout.groupConnector = true;

    return layout;
}

NetworkNodeLayout
groupInputLayout()
{
    NetworkNodeLayout layout = connectorLayout(PLUGINID_NATRON_SHADERGROUPINPUT, "Group Input",
                                               "One input of the Group this node is in. Its value output carries what the Group's "
                                               "input reads; while that input is not connected, the value set here, which the "
                                               "Group's panel shows too, for a Type that has values.",
                                               &ShaderGroupInputNode::BuildEffect);

    layout.attributes.push_back(portNameAttribute("The name of the Group's input, made a USD identifier; empty names it after this node."));
    layout.attributes.push_back(typeAttribute("The type of the Group's input and of this node's value output."));
    for (const NetworkAttribute& parameterAttribute : shaderParameterLayout().attributes) {
        bool isValue = false;
        for (int t = 0; t <= (int)ShaderParameterType::Filename; ++t) {
            isValue = isValue || (parameterAttribute.name == ShaderParameter::valueAttribute((ShaderParameterType)t));
        }
        if (!isValue) {
            continue;
        }
        NetworkAttribute value = parameterAttribute;
        value.page = kControlsPage;
        value.port.page = kControlsPage;
        value.linkable = false;
        value.hint = "The value the Group's input has while it is not connected.";
        layout.attributes.push_back(value);
    }
    if (!valueOutputs().empty()) {
        layout.outputs = valueOutputs()[defaultPortTypeIndex()];
    }
    for (const std::vector<OutputPortDescriptor>& outputs : valueOutputs()) {
        layout.possibleOutputs.push_back(outputs.front());
    }
    layout.searchAliases = { "input", "interface", "port" };

    return layout;
}

std::vector<const NetworkNodeLayout*> groupOutputVariants(const std::string& pluginId);

NetworkNodeLayout
groupOutputLayout(bool withVariants)
{
    NetworkNodeLayout layout = connectorLayout(PLUGINID_NATRON_SHADERGROUPOUTPUT, "Group Output",
                                               "One output of the Group this node is in, carrying what its value input reads. "
                                               "Until its Type is chosen, a connection to it picks the Type.",
                                               &ShaderGroupOutputNode::BuildEffect);

    layout.attributes.push_back(portNameAttribute("The name of the Group's output, made a USD identifier; empty names it after this node."));
    layout.attributes.push_back(typeAttribute("The type of the Group's output and of this node's value input."));
    NetworkAttribute value = knobAttribute(kShaderGroupValuePort, NetworkKnobKind::None, "What the Group's output carries.");
    value.linkable = true;
    value.portOnly = true;
    value.port = valueInputOf(portTypeAt(defaultPortTypeIndex()));
    layout.attributes.push_back(value);
    layout.defaultPorts = { kShaderGroupValuePort };
    layout.searchAliases = { "output", "result", "port" };
    if (withVariants) {
        layout.variantLayouts = &groupOutputVariants;
    }

    return layout;
}

// A Group Output of each type, so that a pipe of any type offers a new Group Output.
std::vector<const NetworkNodeLayout*>
groupOutputVariants(const std::string& /*pluginId*/)
{
    static const std::vector<NetworkNodeLayout> layouts = []() {
        std::vector<NetworkNodeLayout> ret;
        for (const ShaderGroupPortType& type : shaderGroupPortTypes()) {
            NetworkNodeLayout layout = groupOutputLayout(false);
            for (NetworkAttribute& attribute : layout.attributes) {
                if (attribute.name == kShaderGroupValuePort) {
                    attribute.port = valueInputOf(type);
                    attribute.targets = type.targets;
                }
            }
            ret.push_back(layout);
        }

        return ret;
    }();
    std::vector<const NetworkNodeLayout*> ret;

    for (const NetworkNodeLayout& layout : layouts) {
        ret.push_back(&layout);
    }

    return ret;
}

std::string
trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t");

    return (first == std::string::npos) ? std::string() : text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

void
addSecretKnob(EffectInstance* holder,
              const KnobIPtr& knob)
{
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setSecret(true);
    if (KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(holder->getKnobByName(std::string(kControlsPage) + "Page"))) {
        page->addKnob(knob);
    }
}

KnobIntPtr
createOrderKnob(EffectInstance* holder,
                const std::string& label,
                const std::string& name)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);
    knob->setName(name);
    knob->setDefaultValue(-1);
    addSecretKnob(holder, knob);

    return knob;
}

ShaderGroup*
shaderGroupOf(const NodePtr& node)
{
    return dynamic_cast<ShaderGroup*>(NetworkGroup::enclosingGroupOf(node));
}

// The value output of every type, in type order.
const std::vector<OutputPortDescriptor>&
everyValueOutput()
{
    static const std::vector<OutputPortDescriptor> outputs = []() {
        std::vector<OutputPortDescriptor> ret;
        for (const std::vector<OutputPortDescriptor>& typed : valueOutputs()) {
            ret.push_back(typed.front());
        }

        return ret;
    }();

    return outputs;
}

// The index in shaderGroupPortTypes() of the type whose value output output is; -1 for none.
int
portTypeIndexOfOutput(const OutputPortDescriptor& output)
{
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();

    for (std::size_t i = 0; i < types.size(); ++i) {
        if ((types[i].type == output.type) && (types[i].typeClass == output.typeClass) && (types[i].targets == output.targets)) {
            return (int)i;
        }
    }

    return -1;
}

// Whether a type's values are paths, which an image port of the type reads as a file.
bool
isPathType(const ShaderGroupPortType& type)
{
    return type.valueType && ((*type.valueType == ShaderParameterType::Filename) || (*type.valueType == ShaderParameterType::String));
}

class ShaderGroupConnectorTypeCommand
    : public UndoCommand {
public:
    ShaderGroupConnectorTypeCommand(const std::string& text,
                                    const NodePtr& node,
                                    int beforeIndex,
                                    bool beforeSet,
                                    int afterIndex,
                                    bool afterSet)
        : UndoCommand(text)
        , _node(node)
        , _beforeIndex(beforeIndex)
        , _beforeSet(beforeSet)
        , _afterIndex(afterIndex)
        , _afterSet(afterSet)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_afterIndex, _afterSet);
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_beforeIndex, _beforeSet);
    }

private:
    void apply(int index,
               bool typeSet)
    {
        const NodePtr node = _node.lock();
        EffectInstance* effect = node ? node->getEffectInstance().get() : nullptr;
        if (ShaderGroupOutputNode* output = dynamic_cast<ShaderGroupOutputNode*>(effect)) {
            output->applyTypeState(index, typeSet);
        } else if (ShaderGroupInputNode* input = dynamic_cast<ShaderGroupInputNode*>(effect)) {
            input->applyTypeState(index, typeSet);
        }
    }

    NodeWPtr _node;
    int _beforeIndex;
    bool _beforeSet;
    int _afterIndex;
    bool _afterSet;
};

bool
replayingUndo(const AppInstancePtr& app)
{
    const UndoRecorderPtr recorder = app ? app->getUndoRecorder() : UndoRecorderPtr();

    return app && (app->isReplayingUndo() || (recorder && recorder->isReplaying()));
}

// Records a change of node's Type and chosen state, already made, in the open undo step.
void
recordTypeState(const AppInstancePtr& app,
                const NodePtr& node,
                const std::string& text,
                int beforeIndex,
                bool beforeSet,
                int afterIndex,
                bool afterSet)
{
    const UndoRecorderPtr recorder = app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();

    if (!recorder || !node) {
        return;
    }
    UndoTouched touched;
    touched.nodes.push_back(node);
    recorder->record(std::make_shared<ShaderGroupConnectorTypeCommand>(text, node, beforeIndex, beforeSet, afterIndex, afterSet), touched);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

const std::vector<ShaderGroupPortType>&
shaderGroupPortTypes()
{
    static const std::vector<ShaderGroupPortType> types = buildPortTypes();

    return types;
}

int
shaderGroupPortTypeIndex(const std::string& id)
{
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();

    for (std::size_t i = 0; i < types.size(); ++i) {
        if (types[i].id == id) {
            return (int)i;
        }
    }

    return -1;
}

void
registerShaderGroupPlugins()
{
    static std::once_flag once;

    std::call_once(once, []() {
        for (const NetworkNodeLayout& layout : { groupInputLayout(), groupOutputLayout(true) }) {
            if (const NetworkNodeLayout* added = NetworkNode::addLayout(layout)) {
                (void)NetworkNode::registerPlugin(*added);
            }
        }
    });
}

ShaderGroupConnectorNode::ShaderGroupConnectorNode(NodePtr node)
    : NetworkNode(node)
    , NetworkGroupConnector()
    , _settingType(false)
    , _sourceProperty()
{
}

void
ShaderGroupConnectorNode::createSourcePropertyKnob()
{
    KnobStringPtr knob = AppManager::createKnob<KnobString>(this, std::string("Source Property"));
    knob->setName(kShaderGroupParamSourceProperty);
    addSecretKnob(this, knob);
    _sourceProperty = knob;
}

void
ShaderGroupConnectorNode::setSourceProperty(const std::string& propertyPath)
{
    if (const KnobStringPtr knob = _sourceProperty.lock()) {
        knob->setValue(propertyPath);
    }
}

std::string
ShaderGroupConnectorNode::getSourceProperty() const
{
    const KnobStringPtr knob = _sourceProperty.lock();

    return knob ? knob->getValue() : std::string();
}

std::string
ShaderGroupConnectorNode::getPortName() const
{
    const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kShaderGroupParamPortName));
    const std::string name = knob ? trimmed(knob->getValue()) : std::string();

    return name.empty() ? name : ShaderParameter::sanitizeName(name);
}

std::string
ShaderGroupConnectorNode::getEffectivePortName() const
{
    const std::string name = getPortName();
    const NodePtr node = getNode();

    return (name.empty() && node) ? ShaderParameter::sanitizeName(node->getLabel_mt_safe()) : name;
}

std::string
ShaderGroupConnectorNode::getPortType() const
{
    return getPortTypeEntry().type;
}

int
ShaderGroupConnectorNode::getPortTypeIndex() const
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kShaderGroupParamType));
    const int count = (int)shaderGroupPortTypes().size();
    const int index = knob ? knob->getValue() : -1;

    return ((index >= 0) && (index < count)) ? index : defaultPortTypeIndex();
}

const ShaderGroupPortType&
ShaderGroupConnectorNode::getPortTypeEntry() const
{
    return portTypeAt(getPortTypeIndex());
}

void
ShaderGroupConnectorNode::setPortTypeIndex(int index)
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kShaderGroupParamType));

    if (!knob || (knob->getValue() == index)) {
        return;
    }
    _settingType = true;
    knob->setValue(index);
    _settingType = false;
}

void
ShaderGroupConnectorNode::notifyGroup() const
{
    if (NetworkGroup* group = NetworkGroup::enclosingGroupOf(getNode())) {
        group->refreshGroupPorts();
    }
}

void
ShaderGroupConnectorNode::onKnobsLoaded()
{
    NetworkNode::onKnobsLoaded();
    if (onMainThread()) {
        onPortTypeChanged();
        notifyGroup();
    }
}

bool
ShaderGroupConnectorNode::knobChanged(KnobI* k,
                                      ValueChangedReasonEnum reason,
                                      ViewSpec view,
                                      double time,
                                      bool originatedFromMainThread)
{
    const bool handled = NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread);
    const KnobIPtr type = getAttributeKnob(kShaderGroupParamType);
    const KnobIPtr portName = getAttributeKnob(kShaderGroupParamPortName);

    if (!onMainThread() || !k || ((k != type.get()) && (k != portName.get()))) {
        return handled;
    }
    if (k == type.get()) {
        onPortTypeChanged();
    }
    const NodePtr node = getNode();
    NetworkGroup* group = NetworkGroup::enclosingGroupOf(node);
    if (!group) {
        return true;
    }
    group->onConnectorEdited(node, k == portName.get());
    if (ShaderGroup* shaderGroup = dynamic_cast<ShaderGroup*>(group)) {
        shaderGroup->syncInputControls();
        shaderGroup->refreshWarning();
    }

    return true;
}

ShaderGroupInputNode::ShaderGroupInputNode(NodePtr node)
    : ShaderGroupConnectorNode(node)
    , _order()
    , _typeSet()
    , _applyingTypeState(false)
{
}

void
ShaderGroupInputNode::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    _order = createOrderKnob(this, std::string("Input Order"), kNatronGroupInputOrderParamName);
    KnobBoolPtr typeSet = AppManager::createKnob<KnobBool>(this, std::string("Type Set"));
    typeSet->setName(kShaderGroupInputParamTypeSet);
    typeSet->setDefaultValue(false);
    addSecretKnob(this, typeSet);
    _typeSet = typeSet;
    createSourcePropertyKnob();
    refreshValueKnobs();
    if (const NodePtr node = getNode()) {
        const auto sync = [this]() {
            if (ShaderGroup* group = shaderGroupOf(getNode())) {
                group->syncInputControls();
            }
        };
        QObject::connect(node.get(), &Node::activated, this, sync);
        QObject::connect(node.get(), &Node::deactivated, this, sync);
    }
}

int
ShaderGroupInputNode::getGroupInputOrder() const
{
    const KnobIntPtr knob = _order.lock();

    return knob ? knob->getValue() : -1;
}

void
ShaderGroupInputNode::setGroupInputOrder(int order)
{
    const KnobIntPtr knob = _order.lock();

    if (knob && (knob->getValue() != order)) {
        knob->setValue(order);
    }
}

const std::vector<OutputPortDescriptor>&
ShaderGroupInputNode::getOutputPorts() const
{
    static const std::vector<OutputPortDescriptor> none;
    const std::vector<std::vector<OutputPortDescriptor>>& outputs = valueOutputs();
    const int index = getPortTypeIndex();

    return ((index >= 0) && (index < (int)outputs.size())) ? outputs[index] : none;
}

bool
ShaderGroupInputNode::carriesImagePath() const
{
    return isPathType(getPortTypeEntry());
}

bool
ShaderGroupInputNode::outputCarriesImagePath(const OutputPortDescriptor& output) const
{
    const int index = portTypeIndexOfOutput(output);

    return (index >= 0) && isPathType(shaderGroupPortTypes()[index]);
}

const std::vector<OutputPortDescriptor>&
ShaderGroupInputNode::getRetypedOutputs(const std::string& outputName) const
{
    static const std::vector<OutputPortDescriptor> none;

    if ((outputName != kShaderGroupValuePort) || isTypeSet() || !onMainThread() || !getReaders().empty()) {
        return none;
    }

    return everyValueOutput();
}

bool
ShaderGroupInputNode::isTypeSet() const
{
    const KnobBoolPtr knob = _typeSet.lock();

    return knob && knob->getValue();
}

void
ShaderGroupInputNode::applyTypeState(int index,
                                     bool typeSet)
{
    _applyingTypeState = true;
    if (const KnobBoolPtr knob = _typeSet.lock()) {
        if (knob->getValue() != typeSet) {
            knob->setValue(typeSet);
        }
    }
    setPortTypeIndex(index);
    _applyingTypeState = false;
}

void
ShaderGroupInputNode::onReaderConnected(const NetworkNode& reader,
                                        int inputNb)
{
    if (_applyingTypeState || isSettingPortType() || isTypeSet()) {
        return;
    }
    const NodePtr node = getNode();
    const std::vector<std::string> ports = reader.getPorts();
    if (!node || (inputNb < 0) || (inputNb >= (int)ports.size())) {
        return;
    }
    const std::string& label = ports[inputNb];
    const NodePtr readerNode = reader.getNode();
    for (const std::pair<NodePtr, std::string>& other : getReaders()) {
        if ((other.first != readerNode) || (other.second != label)) {
            return;
        }
    }
    const std::optional<PortDescriptor> port = reader.getInputPortDescriptor(inputNb);
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    const int current = getPortTypeIndex();
    if (current >= (int)types.size()) {
        return;
    }
    const auto feeds = [&](int i) {
        return checkOutputConnection(*this, valueOutputOf(types[i]), reader, label) == eConnectionOk;
    };
    if (port && (types[current].type == port->type) && feeds(current)) {
        return;
    }
    int best = -1;
    for (int i = 0; port && (best < 0) && (i < (int)types.size()); ++i) {
        if ((types[i].type == port->type) && feeds(i)) {
            best = i;
        }
    }
    if ((best < 0) && feeds(current)) {
        return;
    }
    for (int i = 0; (best < 0) && (i < (int)types.size()); ++i) {
        if (feeds(i)) {
            best = i;
        }
    }
    if ((best < 0) || (best == current)) {
        return;
    }
    applyTypeState(best, false);
    recordTypeState(getApp(), node, "Group Input Type", current, false, best, false);
}

void
ShaderGroupInputNode::followPipeInput(const PortDescriptor& input,
                                      const std::vector<std::string>& inputTargets)
{
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    int best = -1;

    for (std::size_t i = 0; (best < 0) && (i < types.size()); ++i) {
        if ((types[i].type == input.type) && canConnectPorts(layout().targets, valueOutputOf(types[i]), inputTargets, input)) {
            best = (int)i;
        }
    }
    for (std::size_t i = 0; (best < 0) && (i < types.size()); ++i) {
        if (canConnectPorts(layout().targets, valueOutputOf(types[i]), inputTargets, input)) {
            best = (int)i;
        }
    }
    if (best >= 0) {
        setPortTypeIndex(best);
    }
}

KnobIPtr
ShaderGroupInputNode::getValueKnob() const
{
    const std::optional<ShaderParameterType> valueType = getPortTypeEntry().valueType;

    return valueType ? getAttributeKnob(ShaderParameter::valueAttribute(*valueType)) : KnobIPtr();
}

void
ShaderGroupInputNode::refreshValueKnobs()
{
    const KnobIPtr current = getValueKnob();

    for (int t = 0; t <= (int)ShaderParameterType::Filename; ++t) {
        if (const KnobIPtr knob = getAttributeKnob(ShaderParameter::valueAttribute((ShaderParameterType)t))) {
            knob->setSecret(knob != current);
        }
    }
}

void
ShaderGroupInputNode::onPortTypeChanged()
{
    refreshValueKnobs();
    if (const NodePtr node = getNode()) {
        Q_EMIT node->outputsChanged();
    }
}

bool
ShaderGroupInputNode::knobChanged(KnobI* k,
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
    const KnobIPtr type = getAttributeKnob(kShaderGroupParamType);
    const KnobBoolPtr typeSet = _typeSet.lock();
    const NodePtr node = getNode();
    const bool loading = !node || node->isRestoringKnobs();
    if (type && (k == type.get()) && typeSet && !loading && !_applyingTypeState && !isSettingPortType() && onMainThread() && !replayingUndo(getApp())) {
        // Restoring the default lets a first reader type the Input again.
        const bool chosen = reason != eValueChangedReasonRestoreDefault;
        if (typeSet->getValue() != chosen) {
            typeSet->setValue(chosen);
            // The edit's own record restores the Type only, not this secret knob.
            recordTypeState(getApp(), node, "Group Input Type", getPortTypeIndex(), !chosen, getPortTypeIndex(), chosen);
        }
    }

    return ShaderGroupConnectorNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

ShaderGroupOutputNode::ShaderGroupOutputNode(NodePtr node)
    : ShaderGroupConnectorNode(node)
    , _order()
    , _typeSet()
    , _applyingTypeState(false)
{
}

void
ShaderGroupOutputNode::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    _order = createOrderKnob(this, std::string("Output Order"), kShaderGroupOutputParamOrder);
    KnobBoolPtr typeSet = AppManager::createKnob<KnobBool>(this, std::string("Type Set"));
    typeSet->setName(kShaderGroupOutputParamTypeSet);
    typeSet->setDefaultValue(false);
    addSecretKnob(this, typeSet);
    _typeSet = typeSet;
    createSourcePropertyKnob();
    if (const NodePtr node = getNode()) {
        QObject::connect(node.get(), &Node::inputChanged, this, [this](int) {
            if (ShaderGroup* group = shaderGroupOf(getNode())) {
                group->refreshWarning();
            }
        });
    }
}

int
ShaderGroupOutputNode::getOutputOrder() const
{
    const KnobIntPtr knob = _order.lock();

    return knob ? knob->getValue() : -1;
}

void
ShaderGroupOutputNode::setOutputOrder(int order)
{
    const KnobIntPtr knob = _order.lock();

    if (knob && (knob->getValue() != order)) {
        knob->setValue(order);
    }
}

bool
ShaderGroupOutputNode::isTypeSet() const
{
    const KnobBoolPtr knob = _typeSet.lock();

    return knob && knob->getValue();
}

bool
ShaderGroupOutputNode::keepsType() const
{
    if (isTypeSet()) {
        return true;
    }
    const ShaderGroup* group = onMainThread() ? shaderGroupOf(getNode()) : nullptr;
    if (!group) {
        return false;
    }
    const std::string name = getEffectivePortName();
    const OutputPortDescriptor* first = group->findOutput(std::string());
    for (const std::pair<NodePtr, std::string>& reader : group->getReaders()) {
        const NetworkPorts* ports = networkPortsOf(reader.first);
        const std::string read = ports ? ports->getOutputForInput(reader.second) : std::string();
        if (ports && ((read == name) || (read.empty() && first && (first->name == name)))) {
            return true;
        }
    }

    return false;
}

PortDescriptor
ShaderGroupOutputNode::describeInputPort(const NetworkAttribute& attribute) const
{
    if (attribute.name != kShaderGroupValuePort) {
        return attribute.port;
    }

    return valueInputOf(getPortTypeEntry());
}

bool
ShaderGroupOutputNode::acceptsInput(const NetworkAttribute& attribute,
                                    const std::vector<std::string>& outputTargets,
                                    const OutputPortDescriptor& output,
                                    const std::vector<std::string>& inputTargets,
                                    std::string* reason) const
{
    if (attribute.name != kShaderGroupValuePort) {
        return NetworkNode::acceptsInput(attribute, outputTargets, output, inputTargets, reason);
    }
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    if (!keepsType()) {
        for (const ShaderGroupPortType& type : types) {
            if (canConnectPorts(outputTargets, output, type.targets, valueInputOf(type))) {
                return true;
            }
        }
    }
    const ShaderGroupPortType& current = getPortTypeEntry();

    return canConnectPorts(outputTargets, output, current.targets, valueInputOf(current), reason);
}

std::vector<PortDescriptor>
ShaderGroupOutputNode::acceptedInputPorts(const NetworkAttribute& attribute) const
{
    if (attribute.name != kShaderGroupValuePort) {
        return NetworkNode::acceptedInputPorts(attribute);
    }
    if (keepsType()) {
        return { describeInputPort(attribute) };
    }
    std::vector<PortDescriptor> ret;
    for (const ShaderGroupPortType& type : shaderGroupPortTypes()) {
        ret.push_back(valueInputOf(type));
    }

    return ret;
}

void
ShaderGroupOutputNode::applyTypeState(int index,
                                      bool typeSet)
{
    _applyingTypeState = true;
    if (const KnobBoolPtr knob = _typeSet.lock()) {
        if (knob->getValue() != typeSet) {
            knob->setValue(typeSet);
        }
    }
    setPortTypeIndex(index);
    _applyingTypeState = false;
}

void
ShaderGroupOutputNode::onPortTypeChanged()
{
    refreshInputPorts();
}

bool
ShaderGroupOutputNode::knobChanged(KnobI* k,
                                   ValueChangedReasonEnum reason,
                                   ViewSpec view,
                                   double time,
                                   bool originatedFromMainThread)
{
    const KnobIPtr type = getAttributeKnob(kShaderGroupParamType);
    const KnobBoolPtr typeSet = _typeSet.lock();
    const NodePtr node = getNode();
    const bool loading = !node || node->isRestoringKnobs();

    if (type && (k == type.get()) && typeSet && !loading && !_applyingTypeState && !isSettingPortType() && onMainThread() && !replayingUndo(getApp())) {
        // Restoring the default makes the Output untyped again, so that a connection types it.
        const bool chosen = reason != eValueChangedReasonRestoreDefault;
        if (typeSet->getValue() != chosen) {
            typeSet->setValue(chosen);
            // The edit's own record restores the Type only, not this secret knob.
            recordTypeState(getApp(), node, "Group Output Type", getPortTypeIndex(), !chosen, getPortTypeIndex(), chosen);
        }
    }

    return ShaderGroupConnectorNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
ShaderGroupOutputNode::onPortConnected(int inputNb)
{
    if (_applyingTypeState || isSettingPortType() || keepsType()) {
        return;
    }
    const NodePtr node = getNode();
    const std::vector<std::string> ports = getPorts();
    if (!node || (inputNb < 0) || (inputNb >= (int)ports.size()) || (ports[inputNb] != kShaderGroupValuePort)) {
        return;
    }
    const NetworkPorts* from = networkPortsOf(networkInputOf(*node, inputNb));
    const OutputPortDescriptor* output = from ? from->findOutput(getOutputForInput(ports[inputNb])) : nullptr;
    if (!output) {
        return;
    }
    const std::vector<std::string>& outputTargets = from->getPortTargets();
    const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
    const int current = getPortTypeIndex();
    int best = -1;
    for (std::size_t i = 0; (best < 0) && (i < types.size()); ++i) {
        if ((types[i].type == output->type) && canConnectPorts(outputTargets, *output, types[i].targets, valueInputOf(types[i]))) {
            best = (int)i;
        }
    }
    if ((best < 0) && canConnectPorts(outputTargets, *output, types[current].targets, valueInputOf(types[current]))) {
        return;
    }
    for (std::size_t i = 0; (best < 0) && (i < types.size()); ++i) {
        if (canConnectPorts(outputTargets, *output, types[i].targets, valueInputOf(types[i]))) {
            best = (int)i;
        }
    }
    if ((best < 0) || (best == current)) {
        return;
    }
    applyTypeState(best, false);
    recordTypeState(getApp(), node, "Group Output Type", current, false, best, false);
}

ShaderGroup::ShaderGroup(const NodePtr& node)
    : NetworkGroup(node, builderTargets())
    , _syncingControls(false)
    , _controlsPending(false)
    , _warningPending(false)
    , _sourcePrim()
    , _blockedControls()
{
}

ShaderGroup::~ShaderGroup()
{
}

std::vector<std::string>
ShaderGroup::builderTargets()
{
    return shaderTargets();
}

std::string
ShaderGroup::getPluginDescription() const
{
    return "A group of shader nodes, which shows as one node with a port for each Group Input and "
           "Group Output node inside. Its panel holds the values of the inputs that are not connected. "
           "Dive into the node to edit what it holds.";
}

void
ShaderGroup::getPluginGrouping(std::list<std::string>* grouping) const
{
    grouping->push_back(kShaderCategory);
    grouping->push_back(kStructureCategory);
}

ShaderGroupInputNode*
ShaderGroup::getShaderGroupInput(int inputNb) const
{
    const NodePtr node = getGroupInputNode(inputNb);

    return node ? dynamic_cast<ShaderGroupInputNode*>(node->getEffectInstance().get()) : nullptr;
}

KnobIPtr
ShaderGroup::getInputControl(int inputNb) const
{
    const ShaderGroupInputNode* input = getShaderGroupInput(inputNb);
    const KnobIPtr value = input ? input->getValueKnob() : KnobIPtr();
    const KnobIPtr master = value ? value->getAliasMaster() : KnobIPtr();

    return (master && (master->getHolder() == this)) ? master : KnobIPtr();
}

void
ShaderGroup::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    NodesList existing;

    getActiveNodes(&existing);
    if (!graph || !existing.empty()) {
        return;
    }
    NodePtr created[2];
    const char* const pluginIds[2] = { PLUGINID_NATRON_SHADERGROUPINPUT, PLUGINID_NATRON_SHADERGROUPOUTPUT };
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
        if (created[i]) {
            created[i]->setPosition(0., 200. * i);
        }
        const NetworkNode* connector = created[i] ? dynamic_cast<const NetworkNode*>(created[i]->getEffectInstance().get()) : nullptr;
        const KnobStringPtr portName = connector ? std::dynamic_pointer_cast<KnobString>(connector->getAttributeKnob(kShaderGroupParamPortName)) : KnobStringPtr();
        if (portName) {
            portName->setValue(portNames[i]);
        }
    }
    NetworkPorts* output = networkPortsOf(created[1]);
    if (created[0] && output) {
        ignore_result(output->connectPort(0, created[0], kShaderGroupValuePort));
    }
    ignore_result(createGraphViewer(created[1]));
}

std::optional<PortDescriptor>
ShaderGroup::getInputPortDescriptor(int inputNb) const
{
    std::optional<PortDescriptor> port = NetworkGroup::getInputPortDescriptor(inputNb);
    const ShaderGroupInputNode* input = getShaderGroupInput(inputNb);

    if (port && input) {
        port->typeClass = input->getPortTypeEntry().typeClass;
    }

    return port;
}

NetworkPorts::ConnectionCheckEnum
ShaderGroup::checkGroupInputConnection(const Node& source,
                                       int inputNb) const
{
    const ShaderGroupInputNode* input = getShaderGroupInput(inputNb);

    if ((source.getPluginID() == PLUGINID_NATRON_INPUT) && input && input->carriesImagePath()) {
        return eConnectionOk;
    }

    return NetworkGroup::checkGroupInputConnection(source, inputNb);
}

PortTypeClass
ShaderGroup::getPortTypeClass(const std::string& type) const
{
    for (const ShaderGroupPortType& entry : shaderGroupPortTypes()) {
        if (entry.type == type) {
            return entry.typeClass;
        }
    }

    return PortTypeClass::Custom;
}

OutputPortDescriptor
ShaderGroup::describeGroupOutput(const NetworkGroupConnector& connector) const
{
    const ShaderGroupConnectorNode* node = dynamic_cast<const ShaderGroupConnectorNode*>(&connector);

    if (!node) {
        return NetworkGroup::describeGroupOutput(connector);
    }
    OutputPortDescriptor output = valueOutputOf(node->getPortTypeEntry());
    output.name = connector.getEffectivePortName();

    return output;
}

std::vector<std::string>
ShaderGroup::getInputPortTargets(int inputNb) const
{
    const ShaderGroupInputNode* input = getShaderGroupInput(inputNb);

    return input ? input->getPortTypeEntry().targets : getTargets();
}

void
ShaderGroup::initializeKnobs()
{
    NetworkGroup::initializeKnobs();
    KnobStringPtr sourcePrim = AppManager::createKnob<KnobString>(this, std::string("Source Prim"));
    sourcePrim->setName(kShaderGroupParamSourcePrim);
    sourcePrim->setAnimationEnabled(false);
    sourcePrim->setEvaluateOnChange(false);
    sourcePrim->setSecret(true);
    if (KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(NATRON_PARAMETER_PAGE_NAME_EXTRA))) {
        page->addKnob(sourcePrim);
    }
    _sourcePrim = sourcePrim;
    if (const NodePtr node = getNode()) {
        QObject::connect(node.get(), &Node::inputChanged, this, [this](int) { syncInputControls(); });
        QObject::connect(node.get(), &Node::inputsInitialized, this, [this]() { syncInputControls(); });
        QObject::connect(node.get(), &Node::outputsChanged, this, [this]() { refreshWarning(); });
    }
    const AppInstancePtr app = getApp();
    if (const ProjectPtr project = app ? app->getProject() : ProjectPtr()) {
        QObject::connect(project.get(), &Project::loaded, this, [this]() { syncInputControls(); });
    }
}

void
ShaderGroup::syncInputControls()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    // A load restores the controls and their aliases itself.
    if (_syncingControls || !onMainThread() || !node || !node->isNodeCreated() || !node->isActivated() || !project || project->isLoadingProject() || project->isProjectClosing() || getIsDeactivatingGroup()) {
        return;
    }
    if (isBatchingPorts()) {
        _controlsPending = true;

        return;
    }
    _controlsPending = false;
    _syncingControls = true;

    // The controls on this panel that a Group Input of this Group's value knob is an alias of,
    // in panel order.
    const auto isOurAlias = [this](const KnobIPtr& alias) {
        const ShaderGroupInputNode* input = alias ? dynamic_cast<const ShaderGroupInputNode*>(alias->getHolder()) : nullptr;
        const NodePtr inputNode = input ? input->getNode() : NodePtr();

        return inputNode && (inputNode->getGroup().get() == this);
    };
    std::vector<KnobIPtr> masters;
    for (const KnobIPtr& knob : KnobsVec(getKnobs())) {
        const KnobsVec aliases = knob ? knob->getAliasesOfThis() : KnobsVec();
        if (std::any_of(aliases.begin(), aliases.end(), isOurAlias)) {
            masters.push_back(knob);
        }
    }

    struct Control {
        int input;
        KnobIPtr value;
        std::string name;
    };
    std::vector<Control> wanted;
    std::vector<std::string> blocked;
    for (int i = 0; i < getNInputs(); ++i) {
        ShaderGroupInputNode* input = getShaderGroupInput(i);
        const NodePtr inputNode = input ? input->getNode() : NodePtr();
        const KnobIPtr value = (inputNode && inputNode->isActivated()) ? input->getValueKnob() : KnobIPtr();
        if (!value) {
            continue;
        }
        const std::string name = input->getEffectivePortName();
        const KnobIPtr existing = getKnobByName(name);
        const bool ours = existing && (std::find(masters.begin(), masters.end(), existing) != masters.end());
        if ((NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name) != name) || (existing && !ours)) {
            blocked.push_back(name);
            continue;
        }
        wanted.push_back({ i, value, name });
    }

    // The controls already in place, in order, stay; the rest are made again after them.
    std::size_t kept = 0;
    while ((kept < wanted.size()) && (kept < masters.size())) {
        const KnobIPtr master = wanted[kept].value->getAliasMaster();
        if ((master != masters[kept]) || (master->getName() != wanted[kept].name)) {
            break;
        }
        ++kept;
    }
    for (std::size_t m = kept; m < masters.size(); ++m) {
        const KnobIPtr& master = masters[m];
        for (const KnobIPtr& alias : master->getAliasesOfThis()) {
            if (isOurAlias(alias)) {
                (void)alias->setKnobAsAliasOfThis(master, false);
            }
        }
        // Knobs the user linked to the control since keep it.
        if (master->getAliasesOfThis().empty()) {
            deleteKnob(master.get(), true);
        }
    }
    for (std::size_t w = kept; w < wanted.size(); ++w) {
        const Control& control = wanted[w];
        if (getKnobByName(control.name)) {
            blocked.push_back(control.name);
            continue;
        }
        try {
            (void)control.value->createDuplicateOnHolder(this, KnobPagePtr(), KnobGroupPtr(), -1, true, control.name,
                                                         shaderLabelFromScriptName(control.name), control.value->getHintToolTip(), true, true);
        } catch (const std::exception&) {
            blocked.push_back(control.name);
        }
    }
    for (const Control& control : wanted) {
        const bool connected = bool(node->getRealInput(control.input));
        const KnobIPtr master = control.value->getAliasMaster();
        control.value->setAllDimensionsEnabled(!connected);
        if (master && (master->getHolder() == this)) {
            master->setAllDimensionsEnabled(!connected);
        }
    }
    _blockedControls = blocked;
    _syncingControls = false;
    refreshWarning();
} // ShaderGroup::syncInputControls

void
ShaderGroup::refreshWarning()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    if (!onMainThread() || !node || !project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    if (isBatchingPorts()) {
        _warningPending = true;

        return;
    }
    _warningPending = false;
    std::string text = getProblem();
    const std::string label = node->getLabel_mt_safe();
    for (const NodePtr& output : getGroupOutputNodes()) {
        const NetworkGroupConnector* connector = connectorOf(output);
        if (connector && !networkInputOf(*output, 0)) {
            text += (text.empty() ? "" : "\n") + std::string("Group ") + label + ": output '" + connector->getEffectivePortName() + "' has nothing connected.";
        }
    }
    for (const std::string& name : _blockedControls) {
        text += (text.empty() ? "" : "\n") + std::string("Group ") + label + ": the input '" + name + "' has no control on the panel, which already has a parameter of that name: give its Group Input another Port Name.";
    }
    if (text.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, text);
    }
}

void
ShaderGroup::onPortBatchEnded()
{
    if (_controlsPending) {
        syncInputControls();
    }
    if (_warningPending) {
        refreshWarning();
    }
}

void
ShaderGroup::setSourcePrim(const std::string& primPath)
{
    if (const KnobStringPtr knob = _sourcePrim.lock()) {
        knob->setValue(primPath);
    }
}

std::string
ShaderGroup::getSourcePrim() const
{
    const KnobStringPtr knob = _sourcePrim.lock();

    return knob ? knob->getValue() : std::string();
}

NATRON_NAMESPACE_EXIT
