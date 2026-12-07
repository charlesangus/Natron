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

#include <string>
#include <utility>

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

bool
expandUniformEdf(MtlxExpansion& e)
{
    MtlxNode volume = volumeNode();
    carry(e.source(), "color", "emission_color", &volume);
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(volume)), "out" });
    return true;
}

// Scales a VDF's attenuation or an EDF's emission by a constant weight.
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

bool
expandVolume(MtlxExpansion& e)
{
    bool vdfConnected = false;
    bool edfConnected = false;
    const MtlxNode* vdf = upstreamVolume(e, "vdf", &vdfConnected);
    const MtlxNode* edf = upstreamVolume(e, "edf", &edfConnected);
    if ((vdfConnected && !vdf) || (edfConnected && !edf)) {
        return e.fail("the closure is not one MoonRay's BaseVolume can express");
    }
    MtlxNode volume = vdf ? *vdf : volumeNode();
    if (!vdf) {
        volume.parameters["attenuation_intensity"] = parameter(VtValue(0.f), "float");
    }
    if (edf) {
        carry(*edf, "emission_color", "emission_color", &volume);
        carry(*edf, "emission_intensity", "emission_intensity", &volume);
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

void
mapMtlxMoonRayTerminals(MtlxBackend& backend)
{
    backend.map("ND_displacement_float", normalDisplacement());
    backend.map("ND_displacement_vector3", direct(expandDisplacementVector3));
    backend.map("ND_absorption_vdf", direct(expandAbsorptionVdf));
    backend.map("ND_anisotropic_vdf", direct(expandAnisotropicVdf));
    backend.map("ND_uniform_edf", direct(expandUniformEdf));
    backend.map("ND_multiply_vdfF", direct([](MtlxExpansion& e) { return expandWeight(e, "attenuation_intensity"); }));
    backend.map("ND_multiply_edfF", direct([](MtlxExpansion& e) { return expandWeight(e, "emission_intensity"); }));
    backend.map("ND_volume", direct(expandVolume));
    backend.setTerminal(MtlxTerminal::Displacement, "displacement");
    backend.setTerminal(MtlxTerminal::Volume, "volume");
}

NATRON_NAMESPACE_EXIT
