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

#include "MtlxCyclesBackend.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESBACKEND_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESBACKEND_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESBACKEND_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesClosures.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesGeometry.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesMath.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesProcedurals.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesSurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

const char kMtlxCyclesRenderer[] = "Cycles";
const char kMtlxCyclesContext[] = "cycles";

namespace {
bool
isFourWide(MtlxCyclesKind kind)
{
    return kind == MtlxCyclesKind::Vector4 || kind == MtlxCyclesKind::Colour4;
}

bool
isColour(MtlxCyclesKind kind)
{
    return kind == MtlxCyclesKind::Colour3 || kind == MtlxCyclesKind::Colour4;
}

MtlxParameter
parameter(VtValue value, const char* type)
{
    return MtlxParameter { std::move(value), type, std::string() };
}

int
componentIndex(char c)
{
    switch (c) {
    case 'x':
    case 'r':
        return 0;
    case 'y':
    case 'g':
        return 1;
    case 'z':
    case 'b':
        return 2;
    case 'w':
    case 'a':
        return 3;
    default:
        return -1;
    }
}

MtlxInputMapping
renamed(const char* name)
{
    MtlxInputMapping mapping;
    mapping.name = name;
    return mapping;
}

MtlxParameter
text(const char* value)
{
    return parameter(VtValue(std::string(value)), "string");
}

MtlxNode
principled(const GfVec3f& base, const GfVec3f& emission, float emissionStrength)
{
    MtlxNode node = mtlxCyclesNode("principled_bsdf");
    node.parameters["base_color"] = parameter(VtValue(base), "color3");
    node.parameters["emission_color"] = parameter(VtValue(emission), "color3");
    node.parameters["emission_strength"] = parameter(VtValue(emissionStrength), "float");
    node.parameters["specular_ior_level"] = parameter(VtValue(0.f), "float");
    return node;
}

bool
expandConstant(MtlxExpansion& e, MtlxCyclesKind kind)
{
    return mtlxCyclesOutput(e, "out", mtlxCyclesInput(e, "value", kind));
}

void
mapConstants(MtlxBackend& backend)
{
    const struct {
        const char* nodeDef;
        MtlxCyclesKind kind;
    } expanded[] = {
        // A Cycles value or colour node's own socket cannot be connected, so a constant fed by a
        // connection has to be expanded rather than mapped onto one.
        { "ND_constant_float", MtlxCyclesKind::Float },
        { "ND_constant_color3", MtlxCyclesKind::Colour3 },
        { "ND_constant_vector3", MtlxCyclesKind::Vector3 },
        { "ND_constant_integer", MtlxCyclesKind::Float },
        { "ND_constant_boolean", MtlxCyclesKind::Float },
        { "ND_constant_vector2", MtlxCyclesKind::Vector2 },
        { "ND_constant_vector4", MtlxCyclesKind::Vector4 },
        { "ND_constant_color4", MtlxCyclesKind::Colour4 },
    };
    for (const auto& row : expanded) {
        MtlxNodeMapping mapping;
        const MtlxCyclesKind kind = row.kind;
        mapping.expand = [kind](MtlxExpansion& e) { return expandConstant(e, kind); };
        backend.map(row.nodeDef, std::move(mapping));
    }
}

// Cycles' blackbody colour is normalised, so the intensity of a MaterialX blackbody is approximate.
void
mapBlackbody(MtlxBackend& backend)
{
    MtlxNodeMapping blackbody;
    blackbody.target = "cycles_blackbody";
    blackbody.inputs["temperature"] = renamed("temperature");
    blackbody.inputs["temperature"].approximate = true;
    blackbody.outputs["out"] = "color";
    backend.map("ND_blackbody", blackbody);
}

void
mapMultiplies(MtlxBackend& backend)
{
    MtlxNodeMapping scalar;
    scalar.target = "cycles_math";
    scalar.inputs["in1"] = renamed("value1");
    scalar.inputs["in2"] = renamed("value2");
    scalar.outputs["out"] = "value";
    scalar.constants["math_type"] = text("multiply");
    backend.map("ND_multiply_float", scalar);

    // The mix node blends color1 into color1 times color2 by fac, so fac 1 is the product.
    MtlxNodeMapping colour;
    colour.target = "cycles_mix";
    colour.inputs["in1"] = renamed("color1");
    colour.inputs["in2"] = renamed("color2");
    colour.outputs["out"] = "color";
    colour.constants["mix_type"] = text("multiply");
    colour.constants["fac"] = parameter(VtValue(1.f), "float");
    backend.map("ND_multiply_color3", colour);
}
} // anon namespace

int
mtlxCyclesComponentCount(MtlxCyclesKind kind)
{
    switch (kind) {
    case MtlxCyclesKind::Float:
        return 1;
    case MtlxCyclesKind::Vector2:
        return 2;
    case MtlxCyclesKind::Vector3:
    case MtlxCyclesKind::Colour3:
        return 3;
    case MtlxCyclesKind::Vector4:
    case MtlxCyclesKind::Colour4:
        return 4;
    }
    return 1;
}

const char*
mtlxCyclesTypeName(MtlxCyclesKind kind)
{
    switch (kind) {
    case MtlxCyclesKind::Float:
        return "float";
    case MtlxCyclesKind::Vector2:
        return "vector2";
    case MtlxCyclesKind::Vector3:
        return "vector3";
    case MtlxCyclesKind::Colour3:
        return "color3";
    case MtlxCyclesKind::Vector4:
        return "vector4";
    case MtlxCyclesKind::Colour4:
        return "color4";
    }
    return "float";
}

MtlxCyclesValue
mtlxCyclesConstant(MtlxCyclesKind kind, float a, float b, float c, float d)
{
    MtlxCyclesValue value;
    value.kind = kind;
    value.valid = true;
    value.constant[0] = a;
    value.constant[1] = b;
    value.constant[2] = c;
    value.constant[3] = d;
    return value;
}

MtlxCyclesValue
mtlxCyclesConnected(MtlxCyclesKind kind, const MtlxConnection& connection)
{
    MtlxCyclesValue value;
    value.kind = kind;
    value.valid = true;
    value.connected = true;
    value.connection = connection;
    return value;
}

MtlxCyclesValue
mtlxCyclesInput(const MtlxExpansion& expansion, const std::string& input, MtlxCyclesKind kind)
{
    return mtlxCyclesInput(expansion.source(), input, kind);
}

MtlxCyclesValue
mtlxCyclesInput(const MtlxNode& source, const std::string& input, MtlxCyclesKind kind)
{
    const auto connection = source.connections.find(input);
    if (connection != source.connections.end()) {
        const auto trailing = source.trailing.find(input);
        if (!isFourWide(kind)) {
            return trailing == source.trailing.end() ? mtlxCyclesConnected(kind, connection->second) : MtlxCyclesValue();
        }
        if (trailing == source.trailing.end() || trailing->second.size() != 1) {
            return MtlxCyclesValue();
        }
        MtlxCyclesValue value = mtlxCyclesConnected(kind, connection->second);
        value.alphaConnected = true;
        value.alphaConnection = trailing->second.front();
        return value;
    }
    const auto found = source.parameters.find(input);
    if (found == source.parameters.end()) {
        return MtlxCyclesValue();
    }
    const VtValue& value = found->second.value;
    float c[4] = { 0.f, 0.f, 0.f, 0.f };
    int count = 0;
    if (value.IsHolding<float>()) {
        c[0] = value.UncheckedGet<float>();
        count = 1;
    } else if (value.IsHolding<int>()) {
        c[0] = static_cast<float>(value.UncheckedGet<int>());
        count = 1;
    } else if (value.IsHolding<bool>()) {
        c[0] = value.UncheckedGet<bool>() ? 1.f : 0.f;
        count = 1;
    } else if (value.IsHolding<GfVec2f>()) {
        const GfVec2f& v = value.UncheckedGet<GfVec2f>();
        c[0] = v[0];
        c[1] = v[1];
        count = 2;
    } else if (value.IsHolding<GfVec3f>()) {
        const GfVec3f& v = value.UncheckedGet<GfVec3f>();
        std::copy(v.data(), v.data() + 3, c);
        count = 3;
    } else if (value.IsHolding<GfVec4f>()) {
        const GfVec4f& v = value.UncheckedGet<GfVec4f>();
        std::copy(v.data(), v.data() + 4, c);
        count = 4;
    }
    if (count != mtlxCyclesComponentCount(kind)) {
        return MtlxCyclesValue();
    }
    return mtlxCyclesConstant(kind, c[0], c[1], c[2], c[3]);
}

MtlxCyclesValue
mtlxCyclesFolded(const MtlxExpansion& expansion, const MtlxCyclesValue& v)
{
    if (!v.valid || !v.connected || isFourWide(v.kind)) {
        return v;
    }
    const MtlxNode* node = expansion.nativeNode(v.connection.node);
    if (!node || !node->connections.empty()) {
        return v;
    }
    const auto it = node->parameters.find("value");
    if (it == node->parameters.end()) {
        return v;
    }
    const VtValue& x = it->second.value;
    if (node->nodeDef == "cycles_value" && v.kind == MtlxCyclesKind::Float && x.IsHolding<float>()) {
        return mtlxCyclesConstant(v.kind, x.UncheckedGet<float>());
    }
    if (node->nodeDef == "cycles_color" && v.kind != MtlxCyclesKind::Float && x.IsHolding<GfVec3f>()) {
        const GfVec3f& c = x.UncheckedGet<GfVec3f>();
        return mtlxCyclesConstant(v.kind, c[0], c[1], c[2]);
    }
    return v;
}

MtlxNode
mtlxCyclesNode(const std::string& type)
{
    MtlxNode node;
    node.nodeDef = "cycles_" + type;
    node.category = type;
    return node;
}

void
mtlxCyclesSetEnum(MtlxNode& node, const std::string& socket, const std::string& value)
{
    node.parameters[socket] = parameter(VtValue(value), "string");
}

void
mtlxCyclesSetFloat(MtlxNode& node, const std::string& socket, float value)
{
    node.connections.erase(socket);
    node.parameters[socket] = parameter(VtValue(value), "float");
}

void
mtlxCyclesSet(MtlxNode& node, const std::string& socket, const MtlxCyclesValue& value)
{
    if (!value.valid) {
        return;
    }
    if (value.connected) {
        node.parameters.erase(socket);
        node.connections[socket] = value.connection;
    } else if (value.kind == MtlxCyclesKind::Float) {
        mtlxCyclesSetFloat(node, socket, value.constant[0]);
    } else {
        node.connections.erase(socket);
        node.parameters[socket] = parameter(VtValue(GfVec3f(value.constant[0], value.constant[1], value.constant[2])), isColour(value.kind) ? "color3" : "vector3");
    }
}

MtlxConnection
mtlxCyclesEmit(MtlxExpansion& expansion, const std::string& suffix, MtlxNode node, const std::string& output)
{
    const std::string name = expansion.addNode(suffix, std::move(node));
    return MtlxConnection { name, output };
}

bool
mtlxCyclesComponents(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, MtlxCyclesValue out[4])
{
    if (!value.valid) {
        return false;
    }
    const int count = mtlxCyclesComponentCount(value.kind);
    if (value.kind == MtlxCyclesKind::Float) {
        out[0] = value;
        return true;
    }
    const int main = std::min(count, 3);
    if (!value.connected) {
        for (int i = 0; i < main; ++i) {
            out[i] = mtlxCyclesConstant(MtlxCyclesKind::Float, value.constant[i]);
        }
    } else {
        const bool colour = isColour(value.kind);
        MtlxNode separate = mtlxCyclesNode(colour ? "separate_color" : "separate_xyz");
        mtlxCyclesSet(separate, colour ? "color" : "vector", value);
        const std::string name = expansion.addNode(suffix, std::move(separate));
        const char* const outputs[2][3] = { { "x", "y", "z" }, { "r", "g", "b" } };
        for (int i = 0; i < main; ++i) {
            out[i] = mtlxCyclesConnected(MtlxCyclesKind::Float, MtlxConnection { name, outputs[colour ? 1 : 0][i] });
        }
    }
    if (count == 4) {
        out[3] = value.alphaConnected ? mtlxCyclesConnected(MtlxCyclesKind::Float, value.alphaConnection) : mtlxCyclesConstant(MtlxCyclesKind::Float, value.constant[3]);
    }
    return true;
}

MtlxCyclesValue
mtlxCyclesComponent(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, int index)
{
    MtlxCyclesValue all[4];
    if (index < 0 || index >= mtlxCyclesComponentCount(value.kind) || !mtlxCyclesComponents(expansion, suffix, value, all)) {
        return MtlxCyclesValue();
    }
    return all[index];
}

MtlxCyclesValue
mtlxCyclesCombine(MtlxExpansion& expansion, const std::string& suffix, MtlxCyclesKind kind, const MtlxCyclesValue components[4])
{
    const int count = mtlxCyclesComponentCount(kind);
    for (int i = 0; i < count; ++i) {
        if (!components[i].valid || components[i].kind != MtlxCyclesKind::Float) {
            return MtlxCyclesValue();
        }
    }
    if (kind == MtlxCyclesKind::Float) {
        return components[0];
    }
    const int main = std::min(count, 3);
    MtlxCyclesValue result = mtlxCyclesConstant(kind, 0.f);
    bool anyConnected = false;
    for (int i = 0; i < main; ++i) {
        anyConnected = anyConnected || components[i].connected;
        result.constant[i] = components[i].constant[0];
    }
    if (anyConnected) {
        const bool colour = isColour(kind);
        MtlxNode combine = mtlxCyclesNode(colour ? "combine_color" : "combine_xyz");
        const char* const sockets[2][3] = { { "x", "y", "z" }, { "r", "g", "b" } };
        for (int i = 0; i < main; ++i) {
            mtlxCyclesSet(combine, sockets[colour ? 1 : 0][i], components[i]);
        }
        result.connected = true;
        result.connection = mtlxCyclesEmit(expansion, suffix, std::move(combine), colour ? "color" : "vector");
    }
    if (count == 4) {
        if (components[3].connected) {
            result.alphaConnected = true;
            result.alphaConnection = components[3].connection;
        } else {
            result.constant[3] = components[3].constant[0];
        }
    }
    return result;
}

MtlxCyclesValue
mtlxCyclesFloatToColour(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value)
{
    const MtlxCyclesValue same[4] = { value, value, value, value };
    return mtlxCyclesCombine(expansion, suffix, MtlxCyclesKind::Colour3, same);
}

MtlxCyclesValue
mtlxCyclesFloatToVector(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value)
{
    const MtlxCyclesValue same[4] = { value, value, value, value };
    return mtlxCyclesCombine(expansion, suffix, MtlxCyclesKind::Vector3, same);
}

MtlxCyclesValue
mtlxCyclesSwizzle(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, const std::string& pattern, MtlxCyclesKind outKind)
{
    const int outCount = mtlxCyclesComponentCount(outKind);
    if (!value.valid || static_cast<int>(pattern.size()) != outCount) {
        return MtlxCyclesValue();
    }
    MtlxCyclesValue source[4];
    MtlxCyclesValue picked[4];
    bool split = false;
    for (int i = 0; i < outCount; ++i) {
        const char c = pattern[i];
        if (c == '0' || c == '1') {
            picked[i] = mtlxCyclesConstant(MtlxCyclesKind::Float, c == '1' ? 1.f : 0.f);
            continue;
        }
        const int index = componentIndex(c);
        if (index < 0 || index >= mtlxCyclesComponentCount(value.kind)) {
            return MtlxCyclesValue();
        }
        if (!split) {
            if (!mtlxCyclesComponents(expansion, suffix + "_split", value, source)) {
                return MtlxCyclesValue();
            }
            split = true;
        }
        picked[i] = source[index];
    }
    return mtlxCyclesCombine(expansion, suffix, outKind, picked);
}

bool
mtlxCyclesConnection(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, MtlxConnection* connection)
{
    if (!value.valid) {
        return expansion.fail("a value has no native form");
    }
    if (isFourWide(value.kind)) {
        return expansion.fail("a vector4 or color4 is two native connections, not one");
    }
    if (value.connected) {
        *connection = value.connection;
        return true;
    }
    const bool scalar = value.kind == MtlxCyclesKind::Float;
    MtlxNode node = mtlxCyclesNode(scalar ? "value" : "color");
    if (scalar) {
        mtlxCyclesSetFloat(node, "value", value.constant[0]);
    } else {
        node.parameters["value"] = parameter(VtValue(GfVec3f(value.constant[0], value.constant[1], value.constant[2])), "color3");
    }
    *connection = mtlxCyclesEmit(expansion, suffix, std::move(node), scalar ? "value" : "color");
    return true;
}

bool
mtlxCyclesOutput(MtlxExpansion& expansion, const std::string& output, const MtlxCyclesValue& value)
{
    if (!value.valid) {
        return expansion.fail("a value has no native form");
    }
    if (isFourWide(value.kind)) {
        MtlxCyclesValue main = value;
        main.kind = isColour(value.kind) ? MtlxCyclesKind::Colour3 : MtlxCyclesKind::Vector3;
        const MtlxCyclesValue alpha = value.alphaConnected ? mtlxCyclesConnected(MtlxCyclesKind::Float, value.alphaConnection)
                                                           : mtlxCyclesConstant(MtlxCyclesKind::Float, value.constant[3]);
        MtlxConnection ports[2];
        if (!mtlxCyclesConnection(expansion, output + "_out", main, &ports[0]) || !mtlxCyclesConnection(expansion, output + "_alpha", alpha, &ports[1])) {
            return false;
        }
        expansion.setSplitOutput(output, std::vector<MtlxConnection>(ports, ports + 2));
        return true;
    }
    MtlxConnection connection;
    if (!mtlxCyclesConnection(expansion, output + "_out", value, &connection)) {
        return false;
    }
    expansion.setOutput(output, connection);
    return true;
}

namespace {
std::shared_ptr<const MtlxBackend>
buildCyclesBackend(bool directSurfaces,
                   const std::string& displacementMethod)
{
    std::shared_ptr<MtlxBackend> backend = std::make_shared<MtlxBackend>(kMtlxCyclesContext);
    mapConstants(*backend);
    mapMultiplies(*backend);
    mapBlackbody(*backend);
    mapMtlxCyclesMath(*backend);
    mapMtlxCyclesColour(*backend);
    mapMtlxCyclesGeometry(*backend);
    mapMtlxCyclesProcedurals(*backend);
    mapMtlxCyclesClosures(*backend);
    // The blur nodegraphs reduce to their input, which would translate as a silent no-op.
    backend->reject("blur");
    if (directSurfaces) {
        mapMtlxCyclesSurfaces(*backend);
    }
    backend->setTerminal(MtlxTerminal::Surface, "surface");
    backend->setTerminal(MtlxTerminal::Displacement, "displacement");
    backend->setTerminalConfig(MtlxTerminal::Displacement, "cycles:displacement_method", VtValue(TfToken(displacementMethod)));
    backend->setTerminal(MtlxTerminal::Volume, "volume");

    // Magenta lit by nothing but itself: emission carries the colour and the specular lobe is off, so
    // lights hardly change it.
    MtlxNetwork fallback;
    fallback.nodes["Fallback"] = principled(MtlxBackend::fallbackColour(), MtlxBackend::fallbackColour(), 1.f);
    fallback.terminals["surface"] = MtlxConnection { "Fallback", "BSDF" };
    backend->setFallback(std::move(fallback));
    return backend;
}
} // anon namespace

std::shared_ptr<const MtlxBackend>
mtlxCyclesBackend(const std::string& displacementMethod)
{
    return buildCyclesBackend(true, displacementMethod);
}

std::shared_ptr<const MtlxBackend>
mtlxCyclesInliningBackend()
{
    return buildCyclesBackend(false, "true");
}

void
registerMtlxCyclesBackend()
{
    MtlxSceneIndex::registerBackend(kMtlxCyclesRenderer, []() { return mtlxCyclesBackend(); });
}

NATRON_NAMESPACE_EXIT
