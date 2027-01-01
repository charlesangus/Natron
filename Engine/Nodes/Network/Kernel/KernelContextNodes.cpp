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

#include "KernelContextNodes.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";
const char* const kContextCategory = "Context";

struct ValueType {
    const char* id;
    const char* label;
    const char* prefix;
};

const ValueType kValueTypes[] = {
    { "float", "Float", "f" },
    { "int", "Int", "i" },
    { "vector2", "Vector 2", "u" },
    { "vector", "Vector", "v" },
    { "vector4", "Vector 4", "p" },
    { "matrix3", "Matrix 3", "3" },
    { "matrix", "Matrix", "4" },
    { "string", "String", "s" },
};

const int kValueTypeCount = (int)(sizeof(kValueTypes) / sizeof(kValueTypes[0]));

// The element classes of Read From Input, with the kernel function that reads each.
struct ElementClass {
    const char* id;
    const char* label;
    const char* function;
};

const ElementClass kElementClasses[] = {
    { "point", "Point", "point" },
    { "primitive", "Primitive", "prim" },
    { "vertex", "Vertex", "vertex" },
    { "detail", "Detail", "detail" },
};

const int kElementClassCount = (int)(sizeof(kElementClasses) / sizeof(kElementClasses[0]));

struct ExportChoice {
    const char* id;
    const char* label;
};

const ExportChoice kExportChoices[] = {
    { "never", "Never" },
    { "always", "Always" },
    { "whenInputConnected", "When Input Connected" },
};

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

// The output named value, once for each value type, which outlives every node.
const std::vector<OutputPortDescriptor>&
valueOutputs(int typeIndex)
{
    static const std::vector<std::vector<OutputPortDescriptor>> outputs = [] {
        std::vector<std::vector<OutputPortDescriptor>> ret;
        for (const ValueType& type : kValueTypes) {
            ret.push_back({ outputOf(kKernelValueOutput, type.id) });
        }

        return ret;
    }();

    return outputs[std::clamp(typeIndex, 0, kValueTypeCount - 1)];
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
portAttribute(const std::string& name,
              const std::string& type,
              const std::string& hint)
{
    NetworkAttribute attribute = knobAttribute(name, NetworkKnobKind::None, hint);
    attribute.linkable = true;
    attribute.portOnly = true;
    attribute.port.type = type;
    attribute.port.typeClass = typeClassOf(type);
    attribute.port.varying = true;

    return attribute;
}

NetworkAttribute
choiceAttribute(const std::string& name,
                const std::string& hint,
                const std::vector<std::pair<std::string, std::string>>& entries)
{
    NetworkAttribute attribute = knobAttribute(name, NetworkKnobKind::Choice, hint);
    for (const std::pair<std::string, std::string>& entry : entries) {
        NetworkChoice choice;
        choice.id = entry.first;
        choice.label = entry.second;
        choice.value = entry.first;
        attribute.choices.push_back(choice);
    }

    return attribute;
}

NetworkAttribute
typeAttribute()
{
    std::vector<std::pair<std::string, std::string>> entries;
    for (const ValueType& type : kValueTypes) {
        entries.emplace_back(type.id, type.label);
    }

    return choiceAttribute(kKernelContextNodeParamType, "The type of the attribute's value.", entries);
}

NetworkAttribute
nameAttribute()
{
    NetworkAttribute attribute = knobAttribute(kKernelContextNodeParamName, NetworkKnobKind::String, "The name of the attribute, without the '@'.");
    attribute.defaultText = "";

    return attribute;
}

NetworkNodeLayout
baseLayout(const std::string& pluginId,
           const char* label,
           const char* description,
           EffectInstance* (*build)(NodePtr))
{
    NetworkNodeLayout layout;

    layout.pluginId = pluginId;
    layout.label = label;
    layout.description = description;
    layout.category = kContextCategory;
    layout.grouping = std::string(kKernelNodeGroup) + "/" + kContextCategory;
    layout.targets = { kKernelTarget };
    layout.pages = { kControlsPage };
    layout.buildEffect = build;

    return layout;
}

std::vector<OutputPortDescriptor>
makeContextOutputs(const KernelContext& context,
                   int inputNb)
{
    std::vector<OutputPortDescriptor> outputs;
    for (const KernelContextBuiltin& builtin : context.getBuiltins()) {
        if (!context.hasInputBuiltin(inputNb, builtin.name)) {
            continue;
        }
        outputs.push_back(outputOf(builtin.name, builtin.type));
    }
    for (const KernelContextAttribute& attribute : context.getStandardAttributes()) {
        outputs.push_back(outputOf(attribute.name, attribute.type));
    }

    return outputs;
}

void
addContextOutputs(const KernelContext& context,
                  NetworkNodeLayout* layout)
{
    const std::vector<OutputPortDescriptor> outputs = makeContextOutputs(context, 0);
    layout->outputs.insert(layout->outputs.end(), outputs.begin(), outputs.end());
}

// The outputs of a Context or Input node reading input inputNb in context, made once: they must outlive every node.
const std::vector<OutputPortDescriptor>&
contextOutputs(const KernelContext& context,
               int inputNb)
{
    typedef std::pair<const KernelContext*, int> Key;
    static std::mutex lock;
    static std::map<Key, std::vector<OutputPortDescriptor>> outputs;
    std::lock_guard<std::mutex> guard(lock);
    const Key key(&context, inputNb);
    std::map<Key, std::vector<OutputPortDescriptor>>::iterator it = outputs.find(key);
    if (it == outputs.end()) {
        it = outputs.emplace(key, makeContextOutputs(context, inputNb)).first;
    }

    return it->second;
}

NetworkNodeLayout
contextLayout(const KernelContext& context)
{
    NetworkNodeLayout layout = baseLayout(kernelContextPluginId(context, KernelContextPlugin::Context), "Context",
                                          "What the kernel knows about the element it runs on: its element numbers, the counts of "
                                          "the geometry, the time, and the standard attributes.",
                                          &KernelContextNode::BuildEffect);

    addContextOutputs(context, &layout);
    layout.searchAliases = { "builtin", "time", "frame", "ptnum", "position" };

    return layout;
}

NetworkNodeLayout
graphInputLayout(const KernelContext& context)
{
    NetworkNodeLayout layout = baseLayout(kernelContextPluginId(context, KernelContextPlugin::GraphInput), "Input",
                                          "One of the graph's inputs. Its outputs read the element of that input whose number "
                                          "is the number of the element the kernel runs on: its element numbers, the counts of "
                                          "that input's geometry, the time, and the standard attributes. Input 0 is the "
                                          "geometry the kernel runs over.",
                                          &KernelGraphInputNode::BuildEffect);

    addContextOutputs(context, &layout);
    layout.graphInput = true;
    layout.searchAliases = { "input", "source", "second", "opinput" };

    return layout;
}

NetworkNodeLayout
outputLayout(const KernelContext& context)
{
    const std::string description = context.getOutputDescription();
    NetworkNodeLayout layout = baseLayout(kernelContextPluginId(context, KernelContextPlugin::Output), "Output",
                                          description.c_str(), &KernelOutputNode::BuildEffect);

    layout.builderResult = true;
    for (const KernelContextAttribute& attribute : context.getStandardAttributes()) {
        layout.attributes.push_back(portAttribute(attribute.name, attribute.type, context.getOutputPortHint(attribute)));
        layout.defaultPorts.push_back(attribute.name);
    }
    layout.searchAliases = { "result", "export", "write" };

    return layout;
}

NetworkNodeLayout
readAttributeLayout()
{
    NetworkNodeLayout layout = baseLayout(PLUGINID_KERNEL_READATTRIBUTE, "Read Attribute",
                                          "Reads an attribute of the element the kernel runs on.",
                                          &KernelReadAttributeNode::BuildEffect);

    layout.attributes.push_back(nameAttribute());
    layout.attributes.push_back(typeAttribute());
    NetworkAttribute defaultValue = knobAttribute(kKernelReadAttributeParamDefaultValue, NetworkKnobKind::Double,
                                                  "The value the node stands for when the attribute is missing. A float or int uses the first "
                                                  "component, a vector the first three.");
    defaultValue.dimensions = 4;
    defaultValue.defaults = { 0., 0., 0., 0. };
    defaultValue.dimensionNames = { "x", "y", "z", "w" };
    layout.attributes.push_back(defaultValue);
    NetworkAttribute defaultString = knobAttribute(kKernelReadAttributeParamDefaultString, NetworkKnobKind::String,
                                                   "The string the node stands for when a string attribute is missing.");
    layout.attributes.push_back(defaultString);
    layout.outputs = valueOutputs(0);
    for (const ValueType& type : kValueTypes) {
        layout.possibleOutputs.push_back(outputOf(kKernelValueOutput, type.id));
    }
    layout.searchAliases = { "attribute", "read", "get attribute" };

    return layout;
}

NetworkNodeLayout
writeAttributeLayout()
{
    NetworkNodeLayout layout = baseLayout(PLUGINID_KERNEL_WRITEATTRIBUTE, "Write Attribute",
                                          "Writes its value to an attribute of the element the kernel runs on, creating the "
                                          "attribute when the geometry lacks it.",
                                          &KernelWriteAttributeNode::BuildEffect);

    layout.attributes.push_back(nameAttribute());
    layout.attributes.push_back(typeAttribute());
    std::vector<std::pair<std::string, std::string>> exports;
    for (const ExportChoice& choice : kExportChoices) {
        exports.emplace_back(choice.id, choice.label);
    }
    NetworkAttribute exportMode = choiceAttribute(kKernelWriteAttributeParamExport,
                                                  "When the node writes: never, always, or only when its value input is connected.", exports);
    exportMode.defaultChoice = (int)KernelExportMode::WhenInputConnected;
    layout.attributes.push_back(exportMode);
    layout.attributes.push_back(portAttribute(kKernelWriteAttributeValuePort, "float", "The value to write."));
    NetworkAttribute condition = knobAttribute(kKernelWriteAttributeParamCondition, NetworkKnobKind::Bool,
                                               "Whether the node writes: it writes the elements where the condition is not zero and "
                                               "leaves the others as they are.");
    condition.defaults = { 1. };
    condition.linkable = true;
    condition.port.type = "int";
    condition.port.typeClass = typeClassOf("int");
    condition.port.varying = true;
    layout.attributes.push_back(condition);
    layout.defaultPorts = { kKernelWriteAttributeValuePort };
    layout.searchAliases = { "attribute", "export", "set attribute" };

    return layout;
}

NetworkNodeLayout
readFromInputLayout(const KernelContext& context)
{
    NetworkNodeLayout layout = baseLayout(kernelContextPluginId(context, KernelContextPlugin::ReadFromInput), "Read From Input",
                                          "Reads an attribute of an element of one of the kernel's inputs, such as the Second geometry.",
                                          &KernelReadFromInputNode::BuildEffect);

    std::vector<std::pair<std::string, std::string>> inputs;
    for (int i = 0; i < context.getInputCount(); ++i) {
        const std::string label = context.getInputLabel(i);
        inputs.emplace_back(std::to_string(i), label.empty() ? ("Input " + std::to_string(i)) : label);
    }
    NetworkAttribute input = choiceAttribute(kKernelReadFromInputParamInput, "The input to read from.", inputs);
    input.defaultChoice = std::min(1, std::max(0, context.getInputCount() - 1));
    layout.attributes.push_back(input);
    std::vector<std::pair<std::string, std::string>> classes;
    for (const ElementClass& elementClass : kElementClasses) {
        classes.emplace_back(elementClass.id, elementClass.label);
    }
    layout.attributes.push_back(choiceAttribute(kKernelReadFromInputParamClass, "The kind of element to read.", classes));
    layout.attributes.push_back(nameAttribute());
    layout.attributes.push_back(typeAttribute());
    NetworkAttribute element = knobAttribute(kKernelReadFromInputParamElement, NetworkKnobKind::Int,
                                             "The index of the element to read. Below zero reads the element the kernel is on. "
                                             "Ignored for the detail class.");
    element.linkable = true;
    element.port.type = "int";
    element.port.typeClass = PortTypeClass::Int;
    element.port.varying = true;
    element.defaults = { -1. };
    element.hasMinimum = true;
    element.minimum = -1.;
    layout.attributes.push_back(element);
    layout.outputs = valueOutputs(0);
    for (const ValueType& type : kValueTypes) {
        layout.possibleOutputs.push_back(outputOf(kKernelValueOutput, type.id));
    }
    layout.searchAliases = { "attribute", "point", "second", "lookup" };

    return layout;
}

std::string
floatLiteral(double value)
{
    std::ostringstream stream;

    stream.precision(9);
    stream << value;
    std::string text = stream.str();
    if (text.find_first_of(".eEn") == std::string::npos) {
        text += ".0";
    }

    return text;
}

std::string
quoted(const std::string& text)
{
    std::string ret = "\"";

    for (const char c : text) {
        if ((c == '"') || (c == '\\')) {
            ret += '\\';
        }
        ret += c;
    }
    ret += '"';

    return ret;
}

// A literal of type from its components; a matrix takes the first as the scale of an identity.
std::string
literalOf(const std::string& type,
          const double (&values)[4],
          const std::string& text)
{
    if (type == "int") {
        return std::to_string((long long)(values[0] < 0. ? values[0] - 0.5 : values[0] + 0.5));
    }
    if (type == "string") {
        return quoted(text);
    }
    if (type == "vector2") {
        return "{" + floatLiteral(values[0]) + ", " + floatLiteral(values[1]) + "}";
    }
    if (type == "vector") {
        return "{" + floatLiteral(values[0]) + ", " + floatLiteral(values[1]) + ", " + floatLiteral(values[2]) + "}";
    }
    if (type == "vector4") {
        return "{" + floatLiteral(values[0]) + ", " + floatLiteral(values[1]) + ", " + floatLiteral(values[2]) + ", " + floatLiteral(values[3]) + "}";
    }
    if ((type == "matrix3") || (type == "matrix")) {
        return "1";
    }

    return floatLiteral(values[0]);
}

int
valueTypeIndex(const std::string& type)
{
    for (int i = 0; i < kValueTypeCount; ++i) {
        if (type == kValueTypes[i].id) {
            return i;
        }
    }

    return -1;
}

struct ContextPluginRegistry {
    std::mutex mutex;
    std::set<std::string> registeredContexts;
    std::map<std::string, std::string> contextOfPlugin;
};

ContextPluginRegistry&
contextPluginRegistry()
{
    static ContextPluginRegistry registry;

    return registry;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

const std::vector<std::string>&
kernelAttributeTypes()
{
    static const std::vector<std::string> types = [] {
        std::vector<std::string> ret;
        for (const ValueType& type : kValueTypes) {
            ret.push_back(type.id);
        }

        return ret;
    }();

    return types;
}

const std::vector<std::string>&
kernelAttributeTypeLabels()
{
    static const std::vector<std::string> labels = [] {
        std::vector<std::string> ret;
        for (const ValueType& type : kValueTypes) {
            ret.push_back(type.label);
        }

        return ret;
    }();

    return labels;
}

std::string
kernelAttributePrefix(const std::string& type)
{
    const int index = valueTypeIndex(type);

    return (index < 0) ? std::string() : std::string(kValueTypes[index].prefix);
}

bool
isKernelAttributeName(const std::string& name)
{
    if (name.empty() || !(std::isalpha((unsigned char)name[0]) || (name[0] == '_'))) {
        return false;
    }

    return std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum((unsigned char)c) || (c == '_'); });
}

std::string
kernelContextPluginId(const KernelContext& context,
                      KernelContextPlugin kind)
{
    const char* geometryId = PLUGINID_KERNEL_CONTEXT;
    const char* name = "Context";

    switch (kind) {
    case KernelContextPlugin::Context:
        break;
    case KernelContextPlugin::GraphInput:
        geometryId = PLUGINID_KERNEL_GRAPHINPUT;
        name = "GraphInput";
        break;
    case KernelContextPlugin::Output:
        geometryId = PLUGINID_KERNEL_OUTPUT;
        name = "Output";
        break;
    case KernelContextPlugin::ReadFromInput:
        geometryId = PLUGINID_KERNEL_READFROMINPUT;
        name = "ReadFromInput";
        break;
    }
    const std::string id = context.getId();
    if (id == kKernelContextIdGeometry) {
        return geometryId;
    }

    return "kernel_" + id + "_" + name;
}

std::string
kernelContextIdOfPlugin(const std::string& pluginId)
{
    ContextPluginRegistry& registry = contextPluginRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, std::string>::const_iterator found = registry.contextOfPlugin.find(pluginId);

    return (found == registry.contextOfPlugin.end()) ? std::string() : found->second;
}

bool
kernelContextHostsPlugin(const KernelContext* context,
                         const std::string& pluginId)
{
    if (!context) {
        return true;
    }
    const std::string owner = kernelContextIdOfPlugin(pluginId);

    return owner.empty() || (owner == context->getId());
}

void
registerKernelContextPlugins(const KernelContext& context)
{
    const std::string id = context.getId();
    ContextPluginRegistry& registry = contextPluginRegistry();
    bool withShared = false;
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        if (!registry.registeredContexts.insert(id).second) {
            return;
        }
        withShared = (registry.registeredContexts.size() == 1);
    }

    std::vector<NetworkNodeLayout> layouts = {
        contextLayout(context),
        graphInputLayout(context),
        outputLayout(context),
    };
    if (withShared) {
        layouts.push_back(readAttributeLayout());
        layouts.push_back(writeAttributeLayout());
    }
    layouts.push_back(readFromInputLayout(context));
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        for (const KernelContextPlugin kind : { KernelContextPlugin::Context, KernelContextPlugin::GraphInput, KernelContextPlugin::Output, KernelContextPlugin::ReadFromInput }) {
            registry.contextOfPlugin[kernelContextPluginId(context, kind)] = id;
        }
    }
    for (const NetworkNodeLayout& layout : layouts) {
        if (const NetworkNodeLayout* added = NetworkNode::addLayout(layout)) {
            (void)NetworkNode::registerPlugin(*added);
        }
    }
}

KernelContextNode::KernelContextNode(NodePtr node)
    : KernelNode(node)
{
}

std::string
KernelContextNode::expandCode(const std::function<std::string(const std::string&)>& /*input*/,
                              const std::function<std::string(const std::string&)>& output) const
{
    const KernelContext* context = getNode() ? findKernelContext(*getNode()) : nullptr;
    std::string code;

    if (!context) {
        return code;
    }
    const int inputNb = std::max(0, getReadInput());
    const std::string attributeLead = (inputNb == 0) ? std::string("@") : ("@opinput" + std::to_string(inputNb) + "_");
    for (const KernelContextBuiltin& builtin : context->getBuiltins()) {
        const std::string local = findOutput(builtin.name) ? output(builtin.name) : std::string();
        if (!local.empty()) {
            code += local + " = " + context->readInputBuiltin(inputNb, builtin.name) + ";\n";
        }
    }
    for (const KernelContextAttribute& attribute : context->getStandardAttributes()) {
        const std::string local = findOutput(attribute.name) ? output(attribute.name) : std::string();
        if (!local.empty()) {
            code += local + " = " + kernelAttributePrefix(attribute.type) + attributeLead + attribute.name + ";\n";
        }
    }

    return code;
}

const std::vector<OutputPortDescriptor>&
KernelContextNode::getOutputPorts() const
{
    const NodePtr node = getNode();
    const KernelContext* context = node ? findKernelContext(*node) : nullptr;

    if (!context) {
        return KernelNode::getOutputPorts();
    }

    return contextOutputs(*context, std::max(0, getReadInput()));
}

KernelGraphInputNode::KernelGraphInputNode(NodePtr node)
    : KernelContextNode(node)
    , _order()
{
}

void
KernelGraphInputNode::initializeKnobs()
{
    KernelContextNode::initializeKnobs();

    KnobIntPtr knob = AppManager::createKnob<KnobInt>(this, tr("Input Order").toStdString());
    knob->setName(kNatronGroupInputOrderParamName);
    knob->setDefaultValue(-1);
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setSecret(true);
    if (KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(std::string(kControlsPage) + "Page"))) {
        page->addKnob(knob);
    }
    _order = knob;
}

int
KernelGraphInputNode::getGroupInputOrder() const
{
    const KnobIntPtr knob = _order.lock();

    return knob ? knob->getValue() : -1;
}

void
KernelGraphInputNode::setGroupInputOrder(int order)
{
    const KnobIntPtr knob = _order.lock();

    if (knob && (knob->getValue() != order)) {
        knob->setValue(order);
    }
}

int
KernelGraphInputNode::getInputIndex() const
{
    const NodePtr node = getNode();
    const NodeGroup* group = node ? dynamic_cast<const NodeGroup*>(node->getGroup().get()) : nullptr;

    if (group) {
        for (int i = 0; i < group->getNInputs(); ++i) {
            if (group->getGroupInputNode(i) == node) {
                return i;
            }
        }
    }

    return 0;
}

bool
KernelGraphInputNode::knobChanged(KnobI* k,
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

    return KernelContextNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

KernelOutputNode::KernelOutputNode(NodePtr node)
    : KernelNode(node)
{
}

std::string
KernelOutputNode::expandCode(const std::function<std::string(const std::string&)>& input,
                             const std::function<std::string(const std::string&)>& /*output*/) const
{
    const KernelContext* context = getNode() ? findKernelContext(*getNode()) : nullptr;
    const std::vector<std::string> ports = getPorts();
    std::string code;

    if (!context) {
        return code;
    }
    for (const KernelContextAttribute& attribute : context->getStandardAttributes()) {
        const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), attribute.name);
        if ((port == ports.end()) || !getNode()->getRealInput((int)(port - ports.begin()))) {
            continue;
        }
        code += kernelAttributePrefix(attribute.type) + "@" + attribute.name + " = " + input(attribute.name) + ";\n";
    }

    return code;
}

KernelTypedAttributeNode::KernelTypedAttributeNode(NodePtr node,
                                                   bool typedOutput)
    : KernelNode(node)
    , _typedOutput(typedOutput)
{
}

std::string
KernelTypedAttributeNode::getValueType() const
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelContextNodeParamType));
    const int index = knob ? std::clamp(knob->getValue(), 0, kValueTypeCount - 1) : 0;

    return kValueTypes[index].id;
}

std::string
KernelTypedAttributeNode::getAttributeName() const
{
    const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelContextNodeParamName));
    std::string name = knob ? knob->getValue() : std::string();
    const std::size_t first = name.find_first_not_of(" \t");

    if (first == std::string::npos) {
        return std::string();
    }
    name = name.substr(first, name.find_last_not_of(" \t") - first + 1);

    return name;
}

std::string
KernelTypedAttributeNode::getProblem() const
{
    const std::string name = getAttributeName();

    // A node typed without naming an attribute, such as a Group connector, names nothing wrongly.
    if (!getAttributeKnob(kKernelContextNodeParamName)) {
        return std::string();
    }
    if (name.empty()) {
        return "the attribute has no name";
    }
    if (!isKernelAttributeName(name)) {
        return "'" + name + "' is not an attribute name: use letters, digits and '_', not starting with a digit";
    }

    return std::string();
}

const std::vector<OutputPortDescriptor>&
KernelTypedAttributeNode::getOutputPorts() const
{
    return _typedOutput ? valueOutputs(std::max(0, valueTypeIndex(getValueType()))) : KernelNode::getOutputPorts();
}

bool
KernelTypedAttributeNode::hasVaryingOutputs() const
{
    return _typedOutput;
}

PortDescriptor
KernelTypedAttributeNode::describeInputPort(const NetworkAttribute& attribute) const
{
    PortDescriptor port = attribute.port;

    if (!_typedOutput && (attribute.name == kKernelWriteAttributeValuePort)) {
        port.type = getValueType();
        port.typeClass = typeClassOf(port.type);
    }

    return port;
}

bool
KernelTypedAttributeNode::hasVaryingInputs() const
{
    return !_typedOutput;
}

void
KernelTypedAttributeNode::followPipeInput(const PortDescriptor& input,
                                          const std::vector<std::string>& /*inputTargets*/)
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelContextNodeParamType));
    const int index = valueTypeIndex(input.type);

    if (_typedOutput && knob && (index >= 0) && (knob->getValue() != index)) {
        knob->setValue(index);
    }
}

void
KernelTypedAttributeNode::onKnobsLoaded()
{
    KernelNode::onKnobsLoaded();
    refreshInputPorts();
}

bool
KernelTypedAttributeNode::knobChanged(KnobI* k,
                                      ValueChangedReasonEnum reason,
                                      ViewSpec view,
                                      double time,
                                      bool originatedFromMainThread)
{
    if (KernelNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    const KnobIPtr type = getAttributeKnob(kKernelContextNodeParamType);
    if (type && (k == type.get()) && onMainThread()) {
        refreshInputPorts();

        return true;
    }

    return false;
}

bool
KernelTypedAttributeNode::isPortConnected(const std::string& port) const
{
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);

    return getNode() && (it != ports.end()) && networkInputOf(*getNode(), (int)(it - ports.begin()));
}

KernelReadAttributeNode::KernelReadAttributeNode(NodePtr node)
    : KernelTypedAttributeNode(node, true)
{
}

std::string
KernelReadAttributeNode::getDefaultLiteral() const
{
    double values[4] = { 0., 0., 0., 0. };
    const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kKernelReadAttributeParamDefaultValue));
    const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelReadAttributeParamDefaultString));

    for (int i = 0; knob && (i < std::min(4, knob->getDimension())); ++i) {
        values[i] = knob->getValue(i);
    }

    return literalOf(getValueType(), values, text ? text->getValue() : std::string());
}

std::string
KernelReadAttributeNode::expandCode(const std::function<std::string(const std::string&)>& /*input*/,
                                    const std::function<std::string(const std::string&)>& output) const
{
    if (!getProblem().empty()) {
        return std::string();
    }

    return output(kKernelValueOutput) + " = " + kernelAttributePrefix(getValueType()) + "@" + getAttributeName() + ";\n";
}

KernelWriteAttributeNode::KernelWriteAttributeNode(NodePtr node)
    : KernelTypedAttributeNode(node, false)
{
}

KernelExportMode
KernelWriteAttributeNode::getExportMode() const
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelWriteAttributeParamExport));
    const int index = knob ? std::clamp(knob->getValue(), 0, 2) : (int)KernelExportMode::WhenInputConnected;

    return (KernelExportMode)index;
}

bool
KernelWriteAttributeNode::isExported() const
{
    switch (getExportMode()) {
    case KernelExportMode::Never:
        return false;
    case KernelExportMode::Always:
        return true;
    case KernelExportMode::WhenInputConnected:
        return isPortConnected(kKernelWriteAttributeValuePort);
    }

    return false;
}

std::string
KernelWriteAttributeNode::expandCode(const std::function<std::string(const std::string&)>& input,
                                     const std::function<std::string(const std::string&)>& /*output*/) const
{
    if (!isExported() || !getProblem().empty()) {
        return std::string();
    }
    std::string value;
    if (isPortConnected(kKernelWriteAttributeValuePort)) {
        value = input(kKernelWriteAttributeValuePort);
    } else {
        const double zeros[4] = { 0., 0., 0., 0. };
        value = literalOf(getValueType(), zeros, std::string());
    }

    const std::string write = kernelAttributePrefix(getValueType()) + "@" + getAttributeName() + " = " + value + ";\n";
    const KnobIPtr condition = getAttributeKnob(kKernelWriteAttributeParamCondition);
    const KnobBoolPtr toggle = std::dynamic_pointer_cast<KnobBool>(condition);
    const bool always = !isPortConnected(kKernelWriteAttributeParamCondition)
        && (!toggle || (!toggle->isAnimated(0) && toggle->getExpression(0).empty() && toggle->getValue()));
    if (always) {
        return write;
    }

    return "if (" + input(kKernelWriteAttributeParamCondition) + ") {\n" + write + "}\n";
}

KernelReadFromInputNode::KernelReadFromInputNode(NodePtr node)
    : KernelTypedAttributeNode(node, true)
{
}

int
KernelReadFromInputNode::getInputIndex() const
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelReadFromInputParamInput));

    return knob ? std::max(0, knob->getValue()) : 0;
}

std::string
KernelReadFromInputNode::expandCode(const std::function<std::string(const std::string&)>& input,
                                    const std::function<std::string(const std::string&)>& output) const
{
    if (!getProblem().empty()) {
        return std::string();
    }
    const KnobChoicePtr classKnob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelReadFromInputParamClass));
    const ElementClass& elementClass = kElementClasses[classKnob ? std::clamp(classKnob->getValue(), 0, kElementClassCount - 1) : 0];
    std::string call = std::string(elementClass.function) + "(" + std::to_string(getInputIndex()) + ", " + quoted(getAttributeName());

    if (std::string(elementClass.id) != "detail") {
        std::string element = "@elemnum";
        if (isPortConnected(kKernelReadFromInputParamElement)) {
            element = input(kKernelReadFromInputParamElement);
        } else if (const KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(getAttributeKnob(kKernelReadFromInputParamElement))) {
            if (knob->getValue() >= 0) {
                element = std::to_string(knob->getValue());
            }
        }
        call += ", " + element;
    }

    return output(kKernelValueOutput) + " = " + call + ");\n";
}

NATRON_NAMESPACE_EXIT
