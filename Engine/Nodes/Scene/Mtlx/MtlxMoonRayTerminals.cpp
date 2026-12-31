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

#include "MtlxMoonRayTerminals.h"

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXMOONRAYTERMINALS_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXMOONRAYTERMINALS_CPP_RESTORE_EMIT
#undef NATRON_MTLXMOONRAYTERMINALS_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const char kBaseVolume[] = "BaseVolume";
// Stands in the network for an EDF until a surface or a volume reads it: a colour, and an intensity
// kept apart so a volume can put it on its own attribute. It has no shader, so it is pruned.
const char kEdfColour[] = "EdfColour";
const char kNormalDisplacement[] = "NormalDisplacement";
const char kVectorDisplacement[] = "VectorDisplacement";

MtlxNode
nativeNode(const char* nodeDef, const char* type)
{
    MtlxNode node;
    node.nodeDef = nodeDef;
    node.category = nodeDef;
    node.type = type;
    return node;
}

MtlxNode
volumeNode()
{
    return nativeNode(kBaseVolume, "volumeshader");
}

MtlxParameter
parameter(VtValue value, const char* type)
{
    return MtlxParameter { std::move(value), type, std::string() };
}

bool
vec3Value(const MtlxNode& node, const char* input, GfVec3f* out)
{
    const auto found = node.parameters.find(input);
    if (found == node.parameters.end() || !found->second.value.IsHolding<GfVec3f>()) {
        return false;
    }
    *out = found->second.value.UncheckedGet<GfVec3f>();
    return true;
}

bool
floatValue(const MtlxNode& node, const char* input, float* out)
{
    const auto found = node.parameters.find(input);
    if (found == node.parameters.end() || !found->second.value.IsHolding<float>()) {
        return false;
    }
    *out = found->second.value.UncheckedGet<float>();
    return true;
}

// Puts what the source's input holds, a connection or a value, on the native node's attribute.
void
carry(const MtlxNode& source, const char* input, const char* attribute, MtlxNode* to)
{
    const auto connection = source.connections.find(input);
    if (connection != source.connections.end()) {
        to->parameters.erase(attribute);
        to->connections[attribute] = connection->second;
        return;
    }
    const auto value = source.parameters.find(input);
    if (value != source.parameters.end()) {
        to->connections.erase(attribute);
        to->parameters[attribute] = value->second;
    }
}

// The BaseVolume an upstream VDF or EDF expanded into, or null when the input is not connected or
// is anything else.
const MtlxNode*
upstreamVolume(const MtlxExpansion& e, const char* input, bool* connected)
{
    const auto connection = e.source().connections.find(input);
    *connected = connection != e.source().connections.end();
    if (!*connected) {
        return nullptr;
    }
    const MtlxNode* node = e.nativeNode(connection->second.node);
    return (node && node->nodeDef == kBaseVolume) ? node : nullptr;
}

bool
expandAbsorptionVdf(MtlxExpansion& e)
{
    MtlxNode volume = volumeNode();
    carry(e.source(), "absorption", "attenuation_color", &volume);
    // BaseVolume's scattering albedo defaults to white, which would scatter back all it attenuates.
    volume.parameters["diffuse_color"] = parameter(VtValue(GfVec3f(0.f)), "color3");
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(volume)), "out" });
    return true;
}

// MoonRay scatters diffuse_color times the extinction, so the albedo is the scattering over the
// extinction, which has to be known to divide by it.
bool
expandAnisotropicVdf(MtlxExpansion& e)
{
    const MtlxNode& source = e.source();
    GfVec3f absorption;
    GfVec3f scattering;
    if (!vec3Value(source, "absorption", &absorption) || !vec3Value(source, "scattering", &scattering)) {
        return e.fail("a connected absorption or scattering needs arithmetic BaseVolume cannot take, since its scattering is an albedo over the extinction");
    }
    GfVec3f extinction;
    GfVec3f albedo;
    for (int c = 0; c < 3; ++c) {
        extinction[c] = absorption[c] + scattering[c];
        albedo[c] = extinction[c] > 0.f ? scattering[c] / extinction[c] : 0.f;
    }
    MtlxNode volume = volumeNode();
    volume.parameters["attenuation_color"] = parameter(VtValue(extinction), "color3");
    volume.parameters["diffuse_color"] = parameter(VtValue(albedo), "color3");
    carry(source, "anisotropy", "anisotropy", &volume);
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(volume)), "out" });
    return true;
}

// Scales a VDF's attenuation by a constant weight.
bool
expandWeight(MtlxExpansion& e, const char* intensity)
{
    bool connected = false;
    const MtlxNode* base = upstreamVolume(e, "in1", &connected);
    if (!base) {
        return e.fail("the weighted closure is not a MoonRay volume closure");
    }
    MtlxNode volume = *base;
    float weight = 1.f;
    if (floatValue(e.source(), "in2", &weight)) {
        float current = 1.f;
        floatValue(volume, intensity, &current);
        volume.parameters[intensity] = parameter(VtValue(current * weight), "float");
    } else {
        e.approximate("in2");
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(volume)), "out" });
    return true;
}

// An input as either a connection or a value.
struct Operand {
    bool valid = false;
    bool connected = false;
    MtlxConnection connection;
    MtlxParameter value;
};

Operand
operandOf(const MtlxNode& node, const char* input)
{
    Operand operand;
    const auto connection = node.connections.find(input);
    if (connection != node.connections.end()) {
        operand.valid = operand.connected = true;
        operand.connection = connection->second;
        return operand;
    }
    const auto value = node.parameters.find(input);
    if (value != node.parameters.end()) {
        operand.valid = true;
        operand.value = value->second;
    }
    return operand;
}

void
put(MtlxNode* to, const char* input, const Operand& operand)
{
    if (!operand.valid) {
        return;
    }
    if (operand.connected) {
        to->parameters.erase(input);
        to->connections[input] = operand.connection;
    } else {
        to->connections.erase(input);
        to->parameters[input] = operand.value;
    }
}

Operand
colourOperand(const GfVec3f& colour)
{
    Operand operand;
    operand.valid = true;
    operand.value = parameter(VtValue(colour), "color3");
    return operand;
}

bool
constantColour(const Operand& operand, GfVec3f* out)
{
    if (!operand.valid || operand.connected || !operand.value.value.IsHolding<GfVec3f>()) {
        return false;
    }
    *out = operand.value.value.UncheckedGet<GfVec3f>();
    return true;
}

using Classes = std::shared_ptr<const std::set<std::string>>;

bool
requireClass(MtlxExpansion& e, const std::set<std::string>& classes, const char* nodeDef)
{
    if (classes.count(nodeDef) == 0) {
        return e.fail(std::string("MoonRay computes this emission with ") + nodeDef + ", which is not installed");
    }
    return true;
}

Operand
addColourNode(MtlxExpansion& e, const char* nodeDef, const char* category, const std::vector<std::pair<const char*, Operand>>& inputs)
{
    MtlxNode node = nativeNode(nodeDef, "color3");
    node.category = category;
    for (const auto& input : inputs) {
        put(&node, input.first, input.second);
    }
    Operand result;
    result.valid = result.connected = true;
    result.connection = MtlxConnection { e.addNode(std::string(), std::move(node)), "out" };
    return result;
}

// The colour an EDF carrier emits, its intensity applied, or invalid when it carries none.
bool
emittedColour(MtlxExpansion& e, const std::set<std::string>& classes, const MtlxNode& edf, Operand* out)
{
    *out = operandOf(edf, "color");
    float intensity = 1.f;
    if (!out->valid || !floatValue(edf, "intensity", &intensity) || intensity == 1.f) {
        return true;
    }
    GfVec3f colour;
    if (constantColour(*out, &colour)) {
        *out = colourOperand(colour * intensity);
        return true;
    }
    if (!requireClass(e, classes, "ND_multiply_color3FA")) {
        return false;
    }
    Operand weight;
    weight.valid = true;
    weight.value = parameter(VtValue(intensity), "float");
    *out = addColourNode(e, "ND_multiply_color3FA", "multiply", { { "in1", *out }, { "in2", weight } });
    return true;
}

const MtlxNode*
upstreamEdf(const MtlxExpansion& e, const char* input, bool* connected)
{
    const auto connection = e.source().connections.find(input);
    *connected = connection != e.source().connections.end();
    if (!*connected) {
        return nullptr;
    }
    const MtlxNode* node = e.nativeNode(connection->second.node);
    return (node && node->nodeDef == kEdfColour) ? node : nullptr;
}

constexpr const char* kNotAnEmission = "the closure is not an emission MoonRay can carry as a colour";

// An EDF input as the colour it emits; black when the input is not connected.
bool
edfOperand(MtlxExpansion& e, const std::set<std::string>& classes, const char* input, Operand* out)
{
    bool connected = false;
    const MtlxNode* edf = upstreamEdf(e, input, &connected);
    if (connected && !edf) {
        return e.fail(kNotAnEmission);
    }
    if (!edf) {
        *out = colourOperand(GfVec3f(0.f));
        return true;
    }
    if (!emittedColour(e, classes, *edf, out)) {
        return false;
    }
    if (!out->valid) {
        *out = colourOperand(GfVec3f(0.f));
    }
    return true;
}

void
setEdf(MtlxExpansion& e, const Operand& colour, float intensity)
{
    MtlxNode carrier = nativeNode(kEdfColour, "EDF");
    put(&carrier, "color", colour);
    if (intensity != 1.f) {
        carrier.parameters["intensity"] = parameter(VtValue(intensity), "float");
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(carrier)), "out" });
}

bool
expandUniformEdf(MtlxExpansion& e)
{
    setEdf(e, operandOf(e.source(), "color"), 1.f);
    return true;
}

bool
expandMixEdf(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Operand bg;
    Operand fg;
    if (!requireClass(e, classes, "ND_mix_color3") || !edfOperand(e, classes, "bg", &bg) || !edfOperand(e, classes, "fg", &fg)) {
        return false;
    }
    Operand mix = operandOf(e.source(), "mix");
    if (!mix.valid) {
        mix.valid = true;
        mix.value = parameter(VtValue(0.f), "float");
    }
    setEdf(e, addColourNode(e, "ND_mix_color3", "mix", { { "fg", fg }, { "bg", bg }, { "mix", mix } }), 1.f);
    return true;
}

bool
expandAddEdf(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Operand first;
    Operand second;
    if (!requireClass(e, classes, "ND_add_color3") || !edfOperand(e, classes, "in1", &first) || !edfOperand(e, classes, "in2", &second)) {
        return false;
    }
    setEdf(e, addColourNode(e, "ND_add_color3", "add", { { "in1", first }, { "in2", second } }), 1.f);
    return true;
}

// A constant weight stays on the carrier's intensity, where a volume reads it; a connected one
// multiplies the colour.
bool
expandMultiplyEdfFloat(MtlxExpansion& e, const std::set<std::string>& classes)
{
    bool connected = false;
    const MtlxNode* base = upstreamEdf(e, "in1", &connected);
    if (!base) {
        return e.fail(kNotAnEmission);
    }
    const Operand weight = operandOf(e.source(), "in2");
    if (weight.valid && !weight.connected && weight.value.value.IsHolding<float>()) {
        float current = 1.f;
        floatValue(*base, "intensity", &current);
        setEdf(e, operandOf(*base, "color"), current * weight.value.value.UncheckedGet<float>());
        return true;
    }
    Operand colour;
    if (!emittedColour(e, classes, *base, &colour)) {
        return false;
    }
    if (!weight.valid) {
        setEdf(e, colour, 1.f);
        return true;
    }
    if (!requireClass(e, classes, "ND_multiply_color3FA")) {
        return false;
    }
    setEdf(e, addColourNode(e, "ND_multiply_color3FA", "multiply", { { "in1", colour }, { "in2", weight } }), 1.f);
    return true;
}

bool
expandMultiplyEdfColour(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Operand colour;
    if (!requireClass(e, classes, "ND_multiply_color3") || !edfOperand(e, classes, "in1", &colour)) {
        return false;
    }
    const Operand weight = operandOf(e.source(), "in2");
    setEdf(e, weight.valid ? addColourNode(e, "ND_multiply_color3", "multiply", { { "in1", colour }, { "in2", weight } }) : colour, 1.f);
    return true;
}

bool
expandVolume(MtlxExpansion& e, const std::set<std::string>& classes)
{
    bool vdfConnected = false;
    const MtlxNode* vdf = upstreamVolume(e, "vdf", &vdfConnected);
    if (vdfConnected && !vdf) {
        return e.fail("the closure is not one MoonRay's BaseVolume can express");
    }
    MtlxNode volume = vdf ? *vdf : volumeNode();
    if (!vdf) {
        volume.parameters["attenuation_intensity"] = parameter(VtValue(0.f), "float");
    }
    if (!mtlxMoonRayCarryEmission(e, classes, "edf", &volume, "emission_color", "emission_intensity")) {
        return false;
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(volume)), "out" });
    return true;
}

bool
expandDisplacementVector3(MtlxExpansion& e)
{
    const MtlxNode& source = e.source();
    if (source.connections.count("scale")) {
        return e.fail("a connected scale cannot reach VectorDisplacement, whose factor takes no connection");
    }
    MtlxNode displacement = nativeNode(kVectorDisplacement, "displacementshader");
    carry(source, "displacement", "vector", &displacement);
    carry(source, "scale", "factor", &displacement);
    // MaterialX orders the vector (dPdu, dPdv, N); tbn reads red, green and blue as tangent,
    // binormal and normal, where the default tnb has green as the normal.
    displacement.parameters["tangent_space_style"] = parameter(VtValue(1), "integer");
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(displacement)), "out" });
    return true;
}

MtlxNodeMapping
direct(MtlxExpandFn expand)
{
    MtlxNodeMapping mapping;
    mapping.direct = true;
    mapping.expand = std::move(expand);
    return mapping;
}

MtlxNodeMapping
normalDisplacement()
{
    MtlxNodeMapping mapping;
    mapping.target = kNormalDisplacement;
    mapping.inputs["displacement"].name = "height";
    mapping.inputs["scale"].name = "height_multiplier";
    return mapping;
}
} // anon namespace

bool
mtlxMoonRayCarryEmission(MtlxExpansion& e, const std::set<std::string>& shaderClasses, const char* input, MtlxNode* to, const char* colourAttribute, const char* intensityAttribute)
{
    const std::set<std::string>& classes = shaderClasses;
    bool connected = false;
    const MtlxNode* edf = upstreamEdf(e, input, &connected);
    if (!connected) {
        return true;
    }
    if (!edf) {
        return e.fail(kNotAnEmission);
    }
    if (intensityAttribute) {
        put(to, colourAttribute, operandOf(*edf, "color"));
        const auto intensity = edf->parameters.find("intensity");
        if (intensity != edf->parameters.end()) {
            to->parameters[intensityAttribute] = intensity->second;
        }
        return true;
    }
    Operand colour;
    if (!emittedColour(e, classes, *edf, &colour)) {
        return false;
    }
    put(to, colourAttribute, colour);
    return true;
}

void
mapMtlxMoonRayTerminals(MtlxBackend& backend, const std::set<std::string>& shaderClasses)
{
    const Classes classes = std::make_shared<const std::set<std::string>>(shaderClasses);
    backend.map("ND_displacement_float", normalDisplacement());
    backend.map("ND_displacement_vector3", direct(expandDisplacementVector3));
    backend.map("ND_absorption_vdf", direct(expandAbsorptionVdf));
    backend.map("ND_anisotropic_vdf", direct(expandAnisotropicVdf));
    backend.map("ND_uniform_edf", direct(expandUniformEdf));
    backend.map("ND_multiply_vdfF", direct([](MtlxExpansion& e) { return expandWeight(e, "attenuation_intensity"); }));
    backend.map("ND_mix_edf", direct([classes](MtlxExpansion& e) { return expandMixEdf(e, *classes); }));
    backend.map("ND_add_edf", direct([classes](MtlxExpansion& e) { return expandAddEdf(e, *classes); }));
    backend.map("ND_multiply_edfF", direct([classes](MtlxExpansion& e) { return expandMultiplyEdfFloat(e, *classes); }));
    backend.map("ND_multiply_edfC", direct([classes](MtlxExpansion& e) { return expandMultiplyEdfColour(e, *classes); }));
    backend.map("ND_volume", direct([classes](MtlxExpansion& e) { return expandVolume(e, *classes); }));
    backend.setTerminal(MtlxTerminal::Displacement, "displacement");
    backend.setTerminal(MtlxTerminal::Volume, "volume");
}

NATRON_NAMESPACE_EXIT
