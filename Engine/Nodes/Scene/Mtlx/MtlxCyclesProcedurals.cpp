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

#include "MtlxCyclesProcedurals.h"

#include <algorithm>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESPROCEDURALS_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/vt/value.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/assetPath.h>
#ifdef NATRON_MTLXCYCLESPROCEDURALS_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESPROCEDURALS_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesOps.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

using namespace MtlxCyclesOps;

namespace {

const char kLiveTexturePrefix[] = "natron://";

bool
kindOfType(const std::string& type,
           Kind* kind)
{
    if (type == "float") {
        *kind = Kind::Float;
    } else if (type == "vector2") {
        *kind = Kind::Vector2;
    } else if (type == "vector3") {
        *kind = Kind::Vector3;
    } else if (type == "color3") {
        *kind = Kind::Colour3;
    } else if (type == "vector4") {
        *kind = Kind::Vector4;
    } else if (type == "color4") {
        *kind = Kind::Colour4;
    } else {
        return false;
    }
    return true;
}

const char*
outputTypeName(Kind kind)
{
    switch (kind) {
    case Kind::Float:
        return "float";
    case Kind::Vector2:
        return "vector2";
    case Kind::Vector3:
    case Kind::Colour3:
        return "vector3";
    case Kind::Vector4:
    case Kind::Colour4:
        return "vector4";
    }
    return "float";
}

// A constant integer-valued input. False when the input is wired, which the native node's integer
// and enum sockets cannot take.
bool
integerInput(const MtlxExpansion& e,
             const char* name,
             int* value)
{
    if (e.source().connections.count(name) != 0) {
        return false;
    }
    const auto it = e.source().parameters.find(name);
    if (it == e.source().parameters.end()) {
        return false;
    }
    const VtValue& v = it->second.value;
    if (v.IsHolding<int>()) {
        *value = v.UncheckedGet<int>();
    } else if (v.IsHolding<bool>()) {
        *value = v.UncheckedGet<bool>() ? 1 : 0;
    } else if (v.IsHolding<float>()) {
        *value = static_cast<int>(v.UncheckedGet<float>());
    } else {
        return false;
    }
    return true;
}

bool
setInteger(MtlxExpansion& e,
           MtlxNode& node,
           const char* input,
           const char* socket)
{
    int value = 0;
    if (!integerInput(e, input, &value)) {
        return e.fail(std::string("input '") + input + "' must be a constant");
    }
    node.parameters[socket] = MtlxParameter { VtValue(value), "integer", std::string() };
    return true;
}

bool
setBoolean(MtlxExpansion& e,
           MtlxNode& node,
           const char* input,
           const char* socket)
{
    int value = 0;
    if (!integerInput(e, input, &value)) {
        return e.fail(std::string("input '") + input + "' must be a constant");
    }
    node.parameters[socket] = MtlxParameter { VtValue(value != 0), "boolean", std::string() };
    return true;
}

// Octaves is an integer socket the native node can take a link on; a link carries a float, which
// Cycles converts.
bool
setOctaves(MtlxExpansion& e,
           Math& m,
           MtlxNode& node)
{
    if (e.source().connections.count("octaves") == 0) {
        return setInteger(e, node, "octaves", "octaves");
    }
    const Value v = m.in("octaves", Kind::Float);
    if (!v.valid) {
        return m.finish(Value());
    }
    mtlxCyclesSet(node, "octaves", v);
    return true;
}

// Worley noise is solid for style 1 only; any other value is distance.
bool
setWorleyStyle(MtlxExpansion& e,
               MtlxNode& node)
{
    int value = 0;
    if (!integerInput(e, "style", &value)) {
        return e.fail("input 'style' must be a constant");
    }
    mtlxCyclesSetEnum(node, "style", value == 1 ? "solid" : "distance");
    return true;
}

// The unified noise type selects a switch input: below 1 is the first, and past the four noises the
// unconnected inputs give 0, which the native node's "none" reproduces.
bool
setUnifiedNoiseType(MtlxExpansion& e,
                    MtlxNode& node)
{
    static const char* const names[] = { "perlin", "cell", "worley", "fractal", "none" };
    int value = 0;
    if (!integerInput(e, "type", &value)) {
        return e.fail("input 'type' must be a constant");
    }
    mtlxCyclesSetEnum(node, "noise_type", names[std::max(0, std::min(value, 4))]);
    return true;
}

// The coordinate input: texcoord for the 2D nodes and position for the 3D ones. The translator wires
// an unconnected one to the texcoord or object-space position node, so it is always read as a link
// or a constant.
bool
setCoordinate(Math& m,
              MtlxNode& node,
              bool threeD)
{
    const char* input = threeD ? "position" : "texcoord";
    const Value v = m.in(input, threeD ? Kind::Vector3 : Kind::Vector2);
    if (!v.valid) {
        return false;
    }
    mtlxCyclesSet(node, input, v);
    return true;
}

// The native outputs of a noise node as a value of kind: its float, three-wide or four-wide result.
Value
noiseValue(Math& m,
           const std::string& name,
           Kind kind,
           const char* floatOutput,
           const char* vectorOutput,
           const char* wOutput)
{
    switch (kind) {
    case Kind::Float:
        return mtlxCyclesConnected(Kind::Float, MtlxConnection { name, floatOutput });
    case Kind::Vector2:
        return m.maskZ(mtlxCyclesConnected(Kind::Vector2, MtlxConnection { name, vectorOutput }));
    case Kind::Vector3:
    case Kind::Colour3:
        return mtlxCyclesConnected(kind, MtlxConnection { name, vectorOutput });
    case Kind::Vector4:
    case Kind::Colour4:
        return Math::joinWide(kind, mtlxCyclesConnected(mainKind(kind), MtlxConnection { name, vectorOutput }), mtlxCyclesConnected(Kind::Float, MtlxConnection { name, wOutput }));
    }
    return Value();
}

// noise2d, noise3d, fractal2d and fractal3d. A float amplitude (a float-amplitude nodedef, or the
// float variant) scales every component alike.
bool
expandNoise(MtlxExpansion& e,
            const char* nodeType,
            bool threeD,
            bool fractal)
{
    Math m(e);
    Kind kind;
    if (!kindOfType(e.source().type, &kind)) {
        return e.fail("unsupported noise type");
    }
    MtlxNode node = mtlxCyclesNode(nodeType);
    mtlxCyclesSetEnum(node, "output_type", outputTypeName(kind));
    if (!setCoordinate(m, node, threeD)) {
        return m.finish(Value());
    }

    const std::string& nodeDef = e.source().nodeDef;
    const bool scalarAmplitude = kind == Kind::Float || (nodeDef.size() > 2 && nodeDef.compare(nodeDef.size() - 2, 2, "FA") == 0);
    if (scalarAmplitude) {
        const Value a = m.in("amplitude", Kind::Float);
        if (!a.valid) {
            return m.finish(Value());
        }
        if (a.connected) {
            Value spread = mtlxCyclesFloatToVector(e, "amplitude", a);
            mtlxCyclesSet(node, "amplitude", spread);
        } else {
            mtlxCyclesSet(node, "amplitude", mtlxCyclesConstant(Kind::Vector3, a.constant[0], a.constant[0], a.constant[0]));
        }
        mtlxCyclesSet(node, "amplitude_w", a);
    } else {
        const Value a = m.in("amplitude", kind);
        if (!a.valid) {
            return m.finish(Value());
        }
        Value main = Math::mainOf(a);
        main.kind = main.kind == Kind::Vector2 ? Kind::Vector2 : Kind::Vector3;
        mtlxCyclesSet(node, "amplitude", main);
        if (isWide(kind)) {
            mtlxCyclesSet(node, "amplitude_w", Math::alphaOf(a));
        }
    }

    if (!fractal) {
        const Value pivot = m.in("pivot", Kind::Float);
        if (!pivot.valid) {
            return m.finish(Value());
        }
        mtlxCyclesSet(node, "pivot", pivot);
    } else {
        if (!setOctaves(e, m, node)) {
            return false;
        }
        const Value lacunarity = m.in("lacunarity", Kind::Float);
        const Value diminish = m.in("diminish", Kind::Float);
        if (!lacunarity.valid || !diminish.valid) {
            return m.finish(Value());
        }
        mtlxCyclesSet(node, "lacunarity", lacunarity);
        mtlxCyclesSet(node, "diminish", diminish);
    }
    const std::string name = e.addNode("", std::move(node));
    return m.finish(noiseValue(m, name, kind, "value", "vector", "w"));
}

bool
expandCellNoise(MtlxExpansion& e,
                const char* nodeType,
                bool threeD)
{
    Math m(e);
    MtlxNode node = mtlxCyclesNode(nodeType);
    if (!setCoordinate(m, node, threeD)) {
        return m.finish(Value());
    }
    const std::string name = e.addNode("", std::move(node));
    return m.finish(mtlxCyclesConnected(Kind::Float, MtlxConnection { name, "value" }));
}

bool
expandWorley(MtlxExpansion& e,
             const char* nodeType,
             bool threeD)
{
    Math m(e);
    Kind kind;
    if (!kindOfType(e.source().type, &kind) || isWide(kind) || isColour(kind)) {
        return e.fail("unsupported worley noise type");
    }
    MtlxNode node = mtlxCyclesNode(nodeType);
    mtlxCyclesSetEnum(node, "output_type", outputTypeName(kind));
    if (!setCoordinate(m, node, threeD)) {
        return m.finish(Value());
    }
    const Value jitter = m.in("jitter", Kind::Float);
    if (!jitter.valid) {
        return m.finish(Value());
    }
    mtlxCyclesSet(node, "jitter", jitter);
    if (!setWorleyStyle(e, node)) {
        return false;
    }
    const std::string name = e.addNode("", std::move(node));
    return m.finish(noiseValue(m, name, kind, "value", "vector", "vector"));
}

bool
expandUnified(MtlxExpansion& e,
              const char* nodeType,
              bool threeD)
{
    Math m(e);
    MtlxNode node = mtlxCyclesNode(nodeType);
    if (!setCoordinate(m, node, threeD)) {
        return m.finish(Value());
    }
    const Kind vectorKind = threeD ? Kind::Vector3 : Kind::Vector2;
    for (const char* input : { "freq", "offset" }) {
        const Value v = m.in(input, vectorKind);
        if (!v.valid) {
            return m.finish(Value());
        }
        mtlxCyclesSet(node, input, v);
    }
    for (const char* input : { "jitter", "outmin", "outmax", "lacunarity", "diminish" }) {
        const Value v = m.in(input, Kind::Float);
        if (!v.valid) {
            return m.finish(Value());
        }
        mtlxCyclesSet(node, input, v);
    }
    if (!setBoolean(e, node, "clampoutput", "clampoutput") || !setOctaves(e, m, node) || !setUnifiedNoiseType(e, node) || !setWorleyStyle(e, node)) {
        return false;
    }
    const std::string name = e.addNode("", std::move(node));
    return m.finish(mtlxCyclesConnected(Kind::Float, MtlxConnection { name, "value" }));
}

// The shared inputs of the two hex-tiled nodes: Failed after fail(), Done when there is no image and the caller outputs its fallback, Continue otherwise.
enum class HexResult {
    Failed,
    Done,
    Continue
};

HexResult
setHexTiling(MtlxExpansion& e,
             Math& m,
             MtlxNode& node,
             bool needsImage)
{
    const auto file = e.source().parameters.find("file");
    SdfAssetPath asset;
    if (file != e.source().parameters.end() && file->second.value.IsHolding<SdfAssetPath>()) {
        asset = file->second.value.UncheckedGet<SdfAssetPath>();
    }
    const bool live = asset.GetAssetPath().compare(0, sizeof(kLiveTexturePrefix) - 1, kLiveTexturePrefix) == 0;
    std::string resolved = asset.GetResolvedPath();
    if (!live && resolved.empty() && !asset.GetAssetPath().empty()) {
        resolved = ArGetResolver().Resolve(asset.GetAssetPath()).GetPathString();
    }
    if (needsImage && (asset.GetAssetPath().empty() || (!live && resolved.empty()))) {
        return HexResult::Done;
    }
    MtlxParameter filename { VtValue(SdfAssetPath(asset.GetAssetPath(), resolved)), "filename", std::string() };
    if (file != e.source().parameters.end()) {
        filename.colorSpace = file->second.colorSpace;
    }
    // hdCycles reads the space from the node's colorspace socket, never from the parameter's metadata.
    // A normal map's file is data whatever its tag, which the node's own default already says.
    if (needsImage && !filename.colorSpace.empty()) {
        mtlxCyclesSetEnum(node, "colorspace", filename.colorSpace);
    }
    node.parameters["filename"] = std::move(filename);

    const Value uv = m.in("texcoord", Kind::Vector2);
    if (!uv.valid) {
        e.fail("input 'texcoord' has no value of the expected type");
        return HexResult::Failed;
    }
    mtlxCyclesSet(node, "texcoord", uv);
    if (uv.connected && e.source().defaulted.count("texcoord") == 0) {
        e.approximate("texcoord");
    }
    for (const char* input : { "tiling", "rotationrange", "scalerange", "offsetrange" }) {
        const auto it = e.source().parameters.find(input);
        if (it == e.source().parameters.end() || e.source().connections.count(input) != 0) {
            e.fail(std::string("input '") + input + "' must be a constant");
            return HexResult::Failed;
        }
        node.parameters[input] = it->second;
    }
    for (const char* input : { "rotation", "scale", "offset", "falloff" }) {
        const Value v = m.in(input, Kind::Float);
        if (!v.valid) {
            e.fail(std::string("input '") + input + "' has no value of the expected type");
            return HexResult::Failed;
        }
        mtlxCyclesSet(node, input, v);
    }
    return HexResult::Continue;
}

bool
expandHexTiledImage(MtlxExpansion& e)
{
    Math m(e);
    Kind kind;
    if (!kindOfType(e.source().type, &kind) || !(kind == Kind::Colour3 || kind == Kind::Colour4)) {
        return e.fail("unsupported hex tiled image type");
    }
    // The default input is a constant of the native node, so an unconnected one is required.
    const Value fallback = m.in("default", kind);
    if (!fallback.valid || fallback.connected || fallback.alphaConnected) {
        return e.fail("input 'default' must be a constant");
    }
    MtlxNode node = mtlxCyclesNode("mx_hextiledimage");
    const HexResult result = setHexTiling(e, m, node, true);
    if (result == HexResult::Failed) {
        return false;
    }
    if (result == HexResult::Done) {
        return m.finish(fallback);
    }
    const Value contrast = m.in("falloffcontrast", Kind::Float);
    if (!contrast.valid) {
        return m.finish(Value());
    }
    mtlxCyclesSet(node, "falloffcontrast", contrast);
    if (e.source().connections.count("lumacoeffs") != 0) {
        return e.fail("input 'lumacoeffs' must be a constant");
    }
    const auto luma = e.source().parameters.find("lumacoeffs");
    if (luma != e.source().parameters.end()) {
        node.parameters["lumacoeffs"] = luma->second;
    }
    mtlxCyclesSet(node, "default_value", Math::mainOf(fallback));
    mtlxCyclesSetFloat(node, "default_alpha", fallback.constant[3]);
    mtlxCyclesSetEnum(node, "alpha_type", isWide(kind) ? "unassociated" : "channel_packed");
    const std::string name = e.addNode("", std::move(node));
    const Value colour = mtlxCyclesConnected(Kind::Colour3, MtlxConnection { name, "color" });
    if (kind == Kind::Colour3) {
        return m.finish(colour);
    }
    return m.finish(Math::joinWide(kind, colour, mtlxCyclesConnected(Kind::Float, MtlxConnection { name, "alpha" })));
}

bool
expandHexTiledNormalMap(MtlxExpansion& e)
{
    Math m(e);
    const Value fallback = m.in("default", Kind::Vector3);
    if (!fallback.valid || fallback.connected) {
        return e.fail("input 'default' must be a constant");
    }
    MtlxNode node = mtlxCyclesNode("mx_hextilednormalmap");
    if (setHexTiling(e, m, node, false) != HexResult::Continue) {
        return false;
    }
    mtlxCyclesSet(node, "default_value", fallback);
    const Value strength = m.in("strength", Kind::Float);
    if (!strength.valid) {
        return m.finish(Value());
    }
    mtlxCyclesSet(node, "strength", strength);
    if (!setBoolean(e, node, "flip_g", "flip_g")) {
        return false;
    }
    for (const char* input : { "normal", "tangent", "bitangent" }) {
        const Value v = m.in(input, Kind::Vector3);
        if (!v.valid) {
            return m.finish(Value());
        }
        mtlxCyclesSet(node, input, v);
    }
    const std::string name = e.addNode("", std::move(node));
    return m.finish(mtlxCyclesConnected(Kind::Vector3, MtlxConnection { name, "normal" }));
}

void
mapNode(MtlxBackend& backend,
        const std::string& nodeDef,
        MtlxExpandFn expand)
{
    MtlxNodeMapping mapping;
    mapping.expand = std::move(expand);
    backend.map(nodeDef, std::move(mapping));
}
} // anon namespace

void
mapMtlxCyclesProcedurals(MtlxBackend& backend)
{
    const char* const kinds[] = { "float", "color3", "color4", "vector2", "vector3", "vector4" };
    const char* const amplitudeKinds[] = { "color3", "color4", "vector2", "vector3", "vector4" };
    for (const bool threeD : { false, true }) {
        const std::string dimension = threeD ? "3d" : "2d";
        for (const bool fractal : { false, true }) {
            const std::string family = std::string(fractal ? "fractal" : "noise") + dimension;
            const std::string nodeType = "mx_" + family;
            for (const char* type : kinds) {
                mapNode(backend, "ND_" + family + "_" + type, [nodeType, threeD, fractal](MtlxExpansion& e) { return expandNoise(e, nodeType.c_str(), threeD, fractal); });
            }
            for (const char* type : amplitudeKinds) {
                mapNode(backend, "ND_" + family + "_" + type + "FA", [nodeType, threeD, fractal](MtlxExpansion& e) { return expandNoise(e, nodeType.c_str(), threeD, fractal); });
            }
        }
        const std::string cell = "mx_cellnoise" + dimension;
        mapNode(backend, "ND_cellnoise" + dimension + "_float", [cell, threeD](MtlxExpansion& e) { return expandCellNoise(e, cell.c_str(), threeD); });
        const std::string worley = "mx_worleynoise" + dimension;
        for (const char* type : { "float", "vector2", "vector3" }) {
            mapNode(backend, "ND_worleynoise" + dimension + "_" + type, [worley, threeD](MtlxExpansion& e) { return expandWorley(e, worley.c_str(), threeD); });
        }
        const std::string unified = "mx_unifiednoise" + dimension;
        mapNode(backend, "ND_unifiednoise" + dimension + "_float", [unified, threeD](MtlxExpansion& e) { return expandUnified(e, unified.c_str(), threeD); });
    }
    mapNode(backend, "ND_hextiledimage_color3", expandHexTiledImage);
    mapNode(backend, "ND_hextiledimage_color4", expandHexTiledImage);
    mapNode(backend, "ND_hextilednormalmap_vector3", expandHexTiledNormalMap);
}

NATRON_NAMESPACE_EXIT
