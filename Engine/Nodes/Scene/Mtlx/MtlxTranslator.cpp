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

#include "MtlxTranslator.h"

#include "MtlxDocumentBuilder.h"
#include "MtlxTranslationTimings.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include <MaterialXCore/Definition.h>
#include <MaterialXCore/Document.h>
#include <MaterialXCore/Geom.h>
#include <MaterialXCore/Interface.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Types.h>
#include <MaterialXCore/Value.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXTRANSLATOR_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_MTLXTRANSLATOR_CPP_RESTORE_EMIT
#undef NATRON_MTLXTRANSLATOR_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace mx = MaterialX;

NATRON_NAMESPACE_ENTER

namespace {

// Deep enough for every nodegraph shipped with MaterialX; a deeper chain is a self-referencing
// library rather than a real material.
const int kMaxInlineDepth = 32;
const int kMaxPortHops = 64;

template <class T>
VtArray<T>
toVtArray(const std::vector<T>& values)
{
    VtArray<T> array;
    array.reserve(values.size());
    for (const T& v : values) {
        array.push_back(v);
    }
    return array;
}

VtValue
toVtValue(const mx::ValuePtr& value, const std::string& type)
{
    if (!value) {
        return VtValue();
    }
    if (value->isA<float>()) {
        return VtValue(value->asA<float>());
    }
    if (value->isA<int>()) {
        return VtValue(value->asA<int>());
    }
    if (value->isA<bool>()) {
        return VtValue(value->asA<bool>());
    }
    if (value->isA<mx::Color3>()) {
        const mx::Color3& c = value->asA<mx::Color3>();
        return VtValue(GfVec3f(c[0], c[1], c[2]));
    }
    if (value->isA<mx::Color4>()) {
        const mx::Color4& c = value->asA<mx::Color4>();
        return VtValue(GfVec4f(c[0], c[1], c[2], c[3]));
    }
    if (value->isA<mx::Vector2>()) {
        const mx::Vector2& v = value->asA<mx::Vector2>();
        return VtValue(GfVec2f(v[0], v[1]));
    }
    if (value->isA<mx::Vector3>()) {
        const mx::Vector3& v = value->asA<mx::Vector3>();
        return VtValue(GfVec3f(v[0], v[1], v[2]));
    }
    if (value->isA<mx::Vector4>()) {
        const mx::Vector4& v = value->asA<mx::Vector4>();
        return VtValue(GfVec4f(v[0], v[1], v[2], v[3]));
    }
    if (value->isA<mx::Matrix33>()) {
        const mx::Matrix33& m = value->asA<mx::Matrix33>();
        GfMatrix3d result;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                result[i][j] = m[i][j];
            }
        }
        return VtValue(result);
    }
    if (value->isA<mx::Matrix44>()) {
        const mx::Matrix44& m = value->asA<mx::Matrix44>();
        GfMatrix4d result;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                result[i][j] = m[i][j];
            }
        }
        return VtValue(result);
    }
    if (value->isA<std::string>()) {
        if (type == "filename") {
            return VtValue(SdfAssetPath(value->asA<std::string>()));
        }
        return VtValue(value->asA<std::string>());
    }
    if (value->isA<mx::IntVec>()) {
        return VtValue(toVtArray(value->asA<mx::IntVec>()));
    }
    if (value->isA<mx::FloatVec>()) {
        return VtValue(toVtArray(value->asA<mx::FloatVec>()));
    }
    if (value->isA<mx::StringVec>()) {
        return VtValue(toVtArray(value->asA<mx::StringVec>()));
    }
    if (value->isA<mx::BoolVec>()) {
        const mx::BoolVec& values = value->asA<mx::BoolVec>();
        VtBoolArray array;
        array.reserve(values.size());
        for (bool v : values) {
            array.push_back(v);
        }
        return VtValue(array);
    }
    return VtValue();
}

// hdMtlx carries authored values into the document as strings at six significant digits and drops
// the resolved path of an asset, so the Hydra value is kept whenever it holds the type the input
// expects.
VtValue
preferAuthored(const VtValue& authored, const VtValue& converted)
{
    if (authored.IsEmpty()) {
        return converted;
    }
    if (converted.IsEmpty() || authored.GetType() == converted.GetType()) {
        return authored;
    }
    if (authored.IsHolding<TfToken>() && converted.IsHolding<std::string>()) {
        return VtValue(authored.UncheckedGet<TfToken>().GetString());
    }
    return converted;
}

std::string
defaultOutputName(const mx::NodeDefPtr& nodeDef)
{
    const std::vector<mx::OutputPtr> outputs = nodeDef->getActiveOutputs();
    return outputs.empty() ? std::string("out") : outputs.front()->getName();
}

const MtlxInputMapping*
inputMapping(const MtlxNodeMapping& mapping, const std::string& input)
{
    const auto it = mapping.inputs.find(input);
    return it == mapping.inputs.end() ? nullptr : &it->second;
}

std::string
nativeInputName(const std::string& input, const MtlxInputMapping* mapping)
{
    return (mapping && !mapping->name.empty()) ? mapping->name : input;
}

int
components(const VtValue& value, float* out)
{
    if (value.IsHolding<float>()) {
        out[0] = value.UncheckedGet<float>();
        return 1;
    }
    if (value.IsHolding<GfVec2f>()) {
        const GfVec2f& v = value.UncheckedGet<GfVec2f>();
        out[0] = v[0];
        out[1] = v[1];
        return 2;
    }
    if (value.IsHolding<GfVec3f>()) {
        const GfVec3f& v = value.UncheckedGet<GfVec3f>();
        out[0] = v[0];
        out[1] = v[1];
        out[2] = v[2];
        return 3;
    }
    if (value.IsHolding<GfVec4f>()) {
        const GfVec4f& v = value.UncheckedGet<GfVec4f>();
        out[0] = v[0];
        out[1] = v[1];
        out[2] = v[2];
        out[3] = v[3];
        return 4;
    }
    return 0;
}

VtValue
fromComponents(const float* c, int count)
{
    switch (count) {
    case 1:
        return VtValue(c[0]);
    case 2:
        return VtValue(GfVec2f(c[0], c[1]));
    case 3:
        return VtValue(GfVec3f(c[0], c[1], c[2]));
    case 4:
        return VtValue(GfVec4f(c[0], c[1], c[2], c[3]));
    default:
        return VtValue();
    }
}

bool
convertValue(const MtlxInputMapping& mapping, MtlxParameter* parameter, std::string* error)
{
    if (!mapping.swizzle.empty()) {
        float in[4];
        const int count = components(parameter->value, in);
        if (count == 0 || mapping.swizzle.size() > 4) {
            *error = "cannot swizzle a " + parameter->type + " with '" + mapping.swizzle + "'";
            return false;
        }
        float out[4];
        for (std::size_t i = 0; i < mapping.swizzle.size(); ++i) {
            int index;
            switch (mapping.swizzle[i]) {
            case '0':
                out[i] = 0.f;
                continue;
            case '1':
                out[i] = 1.f;
                continue;
            case 'x':
            case 'r':
                index = 0;
                break;
            case 'y':
            case 'g':
                index = 1;
                break;
            case 'z':
            case 'b':
                index = 2;
                break;
            case 'w':
            case 'a':
                index = 3;
                break;
            default:
                index = 4;
                break;
            }
            if (index >= count) {
                *error = "cannot swizzle a " + parameter->type + " with '" + mapping.swizzle + "'";
                return false;
            }
            out[i] = in[index];
        }
        const int size = static_cast<int>(mapping.swizzle.size());
        parameter->value = fromComponents(out, size);
        parameter->type = size == 1 ? std::string("float") : "vector" + std::to_string(size);
    }
    if (mapping.scale != 1.f) {
        float c[4];
        const int count = components(parameter->value, c);
        if (count == 0) {
            *error = "cannot scale a " + parameter->type;
            return false;
        }
        for (int i = 0; i < count; ++i) {
            c[i] *= mapping.scale;
        }
        parameter->value = fromComponents(c, count);
    }
    if (mapping.assetAsString && parameter->value.IsHolding<SdfAssetPath>()) {
        const SdfAssetPath& asset = parameter->value.UncheckedGet<SdfAssetPath>();
        const std::string& resolved = asset.GetResolvedPath();
        parameter->value = VtValue(resolved.empty() ? asset.GetAssetPath() : resolved);
    }
    if (!mapping.type.empty()) {
        parameter->type = mapping.type;
    }
    return true;
}

// The one place that decides how a nodedef is handled, so translate() and supports() cannot drift.
struct NodeDefClass {
    enum class Kind {
        Emit,
        Rejected,
        Graph,
        NotSupported,
        NoImplementation
    };

    Kind kind = Kind::NoImplementation;
    std::string qualified;
    MaterialX::NodeGraphPtr graph;
};

NodeDefClass
classifyNodeDef(const MtlxBackend& backend, const mx::NodeDefPtr& nodeDef)
{
    NodeDefClass result;
    result.qualified = nodeDef->getQualifiedName(nodeDef->getName());
    if (backend.mapsDirectly(result.qualified) || backend.isAtomic(result.qualified)) {
        result.kind = NodeDefClass::Kind::Emit;
    } else if (backend.rejectsCategory(nodeDef->getNodeString())) {
        result.kind = NodeDefClass::Kind::Rejected;
    } else if ((result.graph = MtlxLibrary::graphImplementation(nodeDef))) {
        result.kind = NodeDefClass::Kind::Graph;
    } else if (MtlxLibrary::hasImplementation(nodeDef)) {
        result.kind = NodeDefClass::Kind::NotSupported;
    } else {
        result.kind = NodeDefClass::Kind::NoImplementation;
    }

    return result;
}

struct Resolved {
    enum class Kind {
        None,
        Connection,
        Value
    };

    Kind kind = Kind::None;
    MtlxConnection connection;
    MtlxParameter parameter;
};

struct Entry;

struct Scope {
    bool authored = true;
    std::string prefix;
    std::string authoredNode;
    int depth = 0;
    std::map<std::string, Resolved> interface;
    std::map<std::string, std::unique_ptr<Entry>> entries;
};

struct Entry {
    bool inProgress = false;
    mx::NodeDefPtr nodeDef;
    std::string name;
    mx::NodeGraphPtr graph;
    std::unique_ptr<Scope> inlined;
    std::map<std::string, Resolved> outputs;
};

class Session {
public:
    Session(const MtlxBackend& backend, HdMaterialNetworkInterface* network, const MtlxColour* colour)
        : _backend(backend)
        , _colour(colour)
        , _network(network)
        , _material(network->GetMaterialPrimPath())
    {
        for (const TfToken& name : network->GetNodeNames()) {
            _hydraByMx.emplace(HdMtlxCreateNameFromPath(SdfPath(name.GetString())), name.GetString());
        }
    }

    void translateTerminal(const TfToken& terminalName, const MtlxLibrary& library)
    {
        const HdMaterialNetworkInterface::InputConnectionResult terminal = _network->GetTerminalConnection(terminalName);
        if (!terminal.first) {
            return;
        }
        const TfToken shaderNode = terminal.second.upstreamNodeName;
        _terminalNode = shaderNode.GetString();
        try {
            mx::DocumentPtr document;
            {
                const MtlxScopedStageTimer timer(MtlxTranslationStage::DocumentBuild);
                document = mtlxBuildTerminalDocument(_network, shaderNode, _network->GetNodeInputConnectionNames(shaderNode), library);
            }
            if (!document) {
                report(MtlxUntranslatable::Reason::BadGraph, _terminalNode, std::string(), "no MaterialX document");
                return;
            }
            _documents.push_back(document);
            _document = document;
            _scratch.reset();
            _shader.reset();
            for (const mx::NodePtr& node : document->getNodes()) {
                if (node->getType() != mx::MATERIAL_TYPE_STRING && !node->hasSourceUri()) {
                    _shader = node;
                    break;
                }
            }
            if (!_shader) {
                report(MtlxUntranslatable::Reason::BadGraph, _terminalNode, std::string(), "no shader in the MaterialX document");
                return;
            }
            const MtlxScopedStageTimer timer(MtlxTranslationStage::Resolve);
            const Resolved out = resolveOutput(_top, _shader, std::string());
            if (out.kind == Resolved::Kind::Connection) {
                _result.terminals[terminalName.GetString()] = out.connection;
            }
        } catch (const std::exception& e) {
            report(MtlxUntranslatable::Reason::BadGraph, _terminalNode, std::string(), e.what());
        }
    }

    MtlxTranslation finish()
    {
        dropDeadClosures();
        if (_errors.empty()) {
            const MtlxScopedStageTimer timer(MtlxTranslationStage::ConvertColours);
            convertColours();
        }
        if (_errors.empty()) {
            const MtlxScopedStageTimer timer(MtlxTranslationStage::MapNetwork);
            mapNetwork();
        }
        MtlxTranslation translation;
        translation.untranslatable = std::move(_errors);
        if (translation.untranslatable.empty()) {
            translation.network = std::move(_native);
            const MtlxScopedStageTimer timer(MtlxTranslationStage::Prune);
            for (auto it = translation.network.nodes.begin(); it != translation.network.nodes.end();) {
                it = it->second.foldedOnly ? translation.network.nodes.erase(it) : std::next(it);
            }
            if (_backend.prunesUnusedNodes() && !translation.network.terminals.empty()) {
                pruneUnreachable(&translation.network);
            }
            translation.approximations = std::move(_approximations);
        }
        return translation;
    }

private:
    static void pruneUnreachable(MtlxNetwork* network)
    {
        std::set<std::string> reached;
        std::vector<std::string> pending;
        for (const auto& terminal : network->terminals) {
            pending.push_back(terminal.second.node);
        }
        while (!pending.empty()) {
            const std::string name = std::move(pending.back());
            pending.pop_back();
            const auto node = network->nodes.find(name);
            if (node == network->nodes.end() || !reached.insert(name).second) {
                continue;
            }
            for (const auto& connection : node->second.connections) {
                pending.push_back(connection.second.node);
            }
        }
        for (auto it = network->nodes.begin(); it != network->nodes.end();) {
            it = reached.count(it->first) ? std::next(it) : network->nodes.erase(it);
        }
    }

    static bool isClosureType(const std::string& type)
    {
        return type == "BSDF" || type == "EDF" || type == "VDF";
    }

    // The nodes the terminals reach. Without throughStandIns the walk stops at a stand-in, since a
    // node that fails names itself and not what lies behind it.
    std::set<std::string> reachable(bool throughStandIns) const
    {
        std::set<std::string> reached;
        std::vector<std::string> pending;
        for (const auto& terminal : _result.terminals) {
            pending.push_back(terminal.second.node);
        }
        while (!pending.empty()) {
            const std::string name = std::move(pending.back());
            pending.pop_back();
            const auto node = _result.nodes.find(name);
            if (node == _result.nodes.end() || !reached.insert(name).second) {
                continue;
            }
            if (!throughStandIns && _deferred.count(name)) {
                continue;
            }
            for (const auto& connection : node->second.connections) {
                pending.push_back(connection.second.node);
            }
        }
        return reached;
    }

    // Whether input holds value in every component, directly or through a chain of constant nodes. A
    // colour in a space of its own only counts as zero, which no conversion moves.
    bool inputIs(const MtlxNode& node, const std::string& input, float value, int depth = 0) const
    {
        const auto connection = node.connections.find(input);
        if (connection != node.connections.end()) {
            const auto upstream = _result.nodes.find(connection->second.node);
            if (upstream == _result.nodes.end() || upstream->second.category != "constant" || _deferred.count(upstream->first)
                || depth >= kMaxPortHops) {
                return false;
            }
            return inputIs(upstream->second, "value", value, depth + 1);
        }
        const auto parameter = node.parameters.find(input);
        if (parameter == node.parameters.end()) {
            return false;
        }
        const std::string& type = parameter->second.type;
        if (value != 0.f && (type == "color3" || type == "color4") && !parameter->second.colorSpace.empty()) {
            return false;
        }
        float c[4];
        const int count = components(parameter->second.value, c);
        if (count == 0) {
            return false;
        }
        for (int i = 0; i < count; ++i) {
            if (c[i] != value) {
                return false;
            }
        }
        return true;
    }

    struct Folded {
        enum class Kind {
            Keep,
            Nothing,
            Alias
        };

        Kind kind = Kind::Keep;
        MtlxConnection alias;
    };

    Folded nothing() const
    {
        Folded folded;
        folded.kind = Folded::Kind::Nothing;
        return folded;
    }

    // The closure becomes what input reads. A layer's VDF base cannot stand in for the BSDF the
    // layer makes, so a side of another type is kept where it is.
    Folded aliasOf(const MtlxNode& node, const std::string& input) const
    {
        const MtlxConnection& connection = node.connections.at(input);
        const auto upstream = _result.nodes.find(connection.node);
        Folded folded;
        if (upstream != _result.nodes.end() && upstream->second.type == node.type) {
            folded.kind = Folded::Kind::Alias;
            folded.alias = connection;
        }
        return folded;
    }

    // MaterialX's mix is fg * mix + bg * (1 - mix), and an unconnected closure input adds nothing.
    Folded foldClosure(const MtlxNode& node) const
    {
        const auto has = [&node](const char* input) { return node.connections.count(input) != 0; };
        const std::string& category = node.category;
        if (category == "mix") {
            if (inputIs(node, "mix", 0.f)) {
                return has("bg") ? aliasOf(node, "bg") : nothing();
            }
            if (inputIs(node, "mix", 1.f)) {
                return has("fg") ? aliasOf(node, "fg") : nothing();
            }
            return has("fg") || has("bg") ? Folded() : nothing();
        }
        if (category == "multiply") {
            if (!has("in1") || inputIs(node, "in2", 0.f)) {
                return nothing();
            }
            return inputIs(node, "in2", 1.f) ? aliasOf(node, "in1") : Folded();
        }
        if (category == "add") {
            if (!has("in1") || !has("in2")) {
                return has("in1") ? aliasOf(node, "in1") : has("in2") ? aliasOf(node, "in2")
                                                                      : nothing();
            }
            return Folded();
        }
        if (category == "layer") {
            if (!has("top") || !has("base")) {
                return has("top") ? aliasOf(node, "top") : has("base") ? aliasOf(node, "base")
                                                                       : nothing();
            }
            return Folded();
        }
        if (inputIs(node, "weight", 0.f) || (category == "uniform_edf" && inputIs(node, "color", 0.f))) {
            return nothing();
        }
        return Folded();
    }

    // Rewrites the closure inputs of name to what their upstream folds to, then folds name itself.
    // Every reader of a shared node sees the same rewrite, which means the same thing for all of them.
    Folded fold(const std::string& name, std::map<std::string, Folded>& memo, std::set<std::string>& visiting)
    {
        const auto known = memo.find(name);
        if (known != memo.end()) {
            return known->second;
        }
        const auto found = _result.nodes.find(name);
        if (found == _result.nodes.end() || !visiting.insert(name).second) {
            return Folded();
        }
        MtlxNode& node = found->second;
        std::map<std::string, MtlxConnection> connections;
        for (const auto& connection : node.connections) {
            const Folded upstream = fold(connection.second.node, memo, visiting);
            if (upstream.kind == Folded::Kind::Nothing) {
                node.defaulted.erase(connection.first);
            } else {
                connections[connection.first] = upstream.kind == Folded::Kind::Alias ? upstream.alias : connection.second;
            }
        }
        node.connections = std::move(connections);
        visiting.erase(name);
        // A stand-in without a nodedef never had its inputs resolved, so it reads as unconnected
        // and would fold away with its error.
        const auto deferred = _deferred.find(name);
        const bool opaque = deferred != _deferred.end() && deferred->second.opaque;
        const Folded folded = isClosureType(node.type) && !opaque ? foldClosure(node) : Folded();
        memo[name] = folded;
        return folded;
    }

    // Drops the closure branches a constant weight or mix turns off, then the nodes only they reached,
    // so neither their mapping nor an untranslatable node among them stops the material. A closure
    // read by a terminal stays even when it adds nothing, as the terminal must read something.
    // Nodes no terminal reached in the first place are left as they were.
    void dropDeadClosures()
    {
        const std::set<std::string> before = reachable(true);
        std::map<std::string, Folded> memo;
        std::set<std::string> visiting;
        for (auto& terminal : _result.terminals) {
            const Folded folded = fold(terminal.second.node, memo, visiting);
            if (folded.kind == Folded::Kind::Alias) {
                terminal.second = folded.alias;
            }
        }
        const std::set<std::string> after = reachable(true);
        for (const std::string& name : before) {
            if (!after.count(name)) {
                _result.nodes.erase(name);
            }
        }
        const std::set<std::string> frontier = reachable(false);
        for (const std::string& name : _deferredOrder) {
            const Deferred& deferred = _deferred.at(name);
            if (frontier.count(name) || (!deferred.shadow && !before.count(name))) {
                report(deferred.error.reason, deferred.error.node, deferred.error.nodeDef, deferred.error.detail);
            }
        }
        if (_errors.empty()) {
            for (const auto& deferred : _deferred) {
                _result.nodes.erase(deferred.first);
            }
        }
    }

    void report(MtlxUntranslatable::Reason reason, const std::string& node, const std::string& nodeDef, const std::string& detail)
    {
        const std::string key = std::to_string(static_cast<int>(reason)) + '\n' + node + '\n' + nodeDef;
        if (!_reported.insert(key).second) {
            return;
        }
        _errors.push_back(MtlxUntranslatable { reason, node, nodeDef, detail });
    }

    std::string hydraName(const mx::NodePtr& node) const
    {
        if (node == _shader) {
            return _terminalNode;
        }
        const auto it = _hydraByMx.find(node->getName());
        return it == _hydraByMx.end() ? std::string() : it->second;
    }

    std::string authoredNodeOf(const Scope& scope, const mx::NodePtr& node) const
    {
        if (!scope.authored) {
            return scope.authoredNode;
        }
        const std::string hydra = hydraName(node);
        return hydra.empty() ? node->getName() : hydra;
    }

    std::string entryKey(const Scope& scope, const mx::NodePtr& node) const
    {
        if (scope.authored) {
            const std::string hydra = hydraName(node);
            if (!hydra.empty()) {
                return hydra;
            }
            return '#' + std::to_string(_documents.size()) + node->getNamePath();
        }
        return node->getNamePath();
    }

    std::string nameHint(const Scope& scope, const mx::NodePtr& node) const
    {
        if (!scope.authored) {
            return scope.prefix + '_' + node->getName();
        }
        const std::string hydra = hydraName(node);
        if (hydra.empty()) {
            return node->getName();
        }
        const SdfPath path(hydra);
        if (path.IsAbsolutePath() && path != _material && path.HasPrefix(_material)) {
            return path.MakeRelativePath(_material).GetString();
        }
        return hydra;
    }

    std::string uniqueName(const std::string& hint)
    {
        return mtlxUniqueName(hint, _usedNames);
    }

    // The authored Hydra type names the exact nodedef, where matching by category could pick another
    // signature, for instance for a shader whose inputs hdMtlx typed after a substituted upstream node.
    mx::NodeDefPtr nodeDefOf(const Scope& scope, const mx::NodePtr& node) const
    {
        if (node->hasNodeDefString()) {
            return node->getNodeDef();
        }
        const std::string hydra = scope.authored ? hydraName(node) : std::string();
        if (!hydra.empty()) {
            const std::string authoredType = HdMtlxGetNodeDefName(_network->GetNodeType(TfToken(hydra)).GetString());
            const mx::NodeDefPtr authored = node->getDocument()->getNodeDef(authoredType);
            if (authored && authored->getNodeString() == node->getCategory() && authored->getType() == node->getType()) {
                return authored;
            }
        }
        mx::NodeDefPtr nodeDef = node->getNodeDef();
        if (!nodeDef) {
            nodeDef = node->getNodeDef(mx::EMPTY_STRING, true);
        }
        return nodeDef;
    }

    Resolved valueOf(const mx::ValueElementPtr& element, const std::string& type) const
    {
        Resolved resolved;
        resolved.parameter.type = type;
        resolved.parameter.value = toVtValue(element->getValue(), type);
        resolved.parameter.colorSpace = element->getActiveColorSpace();
        if (!resolved.parameter.value.IsEmpty()) {
            resolved.kind = Resolved::Kind::Value;
        }
        return resolved;
    }

    Resolved resolvePort(Scope& scope, const mx::GraphElementPtr& graph, const mx::PortElementPtr& port, int hops)
    {
        if (hops > kMaxPortHops) {
            report(MtlxUntranslatable::Reason::BadGraph, scope.authored ? _terminalNode : scope.authoredNode, std::string(),
                   "connection loop at '" + port->getNamePath() + "'");
            return Resolved();
        }
        if (port->hasInterfaceName()) {
            const auto it = scope.interface.find(port->getInterfaceName());
            if (it != scope.interface.end() && it->second.kind != Resolved::Kind::None) {
                Resolved resolved = it->second;
                if (resolved.kind == Resolved::Kind::Value) {
                    resolved.parameter.type = port->getType();
                }
                return resolved;
            }
        } else if (port->hasNodeName()) {
            const mx::NodePtr upstream = graph->getNode(port->getNodeName());
            if (!upstream) {
                report(MtlxUntranslatable::Reason::BadGraph, scope.authored ? _terminalNode : scope.authoredNode, std::string(),
                       "'" + port->getNamePath() + "' connects to missing node '" + port->getNodeName() + "'");
                return Resolved();
            }
            return resolveOutput(scope, upstream, port->getOutputString());
        } else if (port->hasNodeGraphString()) {
            mx::NodeGraphPtr subgraph = graph->getChildOfType<mx::NodeGraph>(port->getNodeGraphString());
            if (!subgraph) {
                subgraph = graph->getDocument()->getNodeGraph(port->getNodeGraphString());
            }
            mx::OutputPtr output;
            if (subgraph) {
                if (port->hasOutputString()) {
                    output = subgraph->getOutput(port->getOutputString());
                } else if (subgraph->getOutputs().size() == 1) {
                    output = subgraph->getOutputs().front();
                }
            }
            if (!output) {
                report(MtlxUntranslatable::Reason::BadGraph, scope.authored ? _terminalNode : scope.authoredNode, std::string(),
                       "'" + port->getNamePath() + "' connects to a missing nodegraph output");
                return Resolved();
            }
            return resolvePort(scope, subgraph, output, hops + 1);
        } else if (port->hasOutputString() && port->isA<mx::Input>()) {
            const mx::OutputPtr output = graph->getOutput(port->getOutputString());
            if (output) {
                return resolvePort(scope, graph, output, hops + 1);
            }
        }
        if (port->hasValueString()) {
            return valueOf(port, port->getType());
        }
        return Resolved();
    }

    Resolved resolveInput(Scope& scope, const mx::NodePtr& node, const mx::InputPtr& nodeDefInput)
    {
        Resolved resolved;
        const mx::InputPtr input = node->getInput(nodeDefInput->getName());
        if (input) {
            const mx::GraphElementPtr graph = node->getParent()->asA<mx::GraphElement>();
            resolved = resolvePort(scope, graph, input, 0);
            if (resolved.kind == Resolved::Kind::Value && scope.authored && input->hasValueString()) {
                const std::string hydra = hydraName(node);
                if (!hydra.empty()) {
                    const HdMaterialNetworkInterface::NodeParamData authored
                        = _network->GetNodeParameterData(TfToken(hydra), TfToken(input->getName()));
                    resolved.parameter.value = preferAuthored(authored.value, resolved.parameter.value);
                }
            }
            if (resolved.kind == Resolved::Kind::Value) {
                resolved.parameter.type = nodeDefInput->getType();
            }
        }
        if (resolved.kind == Resolved::Kind::None && nodeDefInput->hasDefaultGeomPropString()) {
            resolved = geomProp(nodeDefInput, scope.authored ? hydraName(node) : scope.authoredNode);
        }
        if (resolved.kind == Resolved::Kind::None && nodeDefInput->hasValueString()) {
            resolved = valueOf(nodeDefInput, nodeDefInput->getType());
        }
        return resolved;
    }

    // An input left to a default geometric property reads it through the node the property names
    // (texcoord with its index, normal with its space), built once per material in a scratch graph
    // of the working document so it resolves and translates like any authored node.
    Resolved geomProp(const mx::InputPtr& nodeDefInput, const std::string& authoredNode)
    {
        const std::string& propName = nodeDefInput->getDefaultGeomPropString();
        const std::string& type = nodeDefInput->getType();
        const std::string key = propName + ':' + type;
        const auto memo = _geomProps.find(key);
        if (memo != _geomProps.end()) {
            return memo->second;
        }
        const mx::GeomPropDefPtr def = _document->getGeomPropDef(propName);
        mx::NodeDefPtr nodeDef;
        if (def) {
            for (const mx::NodeDefPtr& candidate : _document->getMatchingNodeDefs(def->getGeomProp())) {
                if (candidate->getType() == type) {
                    nodeDef = candidate;
                    break;
                }
            }
        }
        if (!nodeDef) {
            report(MtlxUntranslatable::Reason::BadGraph, authoredNode, nodeDefInput->getParent()->getName(),
                   "no node reads geometric property '" + propName + "' as " + type);
            return Resolved();
        }
        if (!_scratch) {
            _scratch = _document->addNodeGraph(_document->createValidChildName("natron_geomprop"));
        }
        const mx::NodePtr node
            = _scratch->addNode(nodeDef->getNodeString(), _scratch->createValidChildName("geomprop_" + propName), type);
        node->setNodeDefString(nodeDef->getName());
        if (def->hasSpace() && nodeDef->getActiveInput("space")) {
            node->setInputValue("space", def->getSpace(), nodeDef->getActiveInput("space")->getType());
        }
        if (def->hasIndex() && nodeDef->getActiveInput("index")) {
            node->setInputValue("index", def->getIndex(), nodeDef->getActiveInput("index")->getType());
        }
        const Resolved resolved = resolveOutput(_top, node, std::string());
        _geomProps[key] = resolved;
        return resolved;
    }

    Entry* createEntry(Scope& scope, const mx::NodePtr& node, std::unique_ptr<Entry>& slot)
    {
        slot = std::make_unique<Entry>();
        Entry* entry = slot.get();
        const std::string authoredNode = authoredNodeOf(scope, node);
        const mx::NodeDefPtr nodeDef = nodeDefOf(scope, node);
        if (!nodeDef) {
            std::string missing = node->hasNodeDefString() ? node->getNodeDefString() : node->getCategory();
            const std::string hydra = scope.authored ? hydraName(node) : std::string();
            if (!hydra.empty()) {
                missing = _network->GetNodeType(TfToken(hydra)).GetString();
            }
            defer(scope, node, entry, MtlxUntranslatable { MtlxUntranslatable::Reason::UnknownNodeDef, authoredNode, missing, "no MaterialX nodedef" });
            return entry;
        }
        entry->nodeDef = nodeDef;
        entry->inProgress = true;
        const NodeDefClass decision = classifyNodeDef(_backend, nodeDef);
        const std::string& qualified = decision.qualified;
        if (decision.kind == NodeDefClass::Kind::Emit) {
            entry->name = uniqueName(nameHint(scope, node));
            _origins[entry->name] = Origin { nodeDef, authoredNode };
            MtlxNode emitted;
            emitted.nodeDef = qualified;
            emitted.category = nodeDef->getNodeString();
            emitted.type = nodeDef->getType();
            resolveInputs(scope, node, nodeDef, &emitted);
            _result.nodes[entry->name] = std::move(emitted);
        } else if (decision.kind == NodeDefClass::Kind::Rejected) {
            defer(scope, node, entry, MtlxUntranslatable { MtlxUntranslatable::Reason::Rejected, authoredNode, qualified, std::string() });
        } else if (decision.kind == NodeDefClass::Kind::Graph) {
            const mx::NodeGraphPtr& graph = decision.graph;
            if (scope.depth >= kMaxInlineDepth) {
                defer(scope, node, entry, MtlxUntranslatable { MtlxUntranslatable::Reason::BadGraph, authoredNode, qualified, "nodegraphs nest too deeply" });
            } else {
                entry->graph = graph;
                entry->inlined = std::make_unique<Scope>();
                entry->inlined->authored = false;
                entry->inlined->prefix = uniqueName(nameHint(scope, node));
                entry->inlined->authoredNode = authoredNode;
                entry->inlined->depth = scope.depth + 1;
                for (const mx::InputPtr& nodeDefInput : nodeDef->getActiveInputs()) {
                    entry->inlined->interface[nodeDefInput->getName()] = resolveInput(scope, node, nodeDefInput);
                }
            }
        } else if (decision.kind == NodeDefClass::Kind::NotSupported) {
            defer(scope, node, entry, MtlxUntranslatable { MtlxUntranslatable::Reason::NotSupported, authoredNode, qualified, std::string() });
        } else {
            defer(scope, node, entry, MtlxUntranslatable { MtlxUntranslatable::Reason::NoImplementation, authoredNode, qualified, std::string() });
        }
        entry->inProgress = false;
        return entry;
    }

    void resolveInputs(Scope& scope, const mx::NodePtr& node, const mx::NodeDefPtr& nodeDef, MtlxNode* emitted)
    {
        for (const mx::InputPtr& nodeDefInput : nodeDef->getActiveInputs()) {
            const Resolved resolved = resolveInput(scope, node, nodeDefInput);
            if (resolved.kind == Resolved::Kind::Connection) {
                emitted->connections[nodeDefInput->getName()] = resolved.connection;
                if (!node->getInput(nodeDefInput->getName()) && nodeDefInput->hasDefaultGeomPropString()) {
                    emitted->defaulted.insert(nodeDefInput->getName());
                }
            } else if (resolved.kind == Resolved::Kind::Value) {
                emitted->parameters[nodeDefInput->getName()] = resolved.parameter;
            }
        }
    }

    // A node that cannot translate stays in the network as a stand-in, wired like any other, so that
    // dropping dead closure branches can take it away; its error is only reported if it survives.
    // Its inputs are resolved too, which lets a combiner the backend lacks still be folded, but what
    // only they reach is shadowed: a failure there is reported only when something else reaches it.
    void defer(Scope& scope, const mx::NodePtr& node, Entry* entry, MtlxUntranslatable error)
    {
        entry->name = uniqueName(nameHint(scope, node));
        MtlxNode standIn;
        standIn.nodeDef = error.nodeDef;
        standIn.category = entry->nodeDef ? entry->nodeDef->getNodeString() : node->getCategory();
        standIn.type = entry->nodeDef ? entry->nodeDef->getType() : node->getType();
        _deferred[entry->name] = Deferred { std::move(error), _shadowDepth > 0, !entry->nodeDef };
        _deferredOrder.push_back(entry->name);
        if (entry->nodeDef) {
            ++_shadowDepth;
            resolveInputs(scope, node, entry->nodeDef, &standIn);
            --_shadowDepth;
        }
        _result.nodes[entry->name] = std::move(standIn);
    }

    Resolved resolveOutput(Scope& scope, const mx::NodePtr& node, const std::string& outputName)
    {
        std::unique_ptr<Entry>& slot = scope.entries[entryKey(scope, node)];
        Entry* entry = slot.get();
        if (entry && entry->inProgress) {
            report(MtlxUntranslatable::Reason::BadGraph, authoredNodeOf(scope, node), std::string(),
                   "cycle through '" + node->getNamePath() + "'");
            return Resolved();
        }
        if (!entry) {
            entry = createEntry(scope, node, slot);
        }
        const std::string output = !outputName.empty() ? outputName : entry->nodeDef ? defaultOutputName(entry->nodeDef)
                                                                                     : std::string("out");
        Resolved resolved;
        if (!entry->inlined) {
            resolved.kind = Resolved::Kind::Connection;
            resolved.connection = MtlxConnection { entry->name, output };
            return resolved;
        }
        const auto memo = entry->outputs.find(output);
        if (memo != entry->outputs.end()) {
            return memo->second;
        }
        mx::OutputPtr graphOutput = entry->graph->getOutput(output);
        if (!graphOutput && entry->graph->getOutputs().size() == 1) {
            graphOutput = entry->graph->getOutputs().front();
        }
        if (!graphOutput) {
            report(MtlxUntranslatable::Reason::BadGraph, authoredNodeOf(scope, node),
                   entry->nodeDef->getQualifiedName(entry->nodeDef->getName()),
                   "nodegraph '" + entry->graph->getName() + "' has no output '" + output + "'");
            return Resolved();
        }
        entry->inProgress = true;
        resolved = resolvePort(*entry->inlined, entry->graph, graphOutput, 0);
        entry->inProgress = false;
        entry->outputs[output] = resolved;
        return resolved;
    }

    struct Origin {
        mx::NodeDefPtr nodeDef;
        std::string authoredNode;
    };

    struct Mapped {
        bool inProgress = false;
        bool done = false;
        bool failed = false;
        const MtlxNodeMapping* mapping = nullptr;
        std::map<std::string, MtlxConnection> expandedOutputs;
        std::map<std::string, std::vector<MtlxConnection>> expandedTrailing;
    };

    // A colour authored with no space of its own, its nodegraph's or its document's is taken to be in
    // the working space already, which is what the usdMtlx path hands over for an unmarked input.
    void convertColours()
    {
        if (!_colour) {
            return;
        }
        for (auto& node : _result.nodes) {
            for (auto& entry : node.second.parameters) {
                MtlxParameter& parameter = entry.second;
                if (parameter.colorSpace.empty()) {
                    continue;
                }
                if (parameter.type == "filename") {
                    std::string error;
                    const std::string name = _colour->valid() ? _colour->resolve(parameter.colorSpace, &error) : std::string();
                    if (name.empty()) {
                        reportAt(MtlxUntranslatable::Reason::UnknownColourSpace, node.first,
                                 "input '" + entry.first + "': " + (!_colour->valid() ? _colour->error() : error.empty() ? "colour space '" + parameter.colorSpace + "' is not in the OCIO config"
                                                                                                                         : error));
                        continue;
                    }
                    parameter.colorSpace = name;
                    continue;
                }
                if (parameter.type != "color3" && parameter.type != "color4") {
                    continue;
                }
                float c[4];
                const int count = components(parameter.value, c);
                if (count != 3 && count != 4) {
                    continue;
                }
                std::string error;
                if (!_colour->toWorking(parameter.colorSpace, c, &error)) {
                    reportAt(MtlxUntranslatable::Reason::UnknownColourSpace, node.first, "input '" + entry.first + "': " + error);
                    continue;
                }
                parameter.value = fromComponents(c, count);
                parameter.colorSpace.clear();
            }
        }
    }

    void mapNetwork()
    {
        for (const auto& node : _result.nodes) {
            mapNode(node.first);
        }
        for (const auto& terminal : _result.terminals) {
            mapTerminal(terminal.first, terminal.second);
        }
    }

    void reportAt(MtlxUntranslatable::Reason reason, const std::string& name, const std::string& detail)
    {
        const auto node = _result.nodes.find(name);
        const auto origin = _origins.find(name);
        report(reason, origin == _origins.end() ? name : origin->second.authoredNode,
               node == _result.nodes.end() ? std::string() : node->second.nodeDef, detail);
    }

    void mapTerminal(const std::string& name, const MtlxConnection& connection)
    {
        MtlxTerminal kind;
        if (!mtlxTerminalKind(name, &kind)) {
            reportAt(MtlxUntranslatable::Reason::NotSupported, connection.node, "unknown terminal '" + name + "'");
            return;
        }
        const std::string target = _backend.terminal(kind);
        if (target.empty()) {
            reportAt(MtlxUntranslatable::Reason::NotSupported, connection.node, "the renderer takes no " + name + " terminal");
            return;
        }
        NativeSource native;
        if (nativeConnection(connection, std::string(), std::string(), &native)) {
            if (!native.trailing.empty()) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, connection.node,
                         "the " + name + " terminal reads a value of several native connections");
                return;
            }
            _native.terminals[target] = native.connection;
            for (const auto& config : _backend.terminalConfig(kind)) {
                _native.defaultConfig.insert(config);
            }
        }
    }

    // What a MaterialX connection reads in the native network: a connection plus, for a split output,
    // the connections after the first.
    struct NativeSource {
        MtlxConnection connection;
        std::vector<MtlxConnection> trailing;
    };

    // reader is the nodedef of the node reading the connection and readerInput the input it reads
    // it through, both empty for a terminal.
    bool nativeConnection(const MtlxConnection& connection, const std::string& reader, const std::string& readerInput, NativeSource* native)
    {
        *native = NativeSource();
        const Mapped& upstream = mapNode(connection.node);
        if (upstream.failed || !upstream.mapping) {
            return false;
        }
        const std::set<std::string>& readers = upstream.mapping->readers;
        const std::string& onlyInput = upstream.mapping->readerInput;
        if (!readers.empty() && (readers.count(reader) == 0 || (!onlyInput.empty() && readerInput != onlyInput))) {
            reportAt(MtlxUntranslatable::Reason::NotSupported, connection.node,
                     upstream.mapping->readerError.empty() ? std::string("nothing that reads it translates") : upstream.mapping->readerError);
            return false;
        }
        if (upstream.mapping->expand) {
            const auto it = upstream.expandedOutputs.find(connection.output);
            if (it == upstream.expandedOutputs.end()) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, connection.node,
                         "the expansion has no output '" + connection.output + "'");
                return false;
            }
            native->connection = it->second;
            const auto split = upstream.expandedTrailing.find(connection.output);
            if (split != upstream.expandedTrailing.end()) {
                native->trailing = split->second;
            }
            return true;
        }
        const auto renamed = upstream.mapping->outputs.find(connection.output);
        native->connection = MtlxConnection { connection.node, renamed == upstream.mapping->outputs.end() ? connection.output : renamed->second };
        return true;
    }

    const Mapped& mapNode(const std::string& name)
    {
        Mapped& mapped = _mapped[name];
        if (mapped.inProgress) {
            reportAt(MtlxUntranslatable::Reason::BadGraph, name, "cycle through '" + name + "'");
            mapped.failed = true;
            return mapped;
        }
        if (mapped.done) {
            return mapped;
        }
        mapped.inProgress = true;
        mapNodeBody(name, mapped);
        mapped.inProgress = false;
        mapped.done = true;
        return mapped;
    }

    void mapNodeBody(const std::string& name, Mapped& mapped)
    {
        const auto found = _result.nodes.find(name);
        if (found == _result.nodes.end()) {
            reportAt(MtlxUntranslatable::Reason::BadGraph, name, "connection to missing node '" + name + "'");
            mapped.failed = true;
            return;
        }
        const MtlxNode& node = found->second;
        mapped.mapping = _backend.mapping(node.nodeDef);
        if (!mapped.mapping || (mapped.mapping->target.empty() && !mapped.mapping->expand)) {
            reportAt(MtlxUntranslatable::Reason::NotSupported, name, "no mapping for this renderer");
            mapped.failed = true;
            return;
        }
        const MtlxNodeMapping& mapping = *mapped.mapping;
        noteApproximations(name, node, mapping);

        std::map<std::string, MtlxConnection> upstream;
        std::map<std::string, std::vector<MtlxConnection>> upstreamTrailing;
        for (const auto& connection : node.connections) {
            NativeSource native;
            if (nativeConnection(connection.second, node.nodeDef, connection.first, &native)) {
                upstream[connection.first] = native.connection;
                if (!native.trailing.empty()) {
                    upstreamTrailing[connection.first] = std::move(native.trailing);
                }
            } else {
                mapped.failed = true;
            }
        }
        if (mapped.failed) {
            return;
        }

        if (mapping.expand) {
            MtlxNode source = node;
            source.connections = std::move(upstream);
            source.trailing = std::move(upstreamTrailing);
            MtlxExpansion expansion(name, std::move(source), _native, _usedNames, &_shared);
            if (!mapping.expand(expansion)) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, name,
                         expansion.error().empty() ? std::string("cannot be expanded") : expansion.error());
                mapped.failed = true;
                return;
            }
            for (const std::string& input : expansion.approximated()) {
                addApproximation(name, node.nodeDef, input);
            }
            mapped.expandedOutputs = expansion.outputs();
            mapped.expandedTrailing = expansion.trailingOutputs();
            return;
        }

        MtlxNode native;
        native.nodeDef = mapping.target;
        native.category = node.category;
        native.type = node.type;
        for (const auto& parameter : node.parameters) {
            const MtlxInputMapping* input = inputMapping(mapping, parameter.first);
            if (input && input->drop) {
                continue;
            }
            MtlxParameter converted = parameter.second;
            std::string error;
            if (input && !convertValue(*input, &converted, &error)) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, name, "input '" + parameter.first + "': " + error);
                mapped.failed = true;
                continue;
            }
            native.parameters[nativeInputName(parameter.first, input)] = std::move(converted);
        }
        for (const auto& connection : upstream) {
            const MtlxInputMapping* input = inputMapping(mapping, connection.first);
            if (input && input->drop) {
                continue;
            }
            if (upstreamTrailing.count(connection.first)) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, name,
                         "input '" + connection.first + "' is connected to a value of several native connections");
                mapped.failed = true;
                continue;
            }
            if (input && (input->scale != 1.f || !input->swizzle.empty())) {
                reportAt(MtlxUntranslatable::Reason::NotSupported, name,
                         "input '" + connection.first + "' is connected, and its mapping converts values");
                mapped.failed = true;
                continue;
            }
            native.connections[nativeInputName(connection.first, input)] = connection.second;
        }
        for (const auto& constant : mapping.constants) {
            native.parameters[constant.first] = constant.second;
        }
        if (!mapped.failed) {
            _native.nodes[name] = std::move(native);
        }
    }

    void noteApproximations(const std::string& name, const MtlxNode& node, const MtlxNodeMapping& mapping)
    {
        const auto origin = _origins.find(name);
        if (origin == _origins.end()) {
            return;
        }
        for (const auto& input : mapping.inputs) {
            if (!input.second.approximate) {
                continue;
            }
            bool away = node.connections.count(input.first) != 0;
            const auto parameter = node.parameters.find(input.first);
            if (!away && parameter != node.parameters.end()) {
                const mx::InputPtr nodeDefInput
                    = origin->second.nodeDef ? origin->second.nodeDef->getActiveInput(input.first) : mx::InputPtr();
                const VtValue defaultValue
                    = nodeDefInput ? toVtValue(nodeDefInput->getValue(), nodeDefInput->getType()) : VtValue();
                away = defaultValue.IsEmpty() || !(parameter->second.value == defaultValue);
            }
            if (away) {
                addApproximation(name, node.nodeDef, input.first);
            }
        }
    }

    void addApproximation(const std::string& name, const std::string& nodeDef, const std::string& input)
    {
        const auto origin = _origins.find(name);
        if (origin == _origins.end()) {
            return;
        }
        const std::string key = origin->second.authoredNode + '\n' + nodeDef + '\n' + input;
        if (_noted.insert(key).second) {
            _approximations.push_back(MtlxApproximation { origin->second.authoredNode, nodeDef, input });
        }
    }

    const MtlxBackend& _backend;
    const MtlxColour* _colour;
    HdMaterialNetworkInterface* _network;
    SdfPath _material;
    std::map<std::string, std::string> _hydraByMx;
    std::vector<mx::DocumentPtr> _documents;
    mx::DocumentPtr _document;
    mx::NodeGraphPtr _scratch;
    mx::NodePtr _shader;
    std::string _terminalNode;
    Scope _top;
    std::map<std::string, Resolved> _geomProps;
    std::set<std::string> _usedNames;
    std::map<std::string, MtlxConnection> _shared;
    std::set<std::string> _reported;
    std::vector<MtlxUntranslatable> _errors;
    struct Deferred {
        MtlxUntranslatable error;
        bool shadow = false;
        bool opaque = false;
    };
    std::map<std::string, Deferred> _deferred;
    std::vector<std::string> _deferredOrder;
    int _shadowDepth = 0;
    MtlxNetwork _result;
    std::map<std::string, Origin> _origins;
    std::map<std::string, Mapped> _mapped;
    MtlxNetwork _native;
    std::set<std::string> _noted;
    std::vector<MtlxApproximation> _approximations;
};

MtlxSupport
supportOf(const MtlxBackend& backend,
          const mx::NodeDefPtr& nodeDef,
          std::map<std::string, MtlxSupport>& memo,
          std::set<std::string>& active,
          int depth)
{
    const NodeDefClass decision = classifyNodeDef(backend, nodeDef);
    const std::string& qualified = decision.qualified;
    switch (decision.kind) {
    case NodeDefClass::Kind::Emit:
        return MtlxSupport { true, std::string() };
    case NodeDefClass::Kind::Rejected:
        return MtlxSupport { false, "category '" + nodeDef->getNodeString() + "' is rejected" };
    case NodeDefClass::Kind::NotSupported:
        return MtlxSupport { false, "implemented only per shading language, with no mapping" };
    case NodeDefClass::Kind::NoImplementation:
        return MtlxSupport { false, "no implementation" };
    case NodeDefClass::Kind::Graph:
        break;
    }
    const mx::NodeGraphPtr& graph = decision.graph;
    const auto known = memo.find(qualified);
    if (known != memo.end()) {
        return known->second;
    }
    if (depth >= kMaxInlineDepth || !active.insert(qualified).second) {
        return MtlxSupport { false, "nodegraphs nest too deeply or in a cycle" };
    }
    MtlxSupport result { true, std::string() };
    for (const mx::NodePtr& node : graph->getNodes()) {
        mx::NodeDefPtr inner = node->hasNodeDefString() ? node->getNodeDef() : node->getNodeDef(mx::EMPTY_STRING, true);
        if (!inner) {
            result = MtlxSupport { false, "no nodedef for '" + node->getName() + "' (" + node->getCategory() + ")" };
            break;
        }
        const MtlxSupport innerSupport = supportOf(backend, inner, memo, active, depth + 1);
        if (!innerSupport.supported) {
            result = MtlxSupport { false, inner->getQualifiedName(inner->getName()) + ": " + innerSupport.reason };
            break;
        }
    }
    active.erase(qualified);
    memo[qualified] = result;
    return result;
}

} // namespace

MtlxSupport
MtlxTranslator::supports(const mx::NodeDefPtr& nodeDef) const
{
    std::map<std::string, MtlxSupport> memo;
    std::set<std::string> active;
    return nodeDef ? supportOf(_backend, nodeDef, memo, active, 0) : MtlxSupport { false, "no nodedef" };
}

MtlxTranslator::MtlxTranslator(const MtlxBackend& backend, const MtlxLibrary& library, std::shared_ptr<const MtlxColour> colour)
    : _backend(backend)
    , _library(library)
    , _colour(std::move(colour))
{
}

MtlxTranslation
MtlxTranslator::translate(HdMaterialNetworkInterface* network) const
{
    if (!network) {
        return MtlxTranslation();
    }
    std::unique_ptr<Session> session = std::make_unique<Session>(_backend, network, _colour.get());
    for (const TfToken& terminal : network->GetTerminalNames()) {
        session->translateTerminal(terminal, _library);
    }
    MtlxTranslation translation = session->finish();
    translation.authored = authoredTerminals(network);
    {
        const MtlxScopedStageTimer timer(MtlxTranslationStage::SessionTeardown);
        session.reset();
    }
    return translation;
}

std::set<MtlxTerminal>
MtlxTranslator::authoredTerminals(const HdMaterialNetworkInterface* network)
{
    std::set<MtlxTerminal> kinds;
    if (!network) {
        return kinds;
    }
    for (const TfToken& terminal : network->GetTerminalNames()) {
        MtlxTerminal kind;
        if (mtlxTerminalKind(terminal.GetString(), &kind)) {
            kinds.insert(kind);
        }
    }
    return kinds;
}

MtlxTranslation
MtlxTranslator::translateInPlace(HdMaterialNetworkInterface* network) const
{
    MtlxTranslation translation = translate(network);
    if (network) {
        const MtlxScopedStageTimer timer(MtlxTranslationStage::Write);
        write(renderedNetwork(translation), network);
    }
    return translation;
}

MtlxNetwork
MtlxTranslator::renderedNetwork(const MtlxTranslation& translation) const
{
    return translation.translated() ? translation.network : _backend.fallbackFor(translation.authored);
}

void
MtlxTranslator::write(const MtlxNetwork& network, HdMaterialNetworkInterface* target)
{
    if (!target) {
        return;
    }
    for (const TfToken& terminal : target->GetTerminalNames()) {
        target->DeleteTerminal(terminal);
    }
    // A name the result reuses is emptied rather than deleted, so no interface has to bring a
    // deleted node back: HdDataSourceMaterialNetworkInterface tracks deletions and overrides apart.
    for (const TfToken& node : target->GetNodeNames()) {
        if (network.nodes.count(node.GetString()) == 0) {
            target->DeleteNode(node);
            continue;
        }
        for (const TfToken& parameter : target->GetAuthoredNodeParameterNames(node)) {
            target->DeleteNodeParameter(node, parameter);
        }
        for (const TfToken& input : target->GetNodeInputConnectionNames(node)) {
            target->DeleteNodeInputConnection(node, input);
        }
    }
    for (const auto& node : network.nodes) {
        const TfToken name(node.first);
        target->SetNodeType(name, TfToken(node.second.nodeDef));
        for (const auto& parameter : node.second.parameters) {
            if (parameter.second.value.IsEmpty()) {
                continue;
            }
            if (parameter.second.colorSpace.empty()) {
                target->SetNodeParameterValue(name, TfToken(parameter.first), parameter.second.value);
            } else {
                HdMaterialNetworkInterface::NodeParamData data;
                data.value = parameter.second.value;
                data.colorSpace = TfToken(parameter.second.colorSpace);
                target->SetNodeParameterData(name, TfToken(parameter.first), data);
            }
        }
        for (const auto& connection : node.second.connections) {
            HdMaterialNetworkInterface::InputConnectionVector upstream;
            upstream.push_back(
                HdMaterialNetworkInterface::InputConnection { TfToken(connection.second.node), TfToken(connection.second.output) });
            target->SetNodeInputConnection(name, TfToken(connection.first), upstream);
        }
    }
    for (const auto& terminal : network.terminals) {
        target->SetTerminalConnection(
            TfToken(terminal.first),
            HdMaterialNetworkInterface::InputConnection { TfToken(terminal.second.node), TfToken(terminal.second.output) });
    }
}

NATRON_NAMESPACE_EXIT
