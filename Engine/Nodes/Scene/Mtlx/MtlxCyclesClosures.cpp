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

#include "MtlxCyclesClosures.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESCLOSURES_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESCLOSURES_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESCLOSURES_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
using Kind = MtlxCyclesKind;
using Value = MtlxCyclesValue;

// A closure in the native network; absent when the MaterialX input was left unconnected.
struct Closure {
    bool present = false;
    MtlxConnection connection;
};

// The reflectance a Schlick curve with F90 = 1 has at the 82 degrees Cycles' F82 tint is relative to.
const float kSchlickAt82 = std::pow(6.f / 7.f, 5.f);

// Cycles' Fresnel layer weight takes eta = 1 / (1 - blend); this blend is an IOR of 1.5.
const float kDefaultLayerIor = 1.5f;

Value
constant(float v)
{
    return mtlxCyclesConstant(Kind::Float, v);
}

Value
colour(float r, float g, float b)
{
    return mtlxCyclesConstant(Kind::Colour3, r, g, b);
}

bool
isConstant(const Value& v)
{
    return v.valid && !v.connected;
}

bool
isOne(const Value& v)
{
    if (!isConstant(v)) {
        return false;
    }
    const int count = std::min(mtlxCyclesComponentCount(v.kind), 3);
    for (int i = 0; i < count; ++i) {
        if (v.constant[i] != 1.f) {
            return false;
        }
    }
    return true;
}

Value
asKind(Value v, Kind kind)
{
    v.kind = kind;
    return v;
}

MtlxParameter
colourParameter(float r, float g, float b)
{
    return MtlxParameter { VtValue(GfVec3f(r, g, b)), "color3", std::string() };
}

std::string
stringOf(const VtValue& value)
{
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }
    if (value.IsHolding<TfToken>()) {
        return value.UncheckedGet<TfToken>().GetString();
    }
    return std::string();
}

bool
holdsColour(const MtlxNode& node, const char* socket, float out[3])
{
    const auto it = node.parameters.find(socket);
    if (it == node.parameters.end() || !it->second.value.IsHolding<GfVec3f>()) {
        return false;
    }
    const GfVec3f& v = it->second.value.UncheckedGet<GfVec3f>();
    std::copy(v.data(), v.data() + 3, out);
    return true;
}

// Every expansion's working state: the closure and arithmetic helpers, each folding constants so a
// default-valued material adds no node beyond the closures themselves.
class Builder {
public:
    explicit Builder(MtlxExpansion& expansion)
        : e(expansion)
    {
    }

    Value in(const char* input, Kind kind) const
    {
        return resolve(mtlxCyclesInput(e, input, kind));
    }

    std::string text(const char* input, const char* fallback) const
    {
        const auto it = e.source().parameters.find(input);
        const std::string value = it == e.source().parameters.end() ? std::string() : stringOf(it->second.value);
        return value.empty() ? std::string(fallback) : value;
    }

    // A connection to a constant node reads as the constant, so the arithmetic folds through
    // constants a nodegraph routed through a constant node.
    Value resolve(const Value& v) const
    {
        if (!v.valid || !v.connected || v.kind == Kind::Vector4 || v.kind == Kind::Colour4) {
            return v;
        }
        const MtlxNode* node = e.nativeNode(v.connection.node);
        if (!node || !node->connections.empty()) {
            return v;
        }
        const auto it = node->parameters.find("value");
        if (it == node->parameters.end()) {
            return v;
        }
        const VtValue& x = it->second.value;
        if (node->nodeDef == "cycles_value" && v.kind == Kind::Float && x.IsHolding<float>()) {
            return constant(x.UncheckedGet<float>());
        }
        if (node->nodeDef == "cycles_color" && v.kind != Kind::Float && x.IsHolding<GfVec3f>()) {
            const GfVec3f& c = x.UncheckedGet<GfVec3f>();
            return mtlxCyclesConstant(v.kind, c[0], c[1], c[2]);
        }
        return v;
    }

    Closure closureInput(const char* input) const
    {
        Closure c;
        const auto it = e.source().connections.find(input);
        if (it != e.source().connections.end()) {
            c.present = true;
            c.connection = it->second;
        }
        return c;
    }

    Closure emitClosure(const char* suffix, MtlxNode node, const char* output)
    {
        Closure c;
        c.present = true;
        c.connection = mtlxCyclesEmit(e, suffix, std::move(node), output);
        return c;
    }

    // An expansion's output: a missing closure is a closure that adds nothing.
    bool finish(Closure c, const char* output = "out")
    {
        if (!c.present) {
            MtlxNode zero = mtlxCyclesNode("emission");
            zero.parameters["color"] = colourParameter(0.f, 0.f, 0.f);
            mtlxCyclesSetFloat(zero, "strength", 0.f);
            c = emitClosure("empty", std::move(zero), "Emission");
        }
        e.setOutput(output, c.connection);
        return true;
    }

    // Float arithmetic

    Value mul(const Value& a, const Value& b)
    {
        return binary("multiply", a, b, [](float x, float y) { return x * y; });
    }

    Value add(const Value& a, const Value& b)
    {
        return binary("add", a, b, [](float x, float y) { return x + y; });
    }

    Value sub(const Value& a, const Value& b)
    {
        return binary("subtract", a, b, [](float x, float y) { return x - y; });
    }

    Value div(const Value& a, const Value& b)
    {
        return binary("divide", a, b, [](float x, float y) { return y == 0.f ? 0.f : x / y; });
    }

    Value pow(const Value& a, const Value& b)
    {
        return binary("power", a, b, [](float x, float y) { return x <= 0.f && y != 0.f ? 0.f : std::pow(x, y); });
    }

    Value min(const Value& a, const Value& b)
    {
        return binary("minimum", a, b, [](float x, float y) { return std::min(x, y); });
    }

    Value max(const Value& a, const Value& b)
    {
        return binary("maximum", a, b, [](float x, float y) { return std::max(x, y); });
    }

    Value clamp(const Value& a, float lo, float hi)
    {
        return min(max(a, constant(lo)), constant(hi));
    }

    Value sqrt(const Value& a)
    {
        if (!a.valid) {
            return Value();
        }
        if (isConstant(a)) {
            return constant(std::sqrt(std::max(a.constant[0], 0.f)));
        }
        return emitMath("sqrt", a, constant(0.f));
    }

    // Colour arithmetic

    // A colour times a float or colour weight. A float goes through the vector scale since the math
    // node is float only.
    Value mulColour(const Value& c, const Value& w)
    {
        if (!c.valid || !w.valid) {
            return Value();
        }
        const bool weightIsFloat = w.kind == Kind::Float;
        if (isConstant(c) && isConstant(w)) {
            return colour(c.constant[0] * w.constant[0], c.constant[1] * w.constant[weightIsFloat ? 0 : 1], c.constant[2] * w.constant[weightIsFloat ? 0 : 2]);
        }
        if (isOne(w)) {
            return c;
        }
        MtlxNode node = mtlxCyclesNode("vector_math");
        mtlxCyclesSet(node, "vector1", asKind(c, Kind::Vector3));
        if (weightIsFloat) {
            mtlxCyclesSetEnum(node, "math_type", "scale");
            mtlxCyclesSet(node, "scale", w);
        } else {
            mtlxCyclesSetEnum(node, "math_type", "multiply");
            mtlxCyclesSet(node, "vector2", asKind(w, Kind::Vector3));
        }
        return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, "scaled", std::move(node), "vector"));
    }

    Value addColour(const Value& a, const Value& b)
    {
        if (!a.valid || !b.valid) {
            return a.valid ? a : b;
        }
        if (isConstant(a) && isConstant(b)) {
            return colour(a.constant[0] + b.constant[0], a.constant[1] + b.constant[1], a.constant[2] + b.constant[2]);
        }
        MtlxNode node = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(node, "math_type", "add");
        mtlxCyclesSet(node, "vector1", asKind(a, Kind::Vector3));
        mtlxCyclesSet(node, "vector2", asKind(b, Kind::Vector3));
        return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, "added", std::move(node), "vector"));
    }

    // a lerped to b by fac.
    Value mixColour(const Value& a, const Value& b, const Value& fac)
    {
        if (!a.valid || !b.valid || !fac.valid) {
            return a;
        }
        if (isConstant(fac)) {
            const float t = fac.constant[0];
            if (t <= 0.f) {
                return a;
            }
            if (t >= 1.f) {
                return b;
            }
            if (isConstant(a) && isConstant(b)) {
                return colour(a.constant[0] + t * (b.constant[0] - a.constant[0]), a.constant[1] + t * (b.constant[1] - a.constant[1]), a.constant[2] + t * (b.constant[2] - a.constant[2]));
            }
        }
        MtlxNode node = mtlxCyclesNode("mix");
        mtlxCyclesSetEnum(node, "mix_type", "mix");
        mtlxCyclesSet(node, "fac", fac);
        mtlxCyclesSet(node, "color1", asKind(a, Kind::Colour3));
        mtlxCyclesSet(node, "color2", asKind(b, Kind::Colour3));
        return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, "mixed", std::move(node), "color"));
    }

    Value luminance(const Value& c)
    {
        if (!c.valid || c.kind == Kind::Float) {
            return c;
        }
        if (isConstant(c)) {
            return constant(0.2126f * c.constant[0] + 0.7152f * c.constant[1] + 0.0722f * c.constant[2]);
        }
        MtlxNode node = mtlxCyclesNode("rgb_to_bw");
        mtlxCyclesSet(node, "color", asKind(c, Kind::Colour3));
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, "luminance", std::move(node), "val"));
    }

    // Closures

    // The closure scaled by weight in [0, 1]: a mix with nothing.
    Closure weighted(const Closure& c, const Value& weight)
    {
        const Value w = resolve(weight);
        if (!c.present || !w.valid || isOne(w)) {
            return c;
        }
        MtlxNode node = mtlxCyclesNode("mix_closure");
        mtlxCyclesSet(node, "fac", w);
        node.connections["closure2"] = c.connection;
        return emitClosure("weighted", std::move(node), "Closure");
    }

    // fac of bg toward fg.
    Closure mixClosures(const Closure& bg, const Closure& fg, const Value& fac)
    {
        const Value f = resolve(fac);
        if (!bg.present && !fg.present) {
            return Closure();
        }
        if (isConstant(f)) {
            if (f.constant[0] <= 0.f) {
                return bg;
            }
            if (f.constant[0] >= 1.f) {
                return fg;
            }
        }
        MtlxNode node = mtlxCyclesNode("mix_closure");
        mtlxCyclesSet(node, "fac", f);
        if (bg.present) {
            node.connections["closure1"] = bg.connection;
        }
        if (fg.present) {
            node.connections["closure2"] = fg.connection;
        }
        return emitClosure("mix", std::move(node), "Closure");
    }

    Closure addClosures(const Closure& a, const Closure& b)
    {
        if (!a.present || !b.present) {
            return a.present ? a : b;
        }
        MtlxNode node = mtlxCyclesNode("add_closure");
        node.connections["closure1"] = a.connection;
        node.connections["closure2"] = b.connection;
        return emitClosure("add", std::move(node), "Closure");
    }

    // c times weight, a float or a colour. A colour weight cannot be a mix, so the nodes the closure
    // is made of get their colour multiplied in a copy; the closure it was made of stays as it is for
    // whatever else reads it. What has no colour to scale is weighed by the weight's luminance.
    Closure scale(const Closure& c, const Value& weight)
    {
        const Value w = resolve(weight);
        if (!c.present || !w.valid || isOne(w)) {
            return c;
        }
        Closure scaled;
        if (scaleByColour(c, w, &scaled)) {
            return scaled;
        }
        return weighted(c, luminance(w));
    }

    // The IOR of the Fresnel a layer's top is assumed to have: its own when it is a single dielectric
    // with a constant one.
    float topIor(const Closure& top) const
    {
        const MtlxNode* node = top.present ? e.nativeNode(top.connection.node) : nullptr;
        if (!node) {
            return kDefaultLayerIor;
        }
        const char* const socket = node->nodeDef == "cycles_principled_bsdf" ? "ior" : node->nodeDef == "cycles_glass_bsdf" ? "IOR"
                                                                                                                            : nullptr;
        if (socket) {
            const auto it = node->parameters.find(socket);
            if (it != node->parameters.end() && it->second.value.IsHolding<float>() && it->second.value.UncheckedGet<float>() > 1.0001f) {
                return it->second.value.UncheckedGet<float>();
            }
            return kDefaultLayerIor;
        }
        if (node->nodeDef == "cycles_mix_closure") {
            const auto first = node->connections.find("closure1");
            const auto second = node->connections.find("closure2");
            if (first == node->connections.end() && second != node->connections.end()) {
                Closure inner;
                inner.present = true;
                inner.connection = second->second;
                return topIor(inner);
            }
        }
        return kDefaultLayerIor;
    }

    // Anisotropic roughness (alpha along the tangent and across it) as Cycles takes it: a roughness
    // whose square is the geometric mean of both alphas, and an anisotropy that gives their ratio
    // under Cycles' aspect = sqrt(1 - 0.9 anisotropy).
    bool roughness(const char* input, Value* isotropic, Value* anisotropy)
    {
        const Value v = in(input, Kind::Vector2);
        Value alpha[4];
        if (!v.valid || !mtlxCyclesComponents(e, "roughness_split", v, alpha)) {
            return e.fail(std::string("input '") + input + "' is not a vector2");
        }
        *isotropic = pow(mul(alpha[0], alpha[1]), constant(0.25f));
        *anisotropy = clamp(div(sub(constant(1.f), div(alpha[1], alpha[0])), constant(0.9f)), -1.f, 1.f);
        return true;
    }

    void setNormal(MtlxNode& node) const
    {
        const Value normal = mtlxCyclesInput(e, "normal", Kind::Vector3);
        if (normal.valid && normal.connected) {
            mtlxCyclesSet(node, "normal", normal);
        }
    }

    void setTangent(MtlxNode& node) const
    {
        const Value tangent = mtlxCyclesInput(e, "tangent", Kind::Vector3);
        if (tangent.valid && tangent.connected) {
            mtlxCyclesSet(node, "tangent", tangent);
        }
    }

    void setThinFilm(MtlxNode& node) const
    {
        mtlxCyclesSet(node, "thin_film_thickness", in("thinfilm_thickness", Kind::Float));
        mtlxCyclesSet(node, "thin_film_ior", in("thinfilm_ior", Kind::Float));
    }

    MtlxExpansion& e;

private:
    template <typename Fold>
    Value binary(const char* type, const Value& a, const Value& b, Fold fold)
    {
        if (!a.valid || !b.valid) {
            return Value();
        }
        if (isConstant(a) && isConstant(b)) {
            return constant(fold(a.constant[0], b.constant[0]));
        }
        return emitMath(type, a, b);
    }

    Value emitMath(const char* type, const Value& a, const Value& b)
    {
        MtlxNode node = mtlxCyclesNode("math");
        mtlxCyclesSetEnum(node, "math_type", type);
        mtlxCyclesSet(node, "value1", a);
        mtlxCyclesSet(node, "value2", b);
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, type, std::move(node), "value"));
    }

    bool scaleColourSocket(MtlxNode& node, const char* socket, const Value& w, float fallback)
    {
        Value current;
        const auto connection = node.connections.find(socket);
        float c[3];
        if (connection != node.connections.end()) {
            current = mtlxCyclesConnected(Kind::Colour3, connection->second);
        } else if (holdsColour(node, socket, c)) {
            current = colour(c[0], c[1], c[2]);
        } else {
            current = colour(fallback, fallback, fallback);
        }
        const Value scaled = mulColour(current, w);
        if (!scaled.valid) {
            return false;
        }
        mtlxCyclesSet(node, socket, scaled);
        return true;
    }

    bool scaleByColour(const Closure& c, const Value& w, Closure* out)
    {
        const MtlxNode* node = e.nativeNode(c.connection.node);
        if (!node) {
            return false;
        }
        MtlxNode copy = *node;
        const std::string& def = node->nodeDef;
        if (def == "cycles_mix_closure" || def == "cycles_add_closure") {
            for (const char* socket : { "closure1", "closure2" }) {
                const auto it = copy.connections.find(socket);
                if (it != copy.connections.end()) {
                    Closure child;
                    child.present = true;
                    child.connection = it->second;
                    it->second = scale(child, w).connection;
                }
            }
            *out = emitClosure("scaled", std::move(copy), c.connection.output.c_str());
            return true;
        }
        bool ok = false;
        if (def == "cycles_absorption_volume" || def == "cycles_scatter_volume") {
            const auto connection = copy.connections.find("density");
            Value density = constant(1.f);
            if (connection != copy.connections.end()) {
                density = mtlxCyclesConnected(Kind::Float, connection->second);
            } else {
                const auto parameter = copy.parameters.find("density");
                if (parameter != copy.parameters.end() && parameter->second.value.IsHolding<float>()) {
                    density = constant(parameter->second.value.UncheckedGet<float>());
                }
            }
            const Value scaled = mul(density, luminance(w));
            if (scaled.valid) {
                mtlxCyclesSet(copy, "density", scaled);
                ok = true;
            }
        } else if (def == "cycles_diffuse_bsdf" || def == "cycles_translucent_bsdf" || def == "cycles_sheen_bsdf" || def == "cycles_glass_bsdf" || def == "cycles_refraction_bsdf" || def == "cycles_glossy_bsdf" || def == "cycles_subsurface_scattering" || def == "cycles_transparent_bsdf") {
            ok = scaleColourSocket(copy, "color", w, 0.8f);
        } else if (def == "cycles_principled_bsdf") {
            ok = scaleColourSocket(copy, "base_color", w, 0.8f) && scaleColourSocket(copy, "specular_tint", w, 1.f);
        }
        if (!ok) {
            return false;
        }
        *out = emitClosure("scaled", std::move(copy), c.connection.output.c_str());
        return true;
    }
};

// BSDFs

Closure
diffuse(Builder& b, const char* type, bool withRoughness)
{
    MtlxNode node = mtlxCyclesNode(type);
    mtlxCyclesSet(node, "color", b.in("color", Kind::Colour3));
    if (withRoughness) {
        mtlxCyclesSet(node, "roughness", b.in("roughness", Kind::Float));
    }
    b.setNormal(node);
    return b.emitClosure("bsdf", std::move(node), "BSDF");
}

bool
expandDiffuse(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.weighted(diffuse(b, "diffuse_bsdf", true), b.in("weight", Kind::Float)));
}

bool
expandTranslucent(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.weighted(diffuse(b, "translucent_bsdf", false), b.in("weight", Kind::Float)));
}

bool
expandSheen(MtlxExpansion& e)
{
    Builder b(e);
    MtlxNode node = mtlxCyclesNode("sheen_bsdf");
    mtlxCyclesSetEnum(node, "distribution", "microfiber");
    mtlxCyclesSet(node, "color", b.in("color", Kind::Colour3));
    mtlxCyclesSet(node, "roughness", b.in("roughness", Kind::Float));
    b.setNormal(node);
    return b.finish(b.weighted(b.emitClosure("bsdf", std::move(node), "BSDF"), b.in("weight", Kind::Float)));
}

bool
expandSubsurface(MtlxExpansion& e)
{
    Builder b(e);
    MtlxNode node = mtlxCyclesNode("subsurface_scattering");
    mtlxCyclesSetEnum(node, "method", "random_walk");
    // Cycles scales the radius by 0.005 unless told otherwise; the radius here is already in scene units.
    mtlxCyclesSetFloat(node, "scale", 1.f);
    mtlxCyclesSet(node, "color", b.in("color", Kind::Colour3));
    mtlxCyclesSet(node, "radius", asKind(b.in("radius", Kind::Colour3), Kind::Vector3));
    mtlxCyclesSet(node, "subsurface_anisotropy", b.in("anisotropy", Kind::Float));
    b.setNormal(node);
    return b.finish(b.weighted(b.emitClosure("bsdf", std::move(node), "BSSRDF"), b.in("weight", Kind::Float)));
}

bool
expandDielectric(MtlxExpansion& e)
{
    Builder b(e);
    const std::string mode = b.text("scatter_mode", "R");
    if (mode != "R" && mode != "T" && mode != "RT") {
        return e.fail("unknown scatter_mode '" + mode + "'");
    }
    Value roughness;
    Value anisotropy;
    if (!b.roughness("roughness", &roughness, &anisotropy)) {
        return false;
    }
    const Value tint = b.in("tint", Kind::Colour3);
    const Value ior = b.in("ior", Kind::Float);
    MtlxNode node;
    if (mode == "R") {
        // Cycles has no reflection-only dielectric closure. A Principled BSDF with a black base, no
        // metal and no transmission is exactly that: its specular layer with the IOR's Fresnel and
        // nothing underneath.
        node = mtlxCyclesNode("principled_bsdf");
        node.parameters["base_color"] = colourParameter(0.f, 0.f, 0.f);
        mtlxCyclesSetFloat(node, "specular_ior_level", 0.5f);
        mtlxCyclesSet(node, "specular_tint", tint);
        mtlxCyclesSet(node, "ior", ior);
        mtlxCyclesSet(node, "roughness", roughness);
        mtlxCyclesSet(node, "anisotropic", anisotropy);
        b.setThinFilm(node);
        b.setTangent(node);
    } else {
        // Glass and refraction have no anisotropy, so the roughness is the geometric mean of both.
        node = mtlxCyclesNode(mode == "T" ? "refraction_bsdf" : "glass_bsdf");
        mtlxCyclesSetEnum(node, "distribution", mode == "T" ? "ggx" : "multi_ggx");
        mtlxCyclesSet(node, "color", tint);
        mtlxCyclesSet(node, "IOR", ior);
        mtlxCyclesSet(node, "roughness", roughness);
        if (mode == "RT") {
            b.setThinFilm(node);
        }
    }
    b.setNormal(node);
    return b.finish(b.weighted(b.emitClosure("bsdf", std::move(node), "BSDF"), b.in("weight", Kind::Float)));
}

bool
expandConductor(MtlxExpansion& e)
{
    Builder b(e);
    Value roughness;
    Value anisotropy;
    if (!b.roughness("roughness", &roughness, &anisotropy)) {
        return false;
    }
    MtlxNode node = mtlxCyclesNode("metallic_bsdf");
    mtlxCyclesSetEnum(node, "fresnel_type", "physical_conductor");
    mtlxCyclesSetEnum(node, "distribution", "multi_ggx");
    mtlxCyclesSet(node, "ior", asKind(b.in("ior", Kind::Colour3), Kind::Vector3));
    mtlxCyclesSet(node, "k", asKind(b.in("extinction", Kind::Colour3), Kind::Vector3));
    mtlxCyclesSet(node, "roughness", roughness);
    mtlxCyclesSet(node, "anisotropy", anisotropy);
    b.setThinFilm(node);
    b.setNormal(node);
    b.setTangent(node);
    return b.finish(b.weighted(b.emitClosure("bsdf", std::move(node), "BSDF"), b.in("weight", Kind::Float)));
}

bool
expandGeneralizedSchlick(MtlxExpansion& e)
{
    Builder b(e);
    const std::string mode = b.text("scatter_mode", "R");
    if (mode != "R" && mode != "T" && mode != "RT") {
        return e.fail("unknown scatter_mode '" + mode + "'");
    }
    Value roughness;
    Value anisotropy;
    if (!b.roughness("roughness", &roughness, &anisotropy)) {
        return false;
    }
    const Value color0 = b.in("color0", Kind::Colour3);
    MtlxNode node;
    if (mode == "R") {
        // Cycles' F82 conductor is a Schlick curve with F90 = 1 and a tint on its value at 82 degrees,
        // so color82 becomes that tint. color90 and the exponent have no place in it.
        const Value color82 = b.in("color82", Kind::Colour3);
        Value f0[4];
        Value f82[4];
        if (!color0.valid || !color82.valid || !mtlxCyclesComponents(e, "color0_split", color0, f0) || !mtlxCyclesComponents(e, "color82_split", color82, f82)) {
            return e.fail("color0 or color82 is not a colour");
        }
        Value tint[4];
        for (int i = 0; i < 3; ++i) {
            const Value schlick = b.add(f0[i], b.mul(b.sub(constant(1.f), f0[i]), constant(kSchlickAt82)));
            tint[i] = b.clamp(b.div(f82[i], schlick), 0.f, 1.f);
        }
        node = mtlxCyclesNode("metallic_bsdf");
        mtlxCyclesSetEnum(node, "fresnel_type", "f82");
        mtlxCyclesSetEnum(node, "distribution", "multi_ggx");
        mtlxCyclesSet(node, "color", color0);
        mtlxCyclesSet(node, "edge_tint", mtlxCyclesCombine(e, "edge_tint", Kind::Colour3, tint));
        mtlxCyclesSet(node, "roughness", roughness);
        mtlxCyclesSet(node, "anisotropy", anisotropy);
        b.setThinFilm(node);
        b.setTangent(node);
    } else {
        // Transmission has no F82 form. The IOR whose normal-incidence reflectance is the mean of
        // color0 stands in, which needs color0 to be a constant.
        if (!isConstant(color0)) {
            return e.fail("a connected color0 has no IOR to give a transmitting generalized_schlick_bsdf");
        }
        const float f = std::min(std::max((color0.constant[0] + color0.constant[1] + color0.constant[2]) / 3.f, 0.f), 0.99f);
        const float root = std::sqrt(f);
        node = mtlxCyclesNode(mode == "T" ? "refraction_bsdf" : "glass_bsdf");
        mtlxCyclesSetEnum(node, "distribution", mode == "T" ? "ggx" : "multi_ggx");
        mtlxCyclesSet(node, "color", colour(1.f, 1.f, 1.f));
        mtlxCyclesSetFloat(node, "IOR", std::max((1.f + root) / (1.f - root), 1.0001f));
        mtlxCyclesSet(node, "roughness", roughness);
        if (mode == "RT") {
            b.setThinFilm(node);
        }
    }
    b.setNormal(node);
    return b.finish(b.weighted(b.emitClosure("bsdf", std::move(node), "BSDF"), b.in("weight", Kind::Float)));
}

// Closure combinators

bool
expandMixBsdf(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.mixClosures(b.closureInput("bg"), b.closureInput("fg"), b.in("mix", Kind::Float)));
}

bool
expandAddBsdf(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.addClosures(b.closureInput("in1"), b.closureInput("in2")));
}

bool
expandMultiplyBsdfFloat(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.scale(b.closureInput("in1"), b.in("in2", Kind::Float)));
}

bool
expandMultiplyBsdfColour(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.scale(b.closureInput("in1"), b.in("in2", Kind::Colour3)));
}

// A weighted mix of the top and the base, the way a glossy shader is layered over a diffuse one: the
// base is seen through what the top does not reflect, so it is weighed by one minus the Fresnel of
// the top's IOR, and the top is added as it is. The top's own angular falloff and its albedo are not
// modelled, hence the layer inputs are flagged approximate.
bool
expandLayer(MtlxExpansion& e)
{
    Builder b(e);
    const Closure top = b.closureInput("top");
    const Closure base = b.closureInput("base");
    if (!top.present || !base.present) {
        return b.finish(top.present ? top : base);
    }
    MtlxNode fresnel = mtlxCyclesNode("layer_weight");
    mtlxCyclesSetFloat(fresnel, "blend", 1.f - 1.f / b.topIor(top));
    const Value factor = mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, "fresnel", std::move(fresnel), "fresnel"));
    return b.finish(b.addClosures(top, b.mixClosures(base, Closure(), factor)));
}

// EDFs, carried as the colour they emit.

bool
expandUniformEdf(MtlxExpansion& e)
{
    Builder b(e);
    return mtlxCyclesOutput(e, "out", b.in("color", Kind::Colour3));
}

bool
expandMixEdf(MtlxExpansion& e)
{
    Builder b(e);
    const Value bg = b.in("bg", Kind::Colour3);
    const Value fg = b.in("fg", Kind::Colour3);
    const Value black = colour(0.f, 0.f, 0.f);
    return mtlxCyclesOutput(e, "out", b.mixColour(bg.valid ? bg : black, fg.valid ? fg : black, b.in("mix", Kind::Float)));
}

bool
expandAddEdf(MtlxExpansion& e)
{
    Builder b(e);
    const Value sum = b.addColour(b.in("in1", Kind::Colour3), b.in("in2", Kind::Colour3));
    return mtlxCyclesOutput(e, "out", sum.valid ? sum : colour(0.f, 0.f, 0.f));
}

bool
expandMultiplyEdfFloat(MtlxExpansion& e)
{
    Builder b(e);
    const Value scaled = b.mulColour(b.in("in1", Kind::Colour3), b.in("in2", Kind::Float));
    return mtlxCyclesOutput(e, "out", scaled.valid ? scaled : colour(0.f, 0.f, 0.f));
}

bool
expandMultiplyEdfColour(MtlxExpansion& e)
{
    Builder b(e);
    const Value scaled = b.mulColour(b.in("in1", Kind::Colour3), b.in("in2", Kind::Colour3));
    return mtlxCyclesOutput(e, "out", scaled.valid ? scaled : colour(0.f, 0.f, 0.f));
}

// The base emission times a Schlick factor of the angle between the view and the normal.
bool
expandGeneralizedSchlickEdf(MtlxExpansion& e)
{
    Builder b(e);
    const Value base = b.in("base", Kind::Colour3);
    if (!base.valid) {
        return mtlxCyclesOutput(e, "out", colour(0.f, 0.f, 0.f));
    }
    const std::string geometry = e.addNode("geometry", mtlxCyclesNode("geometry"));
    MtlxNode dot = mtlxCyclesNode("vector_math");
    mtlxCyclesSetEnum(dot, "math_type", "dot_product");
    dot.connections["vector1"] = MtlxConnection { geometry, "incoming" };
    dot.connections["vector2"] = MtlxConnection { geometry, "normal" };
    const Value cosine = mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, "cosine", std::move(dot), "value"));
    MtlxNode absolute = mtlxCyclesNode("math");
    mtlxCyclesSetEnum(absolute, "math_type", "absolute");
    mtlxCyclesSet(absolute, "value1", cosine);
    const Value facing = mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, "facing", std::move(absolute), "value"));
    const Value t = b.pow(b.sub(constant(1.f), facing), b.in("exponent", Kind::Float));
    const Value factor = b.mixColour(b.in("color0", Kind::Colour3), b.in("color90", Kind::Colour3), t);
    return mtlxCyclesOutput(e, "out", b.mulColour(base, factor));
}

// Shader constructors

// The closure plus the emission an EDF input carries.
Closure
withEmission(Builder& b, const Closure& closure)
{
    const Value edf = mtlxCyclesInput(b.e, "edf", Kind::Colour3);
    if (!edf.valid || !edf.connected) {
        return closure;
    }
    MtlxNode emission = mtlxCyclesNode("emission");
    mtlxCyclesSet(emission, "color", edf);
    mtlxCyclesSetFloat(emission, "strength", 1.f);
    return b.addClosures(closure, b.emitClosure("emission", std::move(emission), "Emission"));
}

bool
expandSurface(MtlxExpansion& e)
{
    Builder b(e);
    Closure result = withEmission(b, b.closureInput("bsdf"));
    const Value opacity = b.in("opacity", Kind::Float);
    if (opacity.valid && !(isConstant(opacity) && opacity.constant[0] >= 1.f)) {
        MtlxNode clear = mtlxCyclesNode("transparent_bsdf");
        clear.parameters["color"] = colourParameter(1.f, 1.f, 1.f);
        result = b.mixClosures(b.emitClosure("transparent", std::move(clear), "BSDF"), result, opacity);
    }
    return b.finish(result);
}

// MaterialX's unlit surface: the emission colour times its weight, mixed toward a transparent
// closure tinted by transmission_color as transmission rises, and toward clear as opacity falls.
bool
expandSurfaceUnlit(MtlxExpansion& e)
{
    Builder b(e);
    const Value emission = b.in("emission", Kind::Float);
    const Value emissionColour = b.in("emission_color", Kind::Colour3);
    const Value transmission = b.in("transmission", Kind::Float);
    const Value transmissionColour = b.in("transmission_color", Kind::Colour3);
    const Value opacity = b.in("opacity", Kind::Float);
    if (!emission.valid || !emissionColour.valid || !transmission.valid || !transmissionColour.valid || !opacity.valid) {
        return e.fail("an input of the unlit surface has no value of the expected type");
    }
    MtlxNode glow = mtlxCyclesNode("emission");
    mtlxCyclesSet(glow, "color", b.mulColour(emissionColour, emission));
    mtlxCyclesSetFloat(glow, "strength", 1.f);
    Closure result = b.emitClosure("emission", std::move(glow), "Emission");

    if (!isConstant(transmission) || transmission.constant[0] > 0.f) {
        MtlxNode tint = mtlxCyclesNode("transparent_bsdf");
        mtlxCyclesSet(tint, "color", transmissionColour);
        result = b.mixClosures(result, b.emitClosure("transmitted", std::move(tint), "BSDF"), transmission);
    }
    if (!(isConstant(opacity) && opacity.constant[0] >= 1.f)) {
        MtlxNode clear = mtlxCyclesNode("transparent_bsdf");
        clear.parameters["color"] = colourParameter(1.f, 1.f, 1.f);
        result = b.mixClosures(b.emitClosure("transparent", std::move(clear), "BSDF"), result, opacity);
    }
    return b.finish(result);
}

// A shader-typed value passed through unchanged; an unconnected one is a closure that adds nothing.
bool
expandDotClosure(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(b.closureInput("in"));
}

bool
expandDotDisplacement(MtlxExpansion& e)
{
    const auto input = e.source().connections.find("in");
    if (input == e.source().connections.end()) {
        return e.fail("the displacement to pass through is not connected");
    }
    e.setOutput("out", input->second);
    return true;
}

// Displacement is a vector in Cycles, so two of them blend like colours.
bool
expandMixDisplacement(MtlxExpansion& e)
{
    Builder b(e);
    const Value bg = mtlxCyclesInput(e, "bg", Kind::Vector3);
    const Value fg = mtlxCyclesInput(e, "fg", Kind::Vector3);
    if (!bg.connected && !fg.connected) {
        return e.fail("the displacements to mix are not connected");
    }
    const Value none = colour(0.f, 0.f, 0.f);
    MtlxNode node = mtlxCyclesNode("mix");
    mtlxCyclesSetEnum(node, "mix_type", "mix");
    mtlxCyclesSet(node, "fac", b.in("mix", Kind::Float));
    mtlxCyclesSet(node, "color1", bg.connected ? asKind(bg, Kind::Colour3) : none);
    mtlxCyclesSet(node, "color2", fg.connected ? asKind(fg, Kind::Colour3) : none);
    e.setOutput("out", mtlxCyclesEmit(e, "mixed", std::move(node), "color"));
    return true;
}

// Volumes. Cycles' absorption and scatter volumes take a colour and a density that multiply into the
// coefficient, so a constant coefficient splits into its largest channel as the density and the
// rest as the colour; a connected one keeps density 1 and is clamped by what a colour can hold.

bool
splitCoefficient(const Value& coefficient, float* density, Value* normalized)
{
    if (!coefficient.valid) {
        return false;
    }
    if (!isConstant(coefficient)) {
        *density = 1.f;
        *normalized = coefficient;
        return true;
    }
    const float largest = std::max(std::max(coefficient.constant[0], coefficient.constant[1]), std::max(coefficient.constant[2], 0.f));
    if (largest <= 0.f) {
        return false;
    }
    *density = largest;
    *normalized = colour(std::max(coefficient.constant[0], 0.f) / largest, std::max(coefficient.constant[1], 0.f) / largest, std::max(coefficient.constant[2], 0.f) / largest);
    return true;
}

Value
oneMinus(MtlxExpansion& e, const Value& c)
{
    if (isConstant(c)) {
        return colour(1.f - c.constant[0], 1.f - c.constant[1], 1.f - c.constant[2]);
    }
    MtlxNode clamped = mtlxCyclesNode("vector_math");
    mtlxCyclesSetEnum(clamped, "math_type", "minimum");
    mtlxCyclesSet(clamped, "vector1", asKind(c, Kind::Vector3));
    mtlxCyclesSet(clamped, "vector2", mtlxCyclesConstant(Kind::Vector3, 1.f, 1.f, 1.f));
    const MtlxConnection limited = mtlxCyclesEmit(e, "limited", std::move(clamped), "vector");
    MtlxNode inverse = mtlxCyclesNode("vector_math");
    mtlxCyclesSetEnum(inverse, "math_type", "subtract");
    mtlxCyclesSet(inverse, "vector1", mtlxCyclesConstant(Kind::Vector3, 1.f, 1.f, 1.f));
    mtlxCyclesSet(inverse, "vector2", mtlxCyclesConnected(Kind::Vector3, limited));
    return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, "inverse", std::move(inverse), "vector"));
}

Closure
absorptionVolume(Builder& b, const Value& coefficient)
{
    float density = 1.f;
    Value normalized;
    if (!splitCoefficient(coefficient, &density, &normalized)) {
        return Closure();
    }
    MtlxNode node = mtlxCyclesNode("absorption_volume");
    mtlxCyclesSet(node, "color", oneMinus(b.e, normalized));
    mtlxCyclesSetFloat(node, "density", density);
    return b.emitClosure("absorption", std::move(node), "Volume");
}

Closure
scatterVolume(Builder& b, const Value& coefficient, const Value& anisotropy)
{
    float density = 1.f;
    Value normalized;
    if (!splitCoefficient(coefficient, &density, &normalized)) {
        return Closure();
    }
    MtlxNode node = mtlxCyclesNode("scatter_volume");
    mtlxCyclesSet(node, "color", normalized);
    mtlxCyclesSetFloat(node, "density", density);
    mtlxCyclesSet(node, "anisotropy", anisotropy);
    return b.emitClosure("scatter", std::move(node), "Volume");
}

bool
expandAbsorptionVdf(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(absorptionVolume(b, b.in("absorption", Kind::Colour3)));
}

bool
expandAnisotropicVdf(MtlxExpansion& e)
{
    Builder b(e);
    const Closure absorption = absorptionVolume(b, b.in("absorption", Kind::Colour3));
    const Closure scatter = scatterVolume(b, b.in("scattering", Kind::Colour3), b.in("anisotropy", Kind::Float));
    return b.finish(b.addClosures(absorption, scatter));
}

bool
expandVolume(MtlxExpansion& e)
{
    Builder b(e);
    return b.finish(withEmission(b, b.closureInput("vdf")));
}

// Displacement. Cycles takes the height about a midlevel, and MaterialX has none, so it is 0.

bool
expandDisplacementFloat(MtlxExpansion& e)
{
    Builder b(e);
    MtlxNode node = mtlxCyclesNode("displacement");
    mtlxCyclesSet(node, "height", b.in("displacement", Kind::Float));
    mtlxCyclesSetFloat(node, "midlevel", 0.f);
    mtlxCyclesSet(node, "scale", b.in("scale", Kind::Float));
    e.setOutput("out", mtlxCyclesEmit(e, "displacement", std::move(node), "Displacement"));
    return true;
}

bool
expandDisplacementVector(MtlxExpansion& e)
{
    Builder b(e);
    MtlxNode node = mtlxCyclesNode("vector_displacement");
    mtlxCyclesSet(node, "vector", b.in("displacement", Kind::Colour3));
    mtlxCyclesSetFloat(node, "midlevel", 0.f);
    mtlxCyclesSet(node, "scale", b.in("scale", Kind::Float));
    mtlxCyclesSetEnum(node, "space", "tangent");
    e.setOutput("out", mtlxCyclesEmit(e, "displacement", std::move(node), "Displacement"));
    return true;
}

// Helper nodes the bxdf nodegraphs use

// Alpha as Cycles' microfacet models take it, which is what the BSDF roughness inputs carry.
bool
expandRoughnessAnisotropy(MtlxExpansion& e)
{
    Builder b(e);
    const Value roughness = b.in("roughness", Kind::Float);
    const Value anisotropy = b.in("anisotropy", Kind::Float);
    if (!roughness.valid || !anisotropy.valid) {
        return e.fail("roughness or anisotropy is not a float");
    }
    const Value alpha = b.clamp(b.mul(roughness, roughness), 1e-8f, 1.f);
    const Value aspect = b.sqrt(b.sub(constant(1.f), b.clamp(anisotropy, 0.f, 0.98f)));
    Value out[4];
    out[0] = b.min(b.div(alpha, aspect), constant(1.f));
    out[1] = b.mul(alpha, aspect);
    return mtlxCyclesOutput(e, "out", mtlxCyclesCombine(e, "alpha", Kind::Vector2, out));
}

bool
expandRoughnessDual(MtlxExpansion& e)
{
    Builder b(e);
    const Value roughness = b.in("roughness", Kind::Vector2);
    Value in[4];
    if (!roughness.valid || !mtlxCyclesComponents(e, "roughness_split", roughness, in)) {
        return e.fail("roughness is not a vector2");
    }
    Value out[4];
    for (int i = 0; i < 2; ++i) {
        out[i] = b.clamp(b.mul(in[i], in[i]), 1e-8f, 1.f);
    }
    return mtlxCyclesOutput(e, "out", mtlxCyclesCombine(e, "alpha", Kind::Vector2, out));
}

// The complex IOR whose normal-incidence reflectance is reflectivity and whose reflectance at grazing
// angles follows edge_color, per channel.
bool
expandArtisticIor(MtlxExpansion& e)
{
    Builder b(e);
    const Value reflectivity = b.in("reflectivity", Kind::Colour3);
    const Value edgeColour = b.in("edge_color", Kind::Colour3);
    Value r[4];
    Value g[4];
    if (!reflectivity.valid || !edgeColour.valid || !mtlxCyclesComponents(e, "reflectivity_split", reflectivity, r) || !mtlxCyclesComponents(e, "edge_color_split", edgeColour, g)) {
        return e.fail("reflectivity or edge_color is not a colour");
    }
    const Value one = constant(1.f);
    Value ior[4];
    Value extinction[4];
    for (int i = 0; i < 3; ++i) {
        const Value rc = b.clamp(r[i], 0.f, 0.99f);
        const Value gc = b.clamp(g[i], 0.f, 1.f);
        const Value root = b.sqrt(rc);
        const Value nMin = b.div(b.sub(one, rc), b.add(one, rc));
        const Value nMax = b.div(b.add(one, root), b.sub(one, root));
        const Value n = b.add(b.mul(nMax, b.sub(one, gc)), b.mul(nMin, gc));
        const Value plus = b.add(n, one);
        const Value minus = b.sub(n, one);
        const Value k2 = b.div(b.sub(b.mul(b.mul(plus, plus), rc), b.mul(minus, minus)), b.sub(one, rc));
        ior[i] = n;
        extinction[i] = b.sqrt(b.max(k2, constant(0.f)));
    }
    return mtlxCyclesOutput(e, "ior", mtlxCyclesCombine(e, "ior", Kind::Colour3, ior)) && mtlxCyclesOutput(e, "extinction", mtlxCyclesCombine(e, "extinction", Kind::Colour3, extinction));
}

void
mapClosure(MtlxBackend& backend, const char* nodeDef, MtlxExpandFn expand, std::initializer_list<const char*> approximate = {})
{
    MtlxNodeMapping mapping;
    mapping.expand = std::move(expand);
    for (const char* input : approximate) {
        MtlxInputMapping flagged;
        flagged.approximate = true;
        mapping.inputs[input] = flagged;
    }
    backend.map(nodeDef, std::move(mapping));
}
} // anon namespace

void
mapMtlxCyclesClosures(MtlxBackend& backend)
{
    // Cycles' diffuse roughness is Oren-Nayar, so a Burley roughness is only close to it.
    mapClosure(backend, "ND_oren_nayar_diffuse_bsdf", expandDiffuse, { "energy_compensation" });
    mapClosure(backend, "ND_burley_diffuse_bsdf", expandDiffuse, {});
    mapClosure(backend, "ND_translucent_bsdf", expandTranslucent);
    mapClosure(backend, "ND_dielectric_bsdf", expandDielectric, { "retroreflective" });
    mapClosure(backend, "ND_conductor_bsdf", expandConductor, { "retroreflective" });
    mapClosure(backend, "ND_generalized_schlick_bsdf", expandGeneralizedSchlick, { "color90", "exponent", "retroreflective" });
    mapClosure(backend, "ND_sheen_bsdf", expandSheen, { "mode" });
    mapClosure(backend, "ND_subsurface_bsdf", expandSubsurface);

    mapClosure(backend, "ND_layer_bsdf", expandLayer, { "top", "base" });
    mapClosure(backend, "ND_mix_bsdf", expandMixBsdf);
    mapClosure(backend, "ND_add_bsdf", expandAddBsdf);
    mapClosure(backend, "ND_multiply_bsdfF", expandMultiplyBsdfFloat);
    mapClosure(backend, "ND_multiply_bsdfC", expandMultiplyBsdfColour);

    mapClosure(backend, "ND_uniform_edf", expandUniformEdf);
    mapClosure(backend, "ND_generalized_schlick_edf", expandGeneralizedSchlickEdf);
    mapClosure(backend, "ND_mix_edf", expandMixEdf);
    mapClosure(backend, "ND_add_edf", expandAddEdf);
    mapClosure(backend, "ND_multiply_edfF", expandMultiplyEdfFloat);
    mapClosure(backend, "ND_multiply_edfC", expandMultiplyEdfColour);

    mapClosure(backend, "ND_surface", expandSurface, { "thin_walled" });
    mapClosure(backend, "ND_surface_unlit", expandSurfaceUnlit);
    mapClosure(backend, "ND_mix_surfaceshader", expandMixBsdf);
    mapClosure(backend, "ND_mix_volumeshader", expandMixBsdf);
    mapClosure(backend, "ND_mix_displacementshader", expandMixDisplacement);
    mapClosure(backend, "ND_dot_surfaceshader", expandDotClosure);
    mapClosure(backend, "ND_dot_volumeshader", expandDotClosure);
    mapClosure(backend, "ND_dot_displacementshader", expandDotDisplacement);

    mapClosure(backend, "ND_absorption_vdf", expandAbsorptionVdf);
    mapClosure(backend, "ND_anisotropic_vdf", expandAnisotropicVdf);
    mapClosure(backend, "ND_mix_vdf", expandMixBsdf);
    mapClosure(backend, "ND_add_vdf", expandAddBsdf);
    mapClosure(backend, "ND_multiply_vdfF", expandMultiplyBsdfFloat);
    mapClosure(backend, "ND_multiply_vdfC", expandMultiplyBsdfColour);
    mapClosure(backend, "ND_volume", expandVolume);

    mapClosure(backend, "ND_displacement_float", expandDisplacementFloat);
    mapClosure(backend, "ND_displacement_vector3", expandDisplacementVector);

    mapClosure(backend, "ND_roughness_anisotropy", expandRoughnessAnisotropy);
    mapClosure(backend, "ND_roughness_dual", expandRoughnessDual);
    mapClosure(backend, "ND_artistic_ior", expandArtisticIor);
}

NATRON_NAMESPACE_EXIT
