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
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkPorts.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

KernelNode*
kernelNodeOf(const NodePtr& node)
{
    return node ? dynamic_cast<KernelNode*>(node->getEffectInstance().get()) : nullptr;
}

KernelGroup*
kernelGroupOf(const NodePtr& node)
{
    return node ? dynamic_cast<KernelGroup*>(node->getEffectInstance().get()) : nullptr;
}

// Whether group, or a Group nested in it, holds an exported Write Attribute.
bool
groupWrites(const KernelGroup& group)
{
    for (const NodePtr& node : group.getNodes()) {
        if (!node || !node->isActivated()) {
            continue;
        }
        const EffectInstance* effect = node->getEffectInstance().get();
        const KernelWriteAttributeNode* write = dynamic_cast<const KernelWriteAttributeNode*>(effect);
        const KernelGroup* nested = dynamic_cast<const KernelGroup*>(effect);
        if ((write && write->isExported()) || (nested && groupWrites(*nested))) {
            return true;
        }
    }

    return false;
}

// Whether group, or a Group nested in it, holds a Code node.
bool
groupHoldsCode(const KernelGroup& group)
{
    for (const NodePtr& node : group.getNodes()) {
        if (!node || !node->isActivated()) {
            continue;
        }
        const EffectInstance* effect = node->getEffectInstance().get();
        const KernelGroup* nested = dynamic_cast<const KernelGroup*>(effect);
        if (dynamic_cast<const KernelCodeNode*>(effect) || (nested && groupHoldsCode(*nested))) {
            return true;
        }
    }

    return false;
}

const char* const kSelectPluginId = "kernel_Select";
const char* const kSelectCondition = "condition";
const char* const kSelectIfTrue = "ifTrue";
const char* const kSelectIfFalse = "ifFalse";
const char* const kSelectResult = "result";

// Adds the port names of every Code node in collection, or in a Group nested in it, to taken.
void
reserveCodePortNames(const NodeCollection& collection,
                     std::set<std::string>* taken)
{
    for (const NodePtr& node : collection.getNodes()) {
        if (!node || !node->isActivated()) {
            continue;
        }
        const EffectInstance* effect = node->getEffectInstance().get();
        if (const KernelCodeNode* code = dynamic_cast<const KernelCodeNode*>(effect)) {
            for (const KernelCodePort& port : code->getInputs()) {
                taken->insert(port.name);
            }
            for (const KernelCodePort& port : code->getOutputs()) {
                taken->insert(port.name);
            }
        } else if (const KernelGroup* nested = dynamic_cast<const KernelGroup*>(effect)) {
            reserveCodePortNames(*nested, taken);
        }
    }
}

// text with every character a kernel identifier cannot hold replaced by '_'.
std::string
identifier(const std::string& text)
{
    std::string ret = text;
    for (char& c : ret) {
        const bool letter = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || (c == '_');
        if (!letter && !((c >= '0') && (c <= '9'))) {
            c = '_';
        }
    }
    if (ret.empty() || ((ret[0] >= '0') && (ret[0] <= '9'))) {
        ret = "_" + ret;
    }

    return ret;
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

// Whether knob's value can change with the frame: a driver, an expression, a link to another
// knob, or a curve that is not constant.
bool
knobVariesWithTime(const KnobIPtr& knob)
{
    const KnobHelper* helper = dynamic_cast<const KnobHelper*>(knob.get());

    if (helper && helper->hasDrivers()) {
        return true;
    }
    for (int d = 0; d < knob->getDimension(); ++d) {
        if (!knob->getExpression(d).empty() || knob->getMaster(d).second) {
            return true;
        }
        const CurvePtr curve = knob->canAnimate() ? knob->getCurve(ViewIdx(0), d, true) : CurvePtr();
        if (curve && !curve->isConstant()) {
            return true;
        }
    }

    return false;
}

// The parameter reader returning type, for the types a number parameter holds; empty for others.
std::string
numberReaderOf(const std::string& type)
{
    if (type == "float") {
        return "chf";
    }
    if (type == "int") {
        return "chi";
    }
    if (type == "vector") {
        return "chv";
    }

    return std::string();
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
    // What every generator of one source shares, the outermost's and those of the Groups inside.
    struct Shared {
        KernelGenResult result;
        // The names declared anywhere in the source, so that no local hides another.
        std::set<std::string> taken;
        // The attributes the roots emitted so far write, and which root writes each.
        std::map<std::string, NodePtr> written;
    };

    /**
     * scope is empty for the outermost builder; for a Group it is the path of script names down
     * to it, each followed by a '.'.
     **/
    KernelCodeGenerator(const NetworkBuilder& builder,
                        const KernelContext& context,
                        const KernelGenOptions& options,
                        Shared& shared,
                        const std::string& scope)
        : _builder(builder)
        , _group(dynamic_cast<const KernelGroup*>(&builder))
        , _context(context)
        , _options(options)
        , _result(shared.result)
        , _shared(shared)
        , _scope(scope)
    {
    }

    void run();

private:
    // What a connected input reads.
    struct Edge {
        NodePtr upstream;
        std::string output;
        std::string outputType;
    };

    struct NodeInfo {
        // A kernel node, or else a Group.
        KernelNode* effect = nullptr;
        KernelGroup* group = nullptr;
        NetworkPorts* network = nullptr;
        // Keyed by port, the inputs that read an emitted node.
        std::map<std::string, Edge> inputs;
        std::vector<std::string> ports;
        // Keyed by output, the declared locals.
        std::map<std::string, std::string> locals;
        // A block Begin's locals holding its values across the block, keyed by value, the local
        // its loop counts or tests on, and, for a While Loop, the local counting its runs.
        std::map<std::string, std::string> carried;
        std::string control;
        std::string counter;
    };

    // A Begin and its End, and the nodes that run between them.
    struct Block {
        NodePtr begin;
        NodePtr end;
        const KernelBlockNode* beginNode = nullptr;
        const KernelBlockNode* endNode = nullptr;
        std::set<NodePtr> members;
    };

    // The nodes only one side of a Select reads, which run only when that side is selected.
    struct Branch {
        NodePtr select;
        bool whenTrue = true;
        std::set<NodePtr> members;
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

    // The base of the locals of node, unique among the Groups it is nested in.
    std::string localBase(const NodePtr& node) const
    {
        std::string ret = _scope + nameOf(node);
        std::replace(ret.begin(), ret.end(), '.', '_');

        return ret;
    }

    std::vector<NodePtr> roots() const;
    std::vector<Block> pairBlocks();
    std::set<NodePtr> between(const Block& block,
                              const std::map<NodePtr, std::vector<NodePtr>>& consumers);
    void placeBlocks(std::vector<Block> candidates);
    const Block* containerOf(const NodePtr& node) const;
    bool isBranchingSelect(const NodePtr& node) const;
    bool canBranch(const NodePtr& node,
                   const NodePtr& select) const;
    void placeBranches();
    const Branch* branchOf(const NodePtr& node) const;
    void emitScope(const Block* scope);
    void emitNodes(const Block* scope,
                   const Branch* branch);
    void emitBlock(const Block& block);
    void emitSelect(const NodePtr& node);
    void emitNode(const NodePtr& node);
    void emitGroup(const NodePtr& node);
    void resolveInputs(const NodePtr& node);
    void order(const std::vector<NodePtr>& roots);
    void assignLocals();
    void checkProblems(const NodePtr& node,
                       const NodeInfo& info);
    void checkWrites(const NodePtr& node,
                     const NodeInfo& info);
    std::string inputType(const NodeInfo& info,
                          const std::string& attribute) const;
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
    // _builder when it is a Group.
    const KernelGroup* _group;
    const KernelContext& _context;
    const KernelGenOptions& _options;
    KernelGenResult& _result;
    Shared& _shared;
    const std::string _scope;
    /**
     * In a Group, keyed by connector: for a Group Input the value it gives, for a Group Output the
     * local of the Group's output it sets.
     **/
    std::map<NodePtr, std::string> _bindings;
    std::map<NodePtr, NodeInfo> _nodes;
    std::vector<NodePtr> _order;
    // The blocks emitted as blocks, an outer one before those it holds.
    std::vector<Block> _blocks;
    // Keyed by node, the innermost block it runs in; a Begin or End is in the block around its own.
    std::map<NodePtr, const Block*> _containers;
    std::map<NodePtr, const Block*> _blockEndedBy;
    std::set<NodePtr> _blockBegins;
    std::set<NodePtr> _roots;
    // Larger first, so that a branch nested in another comes after it.
    std::vector<Branch> _branches;
    // Keyed by node, the innermost branch it runs in.
    std::map<NodePtr, const Branch*> _branchOf;
    // Keyed by Select, its true and false branches; either may be null.
    std::map<NodePtr, std::pair<const Branch*, const Branch*>> _selectBranches;
};

std::vector<NodePtr>
KernelCodeGenerator::roots() const
{
    std::vector<NodePtr> ret;
    const NodePtr result = _group ? NodePtr() : _builder.getResultNode();

    // A Group is a scope, not a boundary: the writes inside it count as they would outside, so
    // a Group holding one is emitted whether or not anything reads its outputs.
    for (const NodePtr& node : _builder.getNodes()) {
        if (!node || !node->isActivated() || (node == result)) {
            continue;
        }
        const KernelWriteAttributeNode* write = dynamic_cast<const KernelWriteAttributeNode*>(node->getEffectInstance().get());
        const KernelGroup* group = kernelGroupOf(node);
        if ((write && write->isExported()) || (group && groupWrites(*group))) {
            ret.push_back(node);
        }
    }
    if (_group) {
        for (const NodePtr& output : _group->getGroupOutputNodes()) {
            ret.push_back(output);
        }
    } else if (result && result->isActivated() && kernelNodeOf(result)) {
        // The result node goes last, so it wins an attribute a Write Attribute also writes.
        ret.push_back(result);
    }

    return ret;
}

void
KernelCodeGenerator::resolveInputs(const NodePtr& node)
{
    NodeInfo& info = _nodes[node];

    info.effect = kernelNodeOf(node);
    info.group = info.effect ? nullptr : kernelGroupOf(node);
    info.network = networkPortsOf(node);
    info.ports = info.network ? info.network->getPorts() : std::vector<std::string>();
    for (int i = 0; i < (int)info.ports.size(); ++i) {
        const std::string& port = info.ports[i];
        const NodePtr upstream = networkInputOf(*node, i);
        if (!upstream) {
            continue;
        }
        const NetworkPorts* source = (kernelNodeOf(upstream) || kernelGroupOf(upstream)) ? networkPortsOf(upstream) : nullptr;
        if (!source) {
            error(node, "Input " + port + " reads " + nameOf(upstream) + ", which is not a kernel node; it reads its own value instead.");
            continue;
        }
        const std::string outputName = info.network->getOutputForInput(port);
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
    std::set<std::string>& taken = _shared.taken;

    for (const NodePtr& node : _order) {
        for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
            read.insert(std::make_pair(input.second.upstream, input.second.output));
        }
    }
    const auto claim = [&taken](const std::string& name) {
        const std::string base = identifier(name);
        std::string local = base;
        for (int n = 2; taken.count(local); ++n) {
            local = base + "_" + std::to_string(n);
        }
        taken.insert(local);

        return local;
    };
    for (const NodePtr& node : _order) {
        NodeInfo& info = _nodes[node];
        // The Context gives every builtin and standard attribute; only those read are bound, since
        // binding one the geometry holds with another type fails the run.
        const bool readOnly = dynamic_cast<const KernelContextNode*>(info.effect) != nullptr;
        for (const OutputPortDescriptor& output : info.network->getOutputPorts()) {
            if ((readOnly && !read.count(std::make_pair(node, output.name))) || KernelBlockNode::isLinkType(output.type)
                || info.locals.count(output.name)) {
                continue;
            }
            info.locals[output.name] = claim(localBase(node) + "_" + output.name);
        }
        const KernelBlockNode* block = dynamic_cast<const KernelBlockNode*>(info.effect);
        if (!block || !block->isBegin()) {
            continue;
        }
        for (const KernelCodePort& value : block->getValues()) {
            info.carried[value.name] = claim(localBase(node) + "_" + value.name + "_carried");
        }
        if (block->getKind() == KernelBlockKind::ForLoop) {
            info.control = claim(localBase(node) + "_counter");
        } else if (block->getKind() == KernelBlockKind::WhileLoop) {
            info.control = claim(localBase(node) + "_running");
            info.counter = claim(localBase(node) + "_runs");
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
    } else if (const KernelBlockNode* block = dynamic_cast<const KernelBlockNode*>(info.effect)) {
        problem = block->getProblem();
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
    } else if (!_group && (node == _builder.getResultNode())) {
        for (const KernelContextAttribute& attribute : _context.getStandardAttributes()) {
            const std::vector<std::string>::const_iterator port = std::find(info.ports.begin(), info.ports.end(), attribute.name);
            if ((port != info.ports.end()) && networkInputOf(*node, (int)(port - info.ports.begin()))) {
                attributes.push_back(attribute.name);
            }
        }
    }
    for (const std::string& attribute : attributes) {
        const std::map<std::string, NodePtr>::iterator earlier = _shared.written.find(attribute);
        if (earlier != _shared.written.end()) {
            warning(node, "Writes " + attribute + ", which " + nameOf(earlier->second) + " also writes; this node, coming later, wins.");
            earlier->second = node;
        } else {
            _shared.written[attribute] = node;
        }
    }
}

std::string
KernelCodeGenerator::inputType(const NodeInfo& info,
                               const std::string& attribute) const
{
    if (info.effect) {
        const NetworkAttribute* described = info.effect->findAttribute(attribute);

        return described ? info.effect->describeInputPort(*described).type : std::string();
    }
    const std::vector<std::string>::const_iterator port = std::find(info.ports.begin(), info.ports.end(), attribute);
    if (!info.group || (port == info.ports.end())) {
        return std::string();
    }
    const std::optional<PortDescriptor> descriptor = info.group->getInputPortDescriptor((int)(port - info.ports.begin()));

    return descriptor ? descriptor->type : std::string();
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
    const std::string type = inputType(info, attribute);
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
    if (!info.effect) {
        // A Group's input has no value of its own: unconnected, it gives the zero of its type, or
        // the identity for a matrix.
        const std::string type = inputType(info, attribute);

        return typedLiteral(type.empty() ? std::string("float") : type, {}, std::string());
    }
    const NetworkAttribute* described = info.effect->findAttribute(attribute);

    if (!described) {
        return "0";
    }
    std::string type = info.effect->describeInputPort(*described).type;
    if (type.empty()) {
        type = knobType(*described);
    }
    const KnobIPtr knob = info.effect->getInputKnob(attribute);
    const double time = _options.time;
    const ViewIdx view = _options.view;

    switch (described->knob) {
    case NetworkKnobKind::Choice: {
        const KnobIntBasePtr choice = std::dynamic_pointer_cast<KnobIntBase>(knob);
        const int index = choice ? choice->getValueAtTime(time, 0, view) : described->defaultChoice;
        // An int menu is its option's index, so it folds into a builtin's int argument and has a
        // GPU form, which a string comparison would not.
        if (type == "int") {
            if (knob && knobVariesWithTime(knob)) {
                // A menu driven over time is read as a parameter, like any varying int, so the
                // source stays the same from frame to frame.
                break;
            }

            return scalar(intText(((index >= 0) && (index < (int)described->choices.size())) ? index : described->defaultChoice));
        }
        if ((index >= 0) && (index < (int)described->choices.size())) {
            return quoted(described->choices[index].id);
        }

        return quoted(std::string());
    }
    case NetworkKnobKind::Parametric: {
        // The ramp reaches the kernel as a parameter of the node's own, by name.
        const std::string name = _scope + nameOf(node) + "." + attribute;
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
    const std::string reader = numberReaderOf(type);
    // A value changing with the frame is read as a parameter of the node's own, so that the source,
    // and with it the compiled kernel, stays the same from frame to frame.
    if (knob && !reader.empty() && knobVariesWithTime(knob)) {
        const std::string name = _scope + nameOf(node) + "." + attribute;
        GeoKernelParameter parameter;
        parameter.kind = GeoKernelParameterKind::eNumber;
        parameter.components = (type == "vector") ? 3 : 1;
        const int dimensions = std::min(knob->getDimension(), parameter.components);
        for (int d = 0; d < parameter.components; ++d) {
            const int read = (dimensions == 1) ? 0 : d;
            if (read >= dimensions) {
                break;
            }
            if (const KnobDoubleBasePtr number = std::dynamic_pointer_cast<KnobDoubleBase>(knob)) {
                parameter.values[d] = number->getValueAtTime(time, read, view);
            } else if (const KnobIntBasePtr integer = std::dynamic_pointer_cast<KnobIntBase>(knob)) {
                parameter.values[d] = integer->getValueAtTime(time, read, view);
            } else if (const KnobBoolBasePtr toggle = std::dynamic_pointer_cast<KnobBoolBase>(knob)) {
                parameter.values[d] = toggle->getValueAtTime(time, read, view) ? 1. : 0.;
            }
        }
        _result.nodeParameters[name] = parameter;
        _result.parameterKnobs[name] = knob;

        return reader + "(" + quoted(name) + ")";
    }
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

    if (const KernelGroupInputNode* connector = dynamic_cast<const KernelGroupInputNode*>(info.effect)) {
        const std::map<NodePtr, std::string>::const_iterator bound = _bindings.find(node);
        const std::string local = output(kKernelValueOutput);
        if (local.empty()) {
            return std::string();
        }

        return local + " = " + ((bound == _bindings.end()) ? typedLiteral(connector->getValueType(), {}, std::string()) : bound->second) + ";\n";
    }
    if (dynamic_cast<const KernelGroupOutputNode*>(info.effect)) {
        const std::map<NodePtr, std::string>::const_iterator bound = _bindings.find(node);

        return (bound == _bindings.end()) ? std::string() : bound->second + " = " + input(kKernelValueOutput) + ";\n";
    }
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

std::vector<KernelCodeGenerator::Block>
KernelCodeGenerator::pairBlocks()
{
    std::vector<NodePtr> begins;
    std::map<NodePtr, std::vector<NodePtr>> endsOf;
    const auto emitted = [this](const NodePtr& node) { return std::find(_order.begin(), _order.end(), node) != _order.end(); };

    // A block nothing the output reads changes nothing, so only blocks with emitted nodes report.
    for (const NodePtr& node : _builder.getNodes()) {
        const KernelBlockNode* block = (node && node->isActivated()) ? dynamic_cast<const KernelBlockNode*>(node->getEffectInstance().get()) : nullptr;
        if (!block) {
            continue;
        }
        if (block->isBegin()) {
            if (emitted(node)) {
                begins.push_back(node);
            }
            continue;
        }
        const std::string beginLabel = KernelBlockNode::kindLabel(block->getKind()) + " Begin";
        const std::vector<std::string> ports = block->getPorts();
        const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), std::string(kKernelBlockBeginPort));
        const NodePtr upstream = (port == ports.end()) ? NodePtr() : networkInputOf(*node, (int)(port - ports.begin()));
        const KernelBlockNode* begin = upstream ? dynamic_cast<const KernelBlockNode*>(upstream->getEffectInstance().get()) : nullptr;
        const bool valid = begin && begin->isBegin() && (begin->getKind() == block->getKind());
        if (valid) {
            endsOf[upstream].push_back(node);
        } else if (!emitted(node)) {
            continue;
        } else if (!upstream) {
            error(node, "Its begin input reads nothing: connect it to the block output of the " + beginLabel + " whose block it ends.");
        } else {
            error(node, "Its begin input reads " + nameOf(upstream) + ", which is not a " + beginLabel + ": connect it to the block output of one.");
        }
    }

    std::vector<Block> ret;
    for (const NodePtr& begin : begins) {
        const KernelBlockNode* beginNode = dynamic_cast<const KernelBlockNode*>(begin->getEffectInstance().get());
        const std::string endLabel = KernelBlockNode::kindLabel(beginNode->getKind()) + " End";
        const std::vector<NodePtr>& ends = endsOf[begin];
        if (ends.empty()) {
            error(begin, "No " + endLabel + " ends this block: connect the block output to the begin input of one.");
            continue;
        }
        if (ends.size() > 1) {
            std::string names;
            for (const NodePtr& end : ends) {
                names += (names.empty() ? "" : ", ") + nameOf(end);
            }
            error(begin, "More than one " + endLabel + " ends this block (" + names + "): a block has one.");
            continue;
        }
        const NodePtr& end = ends.front();
        if (!emitted(end)) {
            error(begin, "Its End, " + nameOf(end) + ", does not lead to the output, so the block never closes: connect an output of " + nameOf(end) + " on.");
            continue;
        }
        const KernelBlockNode* endNode = dynamic_cast<const KernelBlockNode*>(end->getEffectInstance().get());
        std::map<std::string, std::string> carried;
        for (const KernelCodePort& value : beginNode->getValues()) {
            carried[value.name] = value.type;
        }
        bool matches = true;
        for (const KernelCodePort& value : endNode->getValues()) {
            const std::map<std::string, std::string>::const_iterator found = carried.find(value.name);
            if (found == carried.end()) {
                error(end, "Gives out " + value.name + ", which " + nameOf(begin) + " does not carry: an End gives out only values its Begin carries.");
                matches = false;
            } else if (found->second != value.type) {
                error(end, "Gives out " + value.name + " as " + value.type + ", but " + nameOf(begin) + " carries it as " + found->second + ".");
                matches = false;
            }
        }
        if (matches) {
            Block block;
            block.begin = begin;
            block.end = end;
            block.beginNode = beginNode;
            block.endNode = endNode;
            ret.push_back(block);
        }
    }

    return ret;
}

std::set<NodePtr>
KernelCodeGenerator::between(const Block& block,
                             const std::map<NodePtr, std::vector<NodePtr>>& consumers)
{
    std::set<NodePtr> downstream;
    std::vector<NodePtr> stack { block.begin };

    while (!stack.empty()) {
        const NodePtr node = stack.back();
        stack.pop_back();
        const std::map<NodePtr, std::vector<NodePtr>>::const_iterator readers = consumers.find(node);
        if (readers == consumers.end()) {
            continue;
        }
        for (const NodePtr& reader : readers->second) {
            if ((reader != block.end) && downstream.insert(reader).second) {
                stack.push_back(reader);
            }
        }
    }

    std::set<NodePtr> members;
    std::set<NodePtr> upstream;
    if (std::find(_order.begin(), _order.end(), block.end) != _order.end()) {
        stack.assign(1, block.end);
    }
    while (!stack.empty()) {
        const NodePtr node = stack.back();
        stack.pop_back();
        for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
            const NodePtr& read = input.second.upstream;
            if ((read != block.begin) && upstream.insert(read).second) {
                stack.push_back(read);
                if (downstream.count(read)) {
                    members.insert(read);
                }
            }
        }
    }

    return members;
}

void
KernelCodeGenerator::placeBlocks(std::vector<Block> candidates)
{
    std::map<NodePtr, std::vector<NodePtr>> consumers;
    for (const NodePtr& node : _order) {
        for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
            consumers[input.second.upstream].push_back(node);
        }
    }

    std::vector<Block> blocks;
    for (const Block& candidate : candidates) {
        if (std::find(_order.begin(), _order.end(), candidate.begin) != _order.end()) {
            blocks.push_back(candidate);
        }
    }
    // A block with an error is no block: its Begin and End pass their values on, which changes
    // what the others hold, so they are placed again without it.
    for (;;) {
        for (Block& block : blocks) {
            block.members = between(block, consumers);
        }
        // A block whose End runs inside another block runs inside it whole: its Begin may read
        // only values from outside, but the block's code cannot straddle the other's braces.
        for (bool grew = true; grew;) {
            grew = false;
            for (Block& outer : blocks) {
                for (const Block& inner : blocks) {
                    if ((&outer == &inner) || !outer.members.count(inner.end)) {
                        continue;
                    }
                    grew = outer.members.insert(inner.begin).second || grew;
                    for (const NodePtr& node : inner.members) {
                        grew = outer.members.insert(node).second || grew;
                    }
                }
            }
        }
        std::vector<Block> kept;
        for (const Block& block : blocks) {
            std::string problem;
            for (const NodePtr& node : _order) {
                if ((node == block.end) || block.members.count(node)) {
                    continue;
                }
                for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
                    const NodePtr& read = input.second.upstream;
                    if ((read == block.begin) || block.members.count(read)) {
                        problem = nameOf(node) + " reads " + nameOf(read) + ", which runs inside this block, from outside it: a value leaves a block only through its End, " + nameOf(block.end) + ".";
                        break;
                    }
                }
                if (!problem.empty()) {
                    break;
                }
            }
            // The End's bounds are read in the loop's header, before any of the block runs.
            if (problem.empty() && (block.beginNode->getKind() == KernelBlockKind::ForLoop)) {
                const std::map<std::string, Edge>& endInputs = _nodes[block.end].inputs;
                for (const char* bound : { kKernelBlockParamIterations, kKernelBlockParamStart, kKernelBlockParamStep }) {
                    const std::map<std::string, Edge>::const_iterator input = endInputs.find(bound);
                    if (input == endInputs.end()) {
                        continue;
                    }
                    const NodePtr& read = input->second.upstream;
                    if ((read == block.begin) || block.members.count(read)) {
                        problem = "The " + std::string(bound) + " input of " + nameOf(block.end) + " reads " + nameOf(read)
                            + ", which runs inside this block: the loop's bounds are set before its first run, so connect it to "
                              "a value from outside the block.";
                        break;
                    }
                }
            }
            for (const Block& other : blocks) {
                if (!problem.empty() || (&other == &block)) {
                    continue;
                }
                const bool holds = block.members.count(other.end) > 0;
                const bool held = other.members.count(block.end) > 0;
                bool shared = false;
                for (const NodePtr& node : block.members) {
                    if (other.members.count(node)) {
                        shared = true;
                        break;
                    }
                }
                if ((holds && held) || (shared && !holds && !held)) {
                    problem = "This block and the one " + nameOf(other.begin) + " begins overlap: blocks must nest, one wholly inside the other.";
                }
            }
            if (problem.empty()) {
                kept.push_back(block);
            } else {
                error(block.begin, problem);
            }
        }
        if (kept.size() == blocks.size()) {
            break;
        }
        blocks.swap(kept);
    }

    // Outer blocks first, so that an inner block's claim on a node overrides theirs.
    std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.members.size() > b.members.size(); });
    _blocks = std::move(blocks);
    for (const Block& block : _blocks) {
        for (const NodePtr& node : block.members) {
            _containers[node] = &block;
        }
        _blockEndedBy[block.end] = &block;
        _blockBegins.insert(block.begin);
    }
}

const KernelCodeGenerator::Block*
KernelCodeGenerator::containerOf(const NodePtr& node) const
{
    const std::map<NodePtr, const Block*>::const_iterator found = _containers.find(node);

    return (found == _containers.end()) ? nullptr : found->second;
}

bool
KernelCodeGenerator::isBranchingSelect(const NodePtr& node) const
{
    const std::map<NodePtr, NodeInfo>::const_iterator info = _nodes.find(node);

    return (info != _nodes.end()) && info->second.effect && info->second.effect->getActiveSignature()
        && (node->getPluginID() == kSelectPluginId);
}

bool
KernelCodeGenerator::canBranch(const NodePtr& node,
                               const NodePtr& select) const
{
    if ((containerOf(node) != containerOf(select)) || _roots.count(node) || _blockBegins.count(node) || _blockEndedBy.count(node)) {
        return false;
    }
    const NodeInfo& info = _nodes.find(node)->second;
    // A Code node may write attributes, which skipping it would drop.
    if (info.group) {
        return !groupHoldsCode(*info.group);
    }

    return info.effect && !dynamic_cast<const KernelCodeNode*>(info.effect) && !dynamic_cast<const KernelBlockNode*>(info.effect)
        && !dynamic_cast<const KernelWriteAttributeNode*>(info.effect);
}

void
KernelCodeGenerator::placeBranches()
{
    std::map<NodePtr, std::vector<std::pair<NodePtr, std::string>>> readers;
    for (const NodePtr& node : _order) {
        for (const std::pair<const std::string, Edge>& input : _nodes[node].inputs) {
            readers[input.second.upstream].push_back(std::make_pair(node, input.first));
        }
    }

    std::vector<Branch> branches;
    for (std::size_t s = 0; s < _order.size(); ++s) {
        const NodePtr& select = _order[s];
        if (!isBranchingSelect(select)) {
            continue;
        }
        for (const bool whenTrue : { true, false }) {
            const std::string side = whenTrue ? kSelectIfTrue : kSelectIfFalse;
            Branch branch;
            branch.select = select;
            branch.whenTrue = whenTrue;
            // Readers come after what they read in the order, so walking back from the Select
            // decides every reader of a node before the node.
            for (std::size_t i = s; i-- > 0;) {
                const NodePtr& node = _order[i];
                const std::map<NodePtr, std::vector<std::pair<NodePtr, std::string>>>::const_iterator read = readers.find(node);
                if ((read == readers.end()) || !canBranch(node, select)) {
                    continue;
                }
                bool only = true;
                for (const std::pair<NodePtr, std::string>& reader : read->second) {
                    if (!(((reader.first == select) && (reader.second == side)) || branch.members.count(reader.first))) {
                        only = false;
                        break;
                    }
                }
                if (only) {
                    branch.members.insert(node);
                }
            }
            if (!branch.members.empty()) {
                branches.push_back(std::move(branch));
            }
        }
    }

    // Two branches share nodes only when one holds the other's Select, and so all its nodes.
    std::stable_sort(branches.begin(), branches.end(), [](const Branch& a, const Branch& b) { return a.members.size() > b.members.size(); });
    _branches = std::move(branches);
    for (const Branch& branch : _branches) {
        for (const NodePtr& node : branch.members) {
            _branchOf[node] = &branch;
        }
        std::pair<const Branch*, const Branch*>& sides = _selectBranches[branch.select];
        (branch.whenTrue ? sides.first : sides.second) = &branch;
    }
}

const KernelCodeGenerator::Branch*
KernelCodeGenerator::branchOf(const NodePtr& node) const
{
    const std::map<NodePtr, const Branch*>::const_iterator found = _branchOf.find(node);

    return (found == _branchOf.end()) ? nullptr : found->second;
}

void
KernelCodeGenerator::emitScope(const Block* scope)
{
    emitNodes(scope, nullptr);
}

void
KernelCodeGenerator::emitNodes(const Block* scope,
                               const Branch* branch)
{
    // A block goes where its End is in the order: after everything any of its nodes reads, before
    // everything that reads its End. A branch goes where its Select is, which comes after all of it.
    for (const NodePtr& node : _order) {
        if ((containerOf(node) != scope) || (branchOf(node) != branch)) {
            continue;
        }
        const std::map<NodePtr, const Block*>::const_iterator ended = _blockEndedBy.find(node);
        if (ended != _blockEndedBy.end()) {
            emitBlock(*ended->second);
        } else if (_nodes[node].group) {
            emitGroup(node);
        } else if (_selectBranches.count(node)) {
            emitSelect(node);
        } else if (!_blockBegins.count(node)) {
            emitNode(node);
        }
    }
}

void
KernelCodeGenerator::emitSelect(const NodePtr& node)
{
    NodeInfo& info = _nodes[node];
    const std::pair<const Branch*, const Branch*> sides = _selectBranches[node];
    const std::map<std::string, std::string>::const_iterator found = info.locals.find(kSelectResult);
    const std::string result = (found == info.locals.end()) ? std::string() : found->second;

    checkProblems(node, info);
    std::string code;
    for (const OutputPortDescriptor& output : info.effect->getOutputPorts()) {
        const std::map<std::string, std::string>::const_iterator local = info.locals.find(output.name);
        if (local != info.locals.end()) {
            code += output.type + " " + local->second + ";\n";
        }
    }
    code += "if (" + inputText(info, node, kSelectCondition) + ") {\n";
    append(node, code);
    for (const bool whenTrue : { true, false }) {
        const Branch* branch = whenTrue ? sides.first : sides.second;
        if (branch) {
            emitNodes(containerOf(node), branch);
        }
        code = result.empty() ? std::string() : result + " = " + inputText(info, node, whenTrue ? kSelectIfTrue : kSelectIfFalse) + ";\n";
        append(node, code + (whenTrue ? "} else {\n" : "}\n"));
    }
}

void
KernelCodeGenerator::emitBlock(const Block& block)
{
    const NodePtr& begin = block.begin;
    const NodePtr& end = block.end;
    NodeInfo& beginInfo = _nodes[begin];
    NodeInfo& endInfo = _nodes[end];
    const std::vector<KernelCodePort> values = block.beginNode->getValues();
    const auto localOf = [](const NodeInfo& info, const std::string& output) {
        const std::map<std::string, std::string>::const_iterator local = info.locals.find(output);

        return (local == info.locals.end()) ? std::string() : local->second;
    };

    checkProblems(begin, beginInfo);
    std::string code;
    for (const KernelCodePort& value : values) {
        code += value.type + " " + beginInfo.carried[value.name] + " = " + inputText(beginInfo, begin, value.name) + ";\n";
    }
    const std::string& control = beginInfo.control;
    const std::string& counter = beginInfo.counter;
    const std::string iteration = localOf(beginInfo, kKernelBlockIterationOutput);
    switch (block.beginNode->getKind()) {
    case KernelBlockKind::ForLoop:
        code += "for (int " + control + " = 0; " + control + " < " + inputText(endInfo, end, kKernelBlockParamIterations) + "; " + control + " += 1) {\n";
        if (!iteration.empty()) {
            code += "int " + iteration + " = (" + inputText(endInfo, end, kKernelBlockParamStart) + ") + " + control + " * ("
                + inputText(endInfo, end, kKernelBlockParamStep) + ");\n";
        }
        break;
    case KernelBlockKind::WhileLoop:
        if (!iteration.empty()) {
            code += "int " + counter + " = 0;\n";
        }
        code += "int " + control + " = " + inputText(beginInfo, begin, kKernelBlockParamCondition) + ";\n";
        code += "while (" + control + ") {\n";
        if (!iteration.empty()) {
            code += "int " + iteration + " = " + counter + ";\n";
        }
        break;
    }
    for (const KernelCodePort& value : values) {
        const std::string local = localOf(beginInfo, value.name);
        if (!local.empty()) {
            code += value.type + " " + local + " = " + beginInfo.carried[value.name] + ";\n";
        }
    }
    append(begin, code);

    emitScope(&block);

    checkProblems(end, endInfo);
    const std::vector<KernelCodePort> outputs = block.endNode->getValues();
    code.clear();
    for (const KernelCodePort& value : outputs) {
        if (endInfo.inputs.count(value.name)) {
            code += beginInfo.carried[value.name] + " = " + inputText(endInfo, end, value.name) + ";\n";
        }
    }
    if (block.beginNode->getKind() == KernelBlockKind::ForLoop) {
        code += "if (" + inputText(endInfo, end, kKernelBlockParamStopCondition) + ") {\nbreak;\n}\n";
    } else {
        code += control + " = " + inputText(endInfo, end, kKernelBlockParamCondition) + ";\n";
        if (!iteration.empty()) {
            code += counter + " += 1;\n";
        }
    }
    code += "}\n";
    for (const KernelCodePort& value : outputs) {
        const std::string local = localOf(endInfo, value.name);
        if (!local.empty()) {
            code += value.type + " " + local + " = " + beginInfo.carried[value.name] + ";\n";
        }
    }
    append(end, code);
}

void
KernelCodeGenerator::emitNode(const NodePtr& node)
{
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

void
KernelCodeGenerator::emitGroup(const NodePtr& node)
{
    NodeInfo& info = _nodes[node];
    const KernelGroup& group = *info.group;
    std::string code;

    const std::string problem = group.getProblem();
    if (!problem.empty()) {
        error(node, problem);
    }

    for (const OutputPortDescriptor& output : group.getOutputPorts()) {
        const std::map<std::string, std::string>::const_iterator local = info.locals.find(output.name);
        if (local != info.locals.end()) {
            code += output.type + " " + local->second + ";\n";
        }
    }
    append(node, code + "{\n");

    KernelCodeGenerator inner(group, _context, _options, _shared, _scope + nameOf(node) + ".");
    for (int i = 0; i < (int)info.ports.size(); ++i) {
        const KernelGroupInputNode* connector = group.getGroupInputConnector(i);
        const NodePtr connectorNode = connector ? connector->getNode() : NodePtr();
        if (connectorNode) {
            inner._bindings[connectorNode] = inputText(info, node, info.ports[i]);
        }
    }
    for (const NodePtr& output : group.getGroupOutputNodes()) {
        const KernelGroupOutputNode* connector = dynamic_cast<const KernelGroupOutputNode*>(output->getEffectInstance().get());
        const std::map<std::string, std::string>::const_iterator local = connector ? info.locals.find(connector->getEffectivePortName()) : info.locals.end();
        if (local != info.locals.end()) {
            inner._bindings[output] = local->second;
        }
    }
    inner.run();

    append(node, "}\n");
}

void
KernelCodeGenerator::run()
{
    const std::vector<NodePtr> starts = roots();
    _roots.insert(starts.begin(), starts.end());
    order(starts);
    std::vector<Block> blocks = pairBlocks();
    assignLocals();
    placeBlocks(std::move(blocks));
    placeBranches();
    emitScope(nullptr);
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
    KernelCodeGenerator::Shared shared;

    for (const KernelContextBuiltin& builtin : context.getBuiltins()) {
        shared.taken.insert(builtin.name);
    }
    // A Code node declares its ports as locals of its own scope, which would hide a generated
    // local of the same name that the scope reads or writes.
    reserveCodePortNames(builder, &shared.taken);
    KernelCodeGenerator(builder, context, options, shared, std::string()).run();

    return std::move(shared.result);
}

void
appendKernelExtraHashNodes(const NodeGroup& group,
                           std::vector<NodePtr>* nodes)
{
    NodesList active;

    group.getActiveNodes(&active);
    for (const NodePtr& node : active) {
        const EffectInstance* effect = node ? node->getEffectInstance().get() : nullptr;
        if (dynamic_cast<const KernelWriteAttributeNode*>(effect) || dynamic_cast<const KernelParameterNode*>(effect)
            || dynamic_cast<const KernelGroupInputNode*>(effect) || dynamic_cast<const KernelGraphInputNode*>(effect)) {
            nodes->push_back(node);
        } else if (const KernelGroup* nested = dynamic_cast<const KernelGroup*>(effect)) {
            appendKernelExtraHashNodes(*nested, nodes);
        }
    }
}

NATRON_NAMESPACE_EXIT
