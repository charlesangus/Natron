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

#include "KernelCodegen.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <iomanip>
#include <locale>
#include <memory>
#include <set>
#include <sstream>
#include <typeinfo>

#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

NodePtr
throughDots(NodePtr node)
{
    while (node && (node->getPluginID() == PLUGINID_NATRON_DOT)) {
        node = node->getRealInput(0);
    }

    return node;
}

KernelNode*
kernelNodeOf(const NodePtr& node)
{
    return node ? dynamic_cast<KernelNode*>(node->getEffectInstance().get()) : nullptr;
}

std::string
floatText(double value)
{
    // Kernels hold float32: a value beyond it would lex as an infinity the language cannot write.
    float f = std::isnan(value) ? 0.f : (float)std::clamp(value, (double)-FLT_MAX, (double)FLT_MAX);
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::setprecision(9) << f;
    std::string text = ss.str();
    if (text.find_first_of(".e") == std::string::npos) {
        text += ".0";
    }

    return text;
}

std::string
intText(double value)
{
    const double clamped = std::isnan(value) ? 0. : std::clamp(std::trunc(value), -2147483647., 2147483647.);

    return std::to_string((long long)clamped);
}

// A lone negative number in parentheses, so that it binds as one operand wherever it lands.
std::string
scalar(const std::string& text)
{
    return (!text.empty() && (text[0] == '-')) ? "(" + text + ")" : text;
}

std::string
quoted(const std::string& text)
{
    std::string ret = "\"";
    for (char c : text) {
        switch (c) {
        case '\\':
            ret += "\\\\";
            break;
        case '"':
            ret += "\\\"";
            break;
        case '\n':
            ret += "\\n";
            break;
        case '\r':
            ret += "\\r";
            break;
        case '\t':
            ret += "\\t";
            break;
        case '\0':
            ret += "\\0";
            break;
        default:
            ret += c;
            break;
        }
    }

    return ret + "\"";
}

int
vectorSize(const std::string& type)
{
    if (type == "vector2") {
        return 2;
    }
    if (type == "vector") {
        return 3;
    }
    if (type == "vector4") {
        return 4;
    }

    return 0;
}

int
matrixSize(const std::string& type)
{
    if (type == "matrix3") {
        return 3;
    }
    if (type == "matrix") {
        return 4;
    }

    return 0;
}

std::string
braces(const std::vector<double>& values)
{
    std::string ret = "{";
    for (std::size_t i = 0; i < values.size(); ++i) {
        ret += (i ? ", " : "") + floatText(values[i]);
    }

    return ret + "}";
}

/**
 * The literal of type for values: a vector repeats a lone value and pads others with zeros, a
 * matrix takes all its values or is the identity scaled by the first.
 **/
std::string
typedLiteral(const std::string& type,
             const std::vector<double>& values,
             const std::string& text)
{
    const double first = values.empty() ? 0. : values.front();

    if (type == "string") {
        return quoted(text);
    }
    if (type == "int") {
        return scalar(intText(first));
    }
    if (const int n = vectorSize(type)) {
        std::vector<double> v(n, (values.size() == 1) ? first : 0.);
        for (int i = 0; (values.size() > 1) && (i < n) && (i < (int)values.size()); ++i) {
            v[i] = values[i];
        }

        return braces(v);
    }
    if (const int n = matrixSize(type)) {
        if ((int)values.size() == n * n) {
            return braces(values);
        }
        const double diagonal = values.empty() ? 1. : first;
        std::vector<double> v(n * n, 0.);
        for (int i = 0; i < n; ++i) {
            v[i * n + i] = diagonal;
        }

        return braces(v);
    }
    if ((values.size() >= 2) && (values.size() <= 4)) {
        return braces(values);
    }

    return scalar(floatText(first));
}

// The kernel type a value knob of attribute holds when its port names none.
std::string
knobType(const NetworkAttribute& attribute)
{
    switch (attribute.knob) {
    case NetworkKnobKind::Int:
    case NetworkKnobKind::Bool:
        return "int";
    case NetworkKnobKind::Double:
    case NetworkKnobKind::Color: {
        static const char* const types[] = { "float", "float", "vector2", "vector", "vector4" };

        return types[std::clamp(attribute.dimensions, 0, 4)];
    }
    case NetworkKnobKind::String:
    case NetworkKnobKind::File:
    case NetworkKnobKind::Table:
        return "string";
    default:
        return "float";
    }
}

class KernelCodeGenerator {
public:
    KernelCodeGenerator(const NetworkBuilder& builder,
                        const KernelContext& context,
                        const KernelGenOptions& options)
        : _builder(builder)
        , _context(context)
        , _options(options)
    {
    }

    KernelGenResult run();

private:
    // What a connected input reads.
    struct Edge {
        NodePtr upstream;
        std::string output;
        std::string outputType;
    };

    struct NodeInfo {
        KernelNode* effect = nullptr;
        // Keyed by port, the inputs that read an emitted node.
        std::map<std::string, Edge> inputs;
        std::vector<std::string> ports;
        // Keyed by output, the declared locals.
        std::map<std::string, std::string> locals;
    };

    void error(const NodePtr& node,
               const std::string& message)
    {
        _result.errors.push_back({ node, message });
    }

    void warning(const NodePtr& node,
                 const std::string& message)
    {
        _result.warnings.push_back({ node, message });
    }

    static std::string nameOf(const NodePtr& node)
    {
        return node ? node->getScriptName_mt_safe() : std::string();
    }

    std::vector<NodePtr> roots() const;
    void resolveInputs(const NodePtr& node);
    void order(const std::vector<NodePtr>& roots);
    void assignLocals();
    void checkProblems(const NodePtr& node,
                       const NodeInfo& info);
    void checkWrites(const NodePtr& node,
                     const NodeInfo& info);
    std::string inputText(const NodeInfo& info,
                          const NodePtr& node,
                          const std::string& attribute);
    std::string literal(const NodeInfo& info,
                        const NodePtr& node,
                        const std::string& attribute);
    std::string codeOf(const NodePtr& node,
                       NodeInfo& info);
    void append(const NodePtr& node,
                const std::string& code);

    const NetworkBuilder& _builder;
    const KernelContext& _context;
    const KernelGenOptions& _options;
    KernelGenResult _result;
    std::map<NodePtr, NodeInfo> _nodes;
    std::vector<NodePtr> _order;
    // The attributes the roots emitted so far write, and which root writes each.
    std::map<std::string, NodePtr> _written;
};

std::vector<NodePtr>
KernelCodeGenerator::roots() const
{
    std::vector<NodePtr> ret;
    const NodePtr result = _builder.getResultNode();

    for (const NodePtr& node : _builder.getNodes()) {
        if (!node || !node->isActivated() || (node == result)) {
            continue;
        }
        const KernelWriteAttributeNode* write = dynamic_cast<const KernelWriteAttributeNode*>(node->getEffectInstance().get());
        if (write && write->isExported()) {
            ret.push_back(node);
        }
    }
    // The result node goes last, so it wins an attribute a Write Attribute also writes.
    if (result && result->isActivated() && kernelNodeOf(result)) {
        ret.push_back(result);
    }

    return ret;
}

void
KernelCodeGenerator::resolveInputs(const NodePtr& node)
{
    NodeInfo& info = _nodes[node];

    info.effect = kernelNodeOf(node);
    info.ports = info.effect->getPorts();
    for (int i = 0; i < (int)info.ports.size(); ++i) {
        const std::string& port = info.ports[i];
        const NodePtr upstream = throughDots(node->getInput(i));
        if (!upstream) {
            continue;
        }
        const KernelNode* source = kernelNodeOf(upstream);
        if (!source) {
            error(node, "Input " + port + " reads " + nameOf(upstream) + ", which is not a kernel node; it reads its own value instead.");
            continue;
        }
        const std::string outputName = info.effect->getOutputForInput(port);
        const OutputPortDescriptor* output = source->findOutput(outputName);
        if (!output) {
            error(node, "Input " + port + " reads output " + outputName + ", which " + nameOf(upstream) + " does not have; it reads its own value instead.");
            continue;
        }
        info.inputs[port] = Edge { upstream, output->name, output->type };
    }
}

void
KernelCodeGenerator::order(const std::vector<NodePtr>& roots)
{
    // Iterative, so that a deep network cannot overflow the stack.
    enum Mark { eVisiting,
                eDone };
    struct Frame {
        NodePtr node;
        std::vector<std::string> ports;
        std::size_t next = 0;
    };
    std::map<NodePtr, Mark> marks;
    std::vector<Frame> stack;

    const auto enter = [&](const NodePtr& node) {
        marks[node] = eVisiting;
        resolveInputs(node);
        Frame frame;
        frame.node = node;
        for (const std::string& port : _nodes[node].ports) {
            if (_nodes[node].inputs.count(port)) {
                frame.ports.push_back(port);
            }
        }
        stack.push_back(frame);
    };

    for (const NodePtr& root : roots) {
        if (marks.count(root)) {
            continue;
        }
        enter(root);
        while (!stack.empty()) {
            Frame& top = stack.back();
            if (top.next == top.ports.size()) {
                marks[top.node] = eDone;
                _order.push_back(top.node);
                stack.pop_back();
                continue;
            }
            const std::string port = top.ports[top.next++];
            const NodePtr node = top.node;
            std::map<std::string, Edge>& inputs = _nodes[node].inputs;
            const NodePtr upstream = inputs[port].upstream;
            const std::map<NodePtr, Mark>::const_iterator mark = marks.find(upstream);
            if (mark == marks.end()) {
                enter(upstream);
            } else if (mark->second == eVisiting) {
                error(node, "Input " + port + " reads " + nameOf(upstream) + ", which reads this node: the network has a cycle. The input reads its own value instead.");
                inputs.erase(port);
            }
        }
    }
}

void
KernelCodeGenerator::assignLocals()
{
    std::set<std::pair<NodePtr, std::string>> read;
    std::set<std::string> taken;

    for (const KernelContextBuiltin& builtin : _context.getBuiltins()) {
        taken.insert(builtin.name);
    }
    for (const NodePtr& node : _order) {
        for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
            read.insert(std::make_pair(input.second.upstream, input.second.output));
        }
    }
    for (const NodePtr& node : _order) {
        NodeInfo& info = _nodes[node];
        // The Context gives every builtin and standard attribute; only those read are bound, since
        // binding one the geometry holds with another type fails the run.
        const bool readOnly = dynamic_cast<const KernelContextNode*>(info.effect) != nullptr;
        for (const OutputPortDescriptor& output : info.effect->getOutputPorts()) {
            if (readOnly && !read.count(std::make_pair(node, output.name))) {
                continue;
            }
            const std::string base = nameOf(node) + "_" + output.name;
            std::string local = base;
            for (int n = 2; taken.count(local); ++n) {
                local = base + "_" + std::to_string(n);
            }
            taken.insert(local);
            info.locals[output.name] = local;
        }
    }
}

void
KernelCodeGenerator::checkProblems(const NodePtr& node,
                                   const NodeInfo& info)
{
    std::string problem;
    const KernelNode& effect = *info.effect;

    if (const KernelTypedAttributeNode* attribute = dynamic_cast<const KernelTypedAttributeNode*>(info.effect)) {
        problem = attribute->getProblem();
    } else if (const KernelParameterNode* parameter = dynamic_cast<const KernelParameterNode*>(info.effect)) {
        problem = parameter->getNameProblem();
    } else if (const KernelCodeNode* code = dynamic_cast<const KernelCodeNode*>(info.effect)) {
        problem = code->getProblem();
    } else if ((typeid(effect) == typeid(KernelNode)) && !effect.getActiveSignature()) {
        problem = "The node has no kernel code.";
    }
    if (!problem.empty()) {
        error(node, problem);
    }
}

void
KernelCodeGenerator::checkWrites(const NodePtr& node,
                                 const NodeInfo& info)
{
    std::vector<std::string> attributes;

    if (const KernelWriteAttributeNode* write = dynamic_cast<const KernelWriteAttributeNode*>(info.effect)) {
        if (!write->isExported() || !write->getProblem().empty()) {
            return;
        }
        attributes.push_back(write->getAttributeName());
    } else if (node == _builder.getResultNode()) {
        for (const KernelContextAttribute& attribute : _context.getStandardAttributes()) {
            const std::vector<std::string>::const_iterator port = std::find(info.ports.begin(), info.ports.end(), attribute.name);
            if ((port != info.ports.end()) && node->getInput((int)(port - info.ports.begin()))) {
                attributes.push_back(attribute.name);
            }
        }
    }
    for (const std::string& attribute : attributes) {
        const std::map<std::string, NodePtr>::iterator earlier = _written.find(attribute);
        if (earlier != _written.end()) {
            warning(node, "Writes " + attribute + ", which " + nameOf(earlier->second) + " also writes; this node, coming later, wins.");
            earlier->second = node;
        } else {
            _written[attribute] = node;
        }
    }
}

std::string
KernelCodeGenerator::inputText(const NodeInfo& info,
                               const NodePtr& node,
                               const std::string& attribute)
{
    const std::map<std::string, Edge>::const_iterator input = info.inputs.find(attribute);

    if (input == info.inputs.end()) {
        return literal(info, node, attribute);
    }
    const Edge& edge = input->second;
    const std::map<std::string, std::string>& locals = _nodes[edge.upstream].locals;
    const std::map<std::string, std::string>::const_iterator local = locals.find(edge.output);
    if (local == locals.end()) {
        return literal(info, node, attribute);
    }
    const NetworkAttribute* described = info.effect->findAttribute(attribute);
    const std::string type = described ? info.effect->describeInputPort(*described).type : std::string();
    if (type.empty() || edge.outputType.empty() || (type == edge.outputType)) {
        return local->second;
    }

    return type + "(" + local->second + ")";
}

std::string
KernelCodeGenerator::literal(const NodeInfo& info,
                             const NodePtr& node,
                             const std::string& attribute)
{
    const NetworkAttribute* described = info.effect->findAttribute(attribute);

    if (!described) {
        return "0";
    }
    std::string type = info.effect->describeInputPort(*described).type;
    if (type.empty()) {
        type = knobType(*described);
    }
    const KnobIPtr knob = info.effect->getAttributeKnob(attribute);
    const double time = _options.time;
    const ViewIdx view = _options.view;

    switch (described->knob) {
    case NetworkKnobKind::Choice: {
        const KnobIntBasePtr choice = std::dynamic_pointer_cast<KnobIntBase>(knob);
        const int index = choice ? choice->getValueAtTime(time, 0, view) : described->defaultChoice;
        if ((index >= 0) && (index < (int)described->choices.size())) {
            return quoted(described->choices[index].id);
        }

        return quoted(std::string());
    }
    case NetworkKnobKind::Parametric: {
        // The ramp reaches the kernel as a parameter of the node's own, by name.
        const std::string name = nameOf(node) + "." + attribute;
        const KnobParametric* ramp = dynamic_cast<const KnobParametric*>(knob.get());
        const CurvePtr curve = ramp ? ramp->getParametricCurve(0) : CurvePtr();
        GeoKernelParameter parameter;
        parameter.kind = GeoKernelParameterKind::eRamp;
        if (curve) {
            const std::shared_ptr<const Curve> copy = curve->makeLockedCopy();
            parameter.ramp = [copy](double x) { return copy->getValueAt(x); };
        } else {
            parameter.ramp = [](double x) { return x; };
        }
        _result.nodeParameters[name] = parameter;

        return quoted(name);
    }
    case NetworkKnobKind::String:
    case NetworkKnobKind::File:
    case NetworkKnobKind::Table: {
        const KnobStringBasePtr text = std::dynamic_pointer_cast<KnobStringBase>(knob);
        const std::string value = text ? text->getValueAtTime(time, 0, view) : described->defaultText;
        if (type == "string") {
            return quoted(value);
        }

        return typedLiteral(type, {}, std::string());
    }
    case NetworkKnobKind::Double:
    case NetworkKnobKind::Color:
    case NetworkKnobKind::Int:
    case NetworkKnobKind::Bool:
    case NetworkKnobKind::None:
        break;
    }

    std::vector<double> values;
    if (const KnobDoubleBasePtr number = std::dynamic_pointer_cast<KnobDoubleBase>(knob)) {
        for (int d = 0; d < number->getDimension(); ++d) {
            values.push_back(number->getValueAtTime(time, d, view));
        }
    } else if (const KnobIntBasePtr integer = std::dynamic_pointer_cast<KnobIntBase>(knob)) {
        for (int d = 0; d < integer->getDimension(); ++d) {
            values.push_back(integer->getValueAtTime(time, d, view));
        }
    } else if (const KnobBoolBasePtr toggle = std::dynamic_pointer_cast<KnobBoolBase>(knob)) {
        values.push_back(toggle->getValueAtTime(time, 0, view) ? 1. : 0.);
    } else {
        values = described->defaults;
    }

    return typedLiteral(type, values, described->defaultText);
}

std::string
KernelCodeGenerator::codeOf(const NodePtr& node,
                            NodeInfo& info)
{
    const std::function<std::string(const std::string&)> output = [&info](const std::string& name) {
        const std::map<std::string, std::string>::const_iterator local = info.locals.find(name);

        return (local == info.locals.end()) ? std::string() : local->second;
    };
    const std::function<std::string(const std::string&)> input = [this, &info, &node](const std::string& name) {
        return inputText(info, node, name);
    };

    const KernelReadAttributeNode* read = dynamic_cast<const KernelReadAttributeNode*>(info.effect);
    if (read && _options.attributeExists && read->getProblem().empty() && !_options.attributeExists(read->getAttributeName())) {
        return output(kKernelValueOutput) + " = " + read->getDefaultLiteral() + ";\n";
    }

    return info.effect->expandCode(input, output);
}

void
KernelCodeGenerator::append(const NodePtr& node,
                            const std::string& code)
{
    std::vector<int>& lines = _result.nodeLines[node];
    std::size_t begin = 0;

    while (begin < code.size()) {
        std::size_t end = code.find('\n', begin);
        if (end == std::string::npos) {
            end = code.size();
        }
        _result.source.append(code, begin, end - begin);
        _result.source += '\n';
        _result.lineToNode.push_back(node);
        lines.push_back((int)_result.lineToNode.size());
        begin = end + 1;
    }
}

KernelGenResult
KernelCodeGenerator::run()
{
    order(roots());
    assignLocals();
    for (const NodePtr& node : _order) {
        NodeInfo& info = _nodes[node];
        checkProblems(node, info);
        checkWrites(node, info);
        std::string declarations;
        for (const OutputPortDescriptor& output : info.effect->getOutputPorts()) {
            const std::map<std::string, std::string>::const_iterator local = info.locals.find(output.name);
            if (local != info.locals.end()) {
                declarations += output.type + " " + local->second + ";\n";
            }
        }
        append(node, declarations);
        const int before = (int)_result.lineToNode.size();
        const std::string code = codeOf(node, info);
        append(node, code);
        const KernelNode::UserLines user = info.effect->userLines();
        if (!code.empty() && (user.count > 0)) {
            _result.userLines[node] = KernelNode::UserLines { before + user.first, user.count };
        }
        if (_result.nodeLines[node].empty()) {
            _result.nodeLines.erase(node);
        }
    }

    return _result;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

NodePtr
KernelGenResult::nodeAtLine(int line) const
{
    return ((line >= 1) && (line <= (int)lineToNode.size())) ? lineToNode[line - 1] : NodePtr();
}

int
KernelGenResult::userLineAt(int line) const
{
    const NodePtr node = nodeAtLine(line);
    const std::map<NodePtr, KernelNode::UserLines>::const_iterator found = userLines.find(node);

    if ((found == userLines.end()) || (line < found->second.first) || (line >= found->second.first + found->second.count)) {
        return 0;
    }

    return line - found->second.first + 1;
}

KernelGenResult
generateKernelCode(const NetworkBuilder& builder,
                   const KernelContext& context,
                   const KernelGenOptions& options)
{
    return KernelCodeGenerator(builder, context, options).run();
}

NATRON_NAMESPACE_EXIT
