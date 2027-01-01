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

#include "MtlxCyclesGeometry.h"

#include <initializer_list>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESGEOMETRY_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/assetPath.h>
#ifdef NATRON_MTLXCYCLESGEOMETRY_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESGEOMETRY_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesOps.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

using namespace MtlxCyclesOps;

namespace {

const char kLiveTexturePrefix[] = "natron://";
const char kHeightCarrier[] = "cycles_natron_height_to_normal";
// MaterialX's heighttonormal divides its slope by a fixed Sobel scale factor of 16.
const float kSobelScale = 1.f / 16.f;
// Below this product of the two UV gradients, a UV unit longer than 1e5 world units, the UVs are
// taken to be missing or constant.
const float kUvGradientFloor = 1e-10f;

MtlxParameter
stringParameter(const std::string& value)
{
    return MtlxParameter { VtValue(value), "string", std::string() };
}

std::string
stringInput(const MtlxExpansion& e,
            const char* name,
            const char* fallback)
{
    const auto it = e.source().parameters.find(name);
    if (it == e.source().parameters.end()) {
        return fallback;
    }
    const std::string text = stringOf(it->second.value);
    return text.empty() ? std::string(fallback) : text;
}

bool
kindOfType(const std::string& type,
           Kind* kind)
{
    if (type == "float" || type == "integer" || type == "boolean") {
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

enum class Spatial {
    Position,
    Normal,
    Tangent,
    Bitangent
};

// The geometry node gives world space; object space is a vector transform away. A bitangent is the
// cross product of the normal and tangent, as Cycles has no output for it.
bool
expandSpatial(MtlxExpansion& e,
              Spatial which)
{
    Math m(e);
    std::string space = stringInput(e, "space", "object");
    if (space == "model") {
        space = "object";
    }
    if (space != "object" && space != "world") {
        return e.fail("unknown space '" + space + "'");
    }
    if (which == Spatial::Tangent || which == Spatial::Bitangent) {
        const auto index = e.source().parameters.find("index");
        if (index != e.source().parameters.end() && index->second.value.IsHolding<int>() && index->second.value.UncheckedGet<int>() != 0) {
            return e.fail("only the first texture coordinate set has tangents");
        }
    }
    const auto geometry = [&](const char* suffix, const char* output) {
        return mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, suffix, mtlxCyclesNode("geometry"), output));
    };
    Value v;
    switch (which) {
    case Spatial::Position:
        v = geometry("geometry", "position");
        break;
    case Spatial::Normal:
        v = geometry("geometry", "normal");
        break;
    case Spatial::Tangent:
        v = geometry("geometry", "tangent");
        break;
    case Spatial::Bitangent: {
        const Value cross = m.vmath("cross_product", "cross", Kind::Vector3, geometry("normal", "normal"), geometry("tangent", "tangent"));
        v = m.vmath("normalize", "unit", Kind::Vector3, cross);
        break;
    }
    }
    if (space == "object") {
        MtlxNode transform = mtlxCyclesNode("vector_transform");
        mtlxCyclesSetEnum(transform, "transform_type", which == Spatial::Position ? "point" : (which == Spatial::Normal ? "normal" : "vector"));
        mtlxCyclesSetEnum(transform, "convert_from", "world");
        mtlxCyclesSetEnum(transform, "convert_to", "object");
        mtlxCyclesSet(transform, "vector", v);
        v = mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "object", std::move(transform), "vector"));
    }
    return m.finish(v);
}

bool
expandPosition(MtlxExpansion& e)
{
    return expandSpatial(e, Spatial::Position);
}

bool
expandNormal(MtlxExpansion& e)
{
    return expandSpatial(e, Spatial::Normal);
}

bool
expandTangent(MtlxExpansion& e)
{
    return expandSpatial(e, Spatial::Tangent);
}

bool
expandBitangent(MtlxExpansion& e)
{
    return expandSpatial(e, Spatial::Bitangent);
}

// MaterialX's view direction runs from the camera to the surface and Cycles' incoming vector the
// other way, so it is negated.
bool
expandViewDirection(MtlxExpansion& e)
{
    Math m(e);
    std::string space = stringInput(e, "space", "world");
    if (space == "model") {
        space = "object";
    }
    if (space != "object" && space != "world") {
        return e.fail("unknown space '" + space + "'");
    }
    Value v = mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "incoming", mtlxCyclesNode("geometry"), "incoming"));
    v = m.scale(Kind::Vector3, v, constant(-1.f));
    if (space == "object") {
        MtlxNode transform = mtlxCyclesNode("vector_transform");
        mtlxCyclesSetEnum(transform, "transform_type", "vector");
        mtlxCyclesSetEnum(transform, "convert_from", "world");
        mtlxCyclesSetEnum(transform, "convert_to", "object");
        mtlxCyclesSet(transform, "vector", v);
        v = mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "object", std::move(transform), "vector"));
    }
    return m.finish(v);
}

// A ramp mixes its two values by the texture coordinate along one axis; a split picks one of them
// by which side of center the coordinate is on.
bool
expandGradient(MtlxExpansion& e,
               bool horizontal,
               bool split,
               Kind kind)
{
    Math m(e);
    const Value first = m.in(horizontal ? "valuel" : "valuet", kind);
    const Value second = m.in(horizontal ? "valuer" : "valueb", kind);
    const Value uv = m.in("texcoord", Kind::Vector2);
    if (!first.valid || !second.valid || !uv.valid) {
        return m.finish(Value());
    }
    const Value axis = mtlxCyclesComponent(e, "uv", uv, horizontal ? 0 : 1);
    Value factor;
    if (split) {
        const Value center = m.in("center", Kind::Float);
        if (!center.valid) {
            return m.finish(Value());
        }
        factor = m.fmath("greater_than", "side", axis, center);
    } else {
        factor = m.fclamp(axis, constant(0.f), constant(1.f));
    }
    // The first value is the one at the low end of a horizontal gradient and at the high end of a vertical one.
    const Value& low = horizontal ? first : second;
    const Value& high = horizontal ? second : first;
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) { return m.select(k, pick(low), pick(high), factor); }));
}

// An empty attribute is Cycles' standard UV map, which hdCycles fills from the first
// texture-coordinate primvar; a later set has no name the translation knows.
bool
expandTexcoord(MtlxExpansion& e)
{
    const auto index = e.source().parameters.find("index");
    if (index != e.source().parameters.end() && index->second.value.IsHolding<int>() && index->second.value.UncheckedGet<int>() != 0) {
        return e.fail("only the first texture coordinate set is supported");
    }
    e.setOutput("out", mtlxCyclesEmit(e, "", mtlxCyclesNode("uvmap"), "uv"));
    return true;
}

// A named attribute node read as the node's output type. The fourth component of a 4-wide value is
// the node's alpha output.
bool
emitAttribute(MtlxExpansion& e,
              const std::string& name,
              Kind kind)
{
    Math m(e);
    MtlxNode node = mtlxCyclesNode("attribute");
    node.parameters["attribute"] = stringParameter(name);
    const char* output = kind == Kind::Float ? "fac" : (kind == Kind::Colour3 || kind == Kind::Colour4 ? "color" : "vector");
    const MtlxConnection main = mtlxCyclesEmit(e, "", std::move(node), output);
    Value v = mtlxCyclesConnected(mainKind(kind), main);
    if (kind == Kind::Vector2) {
        v = m.maskZ(v);
    }
    if (isWide(kind)) {
        v = Math::joinWide(kind, v, mtlxCyclesConnected(Kind::Float, MtlxConnection { main.node, "alpha" }));
    }
    return m.finish(v);
}

bool
expandGeomPropValue(MtlxExpansion& e)
{
    const std::string name = stringInput(e, "geomprop", "");
    Kind kind;
    if (name.empty() || !kindOfType(e.source().type, &kind)) {
        return e.fail("no geometric property to read");
    }
    return emitAttribute(e, name, kind);
}

// Cycles reads the display colour primvar under its USD name.
bool
expandGeomColor(MtlxExpansion& e)
{
    const auto index = e.source().parameters.find("index");
    if (index != e.source().parameters.end() && index->second.value.IsHolding<int>() && index->second.value.UncheckedGet<int>() != 0) {
        return e.fail("only the first colour set is supported");
    }
    Kind kind;
    if (!kindOfType(e.source().type, &kind)) {
        return e.fail("unsupported type");
    }
    return emitAttribute(e, "displayColor", kind);
}

const char*
extensionOf(const std::string& mode)
{
    if (mode == "periodic") {
        return "periodic";
    }
    if (mode == "mirror") {
        return "mirror";
    }
    if (mode == "constant") {
        return "black";
    }
    return "clamp";
}

// One texture coordinate brought into 0..1 by math, for an address mode the extension does not
// give that axis.
Value
wrapAxis(Math& m,
         const char* suffix,
         const std::string& mode,
         const Value& axis)
{
    if (mode == "periodic") {
        return m.fmath("fraction", suffix, axis);
    }
    if (mode == "mirror") {
        return m.fmath("pingpong", suffix, axis, constant(1.f));
    }
    return m.fclamp(axis, constant(0.f), constant(1.f));
}

// Where the texture is missing, the image's default input stands in.
bool
expandImage(MtlxExpansion& e)
{
    Math m(e);
    Kind kind;
    if (!kindOfType(e.source().type, &kind)) {
        return e.fail("unsupported image type");
    }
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
    if (asset.GetAssetPath().empty() || (!live && resolved.empty())) {
        return m.finish(m.in("default", kind));
    }

    Value uv = m.in("texcoord", Kind::Vector2);
    if (!uv.valid) {
        return m.finish(Value());
    }
    const std::string ua = stringInput(e, "uaddressmode", "periodic");
    const std::string va = stringInput(e, "vaddressmode", "periodic");
    std::string extension = extensionOf(ua);
    Value outside;
    if (ua != va || ua == "constant") {
        // The extension serves both axes, so the axis that disagrees is wrapped before the lookup.
        // A constant axis is read through the black extension and replaced by the default input
        // wherever its coordinate leaves 0..1; with no constant axis the extension clamps.
        extension = (ua == "constant" || va == "constant") ? "black" : "clamp";
        Value parts[4];
        if (!mtlxCyclesComponents(e, "uv", uv, parts)) {
            return false;
        }
        const char* const modes[2] = { ua.c_str(), va.c_str() };
        const char* const suffixes[2] = { "wrap_u", "wrap_v" };
        bool wrapped = false;
        for (int i = 0; i < 2; ++i) {
            const std::string mode = modes[i];
            if (mode == "constant") {
                const Value axisOutside = m.fmath("maximum", suffixes[i], m.fmath("less_than", suffixes[i], parts[i], constant(0.f)), m.fmath("greater_than", suffixes[i], parts[i], constant(1.f)));
                outside = outside.valid ? m.fmath("maximum", "outside", outside, axisOutside) : axisOutside;
                continue;
            }
            if (mode == "clamp" && extension == "clamp") {
                continue;
            }
            parts[i] = wrapAxis(m, suffixes[i], mode, parts[i]);
            wrapped = true;
        }
        if (wrapped) {
            uv = mtlxCyclesCombine(e, "uv", Kind::Vector2, parts);
        }
    }

    const std::string filter = stringInput(e, "filtertype", "linear");
    MtlxNode node = mtlxCyclesNode("image_texture");
    MtlxParameter filename { VtValue(SdfAssetPath(asset.GetAssetPath(), resolved)), "filename", std::string() };
    if (file != e.source().parameters.end()) {
        filename.colorSpace = file->second.colorSpace;
    }
    const std::string colourSpace = filename.colorSpace;
    node.parameters["filename"] = std::move(filename);
    // hdCycles reads the space from the node's colorspace socket, never from the parameter's metadata.
    // MaterialX converts only a colour-typed image, so any other reads its file as data whatever its tag.
    if (!isColour(mainKind(kind))) {
        mtlxCyclesSetEnum(node, "colorspace", "raw");
    } else if (!colourSpace.empty()) {
        mtlxCyclesSetEnum(node, "colorspace", colourSpace);
    }
    mtlxCyclesSetEnum(node, "extension", extension);
    mtlxCyclesSetEnum(node, "interpolation", filter == "closest" ? "closest" : (filter == "cubic" ? "cubic" : "linear"));
    mtlxCyclesSetEnum(node, "alpha_type", isWide(kind) ? "unassociated" : "channel_packed");
    mtlxCyclesSet(node, "vector", uv);
    const MtlxConnection colour = mtlxCyclesEmit(e, "", std::move(node), "color");

    Value v = mtlxCyclesConnected(Kind::Vector3, colour);
    switch (kind) {
    case Kind::Float:
        v = mtlxCyclesComponent(e, "red", v, 0);
        break;
    case Kind::Vector2:
        v = m.maskZ(mtlxCyclesConnected(Kind::Vector2, colour));
        break;
    case Kind::Colour3:
        v.kind = Kind::Colour3;
        break;
    case Kind::Vector3:
        break;
    case Kind::Colour4:
    case Kind::Vector4: {
        Value main = mtlxCyclesConnected(mainKind(kind), colour);
        v = Math::joinWide(kind, main, mtlxCyclesConnected(Kind::Float, MtlxConnection { colour.node, "alpha" }));
        break;
    }
    }
    if (outside.valid) {
        const Value fallback = m.in("default", kind);
        if (!fallback.valid) {
            return m.finish(Value());
        }
        const Value sampled = v;
        v = m.lanes(kind, [&](Kind k, auto pick) { return m.select(k, pick(sampled), pick(fallback), outside); });
    }
    return m.finish(v);
}

// A heighttonormal has no native form of its own, since Cycles cannot sample a height's neighbours.
// Its inputs stay on a carrier that only a normalmap reading it looks at, and which is dropped from
// the result; the normalmap then builds a Bump node from them.
bool
expandHeightToNormal(MtlxExpansion& e)
{
    MtlxNode carrier = e.source();
    carrier.nodeDef = kHeightCarrier;
    carrier.foldedOnly = true;
    e.setOutput("out", mtlxCyclesEmit(e, "", std::move(carrier), "out"));
    return true;
}

// The world length of one UV unit on the surface. A Bump node of distance 1 whose height is one UV
// component tilts normal by that component's gradient, so the gradient's length is the tilt's length
// over the bent normal's height above the surface. The two axes combine as a geometric mean, so
// stretched or skewed UVs get one length. With no gradient to measure (no UVs, or constant ones) one
// world unit stands in. Expansions of the material that measure the same uv against the same normal
// share one set of nodes, and every uvmap node of the standard set counts as the same texcoord.
Value
uvUnitLength(Math& m,
             const Value& uv,
             const Value& normal)
{
    MtlxExpansion& e = m.e;
    if (!uv.valid || !uv.connected) {
        return constant(1.f);
    }
    const MtlxNode* uvSource = e.nativeNode(uv.connection.node);
    const bool standardUv = uvSource && uvSource->nodeDef == "cycles_uvmap" && uvSource->parameters.empty();
    const std::string key = std::string("uv_unit_length\n") + (standardUv ? std::string("standard_uv") : uv.connection.node + '.' + uv.connection.output) + '\n'
        + (normal.connected ? normal.connection.node + '.' + normal.connection.output : std::string());
    if (const MtlxConnection* known = e.shared(key)) {
        return mtlxCyclesConnected(Kind::Float, *known);
    }
    Value parts[4];
    if (!mtlxCyclesComponents(e, "uv_unit", uv, parts)) {
        return Value();
    }
    const Value n = normal.connected ? normal : mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "uv_unit_normal", mtlxCyclesNode("geometry"), "normal"));
    Value product;
    for (int axis = 0; axis < 2; ++axis) {
        MtlxNode probe = mtlxCyclesNode("bump");
        mtlxCyclesSet(probe, "height", parts[axis]);
        mtlxCyclesSetFloat(probe, "distance", 1.f);
        mtlxCyclesSetFloat(probe, "strength", 1.f);
        if (normal.connected) {
            mtlxCyclesSet(probe, "normal", normal);
        }
        const Value bent = mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, axis == 0 ? "uv_unit_u" : "uv_unit_v", std::move(probe), "normal"));
        const Value rise = m.vmath("dot_product", "uv_unit_rise", Kind::Vector3, bent, n, Value(), true);
        const Value tilt = m.vmath("subtract", "uv_unit_tilt", Kind::Vector3, bent, m.scale(Kind::Vector3, n, rise));
        const Value run = m.vmath("length", "uv_unit_run", Kind::Vector3, tilt, Value(), Value(), true);
        const Value gradient = m.fmath("divide", "uv_unit_gradient", run, rise);
        product = axis == 0 ? gradient : m.fmath("multiply", "uv_unit_product", product, gradient);
    }
    const Value measured = m.fmath("greater_than", "uv_unit_measured", product, constant(kUvGradientFloor));
    const Value length = m.fmath("inversesqrt", "uv_unit_length", m.fmath("maximum", "uv_unit_floor", product, constant(kUvGradientFloor)));
    const Value unit = m.select(Kind::Float, constant(1.f), length, measured);
    e.share(key, unit.connection);
    return unit;
}

// MaterialX tilts the normal by scale * normalmap scale / 16 times the height's slope per UV unit,
// and a Bump node of strength 1 by its distance times the slope per world unit, so the distance is
// that factor times the world length of a UV unit. The Bump builds its frame from the surface, so an
// authored tangent or bitangent is not followed. A negative factor bends the other way.
bool
expandHeightNormalMap(Math& m,
                      const MtlxNode& carrier)
{
    MtlxExpansion& e = m.e;
    const Value height = mtlxCyclesFolded(e, mtlxCyclesInput(carrier, "in", Kind::Float));
    const Value scale = mtlxCyclesFolded(e, mtlxCyclesInput(carrier, "scale", Kind::Float));
    const Value uv = mtlxCyclesInput(carrier, "texcoord", Kind::Vector2);
    Value strength;
    if (e.source().nodeDef != "ND_normalmap_vector2") {
        strength = mtlxCyclesFolded(e, m.in("scale", Kind::Float));
    } else {
        const Value pair = m.in("scale", Kind::Vector2);
        if (pair.valid && (pair.connected || pair.constant[0] != pair.constant[1])) {
            return e.fail("a heighttonormal bends the normal alike along u and v, so the normalmap's two scales must be equal constants");
        }
        strength = pair.valid ? constant(pair.constant[0]) : Value();
    }
    const Value normal = m.in("normal", Kind::Vector3);
    if (!height.valid || !scale.valid || !uv.valid || !strength.valid) {
        return m.finish(Value());
    }
    const Value bumped = normal.valid && normal.connected ? normal : Value();
    const auto flat = [&]() {
        return m.finish(bumped.valid ? bumped : mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "basis", mtlxCyclesNode("geometry"), "normal")));
    };
    if (isConstant(height) || (isConstant(scale) && scale.constant[0] == 0.f) || (isConstant(strength) && strength.constant[0] == 0.f)) {
        return flat();
    }
    for (const char* input : { "tangent", "bitangent" }) {
        if (e.source().connections.count(input) && e.source().defaulted.count(input) == 0) {
            e.approximate(input);
        }
    }
    e.approximate("in");

    Value factor;
    if (isConstant(scale) && isConstant(strength)) {
        factor = constant(scale.constant[0] * strength.constant[0] * kSobelScale);
    } else {
        factor = m.fmath("multiply", "factor", m.fmath("multiply", "scales", scale, strength), constant(kSobelScale));
    }
    const Value unit = uvUnitLength(m, uv, bumped);
    if (!unit.valid) {
        return m.finish(Value());
    }
    const Value distance = isConstant(factor) && isConstant(unit) ? constant(factor.constant[0] * unit.constant[0]) : m.fmath("multiply", "distance", factor, unit);
    MtlxNode node = mtlxCyclesNode("bump");
    mtlxCyclesSet(node, "height", height);
    mtlxCyclesSet(node, "distance", distance);
    mtlxCyclesSetFloat(node, "strength", 1.f);
    if (bumped.valid) {
        mtlxCyclesSet(node, "normal", bumped);
    }
    return m.finish(mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "", std::move(node), "normal")));
}

// Cycles' normal map node takes the geometry's own normal and tangent, and its strength blends
// toward the geometric normal rather than scaling the decoded X and Y, so it serves only a map of
// unit scale whose basis inputs are unconnected. Any other map is built from its basis: the decoded
// vector's components scaled and laid along tangent, bitangent and normal. An all-zero input yields
// the base normal. A heighttonormal input becomes a Bump node instead, with no tangent-space normal
// in between, since Cycles' tangent and MaterialX's can differ.
bool
expandNormalMap(MtlxExpansion& e)
{
    Math m(e);
    const auto in = e.source().connections.find("in");
    if (in != e.source().connections.end()) {
        const MtlxNode* carrier = e.nativeNode(in->second.node);
        if (carrier && carrier->foldedOnly && carrier->nodeDef == kHeightCarrier) {
            return expandHeightNormalMap(m, *carrier);
        }
    }
    Value colour = m.in("in", Kind::Colour3);
    Value scales[2];
    if (!colour.valid) {
        return m.finish(Value());
    }
    if (e.source().nodeDef != "ND_normalmap_vector2") {
        const Value scale = m.in("scale", Kind::Float);
        if (!scale.valid) {
            return m.finish(Value());
        }
        scales[0] = scale;
        scales[1] = scale;
    } else {
        const Value pair = m.in("scale", Kind::Vector2);
        if (!pair.valid) {
            return m.finish(Value());
        }
        if (isConstant(pair)) {
            scales[0] = constant(pair.constant[0]);
            scales[1] = constant(pair.constant[1]);
        } else {
            Value parts[4];
            if (!mtlxCyclesComponents(e, "scale", pair, parts)) {
                return false;
            }
            scales[0] = parts[0];
            scales[1] = parts[1];
        }
    }
    const Value normal = m.in("normal", Kind::Vector3);
    const Value tangent = m.in("tangent", Kind::Vector3);
    const Value bitangent = m.in("bitangent", Kind::Vector3);
    const auto authored = [&](const char* name, const Value& v) { return v.valid && v.connected && e.source().defaulted.count(name) == 0; };
    const bool basis = authored("normal", normal) || authored("tangent", tangent) || authored("bitangent", bitangent);
    const bool unit = isConstant(scales[0]) && isConstant(scales[1]) && scales[0].constant[0] == 1.f && scales[1].constant[0] == 1.f;

    const auto geometry = [&](const char* output) {
        return mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "basis", mtlxCyclesNode("geometry"), output));
    };
    const Value n = normal.valid && normal.connected ? normal : geometry("normal");
    if (isConstant(colour) && colour.constant[0] == 0.f && colour.constant[1] == 0.f && colour.constant[2] == 0.f) {
        return m.finish(n);
    }
    const auto guarded = [&](const Value& result) {
        if (isConstant(colour)) {
            return result;
        }
        const Value length = m.vmath("length", "length", Kind::Vector3, colour, Value(), Value(), true);
        return m.select(Kind::Vector3, n, result, m.fmath("greater_than", "nonzero", length, constant(0.f)));
    };

    if (unit && !basis) {
        MtlxNode node = mtlxCyclesNode("normal_map");
        mtlxCyclesSetEnum(node, "space", "tangent");
        mtlxCyclesSet(node, "color", colour);
        mtlxCyclesSet(node, "strength", constant(1.f));
        return m.finish(guarded(mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "", std::move(node), "normal"))));
    }

    const Value t = tangent.valid && tangent.connected ? tangent : geometry("tangent");
    const Value b = bitangent.valid && bitangent.connected ? bitangent : m.vmath("normalize", "bitangent", Kind::Vector3, m.vmath("cross_product", "cross", Kind::Vector3, n, t));
    const Value two = mtlxCyclesConstant(Kind::Vector3, 2.f, 2.f, 2.f);
    const Value decoded = m.vmath("multiply_add", "decoded", Kind::Vector3, colour, two, mtlxCyclesConstant(Kind::Vector3, -1.f, -1.f, -1.f));
    Value parts[4];
    if (!mtlxCyclesComponents(e, "decoded", decoded, parts)) {
        return false;
    }
    const Value along = m.scale(Kind::Vector3, t, m.fmath("multiply", "tangent_scaled", parts[0], scales[0]));
    const Value across = m.scale(Kind::Vector3, b, m.fmath("multiply", "bitangent_scaled", parts[1], scales[1]));
    const Value out = m.scale(Kind::Vector3, n, parts[2]);
    const Value sum = m.vmath("add", "sum", Kind::Vector3, m.vmath("add", "tilt", Kind::Vector3, along, across), out);
    return m.finish(guarded(m.vmath("normalize", "unit", Kind::Vector3, sum)));
}

// MaterialX's bump is a heighttonormal of the first texture coordinate set read by a normalmap of
// the same scale, so it bends the normal by the same distance as that pairing and shares its UV-unit
// probe. A connected tangent or bitangent is not followed. The normal input, the shaded normal by
// default, is passed on only when something drives it.
bool
expandBump(MtlxExpansion& e)
{
    Math m(e);
    const Value height = m.in("height", Kind::Float);
    const Value scale = m.in("scale", Kind::Float);
    const Value normal = m.in("normal", Kind::Vector3);
    if (!height.valid || !scale.valid) {
        return m.finish(Value());
    }
    for (const char* input : { "tangent", "bitangent" }) {
        if (e.source().connections.count(input) && e.source().defaulted.count(input) == 0) {
            e.approximate(input);
        }
    }
    // The Bump node differences the height its own way rather than by MaterialX's Sobel filter,
    // the same slope the heighttonormal pairing notes on its normalmap's in.
    if (!isConstant(height) && !(isConstant(scale) && scale.constant[0] == 0.f)) {
        e.approximate("height");
    }
    const Value bumped = normal.valid && normal.connected ? normal : Value();
    static const char kStandardUv[] = "standard_uv_map";
    MtlxConnection uvConnection;
    if (const MtlxConnection* known = e.shared(kStandardUv)) {
        uvConnection = *known;
    } else {
        uvConnection = mtlxCyclesEmit(e, "uv_unit_map", mtlxCyclesNode("uvmap"), "uv");
        e.share(kStandardUv, uvConnection);
    }
    const Value unit = uvUnitLength(m, mtlxCyclesConnected(Kind::Vector2, uvConnection), bumped);
    if (!unit.valid) {
        return m.finish(Value());
    }
    const Value factor = isConstant(scale) ? constant(scale.constant[0] * kSobelScale) : m.fmath("multiply", "factor", scale, constant(kSobelScale));
    const Value distance = isConstant(factor) && isConstant(unit) ? constant(factor.constant[0] * unit.constant[0]) : m.fmath("multiply", "distance", factor, unit);
    MtlxNode node = mtlxCyclesNode("bump");
    mtlxCyclesSet(node, "height", height);
    mtlxCyclesSet(node, "distance", distance);
    mtlxCyclesSetFloat(node, "strength", 1.f);
    if (bumped.valid) {
        mtlxCyclesSet(node, "normal", bumped);
    }
    return m.finish(mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "", std::move(node), "normal")));
}

bool
expandFrame(MtlxExpansion& e)
{
    Math m(e);
    return m.finish(constant(static_cast<float>(MtlxFrameScope::current())));
}

bool
expandTime(MtlxExpansion& e)
{
    Math m(e);
    const Value fps = m.in("fps", Kind::Float);
    if (!fps.valid || !fps.connected) {
        const float rate = fps.valid && fps.constant[0] > 0.f ? fps.constant[0] : 24.f;
        return m.finish(constant(static_cast<float>(MtlxFrameScope::current()) / rate));
    }
    return m.finish(m.fmath("divide", "time", constant(static_cast<float>(MtlxFrameScope::current())), fps));
}

void
mapExpand(MtlxBackend& backend,
          const char* nodeDef,
          bool (*expand)(MtlxExpansion&),
          bool direct = false,
          std::initializer_list<const char*> approximate = {})
{
    MtlxNodeMapping mapping;
    mapping.expand = expand;
    mapping.direct = direct;
    for (const char* input : approximate) {
        mapping.inputs[input].approximate = true;
    }
    backend.map(nodeDef, mapping);
}
} // anon namespace

void
mapMtlxCyclesGeometry(MtlxBackend& backend)
{
    mapExpand(backend, "ND_position_vector3", expandPosition);
    mapExpand(backend, "ND_normal_vector3", expandNormal);
    mapExpand(backend, "ND_tangent_vector3", expandTangent);
    mapExpand(backend, "ND_bitangent_vector3", expandBitangent);
    mapExpand(backend, "ND_texcoord_vector2", expandTexcoord);
    mapExpand(backend, "ND_texcoord_vector3", expandTexcoord);
    for (const char* type : { "integer", "boolean", "float", "color3", "color4", "vector2", "vector3", "vector4" }) {
        mapExpand(backend, (std::string("ND_geompropvalue_") + type).c_str(), expandGeomPropValue);
    }
    for (const char* type : { "float", "color3", "color4" }) {
        mapExpand(backend, (std::string("ND_geomcolor_") + type).c_str(), expandGeomColor);
    }
    for (const char* type : { "float", "color3", "color4", "vector2", "vector3", "vector4" }) {
        mapExpand(backend, (std::string("ND_image_") + type).c_str(), expandImage, false, { "layer", "framerange", "frameoffset", "frameendaction" });
    }
    MtlxNodeMapping heightToNormal;
    heightToNormal.expand = expandHeightToNormal;
    heightToNormal.readers = { "ND_normalmap_float", "ND_normalmap_vector2" };
    heightToNormal.readerInput = "in";
    heightToNormal.readerError = "only a heighttonormal read by a normalmap translates, as a Bump node";
    backend.map("ND_heighttonormal_vector3", std::move(heightToNormal));
    mapExpand(backend, "ND_normalmap_float", expandNormalMap);
    mapExpand(backend, "ND_normalmap_vector2", expandNormalMap);
    mapExpand(backend, "ND_bump_vector3", expandBump, true);
    mapExpand(backend, "ND_viewdirection_vector3", expandViewDirection);
    for (const char* family : { "ramplr", "ramptb", "splitlr", "splittb" }) {
        const std::string name = family;
        const bool horizontal = name.back() == 'r';
        const bool split = name.compare(0, 5, "split") == 0;
        for (const char* type : { "float", "color3", "color4", "vector2", "vector3", "vector4" }) {
            Kind kind;
            kindOfType(type, &kind);
            MtlxNodeMapping mapping;
            mapping.expand = [horizontal, split, kind](MtlxExpansion& e) { return expandGradient(e, horizontal, split, kind); };
            backend.map("ND_" + name + "_" + type, std::move(mapping));
        }
    }
    mapExpand(backend, "ND_frame_float", expandFrame);
    mapExpand(backend, "ND_time_float", expandTime);
}

NATRON_NAMESPACE_EXIT
