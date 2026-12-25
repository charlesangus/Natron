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

#include "KernelStructureNodes.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>

#include <QCoreApplication>
#include <QThread>

#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";
const char* const kStructureCategory = "Structure";

const char* const kDefaultCode = "result = value;";
const char* const kDefaultInputs = "float value";
const char* const kDefaultOutputs = "float result";

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

bool
isReservedWord(const std::string& name)
{
    static const std::set<std::string> words = {
        "if",
        "else",
        "for",
        "foreach",
        "while",
        "do",
        "return",
        "break",
        "continue",
        "function",
        "const",
        "export",
        "void",
        "int",
        "float",
        "vector2",
        "vector",
        "vector4",
        "matrix3",
        "matrix2",
        "matrix",
        "string",
        "dict",
        "bsdf",
    };

    return words.count(name) != 0;
}

std::vector<std::string>
splitLines(const std::string& text)
{
    std::vector<std::string> lines;
    std::string line;

    for (const char c : text) {
        if (c == '\n') {
            lines.push_back(line);
            line.clear();
        } else if (c != '\r') {
            line += c;
        }
    }
    lines.push_back(line);

    return lines;
}

std::string
codeBody(const std::string& code)
{
    std::string body;

    for (const std::string& line : splitLines(code)) {
        body += line + "\n";
    }
    const std::size_t last = body.find_last_not_of(" \t\n");

    return (last == std::string::npos) ? std::string() : body.substr(0, last + 1);
}

// The innermost kernel graph holding group, which owns the parameters the ch functions read.
const NetworkBuilder*
kernelContextBuilder(const NodeCollectionPtr& group)
{
    NodeCollectionPtr current = group;
    while (current) {
        if (dynamic_cast<const KernelContextProvider*>(current.get())) {
            return dynamic_cast<const NetworkBuilder*>(current.get());
        }
        const NodeGroup* parent = dynamic_cast<const NodeGroup*>(current.get());
        const NodePtr parentNode = parent ? parent->getNode() : NodePtr();
        current = parentNode ? parentNode->getGroup() : NodeCollectionPtr();
    }

    return nullptr;
}

PortTypeClass
typeClassOf(const std::string& type)
{
    const std::map<std::string, PortTypeClass>::const_iterator it = kernelPortTypeTable().find(type);

    return (it == kernelPortTypeTable().end()) ? PortTypeClass::Custom : it->second;
}

NetworkAttribute
knobAttribute(const std::string& name,
              const std::string& hint,
              const std::string& defaultText)
{
    NetworkAttribute attribute;
    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = kControlsPage;
    attribute.knob = NetworkKnobKind::Table;
    attribute.defaultText = defaultText;

    return attribute;
}

NetworkAttribute
inputAttribute(const KernelCodePort& port,
               const std::string& hint)
{
    NetworkAttribute attribute;
    attribute.name = port.name;
    attribute.label = port.name;
    attribute.hint = hint;
    attribute.page = kControlsPage;
    attribute.linkable = true;
    attribute.portOnly = true;
    attribute.port.attribute = port.name;
    attribute.port.page = kControlsPage;
    attribute.port.type = port.type;
    attribute.port.typeClass = typeClassOf(port.type);
    attribute.port.varying = true;

    return attribute;
}

// Whether next, made by inputAttribute(), is current again: every published list is kept for the
// node's life, so an unchanged one is not published twice.
bool
sameInputAttributes(const std::vector<NetworkAttribute>* current,
                    const std::vector<NetworkAttribute>& next)
{
    if (!current || (current->size() != next.size())) {
        return false;
    }
    for (std::size_t i = 0; i < next.size(); ++i) {
        const NetworkAttribute& a = (*current)[i];
        const NetworkAttribute& b = next[i];
        if ((a.name != b.name) || (a.hint != b.hint) || (a.port.type != b.port.type)) {
            return false;
        }
    }

    return true;
}

OutputPortDescriptor
outputDescriptor(const std::string& name,
                 const std::string& type)
{
    OutputPortDescriptor descriptor;
    descriptor.name = name;
    descriptor.type = type;
    descriptor.typeClass = typeClassOf(type);

    return descriptor;
}

// The text a saved text knob holds, fallback when it was not saved.
std::string
savedText(const Serialization::NodeSerialization& serialization,
          const char* knobName,
          const std::string& fallback)
{
    for (const Serialization::KnobSerialization& knob : serialization.knobs) {
        if ((knob.name != knobName) || knob.dimensions.empty() || !knob.dimensions[0].value) {
            continue;
        }
        if (const std::string* text = std::get_if<std::string>(&*knob.dimensions[0].value)) {
            return *text;
        }
    }

    return fallback;
}

NetworkNodeLayout
codeLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_KERNEL_CODE;
    layout.label = "Code";
    layout.description = "Kernel source of your own, with the inputs and outputs you list. The code runs in a scope of its "
                         "own: each input is a variable of its name, each output a variable of its name that starts at "
                         "zero and leaves the node as the code leaves it.";
    layout.category = kStructureCategory;
    layout.grouping = std::string(kKernelNodeGroup) + "/" + kStructureCategory;
    layout.targets = { kKernelTarget };
    layout.pages = { kControlsPage };
    layout.searchAliases = { "code", "snippet", "script", "expression", "vex" };
    layout.buildEffect = &KernelCodeNode::BuildEffect;
    layout.attributes.push_back(knobAttribute(kKernelCodeParamInputs,
                                              "The inputs, one per line as a type then a name, such as \"vector position\". The types are float, int, "
                                              "vector2, vector, vector4, matrix3, matrix and string.",
                                              kDefaultInputs));
    layout.attributes.push_back(knobAttribute(kKernelCodeParamOutputs,
                                              "The outputs, one per line as a type then a name, such as \"float mask\".",
                                              kDefaultOutputs));
    layout.attributes.push_back(knobAttribute(kKernelCodeParamCode,
                                              "The kernel source. Read the inputs by name and set the outputs by name.",
                                              kDefaultCode));

    return layout;
}

const char* const kDefaultValues = "float value";

const KernelBlockKind kBlockKinds[] = { KernelBlockKind::ForLoop, KernelBlockKind::WhileLoop };

std::string
blockPluginId(KernelBlockKind kind,
              bool begin)
{
    switch (kind) {
    case KernelBlockKind::ForLoop:
        return begin ? PLUGINID_KERNEL_FORLOOPBEGIN : PLUGINID_KERNEL_FORLOOPEND;
    case KernelBlockKind::WhileLoop:
        break;
    }

    return begin ? PLUGINID_KERNEL_WHILELOOPBEGIN : PLUGINID_KERNEL_WHILELOOPEND;
}

typedef EffectInstance* (*EffectBuilder)(NodePtr);

EffectBuilder
blockBuilder(KernelBlockKind kind,
             bool begin)
{
    switch (kind) {
    case KernelBlockKind::ForLoop:
        return begin ? &KernelBlockNode::BuildEffect<KernelBlockKind::ForLoop, true> : &KernelBlockNode::BuildEffect<KernelBlockKind::ForLoop, false>;
    case KernelBlockKind::WhileLoop:
        break;
    }

    return begin ? &KernelBlockNode::BuildEffect<KernelBlockKind::WhileLoop, true> : &KernelBlockNode::BuildEffect<KernelBlockKind::WhileLoop, false>;
}

// A port of the block's own, with a knob of kind unless it is None.
NetworkAttribute
blockPortAttribute(const std::string& name,
                   const std::string& type,
                   NetworkKnobKind knob,
                   double defaultValue,
                   const std::string& hint)
{
    NetworkAttribute attribute;
    attribute.name = name;
    attribute.label = shaderLabelFromScriptName(name);
    attribute.hint = hint;
    attribute.page = kControlsPage;
    attribute.knob = knob;
    if (knob != NetworkKnobKind::None) {
        attribute.defaults = { defaultValue };
    } else {
        attribute.portOnly = true;
    }
    if (knob == NetworkKnobKind::Int) {
        attribute.hasMinimum = true;
        attribute.minimum = 0.;
        attribute.hasDisplayMaximum = true;
        attribute.displayMaximum = 100.;
    }
    attribute.linkable = true;
    attribute.port.attribute = name;
    attribute.port.page = kControlsPage;
    attribute.port.type = type;
    attribute.port.typeClass = typeClassOf(type);
    attribute.port.varying = true;

    return attribute;
}

NetworkNodeLayout
blockLayout(KernelBlockKind kind,
            bool begin)
{
    const std::string label = KernelBlockNode::kindLabel(kind);
    NetworkNodeLayout layout;

    layout.pluginId = blockPluginId(kind, begin);
    layout.label = label + (begin ? " Begin" : " End");
    layout.category = kStructureCategory;
    layout.grouping = std::string(kKernelNodeGroup) + "/" + kStructureCategory;
    layout.targets = { kKernelTarget };
    layout.pages = { kControlsPage };
    layout.buildEffect = blockBuilder(kind, begin);
    switch (kind) {
    case KernelBlockKind::ForLoop:
        layout.searchAliases = { "for", "loop", "repeat", "block" };
        layout.description = begin ? "Starts a For Loop block. The nodes between it and its For Loop End run as many times as "
                                     "the End's Iterations. Inside the block its outputs are the values it carries as the "
                                     "previous run left them, and iteration is the End's Start on the first run and goes up by "
                                     "its Step on each run after it."
                                   : "Ends a For Loop block. Iterations sets how many times the block runs, and Start and Step "
                                     "the Begin's iteration output. Its inputs give the values each run leaves for the next, and "
                                     "its stop condition, computed from them, whether to end the block early; its outputs are "
                                     "the values after the last run.";
        break;
    case KernelBlockKind::WhileLoop:
        layout.searchAliases = { "while", "loop", "repeat", "block" };
        layout.description = begin ? "Starts a While Loop block. The nodes between it and its While Loop End run while the "
                                     "condition holds: this node's before the first run, the While Loop End's after each run. "
                                     "Inside the block its outputs are the values it carries as the previous run left them, and "
                                     "iteration counts the runs from 0. A loop that never ends runs until the render is "
                                     "cancelled."
                                   : "Ends a While Loop block. Its inputs give the values each run leaves for the next, and its "
                                     "condition, computed from them, whether to run again; its outputs are the values after the "
                                     "last run.";
        break;
    }
    if (!begin) {
        NetworkAttribute name;
        name.name = kKernelBlockParamLoopName;
        name.label = shaderLabelFromScriptName(kKernelBlockParamLoopName);
        name.hint = "The loop's name, which sets the colour the node graph draws the loop in.";
        name.page = kControlsPage;
        name.knob = NetworkKnobKind::String;
        layout.attributes.push_back(name);
    }
    layout.attributes.push_back(knobAttribute(kKernelBlockParamValues,
                                              begin ? "The values the block carries, one per line as a type then a name, such as \"vector position\". "
                                                      "Each is an input, its value before the block, and an output, its value inside it. The "
                                                      "types are float, int, vector2, vector, vector4, matrix3, matrix and string."
                                                    : "The values the block gives out, one per line as a type then a name, such as \"vector position\". "
                                                      "Each must be a value the Begin carries, of the same type: an input, its value when a run ends, "
                                                      "and an output, its value after the block.",
                                              kDefaultValues));
    const std::string link = KernelBlockNode::linkType(kind);
    if (begin) {
        if (kind == KernelBlockKind::WhileLoop) {
            layout.attributes.push_back(blockPortAttribute(kKernelBlockParamCondition, "int", NetworkKnobKind::Bool, 1.,
                                                           "Whether the block runs at all: any value but zero runs it once, "
                                                           "after which the While Loop End's condition decides."));
            layout.defaultPorts = { kKernelBlockParamCondition };
        }
        layout.outputs.push_back(outputDescriptor(kKernelBlockOutput, link));
        layout.outputs.push_back(outputDescriptor(kKernelBlockIterationOutput, "int"));
    } else {
        layout.attributes.push_back(blockPortAttribute(kKernelBlockBeginPort, link, NetworkKnobKind::None, 0.,
                                                       "The block output of the " + label + " Begin this node ends the block of."));
        layout.defaultPorts = { kKernelBlockBeginPort };
        if (kind == KernelBlockKind::ForLoop) {
            NetworkAttribute iterations = blockPortAttribute(kKernelBlockParamIterations, "int", NetworkKnobKind::Int, 4.,
                                                             "How many times the block runs. Read before the first run, so it cannot "
                                                             "come from inside the block.");
            iterations.hasDisplayMinimum = true;
            iterations.displayMinimum = 1.;
            iterations.displayMaximum = 64.;
            layout.attributes.push_back(iterations);
            NetworkAttribute start = blockPortAttribute(kKernelBlockParamStart, "int", NetworkKnobKind::Int, 0.,
                                                        "The For Loop Begin's iteration output on the first run.");
            start.hasMinimum = false;
            layout.attributes.push_back(start);
            NetworkAttribute step = blockPortAttribute(kKernelBlockParamStep, "int", NetworkKnobKind::Int, 1.,
                                                       "What the For Loop Begin's iteration output goes up by from one run to "
                                                       "the next.");
            step.hasMinimum = false;
            step.hasDisplayMinimum = true;
            step.displayMinimum = 1.;
            step.displayMaximum = 10.;
            layout.attributes.push_back(step);
            layout.attributes.push_back(blockPortAttribute(kKernelBlockParamStopCondition, "int", NetworkKnobKind::Bool, 0.,
                                                           "Whether to end the block after this run, from the values it leaves: any "
                                                           "value but zero ends it before the next run."));
            layout.defaultPorts.push_back(kKernelBlockParamStopCondition);
        } else {
            layout.attributes.push_back(blockPortAttribute(kKernelBlockParamCondition, "int", NetworkKnobKind::Bool, 0.,
                                                           "Whether to run the block again, from the values this run leaves: any value but zero runs it again."));
            layout.defaultPorts.push_back(kKernelBlockParamCondition);
        }
    }

    return layout;
}

// The names a block's values may not have: its own attributes' and outputs'.
const std::vector<std::string>&
blockReservedNames()
{
    static const std::vector<std::string> names = {
        kKernelBlockParamValues,
        kKernelBlockParamCondition,
        kKernelBlockParamIterations,
        kKernelBlockParamStart,
        kKernelBlockParamStep,
        kKernelBlockParamStopCondition,
        kKernelBlockBeginPort,
        kKernelBlockOutput,
        kKernelBlockIterationOutput,
        kKernelBlockParamLoopName,
    };

    return names;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::vector<KernelCodePort>
parseKernelCodePorts(const std::string& text,
                     const std::vector<std::string>& reserved,
                     std::vector<std::string>* problems)
{
    std::vector<KernelCodePort> ports;
    std::set<std::string> taken(reserved.begin(), reserved.end());
    const std::vector<std::string> lines = splitLines(text);

    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::istringstream words(lines[i]);
        std::string type;
        std::string name;
        std::string extra;
        if (!(words >> type)) {
            continue;
        }
        const std::string where = "Line " + std::to_string(i + 1) + ": ";
        std::string problem;
        if (!(words >> name) || (words >> extra)) {
            problem = "expected a type and a name, such as \"float amount\"";
        } else if (!kernelPortTypeTable().count(type)) {
            problem = "'" + type + "' is not a type a port can have";
        } else if (!isKernelAttributeName(name) || isReservedWord(name)) {
            problem = "'" + name + "' cannot be a name: use letters, digits and '_', not starting with a digit, and no keyword or type name";
        } else if (taken.count(name)) {
            problem = "'" + name + "' is already used";
        }
        if (!problem.empty()) {
            if (problems) {
                problems->push_back(where + problem);
            }
            continue;
        }
        taken.insert(name);
        ports.push_back(KernelCodePort { type, name });
    }

    return ports;
}

void
KernelOutputList::set(std::vector<OutputPortDescriptor> outputs)
{
    const std::vector<OutputPortDescriptor>* current = get();
    if (current && (*current == outputs)) {
        return;
    }
    _history.push_back(std::make_unique<const std::vector<OutputPortDescriptor>>(std::move(outputs)));
    _current.store(_history.back().get(), std::memory_order_release);
}

void
registerKernelStructurePlugins()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* added = NetworkNode::addLayout(codeLayout())) {
            (void)NetworkNode::registerPlugin(*added);
        }
        for (const KernelBlockKind kind : kBlockKinds) {
            for (const bool begin : { true, false }) {
                if (const NetworkNodeLayout* added = NetworkNode::addLayout(blockLayout(kind, begin))) {
                    (void)NetworkNode::registerPlugin(*added);
                }
            }
        }
    });
}

KernelCodeNode::KernelCodeNode(NodePtr node)
    : KernelNode(node)
    , _outputs()
{
    setPortLists(kDefaultInputs, kDefaultOutputs);
    publishDefaultPorts();
}

std::string
KernelCodeNode::textOf(const char* knob) const
{
    const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(knob));

    return text ? text->getValue() : std::string();
}

std::string
KernelCodeNode::getCode() const
{
    return textOf(kKernelCodeParamCode);
}

std::string
KernelCodeNode::bodyOf() const
{
    return codeBody(getCode());
}

std::vector<std::string>
KernelCodeNode::reservedNames() const
{
    std::vector<std::string> names = { kKernelCodeParamCode, kKernelCodeParamInputs, kKernelCodeParamOutputs };
    const KernelContext* context = getNode() ? findKernelContext(*getNode()) : nullptr;

    if (context) {
        for (const KernelContextBuiltin& builtin : context->getBuiltins()) {
            names.push_back(builtin.name);
        }
    }

    return names;
}

void
KernelCodeNode::readLists(std::vector<KernelCodePort>* inputs,
                          std::vector<KernelCodePort>* outputs,
                          std::vector<std::string>* problems) const
{
    std::vector<std::string> reserved = reservedNames();
    std::vector<std::string> inputProblems;
    std::vector<std::string> outputProblems;

    *inputs = parseKernelCodePorts(textOf(kKernelCodeParamInputs), reserved, &inputProblems);
    for (const KernelCodePort& port : *inputs) {
        reserved.push_back(port.name);
    }
    *outputs = parseKernelCodePorts(textOf(kKernelCodeParamOutputs), reserved, &outputProblems);
    if (problems) {
        for (const std::string& problem : inputProblems) {
            problems->push_back("Inputs: " + problem);
        }
        for (const std::string& problem : outputProblems) {
            problems->push_back("Outputs: " + problem);
        }
    }
}

std::vector<KernelCodePort>
KernelCodeNode::getInputs() const
{
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;

    readLists(&inputs, &outputs, nullptr);

    return inputs;
}

std::vector<KernelCodePort>
KernelCodeNode::getOutputs() const
{
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;

    readLists(&inputs, &outputs, nullptr);

    return outputs;
}

std::string
KernelCodeNode::getProblem() const
{
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;
    std::vector<std::string> problems;

    readLists(&inputs, &outputs, &problems);
    std::string text;
    for (const std::string& problem : problems) {
        text += (text.empty() ? "" : "\n") + problem;
    }

    return text;
}

std::string
KernelCodeNode::expandCode(const std::function<std::string(const std::string&)>& input,
                           const std::function<std::string(const std::string&)>& output) const
{
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;
    readLists(&inputs, &outputs, nullptr);
    std::string code = "{\n";

    for (const KernelCodePort& port : inputs) {
        code += port.type + " " + port.name + " = " + input(port.name) + ";\n";
    }
    for (const KernelCodePort& port : outputs) {
        code += port.type + " " + port.name + ";\n";
    }
    const std::string body = bodyOf();
    if (!body.empty()) {
        code += body + "\n";
    }
    for (const KernelCodePort& port : outputs) {
        const std::string local = output(port.name);
        if (!local.empty()) {
            code += local + " = " + port.name + ";\n";
        }
    }
    code += "}\n";

    return code;
}

std::vector<KernelInputAttribute>
KernelCodeNode::kernelInputAttributes(int input) const
{
    std::vector<KernelInputAttribute> variables;
    if (input != 0) {
        return variables;
    }
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;
    readLists(&inputs, &outputs, nullptr);
    for (const std::vector<KernelCodePort>* ports : { &inputs, &outputs }) {
        for (const KernelCodePort& port : *ports) {
            std::string base = port.type;
            const bool array = base.size() > 2 && base.compare(base.size() - 2, 2, "[]") == 0;
            if (array) {
                base.resize(base.size() - 2);
            }
            for (int t = int(KernelBaseType::eInt); t <= int(KernelBaseType::eString); ++t) {
                if (base == kernelBaseTypeName(KernelBaseType(t))) {
                    variables.push_back({ port.name, KernelType(KernelBaseType(t), array), KernelAttributeClass::eVariable });
                    break;
                }
            }
        }
    }

    return variables;
}

std::vector<std::string>
KernelCodeNode::kernelParameterNames() const
{
    std::vector<std::string> names;
    const NodePtr node = getNode();
    const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    const NetworkBuilder* builder = group ? kernelContextBuilder(group) : nullptr;
    if (builder) {
        for (const auto& entry : KernelParameterNode::readParameters(*builder, getCurrentTime(), ViewIdx(0))) {
            names.push_back(entry.first);
        }
    }

    return names;
}

bool
KernelCodeNode::diagnoseKernelSource(const std::string& source,
                                     KernelCompileError& error) const
{
    const NodePtr node = getNode();
    const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    const KernelContext* context = group ? findKernelContext(group) : nullptr;
    if (!context) {
        return true;
    }
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;
    readLists(&inputs, &outputs, nullptr);

    // The scope expandCode() makes, with the inputs left unset: the values they read from
    // upstream do not change what compiles.
    std::string code = "{\n";
    for (const KernelCodePort& port : inputs) {
        code += port.type + " " + port.name + ";\n";
    }
    for (const KernelCodePort& port : outputs) {
        code += port.type + " " + port.name + ";\n";
    }
    const int firstLine = 2 + (int)inputs.size() + (int)outputs.size();
    const std::string body = codeBody(source);
    const std::vector<std::string> bodyLines = splitLines(body);
    code += body + "\n}\n";

    const NetworkBuilder* builder = kernelContextBuilder(group);
    const GeoKernelParameters parameters = builder ? KernelParameterNode::readParameters(*builder, getCurrentTime(), ViewIdx(0)) : GeoKernelParameters();
    // The domain changes how a program runs, never whether it compiles.
    const std::unique_ptr<KernelBinding> contextBinding = context->createBinding(0);
    if (!contextBinding) {
        return true;
    }
    std::optional<GeoKernelBinding> geoBinding;
    const KernelBinding* binding = contextBinding.get();
    if (const GeoKernelBinding* geo = dynamic_cast<const GeoKernelBinding*>(contextBinding.get())) {
        // A context's own binding has no parameters, so every ch function would be unknown.
        geoBinding.emplace(geo->runOver(), &parameters);
        binding = &*geoBinding;
    }
    KernelProgram program;
    if (kernelCompile(code, *binding, program, error)) {
        return true;
    }
    const int lastLine = (int)bodyLines.size();
    const int line = error.line - firstLine + 1;
    if (line < 1) {
        error.line = 1;
        error.column = 1;
    } else if (line > lastLine) {
        // Past the code, at the scope's closing brace: an unclosed block or a missing ';'.
        error.line = std::max(lastLine, 1);
        error.column = (int)(bodyLines.empty() ? 0 : bodyLines.back().size()) + 1;
    } else {
        error.line = line;
    }

    return false;
}

KernelNode::UserLines
KernelCodeNode::userLines() const
{
    std::vector<KernelCodePort> inputs;
    std::vector<KernelCodePort> outputs;
    readLists(&inputs, &outputs, nullptr);
    const std::string body = bodyOf();
    UserLines lines;

    if (!body.empty()) {
        lines.first = 2 + (int)inputs.size() + (int)outputs.size();
        lines.count = (int)std::count(body.begin(), body.end(), '\n') + 1;
    }

    return lines;
}

const std::vector<OutputPortDescriptor>&
KernelCodeNode::getOutputPorts() const
{
    const std::vector<OutputPortDescriptor>* outputs = _outputs.get();

    return outputs ? *outputs : KernelNode::getOutputPorts();
}

bool
KernelCodeNode::hasVaryingOutputs() const
{
    return true;
}

void
KernelCodeNode::setPortLists(const std::string& inputsText,
                             const std::string& outputsText)
{
    std::vector<std::string> reserved = reservedNames();
    const std::vector<KernelCodePort> inputs = parseKernelCodePorts(inputsText, reserved, nullptr);
    for (const KernelCodePort& port : inputs) {
        reserved.push_back(port.name);
    }
    const std::vector<KernelCodePort> outputs = parseKernelCodePorts(outputsText, reserved, nullptr);
    std::vector<NetworkAttribute> attributes;
    std::vector<OutputPortDescriptor> descriptors;

    _inputNames.clear();
    _outputNames.clear();
    for (const KernelCodePort& port : inputs) {
        attributes.push_back(inputAttribute(port, "The value of " + port.name + " in the code."));
        _inputNames.push_back(port.name);
    }
    for (const KernelCodePort& port : outputs) {
        descriptors.push_back(outputDescriptor(port.name, port.type));
        _outputNames.push_back(port.name);
    }
    if (!sameInputAttributes(getExtraAttributes(), attributes)) {
        setExtraAttributes(std::move(attributes));
    }
    _outputs.set(std::move(descriptors));
}

void
KernelCodeNode::initializeKnobs()
{
    KernelNode::initializeKnobs();
    const NodePtr node = getNode();
    const KernelContext* context = node ? findKernelContext(*node) : nullptr;
    const KnobStringPtr code = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelCodeParamCode));
    if (context && code) {
        code->setAsKernelCode(kernelCatalogueContextId(*context));
    }
}

void
KernelCodeNode::restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization)
{
    setPortLists(savedText(*serialization, kKernelCodeParamInputs, kDefaultInputs),
                 savedText(*serialization, kKernelCodeParamOutputs, kDefaultOutputs));
}

bool
KernelCodeNode::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    if (KernelNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    const KnobIPtr inputs = getAttributeKnob(kKernelCodeParamInputs);
    const KnobIPtr outputs = getAttributeKnob(kKernelCodeParamOutputs);
    if (!onMainThread() || !((inputs && (k == inputs.get())) || (outputs && (k == outputs.get())))) {
        return false;
    }
    const std::vector<std::string> inputsBefore = _inputNames;
    const std::vector<std::string> outputsBefore = _outputNames;
    setPortLists(textOf(kKernelCodeParamInputs), textOf(kKernelCodeParamOutputs));
    // Renaming from the knob's own edit, which undo repeats the other way, keeps the connections
    // without a separate undoable step.
    std::string from;
    std::string to;
    if (detectPortRename(inputsBefore, _inputNames, &from, &to)) {
        renamePort(from, to);
    }
    // No ports given: the inputs are shown in the order of the list.
    setPorts(std::vector<std::string>());
    refreshInputPorts();
    noteOutputsChanged(outputsBefore, _outputNames);

    return true;
}

KernelBlockNode::KernelBlockNode(NodePtr node,
                                 KernelBlockKind kind,
                                 bool begin)
    : KernelNode(node)
    , _kind(kind)
    , _begin(begin)
    , _outputs()
{
    setValueList(kDefaultValues);
    publishDefaultPorts();
}

std::string
KernelBlockNode::kindLabel(KernelBlockKind kind)
{
    switch (kind) {
    case KernelBlockKind::ForLoop:
        return "For Loop";
    case KernelBlockKind::WhileLoop:
        break;
    }

    return "While Loop";
}

std::string
KernelBlockNode::linkType(KernelBlockKind kind)
{
    switch (kind) {
    case KernelBlockKind::ForLoop:
        return "forLoopBlock";
    case KernelBlockKind::WhileLoop:
        break;
    }

    return "whileLoopBlock";
}

bool
KernelBlockNode::isLinkType(const std::string& type)
{
    for (const KernelBlockKind kind : kBlockKinds) {
        if (type == linkType(kind)) {
            return true;
        }
    }

    return false;
}

std::vector<KernelCodePort>
KernelBlockNode::readValues(const std::string& text,
                            std::vector<std::string>* problems) const
{
    return parseKernelCodePorts(text, blockReservedNames(), problems);
}

std::string
KernelBlockNode::valuesText() const
{
    const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelBlockParamValues));

    return text ? text->getValue() : std::string(kDefaultValues);
}

std::vector<KernelCodePort>
KernelBlockNode::getValues() const
{
    return readValues(valuesText(), nullptr);
}

std::string
KernelBlockNode::getProblem() const
{
    std::vector<std::string> problems;
    std::string text;

    (void)readValues(valuesText(), &problems);
    for (const std::string& problem : problems) {
        text += (text.empty() ? "Values: " : "\nValues: ") + problem;
    }

    return text;
}

std::string
KernelBlockNode::expandCode(const std::function<std::string(const std::string&)>& input,
                            const std::function<std::string(const std::string&)>& output) const
{
    std::string code;

    for (const KernelCodePort& port : getValues()) {
        const std::string local = output(port.name);
        if (!local.empty()) {
            code += local + " = " + input(port.name) + ";\n";
        }
    }
    const std::string iteration = _begin ? output(kKernelBlockIterationOutput) : std::string();
    if (!iteration.empty()) {
        code += iteration + " = 0;\n";
    }

    return code;
}

const std::vector<OutputPortDescriptor>&
KernelBlockNode::getOutputPorts() const
{
    const std::vector<OutputPortDescriptor>* outputs = _outputs.get();

    return outputs ? *outputs : KernelNode::getOutputPorts();
}

bool
KernelBlockNode::hasVaryingOutputs() const
{
    return true;
}

std::string
KernelBlockNode::getBlockLoopName() const
{
    const KnobStringPtr name = getBlockNameKnob();

    return name ? name->getValue() : std::string();
}

std::vector<NodePtr>
KernelBlockNode::getBlockBegins() const
{
    const NodePtr node = getNode();
    if (_begin || !node) {
        return std::vector<NodePtr>();
    }
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), std::string(kKernelBlockBeginPort));
    const NodePtr upstream = (port == ports.end()) ? NodePtr() : networkInputOf(*node, (int)(port - ports.begin()));
    const KernelBlockNode* begin = upstream ? dynamic_cast<const KernelBlockNode*>(upstream->getEffectInstance().get()) : nullptr;
    if (!begin || !begin->isBegin() || (begin->getKind() != _kind)) {
        return std::vector<NodePtr>();
    }

    return std::vector<NodePtr>(1, upstream);
}

KnobStringPtr
KernelBlockNode::getBlockNameKnob() const
{
    return _begin ? KnobStringPtr() : std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelBlockParamLoopName));
}

std::vector<int>
KernelBlockNode::getBlockBodyInputs() const
{
    const NodePtr node = getNode();
    std::vector<int> inputs;

    for (int i = 0; node && (i < node->getNInputs()); ++i) {
        inputs.push_back(i);
    }

    return inputs;
}

bool
KernelBlockNode::endsOutlinedBlock() const
{
    return !_begin;
}

bool
KernelBlockNode::beginsOutlinedBlock() const
{
    return _begin;
}

void
KernelBlockNode::setValueList(const std::string& text)
{
    const std::vector<KernelCodePort> values = readValues(text, nullptr);
    std::vector<NetworkAttribute> attributes;
    std::vector<OutputPortDescriptor> outputs = layout().outputs;

    _valueNames.clear();
    for (const KernelCodePort& port : values) {
        _valueNames.push_back(port.name);
        attributes.push_back(inputAttribute(port, _begin ? "The value of " + port.name + " before the block." : "The value of " + port.name + " when a run of the block ends; unconnected, the run leaves it as it was."));
        outputs.push_back(outputDescriptor(port.name, port.type));
    }
    if (!sameInputAttributes(getExtraAttributes(), attributes)) {
        setExtraAttributes(std::move(attributes));
    }
    _outputs.set(std::move(outputs));
}

void
KernelBlockNode::restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization)
{
    setValueList(savedText(*serialization, kKernelBlockParamValues, kDefaultValues));
}

void
KernelBlockNode::onEffectCreated(bool /*mayCreateFileDialog*/,
                                 const CreateNodeArgs& /*args*/)
{
    LoopBlocks::assignFreeName(this);
}

bool
KernelBlockNode::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    if (KernelNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    const KnobIPtr values = getAttributeKnob(kKernelBlockParamValues);
    if (!onMainThread() || !values || (k != values.get())) {
        return false;
    }
    const std::vector<std::string> before = _valueNames;
    setValueList(valuesText());
    std::vector<std::string> ports = getPorts();
    std::string from;
    std::string to;
    if (detectPortRename(before, _valueNames, &from, &to)) {
        const std::vector<std::string>::iterator renamed = std::find(ports.begin(), ports.end(), from);
        if (renamed != ports.end()) {
            *renamed = to;
        }
        renamePort(from, to);
    }
    // The block's own ports keep their place; values no longer listed drop out and new ones follow.
    setPorts(ports);
    refreshInputPorts();
    noteOutputsChanged(before, _valueNames);

    return true;
}

NATRON_NAMESPACE_EXIT
