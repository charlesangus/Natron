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
#include <set>
#include <sstream>

#include <QCoreApplication>
#include <QThread>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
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
inputAttribute(const KernelCodePort& port)
{
    NetworkAttribute attribute;
    attribute.name = port.name;
    attribute.label = port.name;
    attribute.hint = "The value of " + port.name + " in the code.";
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
registerKernelStructurePlugins()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* added = NetworkNode::addLayout(codeLayout())) {
            (void)NetworkNode::registerPlugin(*added);
        }
    });
}

KernelCodeNode::KernelCodeNode(NodePtr node)
    : KernelNode(node)
    , _outputs(nullptr)
    , _outputHistory()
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
    std::string body;

    for (const std::string& line : splitLines(getCode())) {
        body += line + "\n";
    }
    const std::size_t last = body.find_last_not_of(" \t\n");

    return (last == std::string::npos) ? std::string() : body.substr(0, last + 1);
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
    const std::vector<OutputPortDescriptor>* outputs = _outputs.load(std::memory_order_acquire);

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

    for (const KernelCodePort& port : inputs) {
        attributes.push_back(inputAttribute(port));
    }
    for (const KernelCodePort& port : outputs) {
        OutputPortDescriptor descriptor;
        descriptor.name = port.name;
        descriptor.type = port.type;
        descriptor.typeClass = typeClassOf(port.type);
        descriptors.push_back(descriptor);
    }
    setExtraAttributes(std::move(attributes));
    _outputHistory.push_back(std::make_unique<const std::vector<OutputPortDescriptor>>(std::move(descriptors)));
    _outputs.store(_outputHistory.back().get(), std::memory_order_release);
}

void
KernelCodeNode::restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization)
{
    std::string inputs = kDefaultInputs;
    std::string outputs = kDefaultOutputs;

    for (const Serialization::KnobSerialization& knob : serialization->knobs) {
        if (knob.dimensions.empty() || !knob.dimensions[0].value) {
            continue;
        }
        const std::string* text = std::get_if<std::string>(&*knob.dimensions[0].value);
        if (text && (knob.name == kKernelCodeParamInputs)) {
            inputs = *text;
        } else if (text && (knob.name == kKernelCodeParamOutputs)) {
            outputs = *text;
        }
    }
    setPortLists(inputs, outputs);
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
    setPortLists(textOf(kKernelCodeParamInputs), textOf(kKernelCodeParamOutputs));
    // No ports given: the inputs are shown in the order of the list.
    setPorts(std::vector<std::string>());
    refreshInputPorts();

    return true;
}

NATRON_NAMESPACE_EXIT
